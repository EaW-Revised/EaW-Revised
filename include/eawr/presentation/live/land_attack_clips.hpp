#pragma once

#include "eawr/presentation/animation/land_locomotion_clips.hpp"
#include "eawr/presentation/animation/unit_clips.hpp"
#include "eawr/sim/tactical/combat.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>

// Which ATTACK clip a land shot plays, and how a type with Attack_Animation_Is_Overlay plays it
// (docs/behaviour/unit-animation.md UA-15, UA-16). Presentation only: nothing here is stored or hashed.
namespace eawr::presentation::live {

// One number for a clip type and its index, so a chosen variant travels wherever a clip type does. Index 0 is the
// plain type.
[[nodiscard]] constexpr std::size_t clip_variant(const std::size_t type, const std::size_t index) noexcept {
    return type + index * animation::clip_type_names.size();
}
// LR7-14: a melee exchange's clip, by its row in the unit's own list of duel clips. These numbers lie above every
// variant. Their type is the one past the last clip type, so none of them passes for an ATTACK clip.
inline constexpr std::size_t duel_clip_first = std::size_t{1} << 20;
[[nodiscard]] constexpr std::size_t duel_clip(const std::size_t row) noexcept { return duel_clip_first + row; }
[[nodiscard]] constexpr bool is_duel_clip(const std::size_t selector) noexcept { return selector >= duel_clip_first; }
[[nodiscard]] constexpr std::size_t clip_variant_type(const std::size_t selector) noexcept {
    return is_duel_clip(selector) ? animation::clip_type_names.size() : selector % animation::clip_type_names.size();
}
[[nodiscard]] constexpr std::size_t clip_variant_index(const std::size_t selector) noexcept {
    return is_duel_clip(selector) ? selector - duel_clip_first : selector / animation::clip_type_names.size();
}

// UA-16: every shot draws its ATTACK index anew, each with the same chance, so a repeat is possible. The key is the
// battle seed, the shot's tick and the shooter: every view of the battle shows the same clip, and nothing is saved.
[[nodiscard]] inline std::size_t land_attack_variant(const std::uint64_t seed, const std::uint64_t shot_tick,
    const sim::EntityId shooter, const std::size_t count) noexcept {
    if (count < 2) return 0;
    return sim::tactical::CombatRandom(seed, shot_tick, shooter, sim::tactical::land_attack_variant_slot)
        .uniform(0, static_cast<std::uint32_t>(count - 1));
}

// UA-07: the draw that picks one of a destroyed unit's Death_Clone alternatives, taken anew at every death. The key is
// the battle seed, the death's tick and the unit, so every view of the battle leaves the same wreck.
[[nodiscard]] inline std::uint64_t death_clone_draw(const std::uint64_t seed, const std::uint64_t death_tick,
    const sim::EntityId unit) noexcept {
    return sim::tactical::CombatRandom(seed, death_tick, unit, sim::tactical::death_clone_slot)
        .uniform(0, std::numeric_limits<std::uint32_t>::max());
}

// UA-15: the firing layer runs three times as fast as its clip and starts over with every shot.
inline constexpr float land_attack_layer_rate = 3.0F;

// The layer's clip position at the completed tick `tick` for the latest shot, fired in the step that began at
// `shot_tick`. The tick that first shows the bolt already shows one step of the clip, so its first frame never shows.
// None before the shot and from the tick the clip reaches one frame short of its last playable one.
[[nodiscard]] inline std::optional<std::uint64_t> land_attack_layer(const std::uint64_t tick, const std::uint64_t shot_tick,
    const std::uint32_t playable_frames, const float frames_per_second) noexcept {
    if (tick <= shot_tick || playable_frames < 2 || !(frames_per_second > 0.0F)) return std::nullopt;
    const double step = static_cast<double>(frames_per_second) * land_attack_layer_rate
        / sim::tactical::logical_frames_per_second;
    const double frame = static_cast<double>(tick - shot_tick) * step;
    if (!(frame < static_cast<double>(playable_frames - 1U))) return std::nullopt;
    return static_cast<std::uint64_t>(frame * animation::land_clip_subdivisions);
}

} // namespace eawr::presentation::live
