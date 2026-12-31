#pragma once

#include "eawr/sim/tactical/land_duel.hpp"

#include "eawr/core/load_note.hpp"

#include "eawr/units/unit_tables_combat.hpp"
#include "eawr/units/unit_tables_abilities.hpp"
#include "eawr/units/unit_tables_spawner.hpp"
#include "eawr/units/unit_tables_galactic.hpp"
#include "eawr/units/land_companies.hpp"
#include "eawr/units/unit_tables_presentation.hpp"

#include "eawr/assets/assets.hpp"
#include "eawr/core/ascii.hpp"
#include "eawr/core/result.hpp"
#include "eawr/data/xml_fwd.hpp"
#include "eawr/sim/math/geometry.hpp"
#include "eawr/sim/tactical/combat.hpp"
#include "eawr/sim/tactical/abilities.hpp"
#include "eawr/sim/tactical/durability.hpp"
#include "eawr/sim/tactical/land_abilities.hpp"
#include "eawr/sim/tactical/land_surface.hpp"
#include "eawr/sim/tactical/land_deployment.hpp"
#include "eawr/sim/tactical/motion.hpp"
#include "eawr/vfs/vfs_fwd.hpp"
#include "eawr/units/population.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// Typed, deterministic unit tables for the pinned M2 fleet (P2-02, #65;
// plan/phase-2/m2-skirmish.md). The tables are built from the P1 catalog
// (#5), the XML files outside the catalog registries (targeting priority sets,
// gameconstants.xml) and the ALO models, and hold only Q24 values, strings and
// indices. Nothing here reads a clock, a thread or host files; the loader is a
// pure function of its inputs. Loading rules are in docs/unit-data.md.
namespace eawr::sim { class PartitionExecutor; }

