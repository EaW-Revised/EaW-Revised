#pragma once

#include "eawr/presentation/ui/command_sink.hpp"
#include "eawr/presentation/ui/selection.hpp"
#include "eawr/sim/tactical/combat.hpp"
#include "eawr/sim/tactical/instance.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>

namespace eawr::presentation::godot_backend {

// The pick row is already visibility filtered. Its entity owns selection, while
// the particular body under the pointer owns the equipment (including slot 0).
[[nodiscard]] inline sim::EntityId reticle_host(const ui::BattleUnit& unit) noexcept {
    return unit.part == sim::invalid_entity_id ? unit.entity : unit.part;
}

[[nodiscard]] inline bool matches_reticle(const ui::BattleUnit& unit, const sim::EntityId root,
                                          const sim::EntityId host) noexcept {
    return unit.entity == root && reticle_host(unit) == host;
}

inline void aim_reticle(ui::WorldPick& pick, const ui::BattleUnit& unit, const std::uint32_t slot) noexcept {
    if (pick.entity != unit.entity || !pick.hostile || !unit.hostile || unit.neutral) return;
    pick.entity = reticle_host(unit);
    pick.hardpoint = slot;
}

[[nodiscard]] inline std::optional<std::uint32_t> land_reticle_bone(
    const sim::tactical::CombatProfile* combat, const sim::tactical::DurabilityProfile* health,
    const std::size_t slot, const std::optional<std::uint32_t> bone) noexcept {
    if (!bone || !combat || !combat->valid_target || !combat->living_projectile_collision
        || !health || slot >= health->hardpoints.size() || !health->hardpoints[slot].destroyable)
        return std::nullopt;
    // The aim list is sparse. A missing socket cannot fall back to the hull origin.
    for (const auto& point : combat->hardpoints)
        if (point.hardpoint == slot && point.targetable) return bone;
    return std::nullopt;
}

[[nodiscard]] inline bool land_reticle_standing(const ui::BattleUnit& unit,
    const sim::tactical::TacticalInstance* host, const std::size_t slot) noexcept {
    if (!host || host->entity_id != reticle_host(unit) || unit.neutral || !unit.selectable || !unit.mouse_sensitive
        || host->script_hidden || host->script_unselectable || host->arrival_hidden() || host->stealth_on
        || host->type_id != (unit.part == sim::invalid_entity_id ? unit.type : unit.part_type)
        || !host->durability || host->durability->hull.raw() <= 0 || slot >= host->durability->hardpoints.size())
        return false;
    const auto& part = host->durability->hardpoints[slot];
    return part.state != sim::tactical::HardpointState::destroyed && part.health.raw() > 0
        && part.max_health.raw() > 0 && (!unit.hostile || part.enabled);
}

[[nodiscard]] inline bool show_shield_pool(const bool land, const sim::tactical::InstanceDurability& health) noexcept {
    return health.max_shields && health.max_shields->raw() > 0
        && (!land || health.hardpoints.empty() || health.shields_online);
}

} // namespace eawr::presentation::godot_backend
