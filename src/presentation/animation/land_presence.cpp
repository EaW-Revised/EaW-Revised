#include "eawr/presentation/animation/land_presence.hpp"

#include "eawr/core/text.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/presentation/animation/unit_clips.hpp"

#include <algorithm>
#include <cmath>

namespace eawr::presentation::animation {
namespace {
[[nodiscard]] bool lists_behaviour(const std::string_view text, const std::string_view behaviour) {
    std::size_t start = 0;
    while (start < text.size()) {
        const std::size_t end = std::min(text.find_first_of(", \t\r\n", start), text.size());
        if (end > start && core::iequals(text.substr(start, end - start), behaviour)) return true;
        start = end + 1;
    }
    return false;
}
} // namespace

bool append_presence_animations(const std::string_view text, std::vector<PresenceAnimation>& groups) {
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t end = std::min(text.find(',', start), text.size());
        const auto token = core::trim_view(text.substr(start, end - start));
        start = end + 1;
        if (token.empty()) continue;
        if (const auto type = clip_type_index(token)) {
            groups.push_back({*type, {}});
        } else if (groups.empty()) {
            return false;
        } else {
            // A name continues the last group, also one an earlier occurrence started.
            groups.back().object_types.emplace_back(token);
        }
    }
    return true;
}

std::optional<std::size_t> presence_clip_type(const std::span<const PresenceAnimation> groups,
                                              const std::string_view object_type) noexcept {
    for (const auto& group : groups) {
        for (const auto& name : group.object_types)
            if (core::iequals(name, object_type)) return group.clip_type;
    }
    return std::nullopt;
}

PresenceType presence_type(const data::EffectiveObject& object) {
    PresenceType type;
    // ML-24: a blank or placeholder variant LandBehavior keeps the inherited list.
    const auto land = object.single("LandBehavior");
    for (const auto* value : {object.value("Behavior"), land ? &*land : nullptr}) {
        if (!value) continue;
        type.imposing = type.imposing || lists_behaviour(value->value.raw_text, "IMPOSING_PRESENCE");
        type.idle = type.idle || lists_behaviour(value->value.raw_text, "IDLE");
    }
    if (const auto range = object.single("Presence_Range")) {
        if (const auto parsed = data::retail::float_value(range->value.raw_text)) {
            data::tag_trace::used(range->value);
            type.range = static_cast<double>(parsed->value.raw()) / sim::math::Fixed::scale;
        }
    }
    for (const auto& field : object.values) {
        if (!core::iequals(field.value.name, "Presence_Induced_Animations")) continue;
        if (append_presence_animations(field.value.raw_text, type.animations)) data::tag_trace::used(field.value);
    }
    return type;
}

std::int32_t presence_relaxation_ticks(const double seconds, const std::uint32_t ticks_per_second) noexcept {
    const double ticks = static_cast<double>(ticks_per_second) * seconds;
    if (!std::isfinite(ticks) || ticks <= 0.0) return 0;
    if (ticks >= 2147483647.0) return 2147483647;
    return static_cast<std::int32_t>(ticks);
}

bool presence_service_due(const std::uint64_t tick, const std::uint64_t key) noexcept {
    return (tick + key % presence_service_ticks) % presence_service_ticks == 0;
}

bool presence_reaches(const std::array<double, 3>& source, const double range, const std::array<double, 3>& unit) noexcept {
    if (!(range > 0.0)) return false;
    for (std::size_t axis = 0; axis < 3; ++axis)
        if (!(std::abs(unit[axis] - source[axis]) <= range)) return false;
    return true;
}

void PresenceMemory::react(const std::uint64_t source, const std::int32_t ticks, const bool moving, const bool targeted) {
    if (moving || targeted) return;
    const auto found = std::lower_bound(records.begin(), records.end(), source,
        [](const PresenceRecord& record, const std::uint64_t key) { return record.source < key; });
    if (found != records.end() && found->source == source) found->remaining = ticks;
    else records.insert(found, {source, ticks});
}

void PresenceMemory::service(const bool moving, const bool targeted) noexcept {
    if (moving || targeted) {
        records.clear();
        return;
    }
    for (auto& record : records) --record.remaining;
    std::erase_if(records, [](const PresenceRecord& record) { return record.remaining <= 0; });
}

std::optional<PresenceIdleStart> presence_idle_start(const std::size_t wanted, const std::size_t active,
                                                     const bool ended) noexcept {
    if (!ended) return std::nullopt;
    return PresenceIdleStart{wanted, wanted == active ? 0.0F : presence_idle_blend_seconds};
}

} // namespace eawr::presentation::animation