namespace eawr::units {

struct ScriptTypeNames;

// The #64 scan list in its unit-table order: stations, ships, the squadrons
// the lobby or the fleet places, then the SK-23 spawned squadrons. Craft are
// reached through squadron composition.
[[nodiscard]] std::span<const std::string_view> pinned_m2_types() noexcept;
// The M2 map's object types that the path finder avoids or may avoid (#71): the non-marker,
// non-prop placements of the fixture map (SK-04) that are not already pinned types.
[[nodiscard]] std::span<const std::string_view> pinned_m2_obstacles() noexcept;

// WGM-128: strict reference-pose collision box for model-backed GC objects.
// Reuses the shared model/bone loader; no collidable meshes yield [-1,1]^3.
// Malformed bounds, bones and arithmetic overflow refuse rather than falling back.
[[nodiscard]] core::Result<CollisionBounds> prepare_galactic_collision_bounds(const assets::Model&);

struct UnitType final {
    std::optional<Fixed> tactical_bribe_cost;
    std::optional<Fixed> bribe_corrupted_modifier, bribe_uncorrupted_modifier; // WGCH-205
    std::optional<Fixed> bounty_sp{}, bounty_mp{}; // WGCH-65: negative means category fallback
    using ObjectTurret = table_rows::ObjectTurret;
    using DeployedWeapon = table_rows::DeployedWeapon;
    std::string id;
    // Position in the type table: the object's file in registry order, then its place in the file.
    // The AI's category teams enumerate in this order (PL-20); it is not part of the content identity.
    std::uint64_t table_order{};
    // WGA-363/364: some Squadron_Units / Company_Units list names this type (or a variant copied the mark). Not part of the
    // content identity.
    bool squadron_member{}, ground_company_member{};
    AuthoredSource source; // #9052: the type's own definition, for load notes; not part of the content identity
    // Shared by economy and durability notes. Only authored fields have rows.
    std::vector<TagSource> economy_sources;
    UnitKind kind{UnitKind::ship};
    std::string campaign_ship_class; // WGT-45: opt-in Ship_Class, independent of movement layer
    bool campaign_hyperspace{};      // WSL-16a: opt-in Hyperspace tag; a station-spawned ship with it arrives by hyperspace
    std::string xml_type; // SpaceUnit, StarBase, Squadron
    std::vector<std::string> variant_chain;
    std::string affiliation;
    std::string model;      // Space_Model_Name as authored
    std::string model_path; // logical ALO path, empty when unresolved
    std::optional<Fixed> scale_factor;
    std::optional<Fixed> hull;          // Tactical_Health
    std::optional<Fixed> shield_points;
    std::optional<Fixed> shield_refresh_rate;
    std::optional<Fixed> energy_capacity;
    std::optional<Fixed> energy_refresh_rate;
    std::string armor_type;
    std::string shield_armor_type;
    std::string damage_type;
    Movement movement;
    std::string targeting_priority_set;
    std::uint32_t targeting_priority_set_index{no_index};
    std::optional<Fixed> targeting_max_attack_distance;
    std::optional<Fixed> targeting_min_attack_distance;
    std::optional<Fixed> targeting_stickiness_seconds;
    std::vector<std::string> category_mask;
    std::uint64_t category_bits{};           // category_mask in GameObjectCategoryType bits
    std::vector<std::string> property_flags; // Property_Flags (#270)
    std::uint64_t property_bits{};           // property_flags in GameObjectPropertiesType bits
    std::optional<Fixed> ai_combat_power;
    // AI-only inputs (#449, docs/behaviour/foc-tactical-ai.md): the type is a space-mode goal target
    // (Has_Space_Evaluator) and its Tech_Level. The world never reads them, so the content
    // identity leaves them out.
    bool has_space_evaluator{};
    bool has_land_evaluator{}; // WLAI-04: Has_Land_Evaluator, a land-mode goal target; AI-only like the space flag
    std::uint32_t tech_level{};
    std::uint32_t base_level{}; // SAE-02: Base_Level on live stations
    std::vector<std::uint32_t> previous_base_levels{}; // SAE-02: resolved Prev_Level_Base chain, AI-only
    std::optional<Fixed> fow_reveal_range; // the type's own range (#68); used only with `reveal`
    bool force_sensitive{}; // WAB-54: Is_Force_Sensitive
    std::uint32_t land_repairing_frames{};
    bool reveal{}; // REVEAL in its Behavior or SpaceBehavior list (#271)
    Fixed dense_fow_multiplier{Fixed::from_raw(Fixed::scale / 2)};
    bool multisample_fow{};
    Vec3 fog_box_offset{};
    // WSU-21, WSU-15: presentation selection eligibility; excluded from content identity.
    bool selectable{};
    bool selection_denied{}; // SEL-MOD-01: Not_Really_Selectable; presentation only, outside content identity.
    bool mouse_sensitive{}; // WSU-13: behaviour, impassable asteroid or living-collidable valid target
    bool bar_admitted{}; // WSU-50: selectable, hero, construction or indigenous-spawner admission
    bool locomotion{};
    bool cancels_hyperspace{}; // TL-17: fighter or simple space locomotor
    bool movie_object{true}; // BCAM-06: presentation eligibility, excluded from content identity.
    std::vector<std::string> glory_cinematics; // BCAM-13: presentation-only authored paths.
    bool decoration{};
    // FW-25/26: presentation memory only; excluded from content identity.
    bool last_state_visible_under_fow{};
    bool initial_state_visible_under_fow{};
    // WNO-45: neither HIDE_WHEN_FOGGED nor TEAM in its Behavior or SpaceBehavior list, so fog never hides the object.
    // AI-only, excluded from content identity.
    bool never_fogged{};
    std::optional<std::uint32_t> neutral_fog_animation_index; // FW-30: presentation only
    bool shielded{}; // SHIELDED in its Behavior or SpaceBehavior list (#74)
    // WLAB-08 (#3238): a land type with DISABLE_FORCE_ABILITIES and an authored Disable_Force_Abilities_Range. Land tables only.
    struct VehicleThief {
        std::string name;
        std::vector<std::string> targets;
        Fixed minimum{}, maximum{}, chance{};
        bool operator==(const VehicleThief&) const = default;
    };
    std::optional<VehicleThief> vehicle_thief;
    struct ConversionBlast {
        Fixed radius{};
        std::uint64_t categories{};
        bool operator==(const ConversionBlast&) const = default;
    };
    std::optional<ConversionBlast> conversion_blast;
    std::optional<std::pair<Fixed, Fixed>> land_bribe;
    struct CrowdControl {
        std::string name;
        std::vector<std::string> targets;
        std::uint64_t categories{};
        Fixed minimum{}, maximum{}, chance{}, length_fraction{}, end_speed_fraction{};
        Fixed travel_seconds{};
        std::uint32_t duration{}, drop{}, pull{};
        bool cancel_on_move{};
        bool operator==(const CrowdControl&) const = default;
    };
    std::optional<CrowdControl> confusion, cable;
    std::string conversion_replacement;
    // WLAB-83: Converted_To_Enemy_Die_Time_Seconds as authored; absent when the type does not author it.
    std::optional<Fixed> converted_die_seconds;
    std::string vehicle_thief_inside_clone;
    std::optional<Fixed> force_disable_range;
    // LBS-01: a land BASE_SHIELD type. Land tables only; a type without the behaviour has none.
    struct BaseShield {
        Fixed radius{};              // Base_Shield_Radius, type default 0
        bool always_off{};           // Base_Shield_Always_Off, default no
        bool requires_power{true};   // Shield_Requires_Base_Power, default yes
        CollisionMesh dome{};        // LBS-05: the model's noncollidable "shield" mesh; no triangles without one
        bool operator==(const BaseShield&) const = default;
    };
    std::optional<BaseShield> base_shield;
    // LBS-07: a land AFFECTED_BY_SHIELD type and its Base_Shield_Penetration_Particle (empty: none authored).
    bool affected_by_shield{};
    std::string base_shield_penetration_particle;
    bool telekinesis_target{}, stunnable{}, earthquake_target{}, destroy_stunned_over_water{};
    std::optional<sim::tactical::LandBurnRule> burning; // LR11-38: present only for an Is_Combustible type
    std::optional<sim::tactical::LandWanderRule> wander; // WLEN-46: present only for a type with INDIGENOUS_UNIT
    std::optional<sim::tactical::LandDeathBlast> death_blast; // WLEN-48: present only when a death explosion has EXPLOSION
    // WLAB-42: how many frames the body stays after a death by Force lightning, 0 when it leaves at once. Present only for
    // a body that leaves before the longest lightning clip of the tables ends.
    std::optional<std::uint32_t> lightning_body_frames;
    std::vector<sim::tactical::LandAttackProfile> land_attacks;
    // WLAB-85: the sound tags of the nested handlers the land abilities name. Kind none: the attack on structures (WLAB-47).
    // Presentation only, excluded from content identity.
    struct AbilitySounds {
        sim::tactical::AbilityKind kind{};
        sim::tactical::AbilityLook look{};
        std::uint32_t loop_frames{}; // the spray's authored time
        bool operator==(const AbilitySounds&) const = default;
    };
    std::vector<AbilitySounds> land_ability_sounds;
    // WLAB-16 (#3239): the locomotor names of a land type with Uses_Multiple_Locomotors. Land tables only; both names stay empty
    // when the type does not use several. A jet-pack carrier names a secondary locomotor beside its walking one.
    bool uses_multiple_locomotors{};
    std::string primary_locomotor_name, secondary_locomotor_name;
    // WLAB-16 (#7084): the flight tags of a land type that uses several locomotors: the jet-pack speed and lift (authored in the
    // same units as Max_Speed), the height held above the ground, and the turn rate while flying (read, no consumer yet: the
    // flight faces its line). Present only when Alternate_Max_Speed is positive. Land tables only.
    struct LandJump {
        Fixed alternate_max_speed{}, max_lift{}, hover_offset{};
        std::optional<Fixed> alternate_rate_of_turn;
        bool operator==(const LandJump&) const = default;
    };
    std::optional<LandJump> land_jump;
    // WLAB-19, WLAB-71 (#3239): a land type's object weapon names `projectile_type_count` projectile types (0 when it has none);
    // the second one is `alternate_projectile` (the first is the weapon's own). Land tables only.
    std::uint32_t projectile_type_count{};
    std::string alternate_projectile;
    std::uint32_t alternate_projectile_index{no_index};
    // WLAB-71: the nested Permanent_Weapon_Swap_Ability, decoded on its own for land (the other nested handlers are G3's).
    struct PermanentWeaponSwap {
        std::string name;
        std::uint32_t weapon_index{};
        bool initially_enabled{true};
        bool automatic{}; // Ground_Automatic: the only style the service reads
        bool market_purchase_required{};
        bool operator==(const PermanentWeaponSwap&) const = default;
    };
    std::optional<PermanentWeaponSwap> permanent_weapon_swap;
    std::optional<sim::tactical::LandPayloadProfile> spawn_attack{};
    std::optional<Fixed> passive_missile_shield_radius;
    std::optional<Fixed> ranged_target_z_adjust;
    std::optional<Fixed> fire_inaccuracy_fixed_radius; // DG-24: Targeting_Fire_Inaccuracy_Fixed_Radius
    bool powered{};  // POWERED in its Behavior or domain behaviour list: it has an energy pool (#361)
    bool land_obstacle{}; // LAND_OBSTACLE in its Behavior or LandBehavior list: it blocks the ground (LC-31)
    std::optional<LandFlightBounds> flight_bounds;
    bool requires_base_power{}; // Requires_Base_Power (BP-01)
    bool provides_base_power{}; // an automatic Base_Power_Ability (BP-01)
    bool ion_stun_effect{}; // ION_STUN_EFFECT in its Behavior or SpaceBehavior list: it can be ion stunned (#561)
    bool damage_tracking{}; // DAMAGE_TRACKING in its Behavior or SpaceBehavior list: its rate of damage taken (WCC-82)
    std::optional<CollisionBounds> collision; // collidable meshes of its model (#74)
    std::optional<CollisionBounds> model_collision_box; // FD-10: authored COLLISIONBOX, before type scale
    // #536: the model's collidable meshes, then each hardpoint's attached model's, placed at its
    // attachment bone; and Collision_Box_Modifier (a value above 1 adds the sphere of DG-37).
    std::vector<CollisionMesh> collision_meshes; // immutable indexed geometry shared by table copies
    std::optional<Fixed> collision_box_modifier;
    // #665 (WSU-10, WSU-12): Mouse_Collide_Override_Sphere_Radius, the pick sphere a pointer ray
    // hits when it misses the collision meshes. Presentation only: the content identity leaves it out.
    std::optional<Fixed> mouse_collide_sphere_radius;
    // WBP-35/36: presentation-only; excluded from simulation content identity.
    bool hides_when_built_on{};
    bool visible_to_enemies_when_empty{};
    // WBS-01: Land_Damage_Thresholds paired with Land_Damage_Alternates in authored order, and Land_Damage_SFX by
    // alternate. Presentation-only; excluded from simulation content identity. Land tables only.
    struct DamageStage {
        Fixed health{};
        std::uint32_t alternate{};
        bool operator==(const DamageStage&) const = default;
    };
    std::vector<DamageStage> damage_stages;
    std::vector<std::string> damage_stage_sfx;
    std::uint32_t gui_row{};
    // Squadrons (#271): the team container the squadron spawns (Create_Team_Type, default
    // `Team`), and that container's Space_FOW_Reveal_Range when the container has REVEAL.
    std::string team_type;
    Movement team_movement; // WMV-44: the spawned container's own formation inputs
    std::optional<Fixed> team_reveal_range;
    Fixed team_dense_fow_multiplier{Fixed::from_raw(Fixed::scale / 2)};
    // V-03/WSQ-05a: a craft that authors Create_Team is a team of one when it flies alone; its container's
    // reveal range (REVEAL containers only) and dense factor.
    std::optional<Fixed> team_of_one_reveal_range;
    Fixed team_of_one_dense_fow_multiplier{Fixed::from_raw(Fixed::scale / 2)};
    // WSQ-60: container trace metadata, independent of the craft's combat durability.
    std::optional<Fixed> team_hull; // Tactical_Health, including the debug-build default
    std::optional<Fixed> team_shield_points;
    // #561: the team container's own Unit_Abilities_Data (ION_CANNON_SHOT's recharge, autofire and
    // override projectile for the Y-wing squadron, AB-60).
    std::vector<Ability> team_abilities;
    std::vector<sim::tactical::SpecialAbilityProfile> team_special_abilities;
    bool victory_relevant{};
    bool destroyed_with_hardpoints{}; // Should_Be_Destroyed_When_All_Hardpoints_Destroyed (#72)
    std::vector<Hardpoint> hardpoints; // in HardPoints order
    std::optional<Weapon> weapon;      // object weapon (Projectile_Types)
    std::vector<BonePoint> target_bones;
    // Get_Bone_Position: every skeleton bone of the unit's model with its rest-pose translation in model space, in
    // skeleton order. Empty without a skeleton model. Scripting data only: not part of the unit identity.
    std::vector<std::pair<std::string, sim::math::Vec3>> bone_rests;
    // WWP-47 (docs/behaviour/walks/weapons.md U-06): the object weapon's muzzle bones, the
    // Muzzle_Bone_Name prefix (default MUZZLEA) with _00 and consecutive two-digit suffixes while
    // the model has them. Empty without an object weapon or without a _00 bone.
    std::vector<BonePoint> muzzle_bones;
    Fixed deployment_anim_rate{Fixed::from_raw(Fixed::scale)}; // UA-06: Deployment_Anim_Rate of a SPOILER_LOCK type; presentation only, WDP-03 has it in deploy_poses
    sim::tactical::LandWeaponRig land_rig{};
    std::optional<DeployPoseData> deploy_poses{}; // WDP-01: the weapon bones' places while SPOILER_LOCK's clips play
    std::optional<ObjectTurret> object_turret{};
    std::optional<DeployedWeapon> deployed_weapon{}; // WDP-07: land DEPLOY holders only
    std::vector<Ability> abilities;
    std::vector<sim::tactical::SpecialAbilityProfile> special_abilities;
    struct HealingBlob final {
        std::string material;
        std::array<std::uint8_t, 4> colour{255, 255, 255, 255};
        Fixed range{};
        sim::tactical::SpecialActivationStyle style{};
        bool operator==(const HealingBlob&) const = default;
    };
    std::vector<HealingBlob> healing_blobs; // WSH-11: presentation only, excluded from identity
    std::optional<BuzzDroids> buzz_droids; // WAB-70: its nested Buzz_Droids_Ability
    std::optional<ClusterBomb> cluster_bomb;
    std::optional<BuzzDroids> team_buzz_droids; // WAB-70: the team container's (AB-60)
    std::uint64_t special_weapon_targets{}; // WAB-73: Special_Weapon_Valid_Targets in category bits
    // `Abilities` sub-objects (station income and radar) as authored; since #530 the income is
    // modelled through `production`, the radar stays off (SK-31):
    // element name and Name attribute.
    std::vector<std::string> inactive_abilities;
    std::size_t ground_only_abilities{}; // WPR-78: authored upgrade nodes excluded from space by Ground_Automatic
    SpaceFootprint footprint; // #71
    std::optional<Spawner> spawner;
    std::optional<IndigenousSpawner> indigenous_spawner;
    std::vector<SquadronMember> members;
    bool homogeneous{true}; // L-2: Is_Homogeneous controls card folding; presentation only.
    std::string lua_script;
    bool script_on_type{}; // SOS-34: Execute_Script_On_Type, the type itself has the script too; objects attach it either way
    std::int32_t build_cost_credits{}; // #10144: Build_Cost_Credits (own or inherited), what Lua Get_Build_Cost answers
    // #75: craft attack runs (Strafe_Distance) and a squadron's diversion ranges and formation
    // tolerance (Guard_Chase_Range, Idle_Chase_Range, Squadron_Formation_Error_Tolerance); #452
    // added the attack-move diversion range (Attack_Move_Response_Range).
    std::optional<Fixed> strafe_distance;
    std::optional<Fixed> guard_chase_range;
    std::optional<Fixed> idle_chase_range;
    std::optional<Fixed> autonomous_move_extension_vs_attacker;
    std::optional<Fixed> attack_move_response_range;
    std::optional<Fixed> formation_error_tolerance;
    // #447 (space-fighter-deaths SP-01): with Spin_Away_On_Death, a killed craft spins away with
    // Spin_Away_On_Death_Chance for Spin_Away_On_Death_Time seconds. Both are read only then,
    // and a yes without both counts as no.
    bool spin_away_on_death{};
    std::optional<Fixed> spin_away_chance;
    std::optional<Fixed> spin_away_time;
    // #409: Out_Of_Combat_Defense_Adjustment, a craft's defense while idle or approaching (DG-26).
    std::optional<Fixed> out_of_combat_defense;
    // LS shoot PR 1 (land bodies only): Collidable_By_Projectile_Dead and the death presentation rows
    // (Death_Clone entries as authored, Death_Fade_Time, Death_Persistence_Duration).
    bool dead_projectile_collision{};
    std::vector<std::string> death_clones;
    std::optional<Fixed> death_fade_time;
    std::optional<Fixed> death_persistence_duration;
    Production production; // #530
    // WBP-01..19: live capture content, and the separate UC replacement path.
    bool capture_point{};
    bool build_pad{};
    bool respects_prebuilt_base{true}; // Provisional project default (absent-tag default open, U-R4-11); LR4-21 records the gate, not the default
    bool under_construction{};
    bool living_projectile_collision{}; // WBP-50/51: effective living object types opt in
    bool valid_target{true}; // WCC-25: effective Is_Valid_Target, default true
    bool target_stealth_units{}; // WST-07: Target_Stealth_Units
    bool squashable{}, squashable_by_supercrusher{}, supercrusher{};
    std::string squash_damage_type; // LC-23: nonempty only for SQUASH
    std::vector<CollisionBounds> crusher_boxes;
    bool turns_limited_turrets{true}; // LC-31: Should_Cause_Limited_Turrets_To_Turn (land only)
    bool special_weapon{}; // effective SPECIAL_WEAPON behavior
    // WSW-01/14: a standalone planetary source, separate from station manual weapons.
    using PlanetaryWeapon = table_rows::PlanetaryWeapon;
    std::optional<PlanetaryWeapon> planetary_weapon;
    // TSW-01: an effective TACTICAL_SUPER_WEAPON behaviour's start placement data. The debug build repositions
    // the object once, at its first service, relative to the nearest enemy-owned super weapon target.
    using TacticalSuperWeapon = table_rows::TacticalSuperWeapon;
    std::optional<TacticalSuperWeapon> tactical_super_weapon;
    using SpecialUnlock = table_rows::SpecialUnlock;
    std::vector<SpecialUnlock> special_unlocks{}; // WSW-10/46: space-automatic battlefield effects.
    bool consume_after_special_fire{}; // WSW-09: authored marker, independent of unlock kind.
    bool consume_after_bombard{}; // LC-68: DUMMY_DESTROY_AFTER_PLANETARY_BOMBARD
    bool consume_after_bombing{}; // LC-61: DUMMY_DESTROY_AFTER_BOMBING_RUN
    // WLEN-15, land only; empty reads the Default modifiers. Outside this table's identity: the land start binds the
    // modifiers it resolves to.
    std::string weather_category;
    bool star_base{}; // effective DUMMY_STAR_BASE behavior
    bool ai_dummy{}; // DCL-01: current runtime type's Is_Dummy; a squadron uses its team container
    bool unit_ai{}; // WTA-29: damage retaliation belongs to the type, regardless of owner
    bool targeting{}; // EX-31: effective TARGETING behavior; AI attack blocks give such movers the attack order
    std::uint64_t attack_category_restrictions{}; // WTA-29: type gate, distinct from weapon restrictions
    bool influences_capture{true};
    bool ownership_sticks{};
    bool community_property{};
    bool ai_community_property{}; // PE-34: tactical perception only, excluded from simulation identity.
    // WSU-16: station selection metadata, separate from capture-pad simulation identity.
    bool station_community_property{};
    bool construction_blocker{true};
    bool ground_structure{}; // PU-06: effective DUMMY_GROUND_STRUCTURE behaviour of a land body; the land AI's skirmish BaseLevel counts these too; outside the content identity
    bool child_persists{true};
    bool destroy_when_child_dies{};
    std::optional<Fixed> pad_rebuild_seconds;
    std::optional<Fixed> tactical_respawn_seconds;
    std::optional<Fixed> capture_radius;
    std::optional<Fixed> capture_seconds;
    std::string constructed_type;
    bool tactical_sale{};
    std::optional<Fixed> tactical_sell_percentage;
    // MAT-15: Build_Tab_Space_Units, the type is listed among the space reinforcements. Only the demo
    // attract's pool return reads it (the setup carries the set); outside it the tag changes nothing.
    bool build_tab_space_units{};
    BonePoint build_attachment;
    // #457: Minimum_Follow_Distance, how close a chasing craft closes before it slows (FD-05).
    std::optional<Fixed> follow_distance;
    std::optional<Fixed> score_cost_credits{}; // WBF-45: result/scoring input; no physics identity
    std::optional<Fixed> score_combat_power{}; // WBF-45: original scoring type's combat metric
    bool named_hero{}; // WHE-01: authored identity, independent of class/category
    bool generic_hero{};
    bool special_weapon_in_space{}; // WTA-36: Is_Special_Weapon_In_Space, a hero to the AI's type query
    bool lobbing_superweapon{}; // Only the type's own LandBehavior.
    bool team_named_hero{};
    bool team_generic_hero{};
    using CompanyMember = table_rows::CompanyMember;
    std::vector<CompanyMember> company_members;
    std::string company_transport;
    std::string deployed_space_type; // WHE-49: ship or automatically formed team
    bool creates_carried_heroes{};
    bool display_contained_hero_bars{};
    std::string replenish_team;
    bool replenish_via_members{}; // WHE-70: TEAM dispatches this ability to its members.
    bool ability_team_dispatch{}; // FS-52: authored TEAM behavior routes default requests
    bool redirect_damage_to_teammates{};
    struct DestructionSurvivor {
        std::string type;
        Fixed weight{};
        std::uint32_t type_index{no_index};
        bool operator==(const DestructionSurvivor&) const = default;
    };
    std::vector<DestructionSurvivor> destruction_survivors;
    std::int32_t survivor_minimum{1}, survivor_maximum{1};
    std::optional<Fixed> survivor_flyout_distance;
    BonePoint survivor_bay;
    bool survivor_ejection{};
    // WNO-29: authored order, resolved independently of ordinary weapons.
    std::vector<std::string> death_projectiles{};
    std::vector<std::uint32_t> death_projectile_indices{};
    // RP-09: the projectile a station creates at its position when a retreat destroys it.
    std::string retreat_self_destruct{};
    std::uint32_t retreat_self_destruct_index{no_index};
    std::uint32_t max_squad_size{10}; // FL-06: debug-build default; positive authored team maximum
    bool creates_team{}; // PG-08: first member's Create_Team guards the tactical power clamp
    // LC-21: the land adapter binds this effective body factor. Unity is the project's fallback.
    Fixed land_cover_damage_factor{Fixed::from_raw(Fixed::scale)};
    bool operator==(const UnitType&) const = default;
};

// One value of a dynamic enum file (data/xml/enum/*.xml). The x64 FoC build reads them as
// 64-bit masks (the Steam patch sets `All` to 0xFFFFFFFFFFFFFFFF).
struct EnumValue final {
    std::string name;
    std::uint64_t value{};
    bool operator==(const EnumValue&) const = default;
};

// One thing the scan could not resolve. `field` is a tag or a reference kind
// (`hardpoint`, `projectile`, `model`, `bone`, ...); `value` names what was
// looked for. Informational notes (duplicate tags, list-tag layers) use
// `note`.
struct Unresolved final {
    std::string owner;
    std::string field;
    std::string value;
    std::string reason;
    bool operator==(const Unresolved&) const = default;
};

struct InputFile final {
    std::string logical_path;
    std::string source_id;
    std::string layer_id;
    std::string sha256;
    bool operator==(const InputFile&) const = default;
};

// Exact decimal text of a Fixed (no trailing zeros), for load-note effective values.
[[nodiscard]] inline std::string fixed_decimal(const Fixed value) {
    const auto raw = value.raw();
    const auto magnitude =
        raw < 0 ? std::uint64_t{0} - static_cast<std::uint64_t>(raw) : static_cast<std::uint64_t>(raw);
    const auto scale = static_cast<std::uint64_t>(Fixed::scale);
    auto text = (raw < 0 ? std::string("-") : std::string{}) + std::to_string(magnitude / scale);
    auto remainder = magnitude % scale;
    if (remainder)
        text += '.';
    while (remainder) {
        remainder *= 10;
        text += static_cast<char>('0' + remainder / scale);
        remainder %= scale;
    }
    return text;
}

// Diagnostic provenance only; excluded from canonical content and replay identity.
struct HardpointHealthDefault final {
    std::string object;
    std::string hardpoint;
    std::string authored;
    std::string file;
    std::string layer;
    std::uint64_t line{};
    std::string effective{"0"}; // the value the slot takes: "0", or the leading number (saturated beyond the fixed range)
    bool keeps_number{false};   // true when the text has a leading number (trailing text ignored, a huge number saturated)
    bool operator==(const HardpointHealthDefault&) const = default;
};

// Case-insensitive (ASCII, like core::iequals) hash and equality for name-keyed lookup tables.
struct NameHash final {
    using is_transparent = void;
    [[nodiscard]] std::size_t operator()(const std::string_view name) const noexcept {
        std::size_t hash = 1469598103934665603ULL;
        for (const char value : name) hash = (hash ^ core::ascii_lower(static_cast<unsigned char>(value))) * 1099511628211ULL;
        return hash;
    }
};
struct NameEqual final {
    using is_transparent = void;
    [[nodiscard]] bool operator()(const std::string_view left, const std::string_view right) const noexcept {
        if (left.size() != right.size()) return false;
        for (std::size_t index = 0; index < left.size(); ++index) {
            if (core::ascii_lower(static_cast<unsigned char>(left[index])) != core::ascii_lower(static_cast<unsigned char>(right[index])))
                return false;
        }
        return true;
    }
};
using NameIndexMap = std::unordered_map<std::string, std::uint32_t, NameHash, NameEqual>;

// Lookup accelerator for UnitTables::find: case-folded id -> position of the FIRST unit of that name. Built by the loader
// for the table it returns; it is derived data, so it never takes part in equality or identity. `built_for` is the unit
// count it was built from: a table whose units were appended to or removed from afterwards simply falls back to the linear
// scan. The map is immutable and shared between copies of a table (a copy costs a pointer, not ~1 MB of nodes).
// Contract: a same-size edit of `units` (a rename, swap or reorder) is invisible to the count, so whoever makes one calls
// UnitTables::rebuild_unit_name_index() afterwards; debug builds assert on a find() hit that disagrees with the scan.
struct UnitNameIndex final {
    std::shared_ptr<const NameIndexMap> first;
    std::size_t built_for{};
    bool operator==(const UnitNameIndex&) const noexcept { return true; }
};

// WGCH-205: absent location means no galactic parent; only target costs above one are bribable.
// The conversion handler is separate from this data/query seam.
[[nodiscard]] core::Result<Fixed> tactical_bribe_cost(const UnitType& briber, const UnitType& target,
    std::optional<bool> corrupted_location = std::nullopt);

// LC-16, WLEN-36. The behaviour and the effective sequence are independent inputs.
struct LandSurfaceSelector {
    bool surface_fx{};
    sim::tactical::LandSurfaceState state{sim::tactical::LandSurfaceState::missing};
    std::vector<std::string> names;
    bool operator==(const LandSurfaceSelector&) const = default;
};

struct UnitTables final {
    struct Duel {
        std::array<std::string, 2> heroes{};
        std::array<std::string, 2> win_speech{}; // LDU-04: presentation only, outside the rule
        sim::tactical::LandDuelRule rule;
        bool operator==(const Duel&) const = default;
    };
    // One hero of a clash record, read when only that hero may be in this load. Its rule holds the shared values
    // and this side's clip clocks.
    struct DuelSide {
        std::uint32_t record{}; // position in the clash database
        std::uint32_t side{};
        bool valid{};
        Duel duel;
        bool operator==(const DuelSide&) const = default;
    };
    std::vector<DuelSide> land_duel_sides; // by record, then side
    std::vector<Duel> land_duels; // in database order; derived from the sides, see register_land_duels
    sim::tactical::BattleDomain domain{sim::tactical::BattleDomain::space}; // BF-2: which variant of the domain tags was read
    bool campaign_scene{}; // opt-in identity for GC-only scene metadata
    bool campaign_multiplayer{}; // WGCH-65: tactical bounty table selection
    std::vector<CampaignAbilityLock> campaign_ability_locks;
    std::optional<Fixed> ai_credit_multiplier{Fixed::from_raw(Fixed::scale)}; // WPR-12: neutral for synthetic content without difficulty data
    std::optional<Fixed> pad_ai_build_multiplier; // WBP-15: difficulty data, only with live capture content
    std::vector<std::uint64_t> pad_neutral_factions; // WHZ-51: authored Is_Neutral, sorted faction type CRCs
    std::vector<std::uint64_t> land_scattering_factions; // LC-110: authored Scatters_From_Crushers, sorted; land tables only
    std::vector<UnitType> units; // pinned types, then craft, in first-reference order
    // SSU-09: ids of the units loaded only because a mounted script names them to Find_Object_Type (sorted). They are
    // lookup-only: no AI category team, attract pool, roster or build list draws on them.
    std::vector<std::string> script_named;
    // WST-45 (campaign raw tables of a solo game only): the loaded types a story battle also answers to Find_Object_Type
    // and Spawn_Unit (sorted), the declared space-creatable types; a story battle adds each its closure does not reach as a
    // lookup-only type, so a name the script builds at run time is found as it is in the original.
    std::vector<std::string> story_named;
    // SSU-09: the damage and armor type names (lower case, sorted) that only lookup-only units and what they bring in use.
    // damage_type_index lists them after every other name, so the indices the ordinary content uses do not move.
    std::vector<std::string> lookup_only_damage_types;
    std::vector<std::string> lookup_only_armor_types;
    [[nodiscard]] bool is_script_named(std::string_view id) const noexcept; // exact unit id
    std::vector<LandCompany> land_companies; // L2a (#1450): land company objects of a land load, in first-reference order
    // LC-51: target inputs keyed by the effective landing type. Separate from units even when a member uses the same type.
    std::vector<UnitType> land_landing_targets;
    std::vector<LandTraversalDefinition> land_movement_classes;
    // Sparse by folded object name, including placed objects and direct companies without a UnitType.
    std::map<std::string, LandSurfaceSelector> land_surface_selectors;
    [[nodiscard]] const LandSurfaceSelector* land_surface_selector(std::string_view type) const;
    std::vector<sim::tactical::LandSurfaceProfile> land_surface_profiles;
    [[nodiscard]] const sim::tactical::LandSurfaceProfile* land_surface_profile(std::string_view name) const noexcept;
    std::vector<LandStaticObject> land_static_objects;
    std::vector<ObstacleType> obstacles; // pinned_m2_obstacles order (#71)
    std::vector<Projectile> projectiles;
    std::vector<TargetingPrioritySet> priority_sets;
    std::vector<EnumValue> categories; // GameObjectCategoryType.xml, file order
    std::vector<EnumValue> properties; // GameObjectPropertiesType.xml, file order
    CombatConstants constants;
    // WLAN-03/06. WDP-09 includes the constants used to time firing poses in content identity.
    std::vector<NamedConstant> land_animation_constants;
    std::vector<Unresolved> unresolved;
    std::vector<Unresolved> notes;
    std::vector<HardpointHealthDefault> hardpoint_health_defaults;
    // #9052: where GameConstants and each of its read scalars were authored, for load notes. Diagnostic
    // provenance only; excluded from canonical content and replay identity.
    AuthoredSource constants_file;
    std::vector<TagSource> constant_sources;
    std::vector<InputFile> inputs; // XML and ALO files read, sorted by path
    UnitNameIndex unit_names; // derived from `units` by the loader; see UnitNameIndex

