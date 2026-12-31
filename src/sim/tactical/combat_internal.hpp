#pragma once

#include "eawr/core/result.hpp"
#include "eawr/sim/tactical/abilities.hpp"
#include "eawr/sim/tactical/combat.hpp"
#include "eawr/sim/tactical/durability.hpp"
#include "eawr/sim/tactical/frame_time.hpp"
#include "eawr/sim/tactical/land_deployment.hpp"
#include "eawr/sim/tactical/motion.hpp"
#include "eawr/sim/tactical/space.hpp"
#include "eawr/sim/tactical/snapshot.hpp"
#include "eawr/sim/world.hpp"
#include "collection.hpp"
#include "rocket_internal.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace eawr::sim::tactical {
class LandTerrain;
}

namespace eawr::sim::tactical::detail {

// Keep hundredths for the random draw. Convert the chosen interval back
// to nearest Q24 seconds before applying TC-05.
[[nodiscard]] constexpr std::uint32_t recharge_frames(const std::uint32_t hundredths) noexcept {
    const auto seconds = math::Fixed::from_raw((hundredths * math::Fixed::scale + 50) / 100);
    return static_cast<std::uint32_t>(truncated_frames(seconds));
}

[[nodiscard]] std::optional<math::Vec3> lead_history(math::Vec3 now, math::Vec3 previous,
    math::Vec3 older, math::Vec3 aim, math::Vec3 muzzle, math::Fixed speed);

// WPJ-17: activation owners publish copied sources in registration order. Radius
// precedence is independent of whether the shield ability itself is active.
struct ProjectileDefenceSource {
    EntityId id{};
    PlayerId owner{};
    math::Vec3 position{}, adjusted_position{};
    bool active_shield{}, passive_shield{}, sensor_jammed{};
    math::Fixed passive_radius{};
    std::optional<math::Fixed> shield_radius{}, jamming_radius{};
    [[nodiscard]] math::Fixed radius() const noexcept {
        return sensor_jammed && jamming_radius ? *jamming_radius : shield_radius.value_or(passive_radius);
    }
};

// Immutable per-phase registry; the existing spatial index handles candidate
// lookup, and the source's ordinal restores registration order after querying.
struct ProjectileDefenceRegistry {
    std::vector<ProjectileDefenceSource> sources;
    SpaceIndex index;
    math::Fixed query_radius{};
    [[nodiscard]] core::Result<void> rebuild(std::vector<ProjectileDefenceSource> registered);
    [[nodiscard]] std::vector<std::size_t> candidates(const math::Vec3& position,
        std::uint64_t* inspected = nullptr) const;
};

// Copied from the existing ability slots, aligned with CombatWorld::units.
// Declared radii remain present while inactive for WPJ-17's radius precedence.
struct ProjectileDefenceAbilityInput {
    bool active_shield{}, active_jamming{};
    std::optional<math::Fixed> shield_radius{}, jamming_radius{};
    bool jammer_registered{};
    bool jammer_registration_explicit{};
};

// One live unit as the targeting phase sees it: copied before the phase, never written by it.
struct CombatUnit {
    EntityId id{};
    TypeId type_id{};
    PlayerId owner{};
    bool ai_owned{}; // R-01: the owner is an AI player (the economy's lobby table)
    TeamId team{};
    std::size_t player_index{};   // the owner's index in the ascending player table
    math::Vec3 position{};
    math::Vec3 previous_position{}; // before this frame's movement (W-10)
    std::optional<math::Vec3> before_previous_position{}; // WWP-51: absent history keeps linear lead
    math::Mat3x4 transform{};     // rotation and position
    std::uint64_t visible_to{};   // bit k: players[k] sees it (the last published snapshot)
    const CombatProfile* profile{};
    const DurabilityProfile* durability_profile{};
    const DurabilityState* durability{};
    const CombatState* combat{};
    bool hold_fire{};             // Lua Prevent_All_Fire: none of its weapons fire
    bool unpowered{};             // BP-01: needs base power and its player has none
    // WTA-21: Lua Set_Targeting_Priorities replaced the type's priority set with this index in CombatTable::priority_sets.
    std::optional<std::uint32_t> priority_override{};
    [[nodiscard]] std::optional<std::uint32_t> priority_set() const noexcept {
        return priority_override ? priority_override : profile != nullptr ? profile->priority_set : std::nullopt;
    }
    bool squadron_idle{};         // FT-07: a squadron craft whose squadron has no target
    bool can_turn{};              // it has a motion profile and is at rest: no plan, no group wait
    // WMV-20: a single ship's unit destination can turn it without a direct combat target.
    std::optional<math::Vec3> facing_destination{};
    // AB-21: the weapon delay multiplier of its active abilities (1 without).
    math::Fixed weapon_delay{math::Fixed::from_raw(math::Fixed::scale)};
    // #7940, WAB-80/81: the kind of its unit-ability list entry 0 and entry 1 while that ability is on
    // (`none` when off, absent or not modelled). A hardpoint applies its own delay multiplier and fire gate for each.
    std::array<AbilityKind, 2> mode_ability{AbilityKind::none, AbilityKind::none};
    // #7940: a hardpoint's fire gate for the on mode abilities (WAB-81); an object weapon has none.
    [[nodiscard]] bool mode_allows(const WeaponProfile& weapon) const noexcept {
        if (weapon.hardpoint == object_weapon) return true;
        return weapon.fires_in_ability(mode_ability[0]) && weapon.fires_in_ability(mode_ability[1]);
    }
    bool rocket_attack{}; // WRA-02: copied active modal flag
    const LandWeaponClock* weapon_clock{};
    std::optional<DeployPoseState> deploy_pose{}; // WDP-02: the SPOILER_LOCK clip its weapon bones follow
    std::optional<math::Fixed> ability_attack_range{}; // WRA-03
    [[nodiscard]] std::optional<math::Fixed> attack_distance() const noexcept {
        return ability_attack_range ? ability_attack_range : profile ? profile->max_attack_distance : std::nullopt;
    }
    // WFR-01: 1 + the unit's fire-range bonus, kept apart from `fire_range`, which also carries the land garrison factor.
    math::Fixed range_bonus{math::Fixed::from_raw(math::Fixed::scale)};
    // A-07/T-05/WFR-01: the targeting attack range, the attack distance x (1 + the fire-range bonus). The order's
    // approach distance (OR-03) and the movement readers take the bare attack distance.
    [[nodiscard]] std::optional<math::Fixed> targeting_range() const noexcept {
        const auto base = attack_distance();
        if (!base || range_bonus.raw() == math::Fixed::scale) return base;
        math::Fixed scaled;
        return math::try_multiply(*base, range_bonus, scaled) ? std::optional<math::Fixed>{scaled} : base;
    }
    std::optional<ChargedBlastState> charged_blast{};
    math::Fixed blast_damage_multiplier{math::Fixed::from_raw(math::Fixed::scale)};
    std::optional<math::Fixed> corrupt_inaccuracy{};
    // IS-06: its fire rate, 1 minus an ion stun's shot rate reduction (1 without a stun).
    math::Fixed fire_rate{math::Fixed::from_raw(math::Fixed::scale)};
    // WFR-01: 1 + the fire-range bonus (Combat_Bonus_Ability); scales a hardpoint weapon's fire range.
    math::Fixed fire_range{math::Fixed::from_raw(math::Fixed::scale)};
    math::Fixed scatter_radius{math::Fixed::from_raw(math::Fixed::scale)}; // WAD-10, current source mode
    // AB-66 (#561): a craft whose squadron's ION_CANNON_SHOT is on (`ion_held`) fires only its
    // override shot, only at `ion_target` (a unit or a squadron's team container) and its hardpoint,
    // and only while its own shot is still due (`ion_armed`).
    TypeId lucky_holder_type{};
    bool lucky_held{}; // WLK-02: shares target/hardpoint routing, not ion spending.
    bool ion_held{};
    bool ion_armed{};
    EntityId ion_target{};
    std::uint32_t ion_target_hardpoint{no_hardpoint};
    bool in_duel{}; // LR7-07: target exclusion without projectile immunity
    bool in_limbo{}; // WAD-11: hidden hyperspace arrivals are absent from blast admission
    bool fires_from_garrison{}; // LG-MUZZLE: a contained land member uses the host origin.
    // T-08: a space object with no locomotor state: no space locomotor, no tactical super weapon behaviour, not a
    // craft, and not a star base (those have no ship-level targeting). A speed and a turn rate alone don't count.
    bool immobile{};
    // T-10: a space ship (a motion profile, not a squadron's craft, not immobile), and whether it is in a movement
    // formation (every ship but a script-created one before its first order).
    bool ship{};
    bool ship_formation{};
    bool in_nebula{};
    const CombatUnit* barrage_point{}; // WLAB-35, transient marker owned by the land combat step
    bool barrage_turning{}; // the marker can drive the turret before the body is planted
    bool barrage_pivot{}; // stationary articulated turn, eligible for turret tracking fire
    math::Fixed fixed_gun_yaw{}; // LC-31: turns from the visible hull to the body's own heading (UseSecondaryFacing)
    bool body_holds_fire{}; // LC-31: the body has yet to turn its fixed gun to the target, or it moves
    std::optional<bool> allow_target_diminishing_firepower{};
    bool alternate_projectile{}; // WLAB-19/71, object weapon only
    EntityId barrage_target{};
    EntityId maximum_firepower_target{};
    std::optional<math::Fixed> fixed_inaccuracy{};
    math::Fixed object_fire_rate{math::Fixed::from_raw(math::Fixed::scale)};
    bool target_prepared{};       // WSQ-42/43: member targeting has already run before team sharing
    bool approaching_ordered_hardpoint{}; // FT-01/OR-23: the team's explicit approach still holds this target
    // WSQ-66: the craft's squadron flies in a movement formation, and that formation's attachment
    // (WSQ-15) on the craft's held target, if it names one.
    bool squadron_formation{};
    std::uint32_t formation_hardpoint{no_hardpoint};
    bool sensor_jammed{}; // WPJ-10: supplied by the recipient-stamping owner
    bool sensor_stamped{}; // WHE-32: a jammer reached it this frame
    bool sensor_stamp_held{}; // FC-78: an earlier frame's stamp still counts
    bool stealth_on{};        // WST-10: its own cloak is on: no target scans (R-05)
    // POF-02: Lua Prevent_Opportunity_Fire marks it: it scans for no target of its own and no scan picks it.
    bool opportunity_fire_prevented{};
    // OR-12: the unit its attack or attack-move names (a ship's, not a squadron's: WSQ-41), its formation's attack
    // target, and the hardpoint an attack names.
    EntityId order_target{invalid_entity_id};
    std::uint32_t order_hardpoint{no_hardpoint};
    bool stealth_invisible{}; // WST-09: hidden from enemies that cannot target stealth units
    bool weapons_enabled{true}; // WTA-29: whole-unit weapon mode, independent of recharge
    const TargetFootprint* footprint{}; // WWP-21: loaded type geometry, even without a movement layer
    // WWP-21: only a specialized formation-team locomotor supplies ideal
    // geometry. Ordinary space team movement leaves this absent (A-07).
    std::optional<TargetFootprint> formation_footprint{};
    bool deployed_extents{}; // A-07: it deploys or stands deployed, so the range tests read its deployed extents
    // LC-29: the squad position of a land soldier whose squad moves in formation. Its squad attacks and is attacked
    // from there: reach is one answer for the whole squad (land_in_reach).
    std::optional<math::Vec3> squad_position{};

