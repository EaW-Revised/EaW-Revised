#pragma once

#include "combat_internal.hpp"
#include "eawr/sim/tactical/land_movement.hpp"
#include "eawr/sim/tactical/land_terrain.hpp"

namespace eawr::sim::tactical::session_detail {

struct LandSession;

[[nodiscard]] LandWeaponClock advance_weapon_clock(const CombatProfile& profile, const LandMovingMember* member,
    const LandWeaponClock* previous, std::uint64_t tick, std::uint64_t seed, EntityId id, bool tracking);

// LC-30/Q2: sourced opportunity cadence. Keep its land policy replaceable independently
// of the space service; the existing ship-slot key supplies deterministic scan jitter.
inline constexpr std::uint32_t land_opportunity_scan_frames = logical_frames_per_second;
inline constexpr std::uint32_t land_opportunity_scan_jitter = logical_frames_per_second / 2;
// Q1/Q4 are unqualified slice policies, not claims of retail equivalence.
inline constexpr bool land_share_leader_target = true;
inline constexpr bool land_free_occupancy_at_death = true; // Q4: corpse persistence is presentation only

// LC-90: resolve a squad order to the physical body admitted for its leader.
[[nodiscard]] const detail::CombatUnit* land_order_target(const detail::CombatWorld& world,
    const detail::CombatUnit& leader, EntityId target);

// LC-31: preview the deployed gun against the same physical target and published fog as combat.
enum class LandDeployAttack : std::uint8_t { refused, walk, engage }; // walk: beyond the reach or inside the minimum
[[nodiscard]] LandDeployAttack land_deploy_attack(const detail::CombatWorld& world, EntityId member, EntityId target,
    std::uint32_t hardpoint);

// LC-29: the point a squad of `type` attacks and is attacked from when it moves in formation, else nothing. A flying
// craft has none: its squad's anchor stays put while it strafes (LR6-18).
[[nodiscard]] std::optional<math::Vec3> land_squad_position(const LandSession& land, const LandMovingSquad& squad, TypeId type);

// LC-29: give a land world's soldiers their squad position and its wrappers the squad's ideal box (WWP-21/27: a shot
// flies on by the target squad's radius).
[[nodiscard]] core::Result<void> land_squad_reach(detail::CombatWorld& world, const LandSession& land);

// LR2-02/12: object wins an exact tie; a ground terminal uses the shared expiry/blast path once.
[[nodiscard]] core::Result<detail::ProjectileStep> land_projectile_contact(
    const LandTerrain& terrain, detail::ProjectileStep flight, std::vector<math::Fixed>* crossings = nullptr);

} // namespace eawr::sim::tactical::session_detail
