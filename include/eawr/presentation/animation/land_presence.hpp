#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::data {
struct EffectiveObject;
}

// Presence-induced idle animations on land (WLAN-14..19, legacy #11896). An object with the IMPOSING_PRESENCE
// behaviour makes nearby idle units that list its type in Presence_Induced_Animations play the authored clip type in
// place of IDLE: stormtroopers stand to attention beside Vader, rebels cheer at a fallen AT-AT. The rules are in
// docs/behaviour/walks/land-animation.md. Presentation only: the simulation never reads the chosen clip.
namespace eawr::presentation::animation {

// One group of Presence_Induced_Animations: a clip type and the object types that induce it.
struct PresenceAnimation final {
    std::size_t clip_type{};
    std::vector<std::string> object_types;

    friend bool operator==(const PresenceAnimation&, const PresenceAnimation&) = default;
};

// WLAN-14: appends one occurrence of the tag. Tokens are split on commas and trimmed. A token naming a clip type
// (ASCII case-insensitive) starts a group; any other non-empty token names an object type of the last group, also
// one an earlier occurrence started. False, with `groups` unchanged, when a name comes before any group.
[[nodiscard]] bool append_presence_animations(std::string_view text, std::vector<PresenceAnimation>& groups);

// WLAN-14: the clip type of the first group that lists `object_type` (ASCII case-insensitive, no variant matching);
// nullopt when no group lists it.
[[nodiscard]] std::optional<std::size_t> presence_clip_type(std::span<const PresenceAnimation> groups,
                                                            std::string_view object_type) noexcept;

// What a type contributes: as a presence source (IMPOSING_PRESENCE in Behavior or LandBehavior, and its
// Presence_Range) and as a reacting unit (the IDLE behaviour and its Presence_Induced_Animations).
struct PresenceType final {
    bool imposing{};
    double range{};
    bool idle{};
    std::vector<PresenceAnimation> animations;

    [[nodiscard]] bool source() const noexcept { return imposing && range > 0.0; }
    [[nodiscard]] bool reacts() const noexcept { return idle && !animations.empty(); }
};
[[nodiscard]] PresenceType presence_type(const data::EffectiveObject& object);

// WLAN-15: a presence source's service interval in logical ticks.
inline constexpr std::uint32_t presence_service_ticks = 30;

// WLAN-15: a record lasts the relaxation time, in seconds, as logical ticks, truncated.
[[nodiscard]] std::int32_t presence_relaxation_ticks(double seconds, std::uint32_t ticks_per_second) noexcept;
// WLAN-15 (D-10): whether a source's service runs at `tick`. The original draws each source's phase once with the
// synchronized generator; the view takes it from the source's key.
[[nodiscard]] bool presence_service_due(std::uint64_t tick, std::uint64_t key) noexcept;
// WLAN-15: the service collects units inside the axis-aligned box of half-width `range` around the source.
[[nodiscard]] bool presence_reaches(const std::array<double, 3>& source, double range,
                                    const std::array<double, 3>& unit) noexcept;

// WLAN-16: the presences one reacting unit holds, with the ticks each has left.
struct PresenceRecord final {
    std::uint64_t source{};
    std::int32_t remaining{};

    friend bool operator==(const PresenceRecord&, const PresenceRecord&) = default;
};
struct PresenceMemory final {
    std::vector<PresenceRecord> records; // ascending source

    // A source's service reached the unit: its record is set to `ticks`, unless the unit moves or has a target.
    void react(std::uint64_t source, std::int32_t ticks, bool moving, bool targeted);
    // The unit's own idle service, every tick: moving or a target forgets every record; otherwise each record
    // counts down by one and is dropped at zero.
    void service(bool moving, bool targeted) noexcept;
};

// WLAN-17: the record whose source chooses the clip. `allied` returns nullopt for a source that no longer exists,
// else whether its controller is an ally of the unit's owner. A record with more ticks left replaces the choice; on a
// tie or fewer ticks, an allied source replaces a choice that is not allied.
template<typename Allied>
[[nodiscard]] std::optional<std::uint64_t> presence_choice(const PresenceMemory& memory, Allied&& allied) {
    std::optional<std::uint64_t> best;
    bool best_allied = false;
    std::int32_t best_remaining = 0;
    for (const auto& record : memory.records) {
        const std::optional<bool> ally = allied(record.source);
        if (!ally) continue;
        if (best && record.remaining <= best_remaining && (!*ally || best_allied)) continue;
        best = record.source;
        best_allied = *ally;
        best_remaining = record.remaining;
    }
    return best;
}

// WLAN-18: the original's idle blend, 12 logical frames.
inline constexpr float presence_idle_blend_seconds = 12.0F / 30.0F;
// WLAN-18: an idle unit changes its idle clip only once the clip it plays has ended. `wanted` is the clip type its
// idle selection names, `active` the one it plays and `ended` whether that has played to its end (a looping IDLE:
// wrapped). Nullopt keeps the active clip; otherwise the wanted clip starts over from its first frame, played once,
// blended over presence_idle_blend_seconds when it differs from the active clip.
struct PresenceIdleStart final {
    std::size_t type{};
    float blend_seconds{};

    friend bool operator==(const PresenceIdleStart&, const PresenceIdleStart&) = default;
};
[[nodiscard]] std::optional<PresenceIdleStart> presence_idle_start(std::size_t wanted, std::size_t active,
                                                                   bool ended) noexcept;

} // namespace eawr::presentation::animation
