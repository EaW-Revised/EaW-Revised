#include "eawr/sim/tactical/land_environment.hpp"

#include "eawr/core/text.hpp"
#include "eawr/sim/tactical/types.hpp"
#include "tactical_internal.hpp"

#include <algorithm>
#include <cstddef>

namespace eawr::sim::tactical {
namespace {
using math::Fixed;
constexpr std::int64_t longest_seconds = 1'000'000; // keeps every product below in range

Fixed product(const Fixed a, const Fixed b) {
    Fixed result;
    return math::try_multiply(a, b, result) ? result : Fixed{}; // validated values never overflow
}
// WLEN-09/10: uniform between three tenths of the authored seconds and all of them. Always one draw.
Fixed draw_seconds(const Fixed longest, std::uint64_t& stream) {
    const auto low = Fixed::from_raw(longest.raw() * 3 / 10);
    const auto part = Fixed::from_raw(static_cast<std::int64_t>(next_land_environment_word(stream) >> (64U - Fixed::fractional_bits)));
    return Fixed::from_raw(low.raw() + product(Fixed::from_raw(longest.raw() - low.raw()), part).raw());
}
bool finished(const LandWeatherState& state) {
    return static_cast<std::int64_t>(state.elapsed) * Fixed::scale >= state.timer.raw() * logical_frames_per_second;
}
// The part of the timer served, 0..1.
Fixed progress(const LandWeatherState& state) {
    const auto one = Fixed::from_raw(Fixed::scale);
    if (finished(state)) return one;
    Fixed part;
    const auto served = Fixed::from_raw(static_cast<std::int64_t>(state.elapsed) * Fixed::scale);
    if (!math::try_divide(served, Fixed::from_raw(state.timer.raw() * logical_frames_per_second), part)) return one;
    return std::min(part, one);
}
Fixed blend(const Fixed from, const Fixed to, const Fixed part) {
    return Fixed::from_raw(from.raw() + product(Fixed::from_raw(to.raw() - from.raw()), part).raw());
}
std::uint32_t following(const LandWeatherScenario& scenario, const std::uint32_t pattern) {
    return static_cast<std::uint32_t>((std::size_t{pattern} + 1) % scenario.patterns.size());
}
// WLEN-08: the notification of a load follows the weather type alone, not the strength.
bool load_pattern(LandWeatherState& state, const LandWeatherScenario& scenario, const std::uint32_t index, std::uint64_t& stream) {
    const auto& pattern = scenario.patterns[index];
    const bool changed = pattern.type != state.type;
    state.loaded = true;
    state.pattern = index;
    state.easing = false;
    state.timer = draw_seconds(pattern.duration, stream);
    state.elapsed = 0;
    state.type = pattern.type;
    state.intensity = pattern.intensity;
    if (changed) ++state.changes;
    return changed;
}
} // namespace

const LandWeatherScenario* land_weather_scenario(const std::span<const LandWeatherScenario> scenarios,
    const LandEnvironment& environment) {
    if (environment.weather_scenario.empty()) return nullptr;
    const auto found = std::find_if(scenarios.begin(), scenarios.end(),
        [&](const auto& row) { return core::iequals(row.name, environment.weather_scenario); });
    return found == scenarios.end() ? nullptr : &*found;
}

bool service_land_weather(LandWeatherState& state, const LandWeatherScenario* scenario, std::uint64_t& stream) {
    if (scenario == nullptr) return false;
    if (!state.loaded) return load_pattern(state, *scenario, 0, stream);
    ++state.elapsed;
    if (!state.easing) {
        if (!finished(state)) return false;
        state.easing = true;
        state.timer = draw_seconds(scenario->patterns[state.pattern].ease_out, stream);
        state.elapsed = 0;
        return false;
    }
    // WLEN-11: the gate opens above one half and closes at it.
    const auto next = following(*scenario, state.pattern);
    const auto half = Fixed::from_raw(Fixed::scale / 2);
    const bool open = state.intensity > half;
    state.intensity = blend(scenario->patterns[state.pattern].intensity, scenario->patterns[next].intensity, progress(state));
    bool changed = open != (state.intensity > half);
    if (changed) ++state.changes;
    if (finished(state) && load_pattern(state, *scenario, next, stream)) changed = true;
    return changed;
}

bool force_land_weather(LandWeatherState& state, const LandWeatherScenario* scenario, std::uint64_t& stream) {
    return scenario != nullptr && state.loaded
        && load_pattern(state, *scenario, following(*scenario, state.pattern), stream);
}

LandWeatherView land_weather_view(const LandWeatherState& state, const LandWeatherScenario* scenario) {
    LandWeatherView view{state.type, state.intensity, {}, {}};
    if (scenario == nullptr || !state.loaded) return view;
    const auto& current = scenario->patterns[state.pattern];
    const auto& next = scenario->patterns[following(*scenario, state.pattern)];
    const auto part = progress(state);
    const auto value = [&](const std::optional<Fixed>& from, const std::optional<Fixed>& to) {
        return state.easing && from && to ? std::optional(blend(*from, *to, part)) : from;
    };
    view.lightning = value(current.lightning, next.lightning);
    view.fog_alpha = value(current.fog_alpha, next.fog_alpha);
    return view;
}

core::Result<void> validate_land_weather(const std::span<const LandWeatherScenario> scenarios) {
    const auto one = Fixed::from_raw(Fixed::scale);
    const auto seconds = [](const Fixed value) { return value >= Fixed{} && value.raw() <= longest_seconds * Fixed::scale; };
    const auto fraction = [&](const Fixed value) { return value >= Fixed{} && value <= one; };
    for (const auto& scenario : scenarios) {
        const bool valid = !scenario.name.empty() && !scenario.patterns.empty()
            && std::all_of(scenario.patterns.begin(), scenario.patterns.end(), [&](const auto& pattern) {
                return static_cast<std::uint8_t>(pattern.type) < land_weather_type_count && fraction(pattern.intensity)
                    && seconds(pattern.duration) && seconds(pattern.ease_out);
            });
        if (!valid) return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_setup,
            "invalid land weather scenario " + scenario.name));
    }
    return core::Result<void>::success();
}

