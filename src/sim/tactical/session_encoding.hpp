#pragma once

#include "session_types.hpp"

namespace eawr::sim::tactical::session_detail {

inline constexpr std::array<std::uint8_t, 4> manual_tag{'M', 'A', 'N', 'N'};

inline constexpr std::array<std::uint8_t, 8> state_magic{'E', 'A', 'W', 'R', 'T', 'S', 'T', 0};
// Tags of the optional state blocks that follow the units (#271, #274).
inline constexpr std::array<std::uint8_t, 4> squadron_tag{'S', 'Q', 'D', 'N'};
inline constexpr std::array<std::uint8_t, 4> fog_tag{'F', 'O', 'G', 'C'};
// The tracking layers' window anchors (#71); only with avoidance rules.
inline constexpr std::array<std::uint8_t, 4> tracking_tag{'T', 'R', 'A', 'K'};
inline constexpr std::array<std::uint8_t, 4> roll_tag{'R', 'O', 'L', 'L'};
// Projectiles in flight (#74); only with damage rules.
inline constexpr std::array<std::uint8_t, 4> projectile_tag{'P', 'R', 'O', 'J'};
// Group members waiting to plan (#344); only while any waits.
inline constexpr std::array<std::uint8_t, 4> formation_tag{'F', 'R', 'M', 'N'};
// Ships waiting for a sliced search to land (PC-08, #520); only while any waits.
inline constexpr std::array<std::uint8_t, 4> sliced_tag{'S', 'L', 'C', 'E'};
// FC-68/FD-64: retained exhausted searches, coordinator-reserved; only while any wait.
inline constexpr std::array<std::uint8_t, 4> path_retry_tag{'R', 'T', 'R', 'Y'};
inline constexpr std::uint32_t path_retry_block_version = 1;
// Approach mappings (#452); only while any unit has one.
inline constexpr std::array<std::uint8_t, 4> approach_tag{'A', 'P', 'P', 'R'};
inline constexpr std::array<std::uint8_t, 4> sighting_tag{'S', 'E', 'E', 'N'}; // WMV-13 (#719)
// Squadron flight, orders and hangars (#75); only with a squadron table that names them.
inline constexpr std::array<std::uint8_t, 4> craft_tag{'C', 'R', 'F', 'T'};
inline constexpr std::array<std::uint8_t, 4> squadron_state_tag{'S', 'Q', 'S', 'T'};
inline constexpr std::array<std::uint8_t, 4> squadron_attack_path_tag{'S', 'Q', 'A', 'P'};
inline constexpr std::array<std::uint8_t, 4> squadron_group_order_tag{'S', 'Q', 'G', 'O'}; // FM-28
inline constexpr std::array<std::uint8_t, 4> hangar_tag{'H', 'N', 'G', 'R'};
// WU-37: independent object and team birth marks; only while any is marked.
inline constexpr std::array<std::uint8_t, 4> garrison_tag{'G', 'R', 'S', 'N'};
inline constexpr std::uint32_t garrison_block_version = 1;
// TL-03: per-unit Lua Make_Invulnerable flags; only while any unit holds one, so other sessions hash as before.
inline constexpr std::array<std::uint8_t, 4> script_invulnerable_tag{'S', 'I', 'N', 'V'};
inline constexpr std::uint32_t script_invulnerable_block_version = 1;
// Per-unit Lua Prevent_All_Fire flags; only while any unit holds one, so other sessions hash as before.
inline constexpr std::array<std::uint8_t, 4> hold_fire_tag{'S', 'H', 'F', 'R'};
inline constexpr std::uint32_t hold_fire_block_version = 1;
inline constexpr std::array<std::uint8_t, 4> suspended_locomotor_tag{'S', 'L', 'O', 'C'};
inline constexpr std::uint32_t suspended_locomotor_block_version = 1;
inline constexpr std::array<std::uint8_t, 4> script_view_tag{'S', 'V', 'E', 'W'};
inline constexpr std::uint32_t script_view_block_version = 2;
// The target scans' collection trees (#469, space-targeting CO rules), once a unit with a combat
// profile has stepped.
inline constexpr std::array<std::uint8_t, 4> collection_tag{'C', 'U', 'L', 'L'};
inline constexpr std::array<std::uint8_t, 4> projectile_collection_tag{'C', 'O', 'L', 'L'}; // DG-30, reserved
// The decided battle (#77), in the state and the snapshot; only once decided. The block carries
// its own format version so an outcome can change shape without touching undecided hashes.
inline constexpr std::array<std::uint8_t, 4> victory_tag{'V', 'I', 'C', 'T'};
// Unit abilities (#76); only when a live unit's type has abilities.
inline constexpr std::array<std::uint8_t, 4> ability_tag{'A', 'B', 'I', 'L'};
// WST-03: cloaks (#1887), coordinator-reserved; only while a live unit's cloak is on.
inline constexpr std::array<std::uint8_t, 4> stealth_tag{'S', 'T', 'L', 'H'};
inline constexpr std::array<std::uint8_t, 4> stealth_end_tag{'S', 'T', 'L', 'X'}; // coordinator-reserved, WST-03
// WSD-09: the Krayt object script's state, coordinator-reserved; only once a live unit's script has run.
inline constexpr std::array<std::uint8_t, 4> self_destruct_script_tag{'K', 'S', 'C', 'R'};
inline constexpr std::array<std::uint8_t, 4> charged_blast_tag{'B', 'L', 'S', 'T'}; // coordinator-reserved
inline constexpr std::array<std::uint8_t, 4> mc30_script_tag{'M', 'S', 'C', 'R'}; // FC-57, coordinator-reserved
// Ion stuns (#561); only while a live unit has one.
inline constexpr std::array<std::uint8_t, 4> ion_stun_tag{'I', 'O', 'N', 'S'};
inline constexpr std::array<std::uint8_t, 4> corrupt_tag{'C', 'R', 'P', 'T'}; // coordinator-reserved
inline constexpr std::array<std::uint8_t, 4> asteroid_tag{'A', 'S', 'T', 'D'}; // coordinator-reserved
inline constexpr std::array<std::uint8_t, 4> hazard_move_tag{'M', 'V', 'H', 'Z'}; // coordinator-reserved
// MV-40: coordinator-reserved; only while a live unit's order carries a final facing.
inline constexpr std::array<std::uint8_t, 4> final_facing_tag{'M', 'V', 'Y', 'W'};
// OR-29: only while a live unit's order carries an attack positioning detour.
inline constexpr std::array<std::uint8_t, 4> attack_detour_tag{'A', 'T', 'D', 'T'};
inline constexpr std::array<std::uint8_t, 4> deploy_pose_tag{'D', 'E', 'P', 'P'}; // WDP-02
// EN-08: coordinator-reserved, only while a unit has a temporary engine-disable deadline.
inline constexpr std::array<std::uint8_t, 4> engine_disable_tag{'E', 'D', 'I', 'S'};
inline constexpr std::array<std::uint8_t, 4> nebula_tag{'N', 'E', 'B', 'C'}; // coordinator-reserved
inline constexpr std::array<std::uint8_t, 4> storm_tag{'S', 'T', 'M', 'C'}; // coordinator-reserved
// WCC-82: damage tracking, coordinator-reserved; only while a live unit's window or rate is not zero.
inline constexpr std::array<std::uint8_t, 4> damage_tracking_tag{'D', 'T', 'R', 'K'};
// WTA-30: the damage each remembered attacker did, coordinator-reserved; only while a live unit remembers one.
inline constexpr std::array<std::uint8_t, 4> attacker_damage_tag{'D', 'A', 'T', 'K'};
inline constexpr std::uint32_t victory_block_version = 1;
// Skirmish purchasing (#530): credits, queues and pools, only with economy rules; arrivals and
// population shares, only while any.
inline constexpr std::array<std::uint8_t, 4> economy_tag{'E', 'C', 'O', 'N'};
inline constexpr std::array<std::uint8_t, 4> arrival_tag{'A', 'R', 'R', 'V'};
inline constexpr std::array<std::uint8_t, 4> pending_creation_tag{'P', 'C', 'R', 'E'}; // TL-20
inline constexpr std::array<std::uint8_t, 4> script_departure_tag{'D', 'P', 'R', 'T'}; // TL-22
inline constexpr std::array<std::uint8_t, 4> sensor_jam_tag{'J', 'S', 'T', 'P'}; // FC-78
inline constexpr std::array<std::uint8_t, 4> beaten_tag{'B', 'T', 'E', 'N'}; // PU-06
inline constexpr std::array<std::uint8_t, 4> population_tag{'P', 'O', 'P', 'S'};
// Killed craft spinning away (#447), in the state and the snapshot; only while any spins.
inline constexpr std::array<std::uint8_t, 4> spin_tag{'S', 'P', 'I', 'N'};
inline constexpr std::array<std::uint8_t, 4> story_tag{'S', 'T', 'R', 'Y'}; // WST-45: a story battle's state
inline constexpr std::array<std::uint8_t, 8> snapshot_magic{'E', 'A', 'W', 'R', 'T', 'S', 'N', 0};

void append_outcome(std::vector<std::uint8_t>& bytes, const BattleOutcome& outcome);

void append_fixed(std::vector<std::uint8_t>& bytes, const math::Fixed value);

void append_ledger(std::vector<std::uint8_t>& bytes, const PlayerEconomy& ledger);

void append_vec3(std::vector<std::uint8_t>& bytes, const math::Vec3& value);

void append_craft(std::vector<std::uint8_t>& bytes, const EntityId id, const CraftState& craft);

void append_spin(std::vector<std::uint8_t>& bytes, const DeathSpin& spin);

void append_squadron_state(std::vector<std::uint8_t>& bytes, const SquadronState& state);

void append_spawner(std::vector<std::uint8_t>& bytes, const EntityId id, const SpawnerState& state);

void append_motion(std::vector<std::uint8_t>& bytes, const MotionState& motion);

void append_nodes(std::vector<std::uint8_t>& bytes, const MotionState& motion);

} // namespace eawr::sim::tactical::session_detail
