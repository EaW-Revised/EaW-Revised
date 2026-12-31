#pragma once

#include "eawr/sim/tactical/combat.hpp"
#include "eawr/sim/tactical/abilities.hpp"

#include "../math/wide.hpp"
#include "../replay_internal.hpp"
#include "combat_internal.hpp"
#include "motion_internal.hpp"
#include "tactical_internal.hpp"

#include "eawr/sim/math/geometry.hpp"
#include "eawr/sim/math/trig.hpp"

#include <algorithm>
#include <cstdlib>
#include <limits>
#include <string>
#include <utility>

namespace eawr::sim::tactical::detail::combat_detail {

constexpr std::int64_t one_raw = math::Fixed::scale;
// One unit's targeting and fire for one frame. The first arithmetic failure is kept and fails
// the step; the rules never reach one for bounded content and positions.
class UnitCombat final {
public:
    struct TargetOnly {};
    UnitCombat(const CombatWorld& world, const CombatUnit& unit);
    UnitCombat(const CombatWorld& world, const CombatUnit& unit, TargetOnly);

    core::Result<CombatStep> run(BattleDomain domain = BattleDomain::space);
    core::Result<CombatStep> fire_planetary(const CombatUnit& target);
    core::Result<bool> admit_manual(const CombatUnit& target, std::uint32_t hardpoint,
        std::optional<math::Fixed> soft_radius = std::nullopt);
    math::Vec3 manual_angles(const WeaponProfile& weapon, const math::Vec3& point);
    math::Vec3 manual_rotate(const math::Vec3& value, const math::Vec3& pivot,
        const std::array<math::Vec3, 3>& axes, math::Fixed angle, bool pitch, bool direction);
    [[nodiscard]] ActiveWeapon active_weapon(std::uint32_t slot, EntityId target);
    [[nodiscard]] math::Vec3 object_origin(const ActiveWeapon& gun, const WeaponState::TurretState& pose);
    [[nodiscard]] bool object_cone(const ActiveWeapon& gun, const math::Vec3& origin, const math::Vec3& point) {
        return gun.straight_ahead() || pointable(*gun.weapon, origin, point);
    }
    [[nodiscard]] math::Vec3 land_weapon_point(const WeaponProfile& weapon, std::size_t muzzle,
        bool second, math::Vec3 fallback, math::Fixed yaw, math::Fixed pitch, bool direction = false);
    [[nodiscard]] math::Vec3 land_attachment_point(const WeaponProfile& weapon, math::Vec3 point, bool direction = false);
    WeaponProfile manual_pose(const WeaponProfile& weapon, const ManualWeaponState& state);
    void manual_turret(const WeaponProfile& weapon, ManualWeaponState& state);
    void hardpoint_turret(std::uint32_t slot);
    math::Vec3 hardpoint_turret_position(const WeaponProfile& weapon, const ManualWeaponState& state,
        math::Vec3 position, bool direction = false);
    bool hardpoint_turret_fire(const WeaponProfile& weapon, const ManualWeaponState& state,
        const CombatUnit& target);
    std::uint64_t hardpoint_turret_steps{}; // HPT-08: deterministic diagnostic; never authoritative state.
    bool point_object_turret(const ActiveWeapon& gun, WeaponState::TurretState& state,
        const CombatUnit& target);
    [[nodiscard]] math::Vec3 adjusted_target(const CombatUnit& target); // its position plus Ranged_Target_Z_Adjust
    [[nodiscard]] math::Vec3 body_origin() {
        return unit_.fires_from_garrison ? unit_.position : adjusted_target(unit_);
    }
    void point_object_turret_target(BattleDomain domain = BattleDomain::space);
    void advance_object_turret(const ManualTurretProfile& profile, WeaponState::TurretState& state);
    void idle_object_turret(const WeaponProfile& weapon, WeaponState::TurretState& state);
    // The weapon's turret bones as they stand (WDP-07); the weapon must have an object turret.
    [[nodiscard]] const ManualTurretProfile& object_turret(const WeaponProfile& weapon) const noexcept;
    math::Vec3 object_turret_muzzle(const WeaponProfile& weapon, const WeaponState::TurretState& state,
        math::Vec3 muzzle, bool direction = false);
    [[nodiscard]] CombatState target_state(math::Fixed divert, EntityId formation_target,
        math::Vec3 diversion_anchor, const FormationAttackContext* formation);
    [[nodiscard]] TargetScan target_scan(math::Fixed divert, EntityId formation_target,
        math::Vec3 diversion_anchor, const FormationAttackContext* formation);
    [[nodiscard]] core::Result<CombatState> retaliation_state(const CombatUnit& attacker,
        math::Fixed divert, math::Vec3 anchor, const FormationAttackContext* formation);

