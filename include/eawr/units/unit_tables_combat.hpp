#pragma once

#include "eawr/units/unit_tables_common.hpp"
#include "eawr/sim/tactical/abilities.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace eawr::units {

enum class UnitKind : std::uint8_t { station, ship, squadron, craft };

enum class HardpointType : std::uint8_t {
    unknown,
    weapon_laser,
    weapon_missile,
    weapon_torpedo,
    weapon_ion_cannon,
    shield_generator,
    engine,
    fighter_bay,
    tractor_beam,
    gravity_well,
    enable_special_ability,
    dummy_art,
    weapon_mass_driver, // MD-01: append to preserve existing content-identity enum values.
    weapon_special, // WAD-31: ordinary weapon type, distinct from enable_special_ability.
};

struct InaccuracyEntry final {
    std::string category;
    Fixed distance;
    bool operator==(const InaccuracyEntry&) const = default;
};

// One way of firing: a weapon hardpoint's Fire_* tags, or a craft's own
// Projectile_* tags (object weapon). Missing values stay nullopt and appear in
// the unresolved list when the table requires them.
struct Weapon final {
    std::string projectile;
    std::uint32_t projectile_index{no_index};
    std::string charged_projectile; // WAD-35: Blast_Ability_Fire_Projectile_Type
    std::uint32_t charged_projectile_index{no_index};
    std::optional<Fixed> min_recharge_seconds;
    std::optional<Fixed> max_recharge_seconds;
    std::optional<std::uint32_t> pulse_count;
    std::optional<Fixed> pulse_delay_seconds;
    std::optional<Fixed> range;              // Fire_Range_Distance (hardpoint weapons only)
    std::optional<Fixed> min_range;          // Fire_Min_Range_Distance; absent means zero (WWP-20)
    std::optional<Fixed> cone_width_degrees; // Fire_Cone_Width
    std::optional<Fixed> cone_height_degrees;
    std::string damage_type;                 // authored Damage_Type, empty when absent
    std::optional<Fixed> damage;             // a hardpoint's own Projectile_Damage (DG-25)
    std::vector<std::string> category_restrictions;
    std::vector<InaccuracyEntry> inaccuracy;
    bool opportunity_fire_when_targeting{};
    bool opportunity_fire_when_idle{};
    std::optional<std::uint32_t> appearance_delay_frames; // WAD-37/40, hardpoint only
    std::vector<std::uint32_t> muzzle_delay_frames; // WWP-54: a land object weapon's delay per muzzle bone
    bool holds_fire_moving{}; // LC-31: a land gun without a turret whose model has an ATTACK clip
    std::optional<Fixed> full_salvo_delay_multiplier; // Full_Salvo_Weapon_Delay_Multiplier, hardpoint only (WAB-80)
    bool fire_in_rocket_mode{true}, fire_in_normal_mode{true}; // WRA-02
    // #7940: the per-ability hardpoint data: Defend/Turbo/Power_To_Weapons_Mode_Weapon_Delay_Multiplier and
    // Fire_When_In_Defend/Turbo/Power_To_Weapons_Mode (hardpoint only; the flags default to yes).
    std::optional<Fixed> defend_delay_multiplier, turbo_delay_multiplier, power_to_weapons_delay_multiplier;
    bool fire_in_defend_mode{true}, fire_in_turbo_mode{true}, fire_in_power_to_weapons_mode{true};
    bool fires_forward{}; // OW-04: space object weapon uses the unit facing, without lead/scatter/cone.
    bool operator==(const Weapon&) const = default;
};