core::Result<void> validate_land_weather_effects(const LandWeatherEffects& effects) {
    const auto bounded = [](const LandWeatherFactors& factors) {
        return std::all_of(factors.begin(), factors.end(), [](const Fixed value) {
            return value.raw() >= -max_weather_factor * Fixed::scale && value.raw() <= max_weather_factor * Fixed::scale; });
    };
    for (std::size_t index = 0; index < effects.sight.size(); ++index) {
        const auto& row = effects.sight[index];
        if ((index != 0 && effects.sight[index - 1].type >= row.type) || !bounded(row.factors)
            || std::any_of(row.factors.begin(), row.factors.end(), [](const Fixed value) { return value <= Fixed{}; }))
            return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_setup, "invalid land weather sight row"));
    }
    if (!std::all_of(effects.accuracy.begin(), effects.accuracy.end(), bounded))
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_setup, "invalid land weather accuracy row"));
    return core::Result<void>::success();
}

std::optional<LandWeatherType> land_weather_in_force(const LandWeatherState& state) {
    if (!state.loaded || state.intensity.raw() <= Fixed::scale / 2) return std::nullopt;
    return state.type;
}

bool valid_land_weather(const LandWeatherState& state, const LandWeatherScenario* scenario) {
    if (scenario == nullptr || !state.loaded) return state == LandWeatherState{};
    if (state.pattern >= scenario->patterns.size()) return false;
    const auto& pattern = scenario->patterns[state.pattern];
    const auto longest = state.easing ? pattern.ease_out : pattern.duration;
    return state.type == pattern.type && state.timer.raw() >= longest.raw() * 3 / 10 && state.timer <= longest
        && state.elapsed <= static_cast<std::uint64_t>(longest_seconds) * logical_frames_per_second
        && state.intensity >= Fixed{} && state.intensity <= Fixed::from_raw(Fixed::scale)
        && (state.easing || state.intensity == pattern.intensity);
}

} // namespace eawr::sim::tactical