    // LC-29: the land step shares one target per squad leader and decides replacement itself, with this
    // object's priority lookup, better() and sticky(). An ordered attack never reaches that decision, so
    // the leader's last-frame direct flag must not protect the held target (better() reads it).
    void land_release_direct() noexcept { state_.direct = false; }
    // `body_turns`: LC-31, a target outside a limited turret's arc still counts, as the body will turn to it.
    [[nodiscard]] bool land_can_engage(const CombatUnit& target, bool body_turns = false);
    // LC-29/LC-31: on land, whether an object gun's limited turret points at the target from where the body faces now.
    [[nodiscard]] bool land_turret_bears(const WeaponProfile& weapon, const CombatUnit& target);

    // --- shared helpers ---------------------------------------------------------------------

    template <typename T>
    T take(core::Result<T> result, T fallback = T{}) {
        if (!result) {
            if (!error_) error_ = result.error();
            return fallback;
        }
        return std::move(result).value();
    }

    [[nodiscard]] math::Vec3 world_point(const CombatUnit& owner, const math::Vec3& local) {
        return take(math::transform_point(owner.transform, local), owner.position);
    }

    [[nodiscard]] bool stealth_targetable(const CombatUnit& target) const noexcept {
        // WST-11 (WCC-13, WWP-13, R-08): an uncountered stealthed enemy is neither kept, found nor fired at.
        return target.team == unit_.team || !target.stealth_invisible || profile_.target_stealth;
    }

    [[nodiscard]] bool visible_to_me(const CombatUnit& target) const noexcept {
        if (!stealth_targetable(target)) return false;
        return target.team == unit_.team || (target.visible_to & (std::uint64_t{1} << unit_.player_index)) != 0U;
    }

    [[nodiscard]] bool hostile(const CombatUnit& target) const noexcept {
        return world_.hostile(unit_.owner, target.owner); // WHZ-51
    }

    [[nodiscard]] std::uint64_t categories(const CombatUnit& target) const noexcept {
        return target.profile != nullptr ? target.profile->category_bits : 0U;
    }

    // R-09 through the resolved set; a parent without a set scores every candidate 1.0.
    [[nodiscard]] std::optional<math::Fixed> priority(const CombatUnit& target) const {
        return target_priority(world_, profile_, target, unit_.priority_override);
    }

    [[nodiscard]] bool hardpoint_destroyed_on(const CombatUnit& target, const std::uint32_t index) const {
        return target.durability_profile != nullptr && target.durability != nullptr
            && index < target.durability_profile->hardpoints.size()
            && tactical::hardpoint_destroyed(*target.durability_profile, *target.durability, index);
    }

    [[nodiscard]] bool weapon_up(const WeaponProfile& weapon) const {
        if (unit_.hold_fire) return false; // Prevent_All_Fire disables every weapon, object weapon included
        if (weapon.hardpoint == object_weapon || unit_.durability_profile == nullptr || unit_.durability == nullptr
            || weapon.hardpoint >= unit_.durability_profile->hardpoints.size()) {
            return true;
        }
        return weapon_enabled(*unit_.durability_profile, *unit_.durability, weapon.hardpoint);
    }

    [[nodiscard]] bool restricted(const WeaponProfile& weapon, const CombatUnit& target) const noexcept {
        return (weapon.category_restrictions & categories(target)) != 0U;
    }

