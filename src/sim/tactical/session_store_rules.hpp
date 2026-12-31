#pragma once

#include "session_types.hpp"

namespace eawr::sim::tactical::session_detail {

// Ordered fragments preserve the session's original member lifetime order.
struct SessionStoreRules {
    TacticalSetup setup;
    // Only opt-in battles retain a second setup: live policy may change, the
    // sealed replay entry and campaign binding must remain immutable.
    std::optional<TacticalSetup> controller_entry;
    std::vector<SensorProfile> sensors;
    DurabilityTable durability;
    // Derived from durability.difficulty at creation, never hashed: one scaled copy of every
    // profile per player whose health or shield scale is not 1, in strictly increasing owner order.
    struct OwnerProfiles {
        PlayerId owner{};
        std::vector<DurabilityProfile> profiles; // parallel to durability.profiles
    };
    std::vector<OwnerProfiles> owner_profiles;
    MotionTable motion;
    std::map<TypeId, math::Vec2> initial_sensor_boxes;
    // Retain the old archive and hash until the first step after a restore.
    bool circle_layout{};
    bool upgrade_on_step{};
    std::optional<std::uint64_t> turn_transition{};
    std::optional<std::uint64_t> parking_transition{};
    void bind_parking(std::optional<std::uint64_t> transition);
    SpaceMovementRules initial_movement{};
    SpaceMovementRules movement_rules{};
    void apply_movement_rules(const SpaceMovementRules& rules);
    const bool prediction_paths; // PL-01: bound once from immutable loaded constants.
    CombatTable combat;
    std::map<std::pair<TypeId, std::uint32_t>, std::shared_ptr<const WeaponProfile>> manual_admission_profiles;
    VictoryRules victory;
    AbilityTable abilities;
    EconomyRules economy;                           // #530
    MapBox map_box;                                 // WDF-05: the fighter grids' low corner
    SessionStoreRules(const TacticalSetup& source, std::span<const SensorProfile> sensor_table,
        const DurabilityTable& table, const MotionTable& motion_table, const CombatTable& combat_table,
        const VictoryRules& victory_rules, const AbilityTable& ability_table, const EconomyRules& economy_rules,
        const MapBox& box)
        : setup(source), controller_entry(source.controllers ? std::optional(source) : std::nullopt),
          sensors(sensor_table.begin(), sensor_table.end()), durability(table), motion(motion_table),
          prediction_paths(motion_table.prediction_paths), combat(combat_table), victory(victory_rules), abilities(ability_table), economy(economy_rules), map_box(box) {}
};

} // namespace eawr::sim::tactical::session_detail