    // The first unit (in table order) whose id matches case-insensitively, duplicates included.
    [[nodiscard]] const UnitType* find(std::string_view id) const noexcept;
    // Rebuild `unit_names` from the current `units` (the loader does it; call it after editing `units` by hand).
    void rebuild_unit_name_index();
    bool operator==(const UnitTables&) const = default;
};

// Model lookup by logical ALO path (scene::VfsAssetCache::access().model fits).
using ModelLookup = std::function<const assets::Model*(std::string_view logical_path)>;
// SHA-256 hex of a logical file, for InputFile rows; may be empty.
using FileDigest = std::function<std::string(std::string_view logical_path)>;

struct LoadInput final {
    sim::tactical::BattleDomain domain{sim::tactical::BattleDomain::space}; // BF-2 (#3779): selects the domain tag variants
    bool campaign_scene{}; // GC extensions are never decoded by ordinary skirmish loads
    const data::Catalog* catalog{};
    const vfs::Vfs* filesystem{}; // targeting priority sets and gameconstants.xml
    ModelLookup model;
    // Load-time hints for a decode-ahead (scene::ModelPrefetch); neither changes what is loaded or in which order.
    // model_hint: a unit type was queued and will probably ask for this model path. model_taken: the loader's own
    // model request for this path has returned. Both are called on the loading thread; empty = no effect.
    std::function<void(const std::string& logical_path)> model_hint;
    // model_skipped: the unit that hinted this path is done (loaded or failed) and the loader never asked for it.
    std::function<void(const std::string& logical_path)> model_skipped;
    std::function<void(const std::string& logical_path)> model_taken;
    // Cooperative stop for a load run off the main thread: when set, the loader stops before its next unit type and
    // load_unit_tables returns a "cancelled" failure. Never changes the result of a load that is not cancelled.
    const std::atomic<bool>* cancel{};
    FileDigest digest;
    std::vector<std::string> types; // empty = pinned_m2_types(), unless `types_may_be_empty`
    bool types_may_be_empty{}; // an empty `types` selects no type: the caller's data authored none
    std::vector<std::string> obstacles; // empty with empty `types` = pinned_m2_obstacles()
    // #10887, land only: requested types that also get a placement-only direct company when they are mobile bodies.
    std::vector<std::string> placement_bodies;
    std::string difficulty{"Normal_Default"}; // SK-42 default; alternate difficulties use their XML values
    std::vector<CampaignAbilityLock> campaign_ability_locks;
    std::string space_map; // WHZ-01: load effective profiles for this map's actual placed types
    // SSU-09: also load the declared game object types the mounted scripts name to Find_Object_Type (after the closure).
    bool script_named_types{true};
    // WRB-05: keep an upgrade's named switch when no loaded type authors its handler. For a load that holds only a seller
    // and its cards; the caller checks the names against the battle's own types.
    bool keep_unmatched_switches{};
    // #14111, land only: keep a weapon mount whose bones cannot be placed, for a reader that loads no models and fights no
    // battle. A session's load leaves it off: a missing muzzle there must not become a shot from the hull's origin (WWP-20).
    bool land_mounts_without_bones{};
    // SSU-09: the scan (script_type_names) when the caller has already scanned the same mounted corpus; null = the loader
    // scans. The space-entry campaign load keeps the names for its battles (#8454). The loader loads `names`, then (#9138)
    // the `candidates` the catalog declares as game object types.
    const ScriptTypeNames* scanned_script_names{};
    // WST-45: the declared space-creatable types a solo campaign's story battles also look up, loaded after the scanned
    // names (space loads only), so the ordinary closure and the script-named types keep their order and bytes.
    const std::vector<std::string>* story_lookup_names{};
    // Threads that decode unit types (space loads): 0 = chosen from the processor, 1 = one after the other. Never changes
    // the result, nor which models are asked for, in which order and on which thread (the loading one). A load with a
    // `digest` callback, a land load and a tag-traced load always use one.
    unsigned decode_threads{};
};

// Fails only when an input is missing (no catalog or filesystem); every data
// gap becomes an Unresolved row instead.
[[nodiscard]] core::Result<UnitTables> load_unit_tables(const LoadInput& input);

// LDU-01: rebuild `land_duels` from `land_duel_sides`, for every record whose two heroes are in `units`. The loader does it;
// call it again after merging tables. Returns a row for each such record whose data cannot make a pair.
[[nodiscard]] std::vector<Unresolved> register_land_duels(UnitTables& tables);

// BHR-10: whether a type's Abilities list holds a handler with an explicit automatic Activation_Style for `domain`. A
// placed marker of such a type is a live map object that serves the ability; any other marker stays a script view row.
[[nodiscard]] bool authors_automatic_ability(const data::EffectiveObject& object, sim::tactical::BattleDomain domain);

// Land-only scene/proxy decoding without combat, model or company expansion.
[[nodiscard]] UnitTables load_land_static_tables(const data::Catalog&, std::span<const std::string> types,
    ModelLookup model = {}, FileDigest digest = {});
// LC-66/67: the projectiles a faction's land strikes fire, decoded alone so the battle's own tables keep their rows. `base`
// supplies the category dictionary the projectile masks read. Its constants hold only the Damage_To_Armor_Mod rows of the
// damage types `base` does not index, against `base`'s armor types.
[[nodiscard]] UnitTables load_land_strike_projectiles(const vfs::Vfs&, const data::Catalog&, const UnitTables& base,
    std::span<const std::string> ids);
// LC-67: the shot of `projectile` (one of load_land_strike_projectiles' rows) against `tables`, the battle's own tables,
// whose damage types it is indexed by. Empty when the projectile has no speed.
[[nodiscard]] core::Result<std::optional<sim::tactical::ShotProfile>> land_strike_shot(const UnitTables& tables,
    const Projectile& projectile);

// WLAB-17 / WBP-06: skirmish data for a mover that gains construction on deployment.
// Read against the catalog that supplied the tables. No live pad or purchase permission.
struct LandDeployedConstruction final {
    struct Offer final {
        std::string faction;
        std::string unfinished_type; // its Production owns cost, time and prerequisites
        std::string constructed_type;
        bool valid_terms{};
        bool tactical_sale{};
        std::optional<Fixed> sell_percentage;
    };
    std::string attachment_bone; // model space and scale belong to the producer
    std::optional<Fixed> deployment_anim_rate;
    std::optional<Fixed> capture_radius;
    std::optional<bool> child_persists;
    std::optional<bool> visible_to_enemies_when_empty;
    std::vector<Offer> offers; // resolved links in multiplayer menu order
};
[[nodiscard]] std::optional<LandDeployedConstruction> load_land_deployed_construction(
    const data::Catalog&, const UnitTables&, std::string_view producer);

// LR13-19. Elapsed logical frames from clip frame zero, before alignment or service phasing.
struct LandDeployment final {
    using Clip = sim::tactical::LandDeploymentClip;
    LandDeployedConstruction construction;
    Clip deploy, undeploy;
    Vec3 held_attachment{}; // last playable DEPLOY frame in model space, before Scale_Factor
    bool auto_deploys{true}; // WLAB-90
};
[[nodiscard]] std::optional<LandDeployment> load_land_deployment(
    const LoadInput&, const UnitTables&, std::string_view producer);

// LC-31. Resolve body and slot policies separately from deployed construction.
[[nodiscard]] std::optional<sim::tactical::LandFireDeployment> load_land_fire_deployment(
    const LoadInput&, const UnitType&);

// The replay content identity of loaded tables: SHA-256 of their canonical
// encoding (docs/unit-data.md). It changes when any loaded value changes and
// ignores host paths, source layers and file bytes the tables do not read.
[[nodiscard]] std::array<std::uint8_t, 32> content_identity(const UnitTables& tables);
// DG-36: prepared coordinate extrema admit usable collision without walking triangles;
// invalid geometry retains the original first-coordinate refusal text and order.
[[nodiscard]] std::optional<std::string> collision_capability_error(const UnitType& unit);
[[nodiscard]] std::vector<std::uint8_t> canonical_encoding(const UnitTables& tables);

// The durability table of loaded tables (#72, docs/behaviour/space-hardpoints.md): one profile
// per station, ship and craft with a Tactical_Health, keyed by the TED object-type CRC of its
// name (assets::object_type_crc) and sorted by it. Health is scaled by
// Object_Max_Health_Multiplier_Space. Missing globals use stock values; duplicate IDs
// retain the first profile. Malformed authored hardpoint Health uses zero with a load note (HD-06).
// FoC has no health cap (SKI-64): a scaled hull above sim::tactical::max_hull_health is held
// at that bound and, when `notes` is given, reported there once per type as a warning.
[[nodiscard]] core::Result<sim::tactical::DurabilityTable> durability_table(const UnitTables& tables,
    std::vector<core::Diagnostic>* notes = nullptr, core::LoadNoteBuffer* load_notes = nullptr);

// The damage and armor type names the tables use, lower case and sorted: the indices of the
// damage rules' armor table (#74). Both durability_table and combat_table index by it.
struct DamageTypeIndex final {
    std::vector<std::string> damage_types;
    std::vector<std::string> armor_types;
    // SSU-09: the first `*_ordinary` names are sorted; the names only lookup-only types use follow, sorted again.
    std::size_t damage_ordinary{static_cast<std::size_t>(-1)};
    std::size_t armor_ordinary{static_cast<std::size_t>(-1)};
    // no_type_index (sim::tactical) for a name that is not listed; an empty name is Damage_Default.
    [[nodiscard]] std::uint32_t damage(std::string_view name) const;
    [[nodiscard]] std::uint32_t armor(std::string_view name) const;
};
[[nodiscard]] DamageTypeIndex damage_type_index(const UnitTables& tables);

// The space sensor range of a type (#271, docs/behaviour/space-visibility.md V-01, V-03): a
// squadron reveals through its team container (team_reveal_range); any other type reveals
// with its own Space_FOW_Reveal_Range only when it has REVEAL. Nothing otherwise.
[[nodiscard]] std::optional<Fixed> sensor_range(const UnitType& type) noexcept;
// Targeting priorities of one set (space-targeting R-09, docs/unit-data.md). Lower wins;
// nullopt is "no priority" (the candidate is not a target). A name the set does not list
// scores unlisted_priority, above every authored weight.
inline constexpr Fixed unlisted_priority = Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
[[nodiscard]] std::optional<Fixed> attack_priority(const TargetingPrioritySet& set, const UnitType& candidate);
[[nodiscard]] std::optional<Fixed> hard_point_priority(const TargetingPrioritySet& set, HardpointType type);
// WSL-16: generic campaign scenes allow ships but retain zero reserves.
// Full campaign space entries also bind authored reserves and owner tech tiers.
struct SpawnPolicy final {
    enum class Mode { skirmish, campaign_scene, campaign };
    struct OwnerTech final {
        sim::tactical::PlayerId owner{};
        std::uint32_t tech{};
    };
    Mode mode{Mode::skirmish};
    std::vector<OwnerTech> owners;
};
// The motion table of loaded tables (#70, docs/behaviour/space-movement.md MV-01): one profile
// per ship with a Max_Speed, keyed like durability_table. With the #71 path finder constants it
// also carries the avoidance rules and one footprint per type with a Space_Layer (ships,
// stations and obstacles; AV-05). Speeds, accelerations and the rate of turn are multiplied by
// Object_Max_Speed_Multiplier_Space, and so is Max_Rate_Of_Roll (default 2; Bank_Turn_Angle
// default 70, #351); a missing OverrideAcceleration or
// OverrideDeceleration is the maximum speed; the turn-in-place slowdown follows Space_Layer
// (Corvette, Frigate, Capital or SuperCapital; 1 otherwise). The rules are 360 /
// MaxRotationsSpace and XYExpansionDistanceSpace. Fails when a scalar it needs is missing, two
// types share a type ID or validate_motion rejects the table. Craft fly with the squadron
// locomotor (#75) and have no profile. Static footprints without a locomotor or profile
// emit one informational diagnostic per type when notes is supplied.
// The resulting squadrons.spawners and campaign_spawners are the shared arrival
// roster: skirmish uses starting squadrons and ships; campaign also includes authored
// reserves and each owner's selected tech tier (WGT-10, WSL-04/16a).
[[nodiscard]] core::Result<sim::tactical::MotionTable> motion_table(
    const UnitTables& tables, const SpawnPolicy& spawn_policy = {},
    std::vector<core::Diagnostic>* notes = nullptr, core::LoadNoteBuffer* load_notes = nullptr);

// #14030: builds a `weapons_only`, skip_object table without load notes on `executor`, the unit types split by index into
// fixed ranges, so the table and what it skips are the same for any worker count. `beside` runs in the same phase.
struct CombatPhase {
    const sim::PartitionExecutor& executor;
    std::function<void()> beside;
    DamageTypeIndex damage_names;          // out: the index the table was built with
    std::optional<core::Diagnostic> failed; // out: the executor could not run the phase
};

// What a content error in one object does to its table (#4589, docs/unit-data.md "Content errors").
// strict: the table is refused (our CI and data checks). skip_object: FoC's way, the object's rows
// are left out and reported, and only a battle that places it fails.
enum class ContentErrors : std::uint8_t { strict, skip_object };
// The combat table of loaded tables (#73, docs/behaviour/space-weapon-fire.md): one profile per
// station, ship and craft, keyed like durability_table, with its CategoryMask bits,
// Targeting_Max_Attack_Distance, weapon hardpoints (Fire_* tags; recharge in truncated
// hundredths of a second, pulse delay in truncated frames), its object weapon (Projectile_Types,
// ranged by Targeting_Max_Attack_Distance), its target bones and hardpoint positions (scaled by
// Scale_Factor), and each used Targeting_Priority_Set resolved by attack_priority against every
// such type. A Fire_Category_Restrictions name outside the category dictionary adds no bit (ML-53; the
// loader reports it in `unresolved`). Fails when two types share a type ID
// or validate_combat rejects the table. Under skip_object a type whose rows fail is left out and
// appended to `skipped` (its message names the type) instead.
// `weapons_only` (#3148, a reader that fights no battle): each profile's weapons and the footprints, without the collision
// geometry, the priority sets, the obstacles or the whole-table check. Such a table is not one a session may bind.
// `phase` (#14030): see CombatPhase.
[[nodiscard]] core::Result<sim::tactical::CombatTable> combat_table(const UnitTables& tables,
    ContentErrors policy = ContentErrors::strict, std::vector<core::Diagnostic>* skipped = nullptr,
    core::LoadNoteBuffer* load_notes = nullptr, bool weapons_only = false, CombatPhase* phase = nullptr);

// The ability table of loaded tables (#76, docs/behaviour/space-abilities.md AB-01 to AB-04): one
// profile per station, ship and craft type that authors a modelled Unit_Ability (DEFEND, TURBO,
// POWER_TO_WEAPONS, SPOILER_LOCK), keyed like durability_table, its seconds truncated to frames and
// its Mod_Multiplier rows by name; squadron types are skipped (their craft carry the ability,
// AB-15). `humans` are the session's human players (AB-41). Fails when an ability authors a
// modifier that is not modelled, two types share a type ID or validate_abilities rejects it.
// `allowed`, when supplied, excludes individual abilities under a caller's release policy (RG-03).
// AB-45: human owners use the enabled creation preference by default; false binds a
// session with the preference disabled. Individual ability commands still override each unit.
[[nodiscard]] core::Result<sim::tactical::AbilityTable> ability_table(
    const UnitTables& tables, std::span<const sim::tactical::PlayerId> humans = {},
    bool (*allowed)(std::string_view unit, std::string_view ability) = nullptr,
    bool default_autofire = true, ContentErrors policy = ContentErrors::strict,
    std::vector<core::Diagnostic>* skipped = nullptr, core::LoadNoteBuffer* load_notes = nullptr);
// WLAB-01, WLAB-03, WLAB-09 (#3238): the ability table of a land table: one profile per land body or company that authors
// a kind of the 75-name vocabulary, timers by WLAB-09, a company's profile its own rows plus its container's. A row whose
// kind needs data the land build does not bind yet is dropped alone with a warning in `skipped` (the kind fails closed).
[[nodiscard]] core::Result<sim::tactical::AbilityTable> land_ability_table(const UnitTables& tables,
    ContentErrors policy = ContentErrors::strict, std::vector<core::Diagnostic>* skipped = nullptr);
// Whether a type runs the PowerToShields object script (`Lua_Script`), whose DEFEND rule the
// ability table's stand-in carries (AB-41).
[[nodiscard]] bool runs_defend_script(const UnitType& type) noexcept;
// Whether a type runs the Krayt object script (`Lua_Script`), whose SELF_DESTRUCT triggers the ability table's
// stand-in carries (WSD-09).
[[nodiscard]] bool runs_self_destruct_script(const UnitType& type) noexcept;

// Q24 bind frames of every bone, root-to-bone in Q24 (docs/unit-data.md).
[[nodiscard]] core::Result<std::vector<sim::math::Mat3x4>> bind_frames(const assets::Model& model);

[[nodiscard]] std::string_view to_string(UnitKind kind) noexcept;
[[nodiscard]] std::string_view to_string(HardpointType type) noexcept;

namespace diagnostic_codes {
inline constexpr std::string_view missing_input = "EAWR-UNITS-0001";
inline constexpr std::string_view bone_frame = "EAWR-UNITS-0002";
inline constexpr std::string_view durability = "EAWR-UNITS-0003";
inline constexpr std::string_view motion = "EAWR-UNITS-0004";
inline constexpr std::string_view combat = "EAWR-UNITS-0005";
inline constexpr std::string_view abilities = "EAWR-UNITS-0006";
} // namespace diagnostic_codes

} // namespace eawr::units