    [[nodiscard]] static math::Vec3 local_midpoint(const bool has_fire_b, const math::Vec3& fire_a, const math::Vec3& fire_b) noexcept {
        if (!has_fire_b) return fire_a;
        return math::Vec3{math::Fixed::from_raw((fire_a.x.raw() + fire_b.x.raw()) / 2),
            math::Fixed::from_raw((fire_a.y.raw() + fire_b.y.raw()) / 2),
            math::Fixed::from_raw((fire_a.z.raw() + fire_b.z.raw()) / 2)};
    }
    [[nodiscard]] math::Vec3 local_midpoint(const WeaponProfile& weapon) const noexcept {
        return local_midpoint(weapon.has_fire_b, weapon.fire_a, weapon.fire_b);
    }

    // The aim check for a fixed hardpoint: the point's yaw and pitch in Fire_Bone_A's
    // frame placed at the weapon midpoint lie within half the cone width and height; a zero
    // (unauthored) cone accepts only a point dead ahead (W-07). The object weapon's cone is its
    // turret extents about the unit's own facing, compared whole; without them it has none (W-09).
    [[nodiscard]] bool pointable(const WeaponProfile& weapon, const math::Vec3& midpoint, const math::Vec3& point);

    // R-10, R-11: target bones in order, then the target's hardpoints that are not destroyed in
    // circular order from one draw, then its position. The first point in range and pointable.
    struct Aim {
        math::Vec3 point{};
        std::uint32_t hardpoint{no_hardpoint};
    };
    // What one weapon's aim test holds for every target of a search while the unit stands: its midpoint and reach, and the
    // sides of its yaw cone as planes through the midpoint. A point the cone admits lies on the inner side of both planes
    // (a cone up to 180 degrees) or of at least one (wider). No planes: the weapon has no such cone.
    struct AimScan {
        enum class Sides : std::uint8_t { none, both, either };
        math::Vec3 midpoint{};
        math::Fixed reach{};
        bool parent_projectile{}; // R-11
        Sides sides{Sides::none};
        std::array<std::array<std::int64_t, 3>, 2> planes{};
    };
    [[nodiscard]] AimScan aim_scan(const WeaponProfile& weapon, const math::Vec3& midpoint);
    // True only when no target bone and no hardpoint of the target passes the range and yaw tests of choose_aim. False says
    // nothing. Reads the box around those points, so its cost does not grow with a test per point.
    [[nodiscard]] bool parts_out_of_aim(const AimScan& scan, const CombatUnit& target, math::Fixed radius, RangeMetric metric);
    // With `scan` (aim_scan of the same weapon and midpoint) the result and the draws are the same, found sooner.
    [[nodiscard]] std::optional<Aim> choose_aim(const WeaponProfile& weapon, const math::Vec3& midpoint,
        const CombatUnit& target, CombatRandom& random, const RangeMetric metric, const AimScan* scan = nullptr);

    // WDP-05: the weapon bones the unit's running DEPLOY/UNDEPLOY clip has put in place for this frame, read in place;
    // null for a unit with no clip state (the profile's own bones apply).
    [[nodiscard]] const WeaponBonePose* posed_bones(std::uint32_t slot) const noexcept;

    struct FirePoints {
        math::Vec3 a{}, b{}, middle{};
    };
    [[nodiscard]] FirePoints fire_points(const WeaponProfile& weapon,
        const WeaponBonePose* bones, const ManualWeaponState* pose);

    // One firing attempt (R-13 and the audit's firing attempt): on success the shot is
    // recorded and the weapon's burst and recharge advance.
    bool attempt(const std::uint32_t slot, const EntityId target_id, CombatRandom& random,
        const bool burst_begun = false, const CombatUnit* planetary_target = nullptr);