    // LC-31. Snapshot the physical form, never the requested modal slot.
    enum class FireForm { mobile, changing, deployed };
    const LandFireDeployment* deployment{};
    FireForm fire_form{FireForm::mobile};
    [[nodiscard]] bool deployment_allows(const WeaponProfile& weapon) const noexcept {
        if (!deployment) return true;
        if (fire_form == FireForm::changing) return false;
        if (weapon.hardpoint != object_weapon && weapon.hardpoint >= deployment->mounts.size()) return false;
        const auto gate = weapon.hardpoint == object_weapon ? deployment->body : deployment->mounts[weapon.hardpoint];
        return fire_form == FireForm::deployed ? gate.deployed : gate.mobile;
    }
};

// The immutable inputs of one tick's targeting phase.
struct CombatWorld {
    std::span<const Player> players; // ascending ID
    std::span<const SnapshotPlayer> relationships; // WHZ-51: shared ordinary-combat relationship gate
    std::vector<CombatUnit> units;   // ascending ID
    SpaceIndex index;                // the same units in the same order (#636 relies on it)
    const CollectionTrees* collection{}; // target scans' candidate order (space-targeting CO rules)
    const CollectionTrees* projectile_collection{}; // DG-30: separate membership and persistent history
    const CombatTable* table{};
    const DurabilityRules* rules{};
    const DamageRules* damage{};     // the energy pool's rules (EN-05); none without damage rules
    std::uint64_t seed{};
    std::uint64_t frame{};
    // #424: each squadron's team container (ascending) with its live craft in team order.
    std::vector<std::pair<EntityId, std::vector<EntityId>>> teams;
    [[nodiscard]] const CombatUnit* find(EntityId id) const noexcept;
    [[nodiscard]] bool hostile(PlayerId owner, PlayerId target) const noexcept {
        return players_hostile(relationships, owner, target, table);
    }
    // FO-04: an attack target that is a squadron's
    // team container stands for its live craft nearest `from` (spatial, the first in team order on
    // a tie); nothing when none is left. Any other target is itself.
    [[nodiscard]] const CombatUnit* resolve_target(const CombatUnit* target, const math::Vec3& from) const;
    // WWP-19: for a weapon hardpoint, a squadron's team container stands for one of its live craft
    // picked by one keyed draw from `random` (team order, every attempt); nothing when none is
    // left. Any other target is itself and takes no draw.
    [[nodiscard]] const CombatUnit* random_member(const CombatUnit* target, CombatRandom& random) const;
    void rebuild_teams(std::span<const Squadron> squadrons, BattleDomain domain);
    // The team container of a squadron craft; invalid_entity_id for any other unit (#561).
    [[nodiscard]] EntityId container_of(EntityId unit) const noexcept;
    // One player's units whose boxes touch the box of `half` about `centre`, in collection order
    // (CO-03); without trees, the index's ascending-ID order.
    [[nodiscard]] std::vector<EntityId> candidates(const math::Vec3& centre, math::Fixed half, PlayerId owner) const;
    // The same into `out`, whose memory a caller can keep.
    void candidates(const math::Vec3& centre, math::Fixed half, PlayerId owner, std::vector<EntityId>& out) const;
    const MotionTable* motion{}; // WSQ-45 / AV-05: canonical hard extents, including custom overrides
    const std::map<EntityId, EntityId>* craft_containers{}; // immutable existing membership index for this tick
    const LandTerrain* land_terrain{}; // RFL-17: what a land rocket's path follows; null in space
    ProjectileDefenceRegistry projectile_defences;
    std::uint32_t sensor_jam_frames{1}; // FC-78: AbilityTable's; 0 never jams
    std::vector<EntityId> static_projectile_defences; // creation registrations, including inactive declared shields
    // Frozen space rosters only. Indexed by units slot, with teams.size() for nonmembers.
    std::vector<std::size_t> unit_team_slots{};
    // LC-29: a land world. Object weapons fire on the squad's reach (land_in_reach), without a range test per soldier.
    bool squad_reach{};
    // WLEN-19: what a shot's scatter is multiplied by, by ShotCategory; empty: no weather is in force. The immune
    // owners (WLEN-17) shoot as in clear weather.
    std::optional<std::array<math::Fixed, shot_category_count>> weather_scatter{};
    std::vector<PlayerId> weather_immune{};
    math::Fixed squad_spread{}; // no soldier stands farther from its squad position, for the scan's broad phase
    // LBS-05: the land units whose base shield dome is up, ascending ID: the index in `units`, and the upgraded flag.
    struct Dome { std::uint32_t unit{}; bool upgraded{}; };
    std::vector<Dome> domes{};
};

// R-09 / LC-28: a scanner's priority for `target` through its resolved set (lower wins); a scanner without a
// set scores every candidate 1.0, and a candidate the set excludes has none. Space and land share it.
// `override_set` is the scanner's Set_Targeting_Priorities index (WTA-21): it replaces the type's set.
[[nodiscard]] std::optional<math::Fixed> target_priority(const CombatWorld& world, const CombatProfile& scanner,
    const CombatUnit& target, std::optional<std::uint32_t> override_set = std::nullopt);

// WHE-32/WPJ-17: derive this frame's recipient stamps and immutable source records.
[[nodiscard]] core::Result<void> prepare_projectile_defences(CombatWorld& world,
    std::span<const ProjectileDefenceAbilityInput> abilities, const PartitionExecutor& executor,
    std::span<const EntityId> registration_order = {});

struct ManualFire {
    PlayerId player{};
    std::uint32_t cooldown_frames{};
};
struct ManualFeedback {
    PlayerId player{};
    std::uint32_t hardpoint{};
};

struct CombatStep {
    CombatState state;
    std::vector<CombatEvent> events;
    // A turn in place toward this point, from the next frame (A-04 to A-07): planned like a face
    // order in the serial commit.
    std::optional<math::Vec3> face;
    // The energy the unit's object weapon spent this frame (EN-05), drained in the serial commit.
    math::Fixed energy_spent{};
    // Per weapon_fired event, in order: the shot's scatter in its target's frame, which a
    // homing projectile keeps adding to its aim point (MS-03). Not state; not hashed.
    std::vector<math::Vec3> aim_offsets;
    std::vector<ManualFire> manual_fired;
    std::vector<ManualFeedback> manual_feedback;
    std::optional<ChargedBlastState> charged_blast{}; // FD-54: mutable budget returned for ordered commit
};

// One unit's ship-level target choice and weapon service at world.frame (docs/behaviour/
// space-weapon-fire.md). Reads only `world`; the result goes to the unit's own slot.
[[nodiscard]] core::Result<CombatStep> step_combat(const CombatWorld& world, const CombatUnit& unit,
    BattleDomain domain = BattleDomain::space);
// WSW-22: one dedicated pulse reuses shared aim and construction, without ordinary gun service.
[[nodiscard]] core::Result<CombatStep> step_planetary_fire(const CombatWorld& world,
    const CombatUnit& unit, const CombatUnit& target);
// Target-only preparation: no fire or pulse/recharge updates; the caller commits team sharing.
struct FormationAttackContext {
    bool present{};
    bool allows_divert{};
    bool unbounded{};
    const CombatUnit* leader{};
    EntityId base_attack_target{invalid_entity_id};
    std::uint32_t base_attack_hardpoint{no_hardpoint};
    // WMV-17: the extension against a target that damaged any member of the unit's team (a craft's squadron, or
    // a formation's craft for the leash) or the unit it escorts. `escort` is set only for an escorted unit that
    // moves and tracks its damage.
    math::Fixed attacker_extension{};
    std::span<const DurabilityState* const> members{};
    const DurabilityState* escort{};
    bool escort_moving{};
};
// WMV-17: the chase range against `target` (a unit or a team container); none when the escort may not leave for it.
[[nodiscard]] std::optional<math::Fixed> diversion_range(const FormationAttackContext& formation,
    EntityId target, math::Fixed divert) noexcept;
// WCC-25: ordinary ship-level type admission. A non-team object needs its effective living-projectile
// collision and Is_Valid_Target; a team container bypasses both. Scans, adoption and a team's share
// to its members all read it (retail's member service adopts a formation target only through it).
[[nodiscard]] bool target_type_admissible(const CombatWorld& world, const CombatUnit& target) noexcept;
[[nodiscard]] core::Result<bool> formation_can_attack(const CombatWorld& world, const CombatUnit& target,
    math::Fixed divert, math::Vec3 anchor, const FormationAttackContext& formation);
// WDF-02/14: finish a member's service after the formation's diversion decision.
// Clear only its target fields, and only after all fallible reach arithmetic succeeds.
[[nodiscard]] core::Result<void> finish_squadron_target(const CombatWorld& world, const CombatUnit& unit,
    CombatState& state, const FormationAttackContext& formation, EntityId formation_target, bool same_cell);
// Scalar targeting fields of CombatState without copying CombatState::weapons.
struct TargetScan {
    EntityId attack_target{};
    bool direct{};
    std::uint32_t attack_hardpoint{no_hardpoint};
    std::uint64_t next_scan_frame{};
    EntityId handed_target{};
    std::uint32_t handed_hardpoint{no_hardpoint};
    bool formationless{};