struct Hardpoint final {
    std::string id;
    HardpointType type{HardpointType::unknown};
    std::string type_name;
    bool targetable{};
    bool destroyable{};
    std::optional<Fixed> health;
    std::optional<Fixed> repair_amount_per_frame; // Repair_Amount_Per_Frame (station hardpoints, #72)
    std::optional<Fixed> repair_cost_per_frame;   // Repair_Cost_Per_Frame
    std::optional<Weapon> weapon;
    std::string model_to_attach;
    std::string collision_mesh; // Collision_Mesh: the mesh whose hits damage it (#536, DG-11)
    BonePoint attachment;
    BonePoint fire_a;
    BonePoint fire_b;
    bool randomize_between_fire_bones{true}; // WWP-22: retail default, including omitted tags
    std::string special_ability_name;
    std::optional<Fixed> fighter_bay_flyout_distance;
    // HARD_POINT_FIGHTER_BAY (#75): the X axis of the attachment bone's bind frame, model space.
    std::optional<Vec3> bay_axis;
    bool requires_manual_target{}; // WAD-39: no automatic shot without a manual assignment
    bool allows_special_weapon_use{}; // WSW-48: allied permission lifecycle notifications
    std::optional<Fixed> manual_cooldown_seconds;
    bool manual_is_turret{};
    BonePoint manual_turret;
    BonePoint manual_barrel;
    Vec3 manual_rest{};
    Vec3 manual_offset{};
    std::optional<Fixed> manual_rotate_speed;
    std::optional<Fixed> manual_yaw_extent;
    std::optional<Fixed> manual_pitch_extent;
    bool operator==(const Hardpoint&) const = default;
};

// ML-54: the values an object type carries before its XML is parsed; a ROCKET projectile that does not
// author a rocket path input flies with these (debug build, object-type defaults).
inline constexpr std::int64_t rocket_default_straight_distance = 40;
inline constexpr std::int64_t rocket_default_curve_distance = 50;
inline constexpr std::int64_t rocket_default_curve_offset = 30;

struct Projectile final {
    std::string id;
    std::optional<Fixed> damage;
    std::string damage_type;
    std::optional<Fixed> max_speed;
    std::optional<Fixed> max_rate_of_turn;
    std::optional<Fixed> max_flight_distance;
    std::string category;
    bool does_shield_damage{};
    bool does_energy_damage{};
    bool disables_engines_when_power_drained{};
    std::optional<Fixed> disable_engines_duration;
    bool does_hitpoint_damage{};
    std::optional<Fixed> energy_per_shot;
    std::optional<Fixed> ai_combat_power; // weighs a hardpoint's share of its unit's (#361)
    // Ion stun on detonation (#561, docs/behaviour/space-damage.md IS-01 to IS-10): the
    // Projectile_Ion_Stun_* tags. The reductions are fractions (0.5 halves the value).
    bool ion_stun{};
    std::optional<Fixed> ion_stun_duration; // seconds
    std::optional<Fixed> ion_stun_speed_reduction;
    std::optional<Fixed> ion_stun_shot_rate_reduction;
    bool ion_stun_stack_duration{};
    std::optional<Fixed> ion_stun_radius;
    sim::tactical::BlastProfile blast{};
    std::string blast_immune_faction;
    std::optional<Fixed> max_lifetime{};
    std::optional<Fixed> acceleration_per_frame{}; // WPJ-08: source units per frame, each frame; either sign
    std::optional<bool> explode_at_target_radius{};
    std::optional<Fixed> rocket_curve_distance{};
    std::optional<Fixed> rocket_curve_offset{};
    std::optional<Fixed> rocket_straight_distance{};
    bool target_point_on_terrain{}; // Projectile_Target_Point_On_Terrain, land rockets only (RFL-17)
    // WPJ-43, land GRENADE only: Projectile_Grenade_Gravity, _Gravity_Lob_Mod and _Can_Lob_Slower.
    std::optional<Fixed> grenade_gravity{}, grenade_gravity_mod{};
    bool grenade_lobs_slower{};
    bool grenade_sticks{}; // WPJ-44: Projectile_Grenade_Sticks_On_Collision
    std::optional<Fixed> bomb_fall_rate{}; // WPJ-19, land BOMB only: Projectile_Bomb_Fall_Accel_Rate
    sim::tactical::WeakenProfile weaken{};
    sim::tactical::InvulnerabilityProfile invulnerability{}; // #10843, LR11-12
    sim::tactical::InstantHealProfile heal{}; // #10843, LR11-13
    sim::tactical::CombatModProfile combat_mod{};
    std::string combat_mod_effect; // Projectile_Combat_Mod_Effect: the status particle attached to each recipient
    Fixed damage_delay{}; // Projectile_Damage_Delay_Secs, WAD-26
    bool damages_random_hardpoints{}; // Projectile_Damages_Random_Hard_Points, WAD-27
    std::optional<Fixed> reveal_range{};
    Fixed dense_reveal_multiplier{Fixed::from_raw(Fixed::scale)};
    bool operator==(const Projectile&) const = default;
};

