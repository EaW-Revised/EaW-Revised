#pragma once

#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/tactical/combat.hpp"
#include "eawr/sim/tactical/fighters.hpp"
#include "eawr/sim/tactical/motion.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/sim/tactical/session.hpp"

#include <cstdint>
#include <string_view>
#include <vector>

namespace fighter_test_support {

namespace tactical = eawr::sim::tactical;
namespace math = eawr::sim::math;
using math::Fixed;

extern int& failures;

constexpr std::int64_t one = std::int64_t{1} << 24;
constexpr std::uint64_t seed = 12345;
constexpr tactical::PlayerId empire = 1;
constexpr tactical::PlayerId rebel = 2;
constexpr tactical::TypeId carrier_type = 100; // SPAWN_SQUADRON station
constexpr tactical::TypeId craft_type = 200;   // TIE-fighter-like craft
constexpr tactical::TypeId squadron_a = 300;   // two craft
constexpr tactical::TypeId squadron_b = 310;   // one craft
constexpr tactical::TypeId frigate_type = 400; // priority 1
constexpr tactical::TypeId corvette_type = 410; // priority 3
// FC-06: a unit's first scan is due 30 + 0..15 frames after its creation, so an opening unit has scanned by tick 46.
constexpr int first_scan_done = 46;

// FC-06: the frame of the first scan of a unit created at `frame` in a battle with this seed.
[[nodiscard]] inline std::uint64_t first_scan(const std::uint64_t battle_seed, const eawr::sim::EntityId id,
    const std::uint64_t frame = 0) {
    tactical::CombatRandom draw(battle_seed, frame, id, tactical::first_scan_slot);
    return frame + 30 + draw.uniform(0, 15);
}

// The first seed from `from` on whose draws give every opening unit in `ids` its first scan in one frame.
[[nodiscard]] inline std::uint64_t seed_scanning_together(std::uint64_t from, const std::vector<eawr::sim::EntityId>& ids) {
    for (;; ++from) {
        bool together = true;
        for (const auto id : ids) together = together && first_scan(from, id) == first_scan(from, ids.front());
        if (together) return from;
    }
}


void expect(const bool condition, const std::string_view message);
[[nodiscard]] Fixed units(const std::int64_t value);
[[nodiscard]] math::Vec3 at(const std::int64_t x, const std::int64_t y, const std::int64_t z = 0);
[[nodiscard]] tactical::SpawnerProfile spawner();
[[nodiscard]] tactical::MotionTable motion();
[[nodiscard]] tactical::DurabilityTable durability();
[[nodiscard]] tactical::CombatTable combat();
[[nodiscard]] std::vector<tactical::SensorProfile> sensors();
[[nodiscard]] tactical::UnitState unit(const eawr::sim::EntityId id, const tactical::TypeId type,
    const tactical::PlayerId owner, const math::Vec3& position);
[[nodiscard]] std::vector<tactical::Player> players();
[[nodiscard]] const tactical::TacticalInstance* instance(const tactical::TacticalSnapshot& snapshot,
    const eawr::sim::EntityId id);
[[nodiscard]] math::Vec3 position(const tactical::TacticalInstance& found);
void test_hangar();
void test_destroyed_bay();
void test_validation();
void test_finite_reserve_boundary();
void test_formation_catch_up();
void test_coordinate_limit();
void test_teamless_idle();
void test_out_of_combat();
void test_approach();
void test_installed_attack_segment();
void test_attack_path_boundary();
void test_attack_path_refresh();
void test_launch_state();
void test_launch();
void test_large_complement();
void test_launched_squadron();
void test_garrison_provenance();
void test_priority_scan();
void test_launch_idle();
void test_worker_equality();
void test_squadron_orders();
void test_squadron_move_bounds();
void test_squadron_attack_move();
void test_squadron_hunt();
void test_idle_cell_claim();
void test_map_box_grids();
void test_idle_grid();
void test_squadron_negative_leash();
void test_squadron_guard();
void test_guard_speed();
void test_attack_order_approach();
void test_attack_path_checkpoint();
void test_team_attack();
void test_chase_range_rule();
void test_attacker_memory();
void test_chase_range_session();
void test_chase_range_boundary();
void test_flight_rules();
void test_flight_range();
void test_flight_apart();
void test_chase_range_escort();
void test_chase_range_attack_move();
void test_chase_extension();
void test_chase_extension_member();
void test_return_wait_approach();
void test_chase_return_ambush();
void test_diversion_return();
void test_return_wait_idles();
void test_diversion_return_orders();
void test_diversion_return_fog();
void test_placed_idle_hold();
void test_team_retarget();
void test_squadron_hardpoint_attack();
void test_empty_table();
void test_staged_flight_rollback();
void test_attract_pool_return();
void test_lost_target_order_ends();
void test_lost_target_flights_repeat();
void test_lost_target_exactly_40();
void test_lost_target_seen_again();
void test_lost_target_in_combat();
void test_own_target_lost_from_sight();


} // namespace fighter_test_support
