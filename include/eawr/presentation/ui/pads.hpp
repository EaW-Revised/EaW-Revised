#pragma once

#include "eawr/presentation/ui/production.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <utility>

namespace eawr::presentation::ui {

// LC-108: a placed seller has a static model and no physical unit row.
// Identify it from the loaded offers across factions. Availability and the
// current owner's menu govern purchases separately.
[[nodiscard]] inline bool placed_research_model(const sim::tactical::EconomyRules& rules,
    const sim::tactical::CaptureProfile& point, const sim::tactical::PadState& state) noexcept {
    if (point.build_pad || !point.captures || state.constructed || state.under_construction) return false;
    auto menu = std::lower_bound(rules.menus.begin(), rules.menus.end(), point.type,
        [](const auto& row, auto type) { return row.station < type; });
    for (; menu != rules.menus.end() && menu->station == point.type; ++menu) {
        if (!menu->station_producer) continue;
        for (const auto& option : menu->options)
            if (option.kind == sim::tactical::BuildKind::upgrade && rules.capture_upgrade(option.type)) return true;
    }
    return false;
}

// WBP-35, WSU-10: the hidden parent resolves to UC first, then its completed child.
[[nodiscard]] inline sim::EntityId pad_pick_target(const sim::EntityId pad, const bool hidden,
    const sim::EntityId constructing, const sim::EntityId constructed) noexcept {
    if (!hidden) return pad;
    return constructing != sim::invalid_entity_id ? constructing : constructed;
}

// #6992 (land): a pad that carries a structure stays drawn under it, so its flat pick volume would sit under the building's.
// The pad yields the click to the structure (or to its construction) only when that entity has a pick volume of its own this
// frame (`drawn`); a structure the viewer could not bind to a ship leaves the pad as the target.
template <class Drawn>
[[nodiscard]] inline bool pad_yields_to_structure(const sim::EntityId constructing, const sim::EntityId constructed,
    Drawn&& drawn) noexcept(noexcept(drawn(constructing))) {
    return (constructing != sim::invalid_entity_id && drawn(constructing))
        || (constructed != sim::invalid_entity_id && drawn(constructed));
}

// WBP-37: neutralization shows remaining owner fill; the capture timer is never hull.
[[nodiscard]] inline double capture_fill(const double progress, const bool neutralizing) noexcept {
    return neutralizing ? 1.0 - std::clamp(progress, 0.0, 1.0) : std::clamp(progress, 0.0, 1.0);
}

// #9390 (debug build capture service, hologram fill): the hologram's fill is the transition, one minus it when the owner
// the service moves the point toward this step is neutral (the target while a capture advances, the point's own owner
// while it falls back); once the transition has ended the last service writes the fill with the transition back at zero,
// so a point that ended owned shows 0 and one that ended neutral shows 1.
[[nodiscard]] inline double capture_hologram_fill(const double progress, const bool toward_neutral) noexcept {
    return progress > 0 ? capture_fill(progress, toward_neutral) : (toward_neutral ? 1.0 : 0.0);
}

// WBP-55 (debug build capture service): the model clip a capture point shows. At rest it loops the idle variant of its
// owner's faction. A capture that begins starts the looping transition variant of the faction that is coming (the
// owner's when the point is being neutralised) and keeps it until the progress is gone or the owner changes.
struct CapturePointClip {
    std::uint32_t owner{};      // the owner the clip was chosen under
    std::uint32_t faction_of{}; // the player whose faction picks the variant
    bool transition{};
    bool chosen{};
};

inline void update_capture_point_clip(CapturePointClip& clip, const std::uint32_t owner, const std::uint32_t target,
    const std::uint32_t neutral, const double progress) noexcept {
    if (progress <= 0) clip = {owner, owner, false, true};
    else if (!clip.chosen || !clip.transition || clip.owner != owner)
        clip = {owner, target == neutral ? owner : target, true, true};
}

// #9390 (debug build capture service): the colour a capture point shows is the old owner's colour moving to the new
// owner's by the transition (0 to 1); a point at rest shows its owner's colour. The model's colourise constant and the
// hologram's Color take the same value. A neutral point's colour is the neutral faction's own, not white.
[[nodiscard]] inline std::array<float, 3> capture_colour(const double progress, const std::array<std::uint8_t, 3>& from,
    const std::array<std::uint8_t, 3>& to) noexcept {
    const double fraction = std::clamp(progress, 0.0, 1.0);
    std::array<float, 3> result{};
    for (std::size_t index = 0; index < result.size(); ++index) {
        result[index] = static_cast<float>((from[index] + (to[index] - static_cast<double>(from[index])) * fraction) / 255.0);
    }
    return result;
}

[[nodiscard]] inline double pad_time_progress(const double frame, const std::uint64_t start,
    const std::uint64_t finish) noexcept {
    if (finish <= start) return 1.0;
    return std::clamp((frame - static_cast<double>(start)) / static_cast<double>(finish - start), 0.0, 1.0);
}

// WBP-17: damage alternates follow hull, independently of the fixed finish deadline.
[[nodiscard]] inline std::uint32_t construction_alternate(const double hull_fraction,
    const std::uint32_t alternates) noexcept {
    const auto value = std::floor((static_cast<double>(alternates) + 1.0)
        * (1.0 - std::clamp(hull_fraction, 0.0, 1.0)) + 0.5);
    return static_cast<std::uint32_t>(std::clamp(value, 0.0, static_cast<double>(alternates)));
}

// WBS-03: a type's damage stages pick the model alternate from its health: the last authored stage whose threshold is at
// or above the health wins, alternate 0 when none is. WBS-02: without stages there is nothing to apply.
struct DamageStage {
    double health{};
    std::uint32_t alternate{};
};
[[nodiscard]] constexpr double stage_health(const double health) noexcept { return health; }
[[nodiscard]] inline double stage_health(const sim::math::Fixed health) noexcept {
    return static_cast<double>(health.raw()) / static_cast<double>(sim::math::Fixed::scale);
}
// `Stages` is a sequence of DamageStage or of a unit table's rows.
template <class Stages>
[[nodiscard]] std::optional<std::uint32_t> damage_alternate(const Stages& stages, const double health_fraction) noexcept {
    if (stages.empty()) return std::nullopt;
    std::uint32_t result{};
    for (const auto& stage : stages)
        if (health_fraction <= stage_health(stage.health)) result = stage.alternate;
    return result;
}

// WBS-03: a stage above the highest one the model has any part for changes nothing: no picture, no effect and no sound.
[[nodiscard]] constexpr std::optional<std::uint32_t> admitted_alternate(const std::optional<std::uint32_t> picked,
    const std::optional<std::uint32_t> highest) noexcept {
    return picked && highest && *picked <= *highest ? picked : std::nullopt;
}

// WBS-07: a model effect can be marked to stay hidden when the alternate falls. A construction child never shows it; a
// finished building does not show an `_ALT<n>` one of the alternate it fell back to by repair.
[[nodiscard]] constexpr bool alternate_effect_held(const bool stays_hidden, const bool alternate_tagged,
    const bool construction, const bool alternate_fell) noexcept {
    return stays_hidden && (construction || (alternate_tagged && alternate_fell));
}

// WBP-08/36: only opening uses proximity. Every button click closes build mode,
// even when disabled; refresh checks credits/cooldown/availability, not occupancy.
class PadPalette final {
public:
    bool open(sim::EntityId entity, bool action_allowed) noexcept {
        if (!action_allowed || entity == sim::invalid_entity_id) return false;
        entity_ = entity;
        return true;
    }
    void close() noexcept { entity_.reset(); }
    [[nodiscard]] std::optional<sim::EntityId> entity() const noexcept { return entity_; }
    [[nodiscard]] std::optional<std::pair<sim::EntityId, sim::tactical::TypeId>> click(
        std::size_t slot, std::span<const BuildButton> buttons) noexcept {
        const auto entity = std::exchange(entity_, std::nullopt);
        if (!entity) return std::nullopt;
        const auto button = std::find_if(buttons.begin(), buttons.end(), [slot](const auto& entry) {
            return entry.slot == slot;
        });
        if (button == buttons.end() || !button->enabled) return std::nullopt;
        return std::pair{*entity, button->type};
    }
private:
    std::optional<sim::EntityId> entity_;
};

} // namespace eawr::presentation::ui