struct Movement final {
    std::optional<Fixed> max_speed;
    std::optional<Fixed> min_speed;
    std::optional<Fixed> max_rate_of_turn;
    std::optional<Fixed> max_rate_of_roll;
    std::optional<Fixed> bank_turn_angle;
    std::optional<Fixed> max_thrust;
    std::optional<Fixed> max_lift;
    std::optional<Fixed> acceleration; // OverrideAcceleration
    std::optional<Fixed> deceleration; // OverrideDeceleration
    std::string space_layer;
    std::optional<Fixed> layer_z_adjust;
    bool operator==(const Movement&) const = default;
};

// How the tracking system and the path finder see a type (#71, docs/unit-data.md, research
// E71-15, E71-17, E71-18). The collision box is the model's collision bounds: the union of its
// collidable meshes' boxes in the bind pose, half extents before Scale_Factor; a model without
// a collidable mesh has the box +-1.
struct HazardProfile final {
    std::vector<std::string> behavior;
    std::vector<std::string> space_behavior;
    bool asteroid_field{};
    bool ion_storm{};
    bool nebula{};
    bool impassable_asteroid{};
    bool asteroid_damage{};
    bool nebula_service{};
    Vec3 obstacle_offset{};
    bool operator==(const HazardProfile&) const = default;
};

enum class RouteBoxMode : std::uint8_t { off, missing_only, always };

struct SpaceFootprint final {
    bool space_obstacle{};                    // SPACE_OBSTACLE in Behavior or SpaceBehavior
    std::optional<Fixed> custom_hard_x;       // Custom_Hard_XExtent
    std::optional<Fixed> custom_hard_y;       // Custom_Hard_YExtent
    std::optional<Fixed> custom_soft_radius;  // Custom_Soft_Footprint_Radius
    std::optional<Fixed> obstacle_radius;     // Space_Obstacle_Radius
    std::optional<Fixed> collision_x;         // model collision half extents, unscaled
    std::optional<Fixed> collision_y;
    bool special_submit{};                    // Use_Special_Submit_Rules (AV-24)
    std::optional<Fixed> custom_hard_x_deployed; // Custom_Hard_XExtent_Deployed
    std::optional<Fixed> custom_hard_y_deployed; // Custom_Hard_YExtent_Deployed
    HazardProfile hazard; // WHZ-01: independent flags and authored service attachment
    RouteBoxMode route_box{};
    bool operator==(const SpaceFootprint&) const = default;
};

// A map object type's footprint and, for a solid asteroid, its immutable FD-10 geometry.
struct ObstacleType final {
    std::string id;
    AuthoredSource source; // #9052: the type's own definition, for load notes; not part of the content identity
    std::string xml_type;
    std::string space_layer;
    std::optional<Fixed> scale_factor;
    std::string model_path;
    SpaceFootprint footprint;
    bool influences_capture{true};
    bool construction_blocker{true};
    bool living_projectile_collision{}; // WBP-50: false by default for map objects
    bool selectable{}; // WSU-21: presentation fields do not enter content identity
    bool selection_denied{}; // SEL-MOD-01: preserve mouse/reticle behavior while denying player selection.
    bool mouse_sensitive{}; // WSU-13: map props use the same admission as live units
    bool last_state_visible_under_fow{};
    bool initial_state_visible_under_fow{};
    std::uint64_t table_order{};
    std::optional<CollisionBounds> collision{};
    std::optional<CollisionBounds> model_collision_box{};
    std::vector<CollisionMesh> collision_meshes{};
    bool operator==(const ObstacleType&) const = default;
};

// What an Attack_Priorities name matches (#270, docs/unit-data.md): a GameObjectCategoryType
// name, else a GameObjectPropertiesType name, else an exact object type.
enum class PriorityMatch : std::uint8_t { category, property, type };

struct PriorityEntry final {
    std::string name;
    Fixed weight;
    PriorityMatch match{PriorityMatch::category};
    std::uint64_t bits{}; // category or property bits; 0 for a type entry
    bool operator==(const PriorityEntry&) const = default;
};

