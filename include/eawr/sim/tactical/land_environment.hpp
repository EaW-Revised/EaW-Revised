#pragma once

// The environment records of a land battle and the weather that runs in the drawn one (docs/behaviour/walks/land-environment.md,
// WLEN-01..14). land_light.hpp draws the record (WLEN-02). The weather belongs to the simulation: it changes sight and accuracy.

#include "eawr/core/result.hpp"
#include "eawr/sim/math/fixed.hpp"
#include "eawr/sim/tactical/combat.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace eawr::sim::tactical {

// One environment record of the map, in map order: the fields the simulation reads.
struct LandEnvironment {
    std::string name;
    std::uint32_t weather_category{1}; // R-DEC-07: 1 where the map authors none; R-DEC-09: never below 0
    std::string weather_scenario;     // as the map spells it; empty: no weather
    friend bool operator==(const LandEnvironment&, const LandEnvironment&) = default;
};

// WLEN-04: the weather draws have a stream of their own, derived from the battle seed. It is part of the
// session's state, so every peer draws the same values, and it moves none of the battle's other draws.
[[nodiscard]] constexpr std::uint64_t land_environment_stream(const std::uint64_t seed) noexcept {
    return seed ^ 0x6c616e6420656e76ULL;
}
[[nodiscard]] constexpr std::uint64_t next_land_environment_word(std::uint64_t& stream) noexcept {
    stream += 0x9e3779b97f4a7c15ULL;
    auto word = stream;
    word = (word ^ (word >> 30U)) * 0xbf58476d1ce4e5b9ULL;
    word = (word ^ (word >> 27U)) * 0x94d049bb133111ebULL;
    return word ^ (word >> 31U);
}

// WLEN-07: the weather types of the data, in its own order.
enum class LandWeatherType : std::uint8_t { clear, ash, rain, sandstorm, snow };
inline constexpr std::uint8_t land_weather_type_count = 5;

struct LandWeatherPattern {
    LandWeatherType type{LandWeatherType::clear};
    math::Fixed intensity{};              // Emitter_Intensity, 0..1: also the strength the gameplay gate compares
    math::Fixed duration{}, ease_out{};   // seconds, both the longest value of their random timer
    std::optional<math::Fixed> lightning, fog_alpha; // as authored; what an absent field means is not known (U-LEN-03)
    friend bool operator==(const LandWeatherPattern&, const LandWeatherPattern&) = default;
};
struct LandWeatherScenario {
    std::string name;
    std::string emitter; // the authored emitter_name, a particle emitter
    std::vector<LandWeatherPattern> patterns; // authored order, never empty
    friend bool operator==(const LandWeatherScenario&, const LandWeatherScenario&) = default;
};

// The running weather. All of it is saved and hashed: a restored battle continues an ease where it stood, where the
// original starts the saved pattern again and restores only its countdown (LR12-03, LR12-04).
struct LandWeatherState {
    bool loaded{};               // a scenario runs; false: no weather
    std::uint32_t pattern{};
    bool easing{};
    math::Fixed timer{};         // seconds the hold or the ease lasts
    std::uint64_t elapsed{};     // logical frames of it served
    LandWeatherType type{LandWeatherType::clear};
    math::Fixed intensity{};
    std::uint64_t changes{};     // weather-changed notifications so far (WLEN-12)
    friend bool operator==(const LandWeatherState&, const LandWeatherState&) = default;
};

// The scenario an environment names, or null: no name, no such scenario (WLEN-06). Letter case is ignored, as the XML names
// are upper-cased on load; how the original compares a mixed-case map name is not known (U-LEN-02).
[[nodiscard]] const LandWeatherScenario* land_weather_scenario(std::span<const LandWeatherScenario> scenarios,
    const LandEnvironment& environment);
// One logical frame (WLEN-06..11). The first one loads the scenario. True when the weather-changed notification is due.
bool service_land_weather(LandWeatherState& state, const LandWeatherScenario* scenario, std::uint64_t& stream);
// WLEN-13: on to the next pattern at once, without an ease. Does nothing without running weather.
bool force_land_weather(LandWeatherState& state, const LandWeatherScenario* scenario, std::uint64_t& stream);

// WLEN-09/10: what the presentation draws now. A value blends only between two patterns that both author it.
struct LandWeatherView {
    LandWeatherType type{LandWeatherType::clear};
    math::Fixed intensity{};
    std::optional<math::Fixed> lightning, fog_alpha;
};
[[nodiscard]] LandWeatherView land_weather_view(const LandWeatherState& state, const LandWeatherScenario* scenario);
[[nodiscard]] core::Result<void> validate_land_weather(std::span<const LandWeatherScenario> scenarios);
// Whether a saved state can belong to this scenario (null: no weather).
[[nodiscard]] bool valid_land_weather(const LandWeatherState& state, const LandWeatherScenario* scenario);

// WLEN-16: one modifier per weather type, in the order of LandWeatherType. One is no change.
using LandWeatherFactors = std::array<math::Fixed, land_weather_type_count>;
[[nodiscard]] constexpr LandWeatherFactors plain_weather_factors() noexcept {
    LandWeatherFactors result{};
    result.fill(math::Fixed::from_raw(math::Fixed::scale));
    return result;
}
struct LandWeatherSight {
    TypeId type{};
    LandWeatherFactors factors{plain_weather_factors()};
    friend bool operator==(const LandWeatherSight&, const LandWeatherSight&) = default;
};
// The modifier tables resolved for this battle: each lookup already fell back to Default and then to one.
struct LandWeatherEffects {
    std::vector<LandWeatherSight> sight; // ascending type; a type without a row is not changed by any weather
    std::array<LandWeatherFactors, shot_category_count> accuracy; // by ShotCategory
    LandWeatherEffects() { accuracy.fill(plain_weather_factors()); }
    [[nodiscard]] bool none() const { return *this == LandWeatherEffects{}; }
    friend bool operator==(const LandWeatherEffects&, const LandWeatherEffects&) = default;
};
inline constexpr std::int64_t max_weather_factor = 1024; // of either sign; keeps every scaled radius in range
[[nodiscard]] core::Result<void> validate_land_weather_effects(const LandWeatherEffects& effects);
// WLEN-16: the weather type whose modifiers apply now; empty while the strength is at most one half or no weather runs.
[[nodiscard]] std::optional<LandWeatherType> land_weather_in_force(const LandWeatherState& state);

} // namespace eawr::sim::tactical