    // One pulse of the burst (W-06, W-06a): while pulses remain the countdown becomes the pulse
    // delay; after the last the recharge, and the burst refills. The object weapon's recharge
    // adds a draw of 0 to 10 frames. AB-21: an active ability's weapon delay multiplier
    // lengthens the gap within a burst and shortens, never lengthens, the recharge after it.
    void spend_pulse(const WeaponProfile& weapon, WeaponState& state, CombatRandom& random);

    // WAB-80: the weapon delay factor of one hardpoint: the unit's ability multiplier, times the
    // hardpoint's full-salvo multiplier while FULL_SALVO is on (rounded to Q24).
    [[nodiscard]] math::Fixed delay_factor(const WeaponProfile& weapon) const noexcept;
    // WFR-01: the weapon's fire range with the unit's fire-range bonus; the object weapon's range is its
    // targeting distance, which the bonus does not touch.
    [[nodiscard]] math::Fixed fire_reach(const WeaponProfile& weapon);
    // WDF-14: whether the held target puts the unit's own weapon in the "okay to attack" state at this attack distance.
    [[nodiscard]] bool okay_to_attack(const CombatUnit& held, math::Fixed distance);

    // W-10: the shot leads the target, which keeps the velocity of its last frame's move. No lead
    // without a projectile.
    [[nodiscard]] std::optional<math::Vec3> lead(
        const ActiveWeapon& gun, const CombatUnit& target, const math::Vec3& aim, const math::Vec3& muzzle);

    // DG-24, W-11: a projectile shot is aimed off its led point by a draw in [-r, r] on each axis,
    // r = `distance` x the inaccuracy / range. A hardpoint measures the planar distance from the
    // weapon midpoint to the aim point before the lead, the object weapon (#607) the spatial
    // distance from its muzzle to the led point against its Targeting_Max_Attack_Distance. The
    // inaccuracy is the first Fire_Inaccuracy_Distance row that names one of the target's
    // categories, doubled: in space the authored distance counts twice (#536).
    [[nodiscard]] math::Vec3 scatter(const ActiveWeapon& gun, const math::Fixed distance, const CombatUnit& target,
        const math::Vec3& point, CombatRandom& random);

    // Exact: |from - p|^2 < |from - q|^2.
    [[nodiscard]] static bool closer(const math::Vec3& from, const math::Vec3& p, const math::Vec3& q) {
        return math::detail::compare(squared(from, p, RangeMetric::spatial), squared(from, q, RangeMetric::spatial)) < 0;
    }

    // Exact squared distance: at most three squares below 2^128 each, so the 192-bit sum cannot overflow.
    [[nodiscard]] static math::detail::UInt192 squared(const math::Vec3& a, const math::Vec3& b, const RangeMetric metric) {
        math::detail::UInt192 total{};
        const auto add_square = [&](const std::int64_t left, const std::int64_t right) {
            const auto d = left >= right ? static_cast<std::uint64_t>(left) - static_cast<std::uint64_t>(right)
                                         : static_cast<std::uint64_t>(right) - static_cast<std::uint64_t>(left);
            static_cast<void>(math::detail::add_magnitude(total, math::detail::multiply_u64(d, d)));
        };
        add_square(a.x.raw(), b.x.raw());
        add_square(a.y.raw(), b.y.raw());
        if (metric == RangeMetric::spatial) add_square(a.z.raw(), b.z.raw());
        return total;
    }

    // --- hardpoint opportunity world (space-targeting R-05 to R-12) ------------------------

    class Opportunity final : public OpportunityWorld {
    public:
        Opportunity(UnitCombat& owner, const std::uint32_t slot, CombatRandom& random)
            : owner_(owner), slot_(slot), random_(random) {
            const auto set_index = owner_.unit_.priority_override ? owner_.unit_.priority_override : owner_.profile_.priority_set;
            priority_set_ = (set_index && owner_.world_.table != nullptr)
                ? &owner_.world_.table->priority_sets[*set_index] : nullptr;
        }