struct TargetingPrioritySet final {
    std::string id;
    std::vector<PriorityEntry> attack_priorities;
    std::vector<std::string> hard_point_priorities;
    std::vector<std::string> category_exclusions;
    std::vector<std::string> property_exclusions;
    std::vector<std::string> unit_exclusions;
    std::vector<std::string> hard_point_exclusions;
    std::uint64_t category_exclusion_bits{};
    std::uint64_t property_exclusion_bits{};
    bool operator==(const TargetingPrioritySet&) const = default;
};

struct DamageToArmor final {
    std::string damage_type;
    std::string armor_type;
    Fixed multiplier;
    bool operator==(const DamageToArmor&) const = default;
};

// gameconstants.xml values the M2 combat tickets read (#70-#76). Scalars are
// listed by tag name in unit_tables.cpp; the damage table holds only the rows
// whose damage and armor types the fleet uses.
struct NamedConstant final {
    std::string tag;
    std::optional<Fixed> value;
    std::string text; // authored text, for the boolean constants
    bool operator==(const NamedConstant&) const = default;
};

struct CombatConstants final {
    struct Bounty { std::uint64_t category{}; Fixed value{}; bool operator==(const Bounty&) const = default; };
    std::vector<Bounty> bounty_sp{}, bounty_mp{};
    std::vector<NamedConstant> scalars;
    std::vector<DamageToArmor> damage_to_armor;
    // PL-01: load-time presentation opt-in; excluded from content identity.
    bool prediction_paths{};
    // PU-15: Pay_As_You_Go. An omitted constant keeps the debug build's "on"; stock authors it off.
    bool pay_as_you_go{};
    // WHZ-40: Space_Capture_Allowed_Countdown_Seconds, read by campaign space loads only. A standalone or multiplayer
    // battle has no opening delay, so neither carries it in its content identity.
    std::optional<Fixed> space_capture_countdown{};
    // PU-06: Multiplayer_Losing_Team_Bonus_Credit_Percentage, zero when omitted. It acts only between three teams, so it
    // stays out of `scalars` and of the content identity; the match identity's ai-data domain covers the whole file.
    Fixed losing_team_bonus{};
    // WGT-30, SND-65: Tactical_Overrun_Multiple and Minimum_Tactical_Overrun_Time_In_Secs, space tables only. They act in
    // a campaign's network battles alone, so they stay out of `scalars` and of the content identity; the campaign agreement
    // covers the file they come from.
    std::optional<Fixed> overrun_multiple{}, overrun_seconds{};
    bool operator==(const CombatConstants&) const = default;
};

namespace table_rows {
struct ObjectTurret {
    BonePoint turret, barrel;
    Vec3 rest{};
    std::optional<Fixed> speed, yaw_extent, pitch_extent, rest_delay;
    bool xy_only{};
    // FC-61: ticks the power-up clip runs, for a type that needs base power and has both power clips; else zero.
    std::uint32_t power_up_frames{};
    bool operator==(const ObjectTurret&) const = default;
};

// WDP-07: the object weapon's bones on the last frame of the unit's DEPLOY clip; muzzle_bones run parallel to
// UnitType::muzzle_bones. A bone the unit does not have stays without a position.
struct DeployedWeapon {
    std::vector<BonePoint> muzzle_bones;
    BonePoint turret, barrel;
    bool operator==(const DeployedWeapon&) const = default;
};

struct PlanetaryWeapon {
    std::uint32_t index{}, target_action{};
    std::uint64_t valid_targets{};
    bool operator==(const PlanetaryWeapon&) const = default;
};

struct TacticalSuperWeapon {
    Fixed start_distance{}, attack_distance{}, z_adjust{};
    // TSW-02..TSW-05: the sequence timings as authored (seconds, then frame counts); the session truncates them to
    // whole frames (units::combat_table). Absent tags are zero.
    Fixed power_up_countdown_seconds{}, attack_clip_seconds{};
    Fixed explosion_debris_creation_frame_delay{}, post_destruction_wait_frames{};
    bool start_pos_match_target_z{};
    bool operator==(const TacticalSuperWeapon&) const = default;
};
} // namespace table_rows

} // namespace eawr::units
