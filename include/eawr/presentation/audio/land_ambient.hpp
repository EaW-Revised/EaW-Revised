#pragma once

#include "eawr/core/from_chars.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/presentation/audio/sfx.hpp"

#include <cmath>
#include <numbers>

namespace eawr::presentation::audio {

// BA-LA-01. The engine service owns either matching event, even while idle.
inline const SfxEvent* land_ambient_loop(const SfxEvent* cue, const SfxEvent* idle = nullptr,
                                         const SfxEvent* moving = nullptr) {
    return cue && cue->is_3d && cue->play_count == -1 && cue != idle && cue != moving ? cue : nullptr;
}

struct LandWeather final {
    std::string type;
    double intensity{};
};

inline std::optional<double> weather_number(std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == text.npos) return {};
    text = text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
    double value{};
    const auto end = text.data() + text.size();
    const auto result = core::from_chars(text.data(), end, value);
    if (result.ec != std::errc{} || result.ptr != end || !std::isfinite(value) || value < 0) return {};
    return value;
}

// WLEN-06..08. Only the opening phase is known without a published weather clock.
inline std::optional<LandWeather> opening_weather(const data::XmlNode& root, std::string_view scenario) {
    if (scenario.empty()) return {};
    for (const auto& entry : root.children) {
        if (upper(entry.name) != "WEATHER_SCENARIO") continue;
        const auto named = std::any_of(entry.attributes.begin(), entry.attributes.end(), [&](const auto& attr) {
            return upper(attr.name) == "NAME" && upper(attr.value) == upper(scenario);
        });
        if (!named) continue;
        for (const auto& phase : entry.children) {
            if (upper(phase.name) != "PHASE") continue;
            std::string type;
            for (const auto& attr : phase.attributes) {
                if (upper(attr.name) == "NAME") type = upper(attr.value);
            }
            if (type.empty()) return {};
            for (const auto& field : phase.children) {
                if (upper(field.name) != "EMITTER_INTENSITY") continue;
                const auto value = weather_number(field.raw_text);
                if (!value || *value > 1) return {};
                return LandWeather{type, *value};
            }
            return {};
        }
        return {};
    }
    return {};
}

struct LandBed final {
    std::optional<SfxEvent> loop;
    const SfxEvent* intermittent{};
    double low{}, high{};
};

// WLEN-26/27. Preserve source order independently for each channel.
inline LandBed land_bed(const std::optional<LandWeather>& weather, std::string_view environment,
                        std::span<const Field> rows, const SfxRegistry& registry) {
    LandBed bed;
    const bool active = weather && weather->type != "CLEAR" && weather->intensity > 0;
    for (const auto& [key, text] : rows) {
        const auto tag = upper(key);
        const bool loop = tag == "WEATHER_SFXEVENT_LOOP";
        if (active ? (!loop && tag != "WEATHER_SFXEVENT_INTERMITTENT") : tag != "AMBIENT_SFXEVENT_INTERMITTENT") continue;
        if (loop ? bed.loop.has_value() : bed.intermittent != nullptr) continue;
        const auto fields = split_list(text);
        if (fields.size() != (loop ? 3U : active ? 5U : 4U)) continue;
        if (active) {
            const auto threshold = weather_number(fields[1]);
            if (upper(fields[0]) != weather->type || !threshold || *threshold > weather->intensity) continue;
        } else if (environment.empty() || upper(fields[0]) != upper(environment)) continue;
        const auto* event = registry.find(fields[active ? 2 : 1]);
        if (!event || event->preset || event->samples.empty() || event->play_count == 0) continue;
        if (loop) {
            // WLEN-26 owns repetition, even if other callers use this event once.
            bed.loop = *event;
            bed.loop->play_count = -1;
        } else {
            const auto low = weather_number(fields[fields.size() - 2]);
            const auto high = weather_number(fields.back());
            if (!low || !high || *high < *low || *high == 0 || event->play_count == -1) continue;
            bed.intermittent = event;
            bed.low = *low;
            bed.high = *high;
        }
    }
    return bed;
}

struct LandSurround final {
    Random random{0x574c454e};
    std::optional<double> remaining;
    std::optional<Vec3> advance(const LandBed& bed, const Vec3& listener, double seconds) {
        if (!bed.intermittent || seconds <= 0) return {};
        const auto draw = [&] { return random.between(0, 1000000) / 1000000.0; };
        if (!remaining) remaining = std::lerp(bed.low, bed.high, draw());
        *remaining -= seconds;
        if (*remaining > 0) return {};
        remaining.reset();
        const double angle = draw() * 2 * std::numbers::pi;
        return Vec3{listener[0] + 50 * std::cos(angle), listener[1] + 50 * std::sin(angle), listener[2]};
    }
};

} // namespace eawr::presentation::audio