        [[nodiscard]] std::size_t player_count() const override { return owner_.world_.players.size(); }
        [[nodiscard]] PlayerRelation relation(const std::size_t index) const override {
            const auto& player = owner_.world_.players[index];
            if (player.player_id == owner_.unit_.owner) return PlayerRelation::owner;
            return owner_.world_.hostile(owner_.unit_.owner, player.player_id) ? PlayerRelation::hostile : PlayerRelation::other;
        }
        [[nodiscard]] bool nebula_fogged(const std::size_t index) const override {
            return owner_.unit_.in_nebula && (owner_.unit_.visible_to & (std::uint64_t{1} << index)) == 0;
        }
        [[nodiscard]] std::span<const EntityId> candidates(const std::size_t index) override {
            const auto& weapon = owner_.profile_.weapons[slot_];
            // R-07: box of half extent 1.1 x range on every axis, one player's objects.
            const auto half = math::Fixed::from_raw(owner_.fire_reach(weapon).raw() * 11 / 10);
            const auto player_id = owner_.world_.players[index].player_id;
            hostile_player_id_ = owner_.world_.hostile(owner_.unit_.owner, player_id)
                ? std::optional<PlayerId>{player_id} : std::nullopt;
            static thread_local std::vector<EntityId> ids; // one worker's query memory; the scan never nests
            if (!owner_.opp_cache_valid_ || owner_.opp_cache_player_ != player_id || owner_.opp_cache_half_ != half) {
                owner_.world_.candidates(owner_.unit_.position, half, player_id, ids);
                owner_.opp_cache_valid_ = true;
                owner_.opp_cache_player_ = player_id;
                owner_.opp_cache_half_ = half;
            }
            return ids;
        }
        [[nodiscard]] OpportunityCandidate candidate(const EntityId id) const override {
            OpportunityCandidate candidate;
            candidate.id = id;
            const auto* target = owner_.world_.find(id);
            last_target_ = target;
            if (target == nullptr || target->profile == nullptr) return candidate;
            candidate.suitable = target->profile->valid_target // R-08: valid-type admission precedes turret pointing
                && ((hostile_player_id_ && target->owner == *hostile_player_id_) || owner_.hostile(*target))
                && owner_.visible_to_me(*target);
            // R-08: pads can be hostile and visible while living projectiles cannot hit
            // them. Reject them before priority and aim so they cannot retain the weapon.
            candidate.eligible = target->profile->living_projectile_collision
                && !owner_.restricted(owner_.profile_.weapons[slot_], *target);
            if (!candidate.suitable || !candidate.eligible) return candidate;
            if (priority_set_ == nullptr) {
                candidate.priority = math::Fixed::from_raw(one_raw);
            } else if (has_last_prio_ && target->type_id == last_prio_type_) {
                candidate.priority = last_prio_val_;
            } else {
                const auto found = std::lower_bound(priority_set_->rows.begin(), priority_set_->rows.end(), target->type_id,
                    [](const PriorityRow& row, const TypeId type) { return row.type_id < type; });
                last_prio_type_ = target->type_id;
                last_prio_val_ = found != priority_set_->rows.end() && found->type_id == target->type_id
                    ? found->priority : priority_set_->unlisted;
                has_last_prio_ = true;
                candidate.priority = last_prio_val_;
            }
            candidate.opportunity_fire_disabled = target->opportunity_fire_prevented; // R-08, POF-02
            return candidate;
        }
        [[nodiscard]] bool aim_acceptable(const OpportunityCandidate& candidate) override {
            const auto& weapon = owner_.profile_.weapons[slot_];
            const auto* target = (last_target_ != nullptr && last_target_->id == candidate.id)
                ? last_target_ : owner_.world_.find(candidate.id);
            if (target == nullptr) return false;
            if (!scan_) {
                // WDP-05: the same posed bones the shot leaves from, so a bone the clip has brought into reach admits the target.
                const auto& mounts = owner_.state_.weapons;
                const auto* pose = owner_.unit_.weapon_clock && slot_ < mounts.size() && mounts[slot_].manual
                    ? &*mounts[slot_].manual : nullptr;
                const auto points = owner_.fire_points(weapon, owner_.posed_bones(slot_), pose);
                scan_ = owner_.aim_scan(weapon, owner_.world_point(owner_.unit_, points.middle));
            }
            return owner_.choose_aim(weapon, scan_->midpoint, *target, random_, RangeMetric::spatial, &*scan_).has_value();
        }
        [[nodiscard]] bool attempt(const EntityId target, bool) override { return owner_.attempt(slot_, target, random_); }
        [[nodiscard]] std::uint32_t draw_player_start(const std::uint32_t count) override {
            return random_.uniform(0, count - 1U);
        }