    [[nodiscard]] static TargetScan from(const CombatState& state) noexcept {
        return {state.attack_target, state.direct, state.attack_hardpoint, state.next_scan_frame,
            state.handed_target, state.handed_hardpoint, state.formationless};
    }
    void apply_to(CombatState& state) const noexcept {
        state.attack_target = attack_target;
        state.direct = direct;
        state.attack_hardpoint = attack_hardpoint;
        state.next_scan_frame = next_scan_frame;
        state.handed_target = handed_target;
        state.handed_hardpoint = handed_hardpoint;
        state.formationless = formationless;
    }
};

[[nodiscard]] CombatState target_combat(const CombatWorld& world, const CombatUnit& unit, math::Fixed divert,
    EntityId formation_target, math::Vec3 diversion_anchor, const FormationAttackContext* formation = nullptr);
[[nodiscard]] TargetScan target_combat_scan(const CombatWorld& world, const CombatUnit& unit, math::Fixed divert,
    EntityId formation_target, math::Vec3 diversion_anchor, const FormationAttackContext* formation = nullptr);
// WTA-29: notification already normalizes the attacker and admits UNIT_AI. No scan, draw,
// turn, shot or movement destination; formed teams supply WMV-17's diversion context.
[[nodiscard]] core::Result<CombatState> retaliate_combat(const CombatWorld& world, const CombatUnit& unit,
    const CombatUnit& attacker, math::Fixed divert = {}, math::Vec3 anchor = {},
    const FormationAttackContext* formation = nullptr);

// WAD-39: command admission reads one immutable target and the current weapon state.
[[nodiscard]] core::Result<bool> manual_target_admissible(const CombatWorld& world, const CombatUnit& unit,
    const CombatUnit& target, std::uint32_t hardpoint);

// WWP-16: the standing targetable hardpoint of `target` nearest `reference` (the first in
// HardPoints order on a tie), else null.
[[nodiscard]] const TargetHardpoint* nearest_hardpoint(const CombatUnit& target, const math::Vec3& reference);

// UA-05/WWP-17: where an object turret of a body at `transform` has to point for `target`, in degrees from its bind pose,
// and whether its authored extents admit that.
struct ObjectTurretPose {
    math::Fixed yaw{}, pitch{};
    bool yaw_admitted{}, pitch_admitted{};
};
[[nodiscard]] core::Result<ObjectTurretPose> object_turret_pose(const ManualTurretProfile& turret,
    const math::Mat3x4& transform, const CombatUnit& target);

// WCC-18: the best hardpoint of `target` for an attacker of type `attacker` at `from`, else null.
// With a priority set: the standing destroyable hardpoints (targetable or not) not excluded by the
// set, lowest rank first, then strictly nearer, then first in HardPoints order. Without a set (or
// without an attacker profile): the nearest standing targetable hardpoint. Distances are 3D from
// `from` raised by the attacker's Ranged_Target_Z_Adjust to the hardpoint's point.
[[nodiscard]] const TargetHardpoint* best_hardpoint(
    const CombatTable* table, const CombatProfile* attacker, const CombatUnit& target, const math::Vec3& from,
    std::optional<std::uint32_t> override_set = std::nullopt); // WTA-21: the attacker's Set_Targeting_Priorities index

// A-04's aim point on `target` seen from `from`: its best hardpoint for `attacker` (WCC-18),
// else its position. The approach checks of #452 use it (docs/behaviour/space-orders.md OR-04).
// With `hardpoint` (an attack order's, #531 OR-25) that hardpoint's position while it stands.
[[nodiscard]] math::Vec3 ordered_aim_point(const CombatTable* table, const CombatProfile* attacker,
    const CombatUnit& target, const math::Vec3& from, std::uint32_t ordered_index = no_hardpoint,
    std::optional<std::uint32_t> override_set = std::nullopt);

// The hardpoint of `target` with HardPoints index `index` while it is targetable and not
// destroyed, else null (also for no_hardpoint and a target without a combat profile).
[[nodiscard]] const TargetHardpoint* standing_hardpoint(const CombatUnit& target, std::uint32_t index);

// As standing_hardpoint, targetable or not (the hardpoint an object without a locomotor keeps, T-09).
[[nodiscard]] const TargetHardpoint* surviving_hardpoint(const CombatUnit& target, std::uint32_t index);

// AT-10 / OR-03: range includes the target's loaded dimensions. Hardpoint aim uses
// the soft radius; centre aim uses the hard extent along the incoming bearing.
[[nodiscard]] math::Fixed target_soft_radius(const MotionTable* motion, const CombatUnit& target) noexcept;
// A-07 / AT-10: the single-axis hard extents (X along bow/stern, Y across) the targeting range tests read.
[[nodiscard]] std::pair<math::Fixed, math::Fixed> targeting_extents(const TargetFootprint& footprint, bool deployed) noexcept;
[[nodiscard]] std::pair<math::Fixed, math::Fixed> hard_half_sizes(const MotionTable* motion, const CombatUnit& target) noexcept;
// WWP-21: the soft radius of a unit of `type_id` outside a formation, from the same tables the
// combat world reads (squadron craft and team containers included).
[[nodiscard]] math::Fixed type_soft_radius(const CombatTable& table, const MotionTable* motion, TypeId type_id) noexcept;
[[nodiscard]] core::Result<TargetFootprint> formation_target_footprint(const CombatWorld& world,
    std::span<const EntityId> members, const SquadronProfile& profile);
// The same ideal team box from the members' types in roster order (nothing for a missing member).
[[nodiscard]] core::Result<TargetFootprint> formation_target_footprint(const CombatTable& table, const MotionTable* motion,
    std::span<const std::optional<TypeId>> member_types, const SquadronProfile& profile);
[[nodiscard]] core::Result<math::Fixed> projectile_target_radius(const CombatWorld& world,
    const CombatUnit& shooter, const CombatUnit* target);
[[nodiscard]] core::Result<math::Fixed> target_attack_distance(const MotionTable* motion, const CombatUnit& target,
    math::Vec3 from, math::Fixed distance, bool hardpoint_aim);
// LC-31 (debug build): how near a centre aim is too close on land: `minimum` plus the target's front half size (X). The side
// one (Y) counts only while `from` is within 0.7071 units of exactly side on: unlike the attack distance above, this test
// compares the offset along the target's facing, not its share of the distance.
struct TargetMinimumReach {
    math::Fixed closest{}; // from where the attacker stands
    math::Fixed widest{};  // with the larger half size, whatever the side
};
[[nodiscard]] core::Result<TargetMinimumReach> target_minimum_reach(const MotionTable* motion, const CombatUnit& target,
    math::Vec3 from, math::Fixed minimum);
[[nodiscard]] bool has_aim_hardpoint(const CombatUnit& target) noexcept;
// WLAB-19/71, WDP-09. A read-only view over the selected shot and its barrel.
// Targeting distance and cone extents belong to the gun. Grenade reach and
// pitch come from the selected flight and speed. Only firing advances the cycle.
struct ActiveWeapon {
    const WeaponProfile* weapon{};
    const ShotProfile* shot{};
    std::uint32_t outcome{};
    bool ion{};
    bool available{};
    const WeaponBonePose* bones{};
    std::span<const math::Vec3> muzzles{};
    std::size_t ordinal{}, marker{};
    math::Fixed range{}, scatter_range{};

