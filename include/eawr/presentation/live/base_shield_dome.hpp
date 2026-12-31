#pragma once

#include "eawr/core/text.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/presentation/live/base_power_clips.hpp"
#include "eawr/sim/math/fixed.hpp"
#include "eawr/sim/tactical/snapshot.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string_view>

// LBS-05, LBS-12: the visible dome of a land base shield (docs/behaviour/land-base-shields.md). Presentation only.
namespace eawr::presentation::live {

// LBS-01: whether a type's `Behavior` or `LandBehavior` text lists BASE_SHIELD, for a type that is not always off.
[[nodiscard]] inline bool has_base_shield_dome(const std::string_view behavior, const std::string_view land_behavior,
                                               const std::string_view always_off) {
    if (data::retail::boolean(always_off).value_or(false)) return false;
    constexpr std::string_view separators = ", \t\r\n";
    for (auto rest : {behavior, land_behavior}) {
        while (!rest.empty()) {
            const auto end = rest.find_first_of(separators);
            if (core::iequals(rest.substr(0, end), "BASE_SHIELD")) return true;
            if (end == std::string_view::npos) break;
            rest.remove_prefix(end + 1);
        }
    }
    return false;
}

// The dome to draw on `object`: none while its shield is down or without one, else whether it has the upgraded colour.
// `shields` ascends by object, as TacticalSnapshot::land_base_shields() has it.
[[nodiscard]] inline std::optional<bool> base_shield_dome(const std::span<const sim::tactical::LandBaseShieldView> shields,
                                                          const sim::EntityId object) {
    const auto row = std::lower_bound(shields.begin(), shields.end(), object,
        [](const sim::tactical::LandBaseShieldView& shield, const sim::EntityId id) { return shield.object < id; });
    if (row == shields.end() || row->object != object || !row->up) return std::nullopt;
    return row->upgraded;
}

using DomeColour = std::array<float, 4>;

// LBS-12: the dish follows the committed shield, including its recovery delay. Both clips loop.
// On a reversal the opposite clip starts at the nearest whole frame of the outgoing one.
class BaseShieldClips final {
public:
    void observe(const std::span<const sim::tactical::LandBaseShieldView> shields, const std::uint64_t tick) {
        if (shields.empty() && states_.empty()) return;
        for (const auto& shield : shields) {
            auto [entry, added] = states_.try_emplace(shield.object);
            auto& state = entry->second;
            if (added || state.up != shield.up || state.upgraded != shield.upgraded) {
                state.start = !added && state.up != shield.up ? std::round(state.frame(static_cast<double>(tick))) : 0.0;
                state.up = shield.up;
                state.upgraded = shield.upgraded;
                state.since = tick;
            }
            state.seen = tick;
        }
        std::erase_if(states_, [&](const auto& entry) { return entry.second.seen != tick; });
    }

    [[nodiscard]] bool contains(const sim::EntityId entity) const { return states_.contains(entity); }

    [[nodiscard]] std::optional<BasePowerPose> pose(const sim::EntityId entity, const double tick,
                                                   const BasePowerClip& off, const BasePowerClip& on) {
        const auto found = states_.find(entity);
        if (found == states_.end()) return std::nullopt;
        auto& state = found->second;
        state.off = off;
        state.on = on;
        if ((state.up ? on : off).playable_frames == 0) return std::nullopt;
        return BasePowerPose{state.up, state.frame(tick)};
    }

private:
    struct State final {
        bool up{}, upgraded{};
        std::uint64_t since{}, seen{};
        double start{};
        BasePowerClip off{}, on{};
        [[nodiscard]] double frame(const double tick) const {
            const auto& clip = up ? on : off;
            if (!clip.playable_frames) return 0.0;
            const double elapsed = std::max(0.0, tick - static_cast<double>(since));
            return std::fmod(start + elapsed * clip.frames_per_second / sim::tactical::logical_frames_per_second,
                             static_cast<double>(clip.playable_frames));
        }
    };
    std::map<sim::EntityId, State> states_;
};

// `Shield_Normal_Color` or `Shield_Upgraded_Color`: red, green, blue and an optional alpha (1), comma separated.
// Nothing for a text without three numbers.
[[nodiscard]] inline std::optional<DomeColour> parse_dome_colour(std::string_view text) {
    DomeColour colour{0.0F, 0.0F, 0.0F, 1.0F};
    std::size_t count = 0;
    while (count < colour.size()) {
        const auto end = text.find(',');
        const auto number = data::retail::leading_number(text.substr(0, end));
        if (!number) break;
        colour[count++] = static_cast<float>(static_cast<double>(number->value.raw()) / sim::math::Fixed::scale);
        if (end == std::string_view::npos) break;
        text.remove_prefix(end + 1);
    }
    if (count < 3) return std::nullopt;
    return colour;
}

// LBS-12: the two type defaults are independent, including when a type supplies just one colour.
[[nodiscard]] inline DomeColour dome_colour(const bool upgraded, const std::optional<DomeColour>& normal,
                                            const std::optional<DomeColour>& upgraded_colour) {
    return upgraded ? upgraded_colour.value_or(DomeColour{1.0F, 0.0F, 1.0F, 1.0F})
                    : normal.value_or(DomeColour{0.0F, 0.0F, 1.0F, 1.0F});
}

// How far the drawn dome reaches from its middle over the ground: its mesh's larger horizontal half width at the object's scale.
// The report shows it beside Base_Shield_Radius; the mesh is not resized to it (LBS-12).
[[nodiscard]] inline float dome_reach(const std::array<float, 2>& low, const std::array<float, 2>& high, const float scale) {
    return std::max(high[0] - low[0], high[1] - low[1]) * 0.5F * scale;
}

} // namespace eawr::presentation::live