    private:
        UnitCombat& owner_;
        std::uint32_t slot_;
        CombatRandom& random_;
        const PrioritySet* priority_set_{};
        std::optional<PlayerId> hostile_player_id_{};
        mutable const CombatUnit* last_target_{};
        mutable TypeId last_prio_type_{};
        mutable bool has_last_prio_{};
        mutable std::optional<math::Fixed> last_prio_val_{};
        std::optional<AimScan> scan_{}; // the unit stands while it searches, so one serves every candidate
    };

    // A hardpoint weapon's turn, one frame (docs/behaviour/space-weapon-fire.md W-rules).
    void service_weapon(const std::uint32_t slot);

    // --- ship-level target choice (docs/behaviour/space-weapon-fire.md T-rules) -------------

    struct Suitability {
        bool suitable{};
        std::optional<math::Fixed> priority{};
    };

    [[nodiscard]] math::Fixed member_attack_reach(const CombatUnit& target, const math::Vec3& from);

    [[nodiscard]] bool in_attack_range(const CombatUnit& target);
    // LC-29: land_in_reach from this unit's squad.
    [[nodiscard]] bool in_squad_reach(const CombatUnit& target, math::Fixed distance, const ActiveWeapon& gun);
    [[nodiscard]] bool in_immobile_reach(const CombatUnit& target);

    [[nodiscard]] Suitability ship_suitable(const CombatUnit& target, BattleDomain domain = BattleDomain::space);

    [[nodiscard]] bool damaged(const CombatUnit& target);

    // WCC-15: the held target is sticky (its estimated time to death is within the threshold).
    [[nodiscard]] bool sticky(const CombatUnit& target) const;

    // The target comparison (T-04).
    [[nodiscard]] bool better(const CombatUnit& candidate, const std::optional<math::Fixed> candidate_priority,
        const CombatUnit* current, const std::optional<math::Fixed> current_priority);

    // The new-target scan (T-02, T-03).
    [[nodiscard]] std::pair<const CombatUnit*, std::optional<math::Fixed>> scan(BattleDomain domain = BattleDomain::space);

    // T-01: the drop runs for every unit. Without an attack distance FoC's scan finds nothing,
    // so the remake skips it (its next-scan frame is then never read).
    void ship_target(BattleDomain domain = BattleDomain::space);
    void keep_scanned_hardpoint(const CombatUnit& found);
    void hand_off_hardpoint();
    // T-10/A-02: the target and hardpoint a ship's weapon hardpoint holds, from the last hand-off it took.
    [[nodiscard]] std::pair<EntityId, std::uint32_t> handed_to(const WeaponProfile& weapon) const noexcept {
        if (state_.ordered_split && weapon.hardpoint != object_weapon && !weapon.opportunity_when_targeting)
            return {state_.ordered_target, state_.ordered_hardpoint};
        return {state_.handed_target, state_.handed_hardpoint};
    }
    // T-10: a hand-off to every weapon hardpoint.
    void hand_all(const EntityId target, const std::uint32_t hardpoint) noexcept {
        state_.handed_target = target;
        state_.handed_hardpoint = hardpoint;
        state_.ordered_split = false;
        state_.ordered_target = invalid_entity_id;
        state_.ordered_hardpoint = no_hardpoint;
    }
    // T-09/T-10 are space rules: a land targeting turn takes a scanned target with no hardpoint.
    [[nodiscard]] bool keeps_hardpoint() const noexcept {
        return (unit_.immobile || unit_.ship) && domain_ == BattleDomain::space;
    }
    // WSQ-41/OR-12: lock a formation's attack target the unit can fire at; false when the range arithmetic fails.
    [[nodiscard]] bool adopt_attack_target(EntityId target, std::uint32_t hardpoint);

