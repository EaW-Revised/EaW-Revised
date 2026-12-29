#pragma once

#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/math/geometry.hpp"
#include "eawr/sim/tactical/combat.hpp"
#include "eawr/sim/tactical/motion.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/sim/tactical/session.hpp"

#include <cstdint>
#include <filesystem>
#include <string_view>
#include <vector>

namespace combat_test_support {

namespace tactical = eawr::sim::tactical;
namespace math = eawr::sim::math;
using math::Fixed;

extern int& failures;

constexpr std::int64_t one = std::int64_t{1} << 24;
constexpr tactical::TypeId shooter_type = 1;
constexpr tactical::TypeId fighter_type = 2;
constexpr tactical::TypeId bomber_type = 3;
constexpr tactical::TypeId transport_type = 4;
constexpr tactical::TypeId gunship_type = 5; // object weapon, ship-level targeting only
constexpr std::uint64_t fighter_bit = 1U;
constexpr std::uint64_t bomber_bit = 2U;
constexpr std::uint64_t transport_bit = 4U;
struct Shot {
    std::uint64_t tick{};
    tactical::CombatEventKind kind{};
    eawr::sim::EntityId shooter{};
    eawr::sim::EntityId target{};
    std::uint32_t hardpoint{tactical::no_hardpoint};
};


void expect(bool condition, std::string_view message);
[[nodiscard]] Fixed units(std::int64_t value);
[[nodiscard]] math::Vec3 at(std::int64_t x, std::int64_t y, std::int64_t z = 0);
[[nodiscard]] tactical::WeaponProfile ion(std::uint64_t restrictions = 0);
[[nodiscard]] tactical::CombatTable table(std::uint64_t restrictions = 0);
[[nodiscard]] std::vector<tactical::SensorProfile> sensors(std::int64_t range = 2000);
[[nodiscard]] tactical::UnitState unit(eawr::sim::EntityId id, tactical::TypeId type,
    tactical::PlayerId owner, math::Vec3 position, bool facing_west = false);
[[nodiscard]] tactical::TacticalSetup setup(std::vector<tactical::UnitState> units_in);
[[nodiscard]] tactical::TacticalSession session(const tactical::TacticalSetup& value,
    const tactical::CombatTable& combat = table(), std::int64_t sensor_range = 2000);
std::vector<Shot> run(tactical::TacticalSession& value, std::uint64_t ticks);
[[nodiscard]] eawr::sim::EntityId opportunity_target(const tactical::TacticalSession& value, eawr::sim::EntityId id);
[[nodiscard]] tactical::MotionTable turning_motion();
[[nodiscard]] tactical::MotionTable turning_motion_all();
void test_note_cases(const std::filesystem::path& path);
void test_fire_reveal();
void test_priority_beats_distance();
void test_retention_and_replacement();
void test_fire_cycle();
void test_attack_order();
void test_ship_level_choice();
void test_scan_stops_at_first_choice();
void test_ship_level_suitability();
void test_immobile_target_reach();
void test_displayed_health_damaged();
void test_target_stickiness();
void test_target_stickiness_session();
void test_targeting_set_override();
void test_targeting_set_session();
void test_restrictions_and_fog();
void test_noncollidable_opportunity_target();
void test_scan_across_players();
void test_fogged_ship_target_drop();
void test_ordered_restricted_target();
void test_opportunity_flags();
void test_destroyed_hardpoint_recharge();
void test_initial_countdown();
void test_hardpoint_scatter();
void test_search_aim_matches_every_point_test();
void test_search_aim_keeps_a_touching_target();
void test_zero_cone();
void test_fire_bone_cone();
void test_randomized_fire_bones();
void test_hardpoint_min_range();
void test_launcher_cone();
void test_object_turret();
void test_object_turret_power_up();
void test_object_turret_squadron_reach();
void test_hardpoint_turret();
void test_fire_bone_pole();
void test_object_weapon_cone();
void test_fires_forward();
void test_fixed_scatter_radius();
void test_immobile_kept_hardpoint();
void test_ship_formation_hardpoint();
void test_ordered_hardpoint_split();
void test_unit_weapon_targeting_and_muzzles();
void test_deploy_pose_weapon_bones();
void test_deploy_pose_checkpoint();
void test_rocket_launch_axis();
void test_lead();
void test_history_checkpoint();
void test_attack_turn();
void test_attack_turn_edges();
void test_best_hardpoint();
void test_order_without_attack_distance();
void test_orders_approach();
void test_orders_attack_move();
void test_orders_attack_detour();
void test_failed_search_replays();
void test_orders_guard();
void test_orders_phase();
void test_orders_lost_target();
void test_orders_unseen_target();
void test_orders_regained_target();
void test_orders_workers_and_replay();
void test_hardpoint_orders();
void test_ship_hardpoint_handoff();
void test_ship_attack_order_handoff();
void test_handed_target_owner_change();
void test_hardpoint_orders_replay();

} // namespace combat_test_support