    [[nodiscard]] bool is_grenade() const noexcept {
        return shot && shot->flight && shot->flight->kind == FlightKind::grenade;
    }
    [[nodiscard]] std::optional<GrenadeLob> lob(const math::Vec3& from, const math::Vec3& to) const {
        return is_grenade() ? grenade_lob(*shot->flight, shot->speed, from, to) : std::nullopt;
    }
    [[nodiscard]] bool straight_ahead() const noexcept {
        return (weapon && weapon->hardpoint == object_weapon && weapon->fires_forward)
            || (shot && shot->flight && shot->flight->kind == FlightKind::falling_bomb);
    }
};
[[nodiscard]] ProjectileProfileKind fired_projectile_kind(std::uint32_t outcome) noexcept;
[[nodiscard]] const std::optional<ShotProfile>& fired_projectile(const WeaponProfile& weapon,
    ProjectileProfileKind kind, TypeId holder) noexcept;
[[nodiscard]] ActiveWeapon body_weapon(const CombatProfile* attacker, bool alternate) noexcept;

// LC-29 (debug build): the one reach test of land targeting, planar. A target whose squad moves in formation is measured
// to its squad position, `distance` plus 10; one with a hardpoint to aim at (the ordered one while it stands, else the
// attacker's best) to that hardpoint, plus the soft radius; any other to its position, plus the hard extent facing `from`.
// A body gun that throws grenades has no use for `distance`: an arc from `from` itself, not from its muzzle, has to reach
// the point aimed at (WPJ-43). Supply the active gun or the first body gun for a squad-wide query.
inline constexpr math::Fixed land_squad_reach_margin = math::Fixed::from_raw(10 * math::Fixed::scale);
[[nodiscard]] core::Result<bool> land_in_reach(const CombatTable* table, const MotionTable* motion,
    const CombatProfile* attacker, const CombatUnit& target, const math::Vec3& from, math::Fixed distance,
    std::uint32_t ordered_hardpoint, std::optional<std::uint32_t> priority_override, const ActiveWeapon& gun);
// How far from the target a walk into that reach may be planned: `distance`, cut back until a grenade gun has an arc and
// then two tenths more to brake in.
[[nodiscard]] core::Result<math::Fixed> land_approach_distance(const CombatTable* table, const MotionTable* motion,
    const CombatProfile* attacker, const CombatUnit& target, const math::Vec3& from, math::Fixed distance,
    std::uint32_t ordered_hardpoint, std::optional<std::uint32_t> priority_override, const ActiveWeapon& gun);

// One projectile's flight for one frame (docs/behaviour/space-damage.md DG-30 to DG-34): the
// segment it flies this frame, the first eligible hostile unit in collection order,
// and whether it runs out of travel. Reads only `world`.
struct RocketPathPolicy;
struct ProjectileStep {
    Projectile projectile;          // moved on by one frame
    std::optional<EntityId> hit;    // the unit it reached
    // #536 (DG-36): the hardpoint whose collision mesh it met, else no_hardpoint; `meshed` when
    // the unit it reached was tested by its meshes rather than its box.
    std::uint32_t mesh_hardpoint{no_hardpoint};
    bool meshed{};
    bool dome{};                    // LBS-05: `hit` is a base shield whose raised dome stopped it
    math::Vec3 contact{};
    math::Vec3 from{};              // its position at the start of the frame
    bool expired{};
    ProjectileExpiryReason expiry_reason{ProjectileExpiryReason::none};
    std::optional<core::Diagnostic> path_diagnostic; // RFL-09, ordered and noncanonical
};
// WPJ-44: a sticking grenade's frame after its flight's contact: it stays where it touched, on the unit it hit or the ground.
[[nodiscard]] core::Result<ProjectileStep> stick_projectile(const CombatWorld& world, ProjectileStep flight);
// WPJ-44: the frame of a stuck one: it moves with its host. A host that is gone leaves it where it was.
[[nodiscard]] core::Result<ProjectileStep> hold_stuck_projectile(const CombatWorld& world, const Projectile& projectile);
// #636: a worker's candidate buffers, reused from one projectile to the next.
struct ProjectileScratch {
    std::uint64_t defence_inspected{}, defence_candidates{};
    std::vector<EntityId> contacts; // DG-30 ray matches, retained per partition
    std::vector<std::uint32_t> near;       // immutable unit positions in hostile-player/ray order
    std::uint64_t candidate_count{};       // the work done so far (TacticalTick's counters)
    std::uint64_t exact_count{};
    // What this partition's flights leave for the ordered commit, reset by each projectile phase.
    bool detonation_due{};                 // a shot with a blast or a combat modifier ended
    bool path_diagnostic{};                // RFL-09: a flight carries a message
    std::optional<std::pair<std::size_t, core::Diagnostic>> error{}; // the first flight that failed, by its position
};
[[nodiscard]] core::Result<ProjectileStep> step_projectile(
    const CombatWorld& world, const Projectile& projectile, ProjectileScratch& scratch,
    MeshCollisionWork* mesh_work = nullptr, const RocketPathPolicy* path_policy = nullptr); // noncanonical diagnostics; deterministic injected policy

// LR2-14: whether this frame's motion points at the shot's target: on each axis the displacement has the sign of the way
// from the frame's start to the aimed hardpoint, else to the height-adjusted target. False once the target is gone.
[[nodiscard]] core::Result<bool> heads_for_target(const CombatWorld& world, const ProjectileStep& flight);

// A new projectile for a weapon_fired event of a weapon with a shot profile (DG-21 to DG-25).
// `allow_diminishing_firepower` is the shooter's DG-05 mode flag, snapshotted at the shot; a
// homing one (MS-02) faces the shot's aim point and keeps `offset`, the scatter in its target's frame.
[[nodiscard]] core::Result<Projectile> launch_projectile(const CombatEvent& shot, const ShotProfile& profile,
    PlayerId owner, bool allow_diminishing_firepower, std::uint64_t id, const math::Vec3& offset,
    math::Fixed target_radius = {});

void append_projectile(std::vector<std::uint8_t>& bytes, const Projectile& projectile);

// WPJ-42: caller owns admission/probability, random draws and disposal of the old
// projectile. This helper creates a fresh instance; it never guesses callback odds.
struct ProjectileRedirect {
    std::uint64_t new_id{};
    const CombatUnit* source{};
    const CombatUnit* target{};
    math::Fixed yaw_spread_draw{};
    bool add_pitch{};
    math::Fixed pitch_draw{}; // caller's uniform draw in [-60,30]
};
[[nodiscard]] core::Result<Projectile> redirect_projectile(Projectile& original,
    const ShotProfile& projectile_type, const ProjectileRedirect& request);

// WRB-06..WRB-10: one Redirect_Blaster handler reacting to a shot that reached `defender`. `blocked`: the
// handler cancelled the hit (the caller delivers no direct damage); `created`: the fresh projectile the
// defender's owner now flies, from `new_id`, even when movement prevents cancellation.
// The caller retains both streams across the enabled-handler sequence.
struct RedirectReaction {
    bool blocked{};
    std::optional<Projectile> created{};
};
[[nodiscard]] core::Result<RedirectReaction> redirect_blaster_reaction(const Projectile& original,
    const ShotProfile& shot, const SpecialAbilityProfile& handler, const CombatUnit& defender,
    const CombatUnit& attacker, std::uint64_t new_id, CombatRandom& random,
    CombatRandom& direction_random, bool defender_moving);

// Canonical combat record of a unit (docs/replay-format.md): attack target, flags, next scan
// frame, then per weapon its opportunity target, last scan frame, countdown and pulses left.
void append_combat(std::vector<std::uint8_t>& bytes, const CombatState& state);
void append_combat_event(std::vector<std::uint8_t>& bytes, const CombatEvent& event);

} // namespace eawr::sim::tactical::detail