    // --- turning to bring weapons to bear (docs/behaviour/space-weapon-fire.md A-04 to A-07) ----

    // Every hardpoint of the type, weapon or not.
    [[nodiscard]] std::size_t total_hardpoints() const noexcept {
        if (unit_.durability_profile != nullptr) return unit_.durability_profile->hardpoints.size();
        const auto weapons = static_cast<std::size_t>(std::count_if(profile_.weapons.begin(), profile_.weapons.end(),
            [](const WeaponProfile& weapon) { return weapon.hardpoint != object_weapon; }));
        return std::max(profile_.hardpoints.size(), weapons);
    }

    // The turn that brings most guns to bear (A-06): 0 to face the target, +90 to turn the right side
    // toward it, -90 the left, by the AI combat power each side's live weapon hardpoints bring.
    // `delta` is the bearing minus the unit's yaw, wrapped to [-180, 180).
    [[nodiscard]] std::int64_t firepower_adjust(motion_detail::Calc& calc, const math::Fixed delta);

    // The space targeting service's facing branch (A-04 to A-07; research AT-01 to AT-13): a
    // unit at rest whose player-ordered target is within its attack distance turns in place
    // toward the target's nearest live hardpoint, adjusted for firepower, when that heading lies
    // more than 10 degrees from its own. With Auto_Rotate_For_Space_Targeting false (FoC's
    // value) only an attack order (or a type without hardpoints) turns a unit.
    void face_target();

private:
    template<class Apply>
    bool land_chain(std::uint32_t joint, const Apply& apply);
    [[nodiscard]] const math::Mat3x4* land_socket(const WeaponProfile& weapon);
    [[nodiscard]] math::Vec3 land_model_point(math::Vec3 value, bool direction);
    [[nodiscard]] math::Vec3 land_bank(math::Vec3 point);
    // Per combat step. All queries for one mount share its sampled owner chain.
    std::optional<std::size_t> owner_turret_slot_;
    std::uint32_t socket_slot_{object_weapon};
    math::Mat3x4 socket_frame_{};
    const CombatWorld& world_;
    const CombatUnit& unit_;
    BattleDomain domain_ = BattleDomain::space; // set by run() and ship_target()
    const CombatProfile& profile_;
    CombatState state_;
    std::optional<ChargedBlastState> charged_blast_{};
    math::Fixed scan_divert_{};
    std::optional<math::Vec3> diversion_anchor_;
    EntityId formation_target_{};
    const FormationAttackContext* formation_context_{};
    std::vector<CombatEvent> events_;
    std::optional<math::Vec3> face_;
    math::Fixed energy_spent_{};
    std::vector<math::Vec3> aim_offsets_;
    std::vector<ManualFire> manual_fired_;
    std::vector<ManualFeedback> manual_feedback_;
    std::optional<core::Diagnostic> error_;
    // FO-04: hull-centred scans share one immutable world and origin for this unit's turn.
    // Muzzle-relative and random-member attempts still resolve separately (WWP-19/49).
    EntityId resolved_id_{invalid_entity_id};
    const CombatUnit* resolved_{};
    [[nodiscard]] const CombatUnit* resolved_from_hull(const EntityId id) {
        if (id == invalid_entity_id) return nullptr;
        if (id != resolved_id_) {
            resolved_ = world_.resolve_target(world_.find(id), unit_.position);
            resolved_id_ = id;
        }
        return resolved_;
    }
    std::optional<bool> parent_projectile_;
    // Single-unit opportunity candidate cache shared across equal-range hardpoints in one run().
    bool opp_cache_valid_{};
    PlayerId opp_cache_player_{};
    math::Fixed opp_cache_half_{};
};


} // namespace eawr::sim::tactical::detail::combat_detail
