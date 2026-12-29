#include "combat_algorithms.hpp"
#include "rocket_internal.hpp"

namespace eawr::sim::tactical {
using detail::combat_detail::one_raw;

namespace {
// WAB-65: a rate above 1 can push a count past 32 bits; saturate instead of wrapping.
[[nodiscard]] std::uint32_t saturate_u32(const std::int64_t value) noexcept {
    return static_cast<std::uint32_t>(std::clamp<std::int64_t>(value, 0, std::numeric_limits<std::uint32_t>::max()));
}

// floor(count x rate / one_raw) without a 128-bit product: split the count at the scale.
[[nodiscard]] std::uint32_t scaled_pulses(const std::uint32_t count, const std::int64_t rate_raw) noexcept {
    const auto whole = static_cast<std::int64_t>(count / one_raw) * rate_raw;
    const auto fraction = static_cast<std::int64_t>(count % one_raw) * rate_raw / one_raw;
    return saturate_u32(whole + fraction);
}
} // namespace


namespace detail {
using namespace combat_detail;

core::Result<CombatStep> step_combat(const CombatWorld& world, const CombatUnit& unit, const BattleDomain domain) {
    if (unit.profile == nullptr || unit.combat == nullptr) {
        return core::Result<CombatStep>::success(CombatStep{});
    }
    return UnitCombat(world, unit).run(domain);
}

core::Result<bool> manual_target_admissible(const CombatWorld& world, const CombatUnit& unit,
    const CombatUnit& target, const std::uint32_t hardpoint) {
    if (unit.profile == nullptr || unit.combat == nullptr) return core::Result<bool>::success(false);
    return combat_detail::UnitCombat(world, unit).admit_manual(target, hardpoint);
}

core::Result<CombatStep> step_planetary_fire(const CombatWorld& world, const CombatUnit& unit,
    const CombatUnit& target) {
    if (!unit.profile || !unit.profile->planetary_weapon || unit.profile->weapons.size() != 1)
        return core::Result<CombatStep>::success(CombatStep{});
    CombatState state;
    state.weapons.resize(1);
    auto source = unit;
    source.combat = &state;
    return UnitCombat(world, source).fire_planetary(target);
}

namespace combat_detail {

UnitCombat::UnitCombat(const CombatWorld& world, const CombatUnit& unit)
        : world_(world), unit_(unit), profile_(*unit.profile), state_(*unit.combat), charged_blast_(unit.charged_blast) {}

core::Result<CombatStep> UnitCombat::run(const BattleDomain domain) {
        if (state_.weapons.size() != profile_.weapons.size()) {
            return core::Result<CombatStep>::failure(detail::diagnostic(diagnostic_codes::worker_failure,
                "combat state does not match the type's weapons"));
        }
        domain_ = domain;
        if (unit_.unpowered) {
            // BP-01 (debug build, the turret service): without base power it drops its target on every service and leaves
            // before the turret turns.
            state_.attack_target = invalid_entity_id;
            state_.attack_hardpoint = no_hardpoint;
            hand_all(invalid_entity_id, no_hardpoint);
            state_.direct = false;
            for (std::size_t slot = 0; slot < state_.weapons.size(); ++slot) if (auto& turret = state_.weapons[slot].turret) {
                turret->target = invalid_entity_id;
                turret->ready = false;
                turret->power_up_left = profile_.weapons[slot].object_turret_power_up_frames;
            }
        } else {
            ship_target(domain);
            point_object_turret_target(domain);
        }
        // OR-23: an ordered hardpoint lasts while the order's target stands and so does it; then
        // the unit goes back to picking the target's nearest hardpoint (OR-24). WSQ-65: a squadron
        // craft's held hardpoint lasts the same way.
        // T-09/T-10: an object without a locomotor, or a ship, keeps the hardpoint it took with its
        // scanned target until it is destroyed.
        if (state_.attack_hardpoint != no_hardpoint) {
            const bool kept = keeps_hardpoint() && !state_.direct && !unit_.target_prepared;
            const auto* ordered = (state_.direct || unit_.target_prepared || kept) && state_.attack_target != invalid_entity_id
                ? world_.resolve_target(world_.find(state_.attack_target), unit_.position)
                : nullptr;
            if (ordered == nullptr
                || (kept ? surviving_hardpoint(*ordered, state_.attack_hardpoint)
                         : standing_hardpoint(*ordered, state_.attack_hardpoint)) == nullptr) {
                state_.attack_hardpoint = no_hardpoint;
            }
        }
        hand_off_hardpoint();
        // WSQ-66: without one, a craft of a squadron in a formation takes the formation's attachment
        // on its autonomous target while it stands, else the target's best hardpoint as it sees it.
        if (unit_.target_prepared && unit_.squadron_formation && !state_.direct
            && state_.attack_hardpoint == no_hardpoint && state_.attack_target != invalid_entity_id) {
            if (const auto* held = world_.find(state_.attack_target)) {
                const auto* chosen = standing_hardpoint(*held, unit_.formation_hardpoint);
                if (chosen == nullptr) chosen = best_hardpoint(world_.table, &profile_, *held, unit_.position, unit_.priority_override);
                if (chosen != nullptr) state_.attack_hardpoint = chosen->hardpoint;
            }
        }
        face_target();
        for (std::uint32_t slot = 0; slot < profile_.weapons.size(); ++slot) {
            service_weapon(slot);
            // HPT-02 / FS-12: weapon work reads the old pose; turret work commits the next one.
            if (!unit_.unpowered && !profile_.weapons[slot].requires_manual_target
                && unit_.deployment_allows(profile_.weapons[slot])) hardpoint_turret(slot);
        }
        // FS-33/FC-61: the later turret turn adjusts only when object tracking is off.
        for (std::uint32_t slot = 0; slot < profile_.weapons.size(); ++slot) {
            auto& turret = state_.weapons[slot].turret;
            // FC-60/61: a retained out-of-range target holds, without starting a rest timer.
            if (!turret || unit_.unpowered) continue;
            // With the power back this later turn waits for the power-up clip. Targeting, aiming and fire do not.
            if (turret->power_up_left != 0) {
                --turret->power_up_left;
                continue;
            }
            if (!unit_.barrage_point && turret->target == invalid_entity_id)
                idle_object_turret(profile_.weapons[slot], *turret);
        }
        if (error_) {
            return core::Result<CombatStep>::failure(std::move(*error_));
        }
        return core::Result<CombatStep>::success(
            CombatStep{std::move(state_), std::move(events_), face_, energy_spent_, std::move(aim_offsets_),
                std::move(manual_fired_), std::move(manual_feedback_), charged_blast_});
    }

void UnitCombat::hand_off_hardpoint() {
        // T-10: a handed target that died or is no longer an enemy is dropped, and stealth drops it too.
        const auto dropped = [&](const EntityId id) {
            const auto* handed = world_.find(id);
            return handed == nullptr || (handed->durability && handed->durability->hull.raw() <= 0) || !hostile(*handed);
        };
        if (state_.handed_target != invalid_entity_id && dropped(state_.handed_target)) {
            state_.handed_target = invalid_entity_id;
            state_.handed_hardpoint = no_hardpoint;
        }
        if (state_.ordered_target != invalid_entity_id && dropped(state_.ordered_target)) {
            state_.ordered_target = invalid_entity_id;
            state_.ordered_hardpoint = no_hardpoint;
        }
        if (unit_.stealth_on) hand_all(invalid_entity_id, no_hardpoint);
        if (!unit_.ship) return;
        if (unit_.ship_formation) state_.formationless = false;
        // T-10: a ship in a movement formation whose held hardpoint is gone takes the formation's for its
        // target while it stands, else the target's best for the ship, and hands both to every weapon
        // hardpoint. Without a formation it takes none (T-09).
        if (!unit_.ship_formation || unit_.target_prepared || state_.attack_target == invalid_entity_id
            || state_.attack_hardpoint != no_hardpoint) return;
        const auto* target = world_.find(state_.attack_target);
        if (target == nullptr) return;
        const TargetHardpoint* chosen = unit_.order_target == state_.attack_target
            ? surviving_hardpoint(*target, unit_.order_hardpoint) : nullptr;
        if (chosen == nullptr) chosen = best_hardpoint(world_.table, &profile_, *target, unit_.position, unit_.priority_override);
        if (chosen == nullptr) return;
        state_.attack_hardpoint = chosen->hardpoint;
        hand_all(state_.attack_target, chosen->hardpoint);
    }

core::Result<CombatStep> UnitCombat::fire_planetary(const CombatUnit& target) {
    CombatRandom random(world_.seed, world_.frame, unit_.id, 0);
    static_cast<void>(attempt(0, target.id, random, true, &target));
    if (error_) return core::Result<CombatStep>::failure(std::move(*error_));
    return core::Result<CombatStep>::success(CombatStep{std::move(state_), std::move(events_),
        {}, {}, std::move(aim_offsets_), {}, {}, charged_blast_});
}

const WeaponBonePose* UnitCombat::posed_bones(const std::uint32_t slot) const noexcept {
    // WDP-07: a deployed land unit holds the last frame of its DEPLOY clip.
    if (unit_.fire_form == CombatUnit::FireForm::deployed && slot < profile_.weapons.size() && profile_.weapons[slot].deployed)
        return &*profile_.weapons[slot].deployed;
    if (!unit_.deploy_pose || unit_.profile == nullptr || !unit_.profile->deploy_poses) return nullptr;
    const auto* segment = deploy_pose_segment(*unit_.profile->deploy_poses, *unit_.deploy_pose, world_.frame);
    return segment != nullptr && slot < segment->weapons.size() ? &segment->weapons[slot] : nullptr;
}

bool UnitCombat::attempt(const std::uint32_t slot, const EntityId target_id, CombatRandom& random,
    const bool burst_begun, const CombatUnit* planetary_target) {
        const auto& mode_weapon = profile_.weapons[slot];
        if (!unit_.deployment_allows(mode_weapon) || !mode_weapon.fires_in_mode(unit_.rocket_attack)) return false;
        if (!unit_.mode_allows(mode_weapon)) return false; // WAB-81 (#7940): entry 0, then entry 1
        if (!unit_.weapons_enabled) return false; // WR-44/46: covers direct/manual/burst fire too
        // WAD-34, FD-54: these gates read the budget after each earlier successful attempt.
        if (charged_blast_ && charged_blast_->charge_remaining != 0) return false;
        const bool charged = charged_blast_ && charged_blast_->shots_remaining != 0;
        if (charged && !profile_.weapons[slot].special) return false;
        std::optional<WeaponProfile> blast;
        if (charged && profile_.weapons[slot].charged_shot) {
            blast = profile_.weapons[slot];
            blast->shot = blast->charged_shot;
        }
        // AB-66 (#561): while the squadron's ION_CANNON_SHOT is on, a craft's hardpoint fires only
        // the override shot, at the ion target, until the craft has fired it; otherwise nothing.
        std::optional<WeaponProfile> ion;
        std::optional<WeaponProfile> targeted;
        if (unit_.ion_held) {
            const auto& selected = unit_.lucky_held ? lucky_shot(profile_.weapons[slot], unit_.lucky_holder_type) : profile_.weapons[slot].ability_shot;
            if (!unit_.ion_armed || !selected) {
                // WLK-02: only a team hardpoint suppresses its ordinary fallback.
                const auto parent = world_.container_of(unit_.id);
                if (!unit_.lucky_held || (mode_weapon.hardpoint != object_weapon
                    && parent != invalid_entity_id && parent != unit_.id)) return false;
            } else {
                ion = profile_.weapons[slot];
                ion->shot = selected;
            }
        }
        const bool barrage = unit_.barrage_point || (target_id != invalid_entity_id && target_id == unit_.barrage_target);
        const bool firepower = target_id != invalid_entity_id && target_id == unit_.maximum_firepower_target
            && mode_weapon.maximum_firepower_shot.has_value();
        if (!ion && (barrage || firepower)) {
            const auto& shot = barrage ? mode_weapon.barrage_shot : mode_weapon.maximum_firepower_shot;
            if (!shot) return false;
            targeted = mode_weapon;
            targeted->shot = shot;
        }
        // WAD-35: charged selection precedes the ordinary unit-ability override.
        const bool alternate = unit_.alternate_projectile && mode_weapon.hardpoint == object_weapon && !ion && !targeted && !charged;
        if (alternate) {
            if (!mode_weapon.ability_shot) return false;
            blast = mode_weapon;
            blast->shot = mode_weapon.ability_shot;
        }
        const auto& authored = ion ? *ion : targeted ? *targeted : blast ? *blast : profile_.weapons[slot];
        const auto& assignment = state_.weapons[slot].manual;
        std::optional<WeaponProfile> posed;
        if (authored.requires_manual_target && assignment && authored.manual_turret) {
            posed = manual_pose(authored, *assignment);
        }
        const auto& unmoved = posed ? *posed : authored;
        // WDP-05: the shot leaves the weapon bones where the unit's running DEPLOY/UNDEPLOY clip has put them, as read
        // when the shot is made (the opportunity scan reads the same frame), so a bone parked far from the hull is out of reach.
        // Only a unit holding a deploy clip state looks anything up; the posed bones are read in place, never copied.
        const WeaponBonePose* bones = posed_bones(slot);
        const auto& weapon = unmoved;
        const auto& muzzles = bones ? bones->muzzles : weapon.muzzles;
        // LG-MUZZLE: a garrison supplies the origin for an occupant's own gun until host gun bones are available.
        const bool host_origin = unit_.fires_from_garrison && weapon.hardpoint == object_weapon;
        const auto bone_a = host_origin ? math::Vec3{} : (bones ? bones->fire_a : weapon.fire_a);
        const bool has_fire_b = weapon.has_fire_b && !host_origin;
        const auto bone_b = bones ? bones->fire_b : weapon.fire_b;
        // WAD-31/39: a missing selected SPECIAL projectile produces no shot;
        // manual-only guns wait for their dedicated assignment consumer.
        if (weapon.special && !weapon.shot) return false;
        if (weapon.requires_manual_target && (!assignment || assignment->target != target_id)) return false;
        // WWP-49: only a parent with ordinary targeting substitutes its centre for the next
        // muzzle. A team's target metadata alone is not an ordinary combat binding.
        // A hardpoint weapon takes a random craft of the team each attempt (WWP-19).
        const bool own_weapon = weapon.hardpoint == object_weapon;
        const bool muzzled = own_weapon && !host_origin && !muzzles.empty();
        const auto muzzle_index = muzzled ? state_.weapons[slot].next_muzzle % muzzles.size() : std::size_t{0};
        const auto* parent = own_weapon ? world_.find(world_.container_of(unit_.id)) : nullptr;
        const auto reference = parent != nullptr && parent->combat != nullptr ? parent->position
            : muzzled ? world_point(unit_, muzzles[muzzle_index]) : unit_.position;
        const auto* held = planetary_target ? planetary_target : world_.find(target_id);
        const auto* target = planetary_target ? planetary_target
            : own_weapon                         ? world_.resolve_target(held, reference)
                                                 : world_.random_member(held, random);
        if (target == nullptr || target->profile == nullptr
            || (planetary_target && !stealth_targetable(*target))
            || (!planetary_target && (!visible_to_me(*target) || restricted(weapon, *target)))) {
            return false;
        }
        if (!planetary_target && !hostile(*target)) return false; // WHZ-51; WSW-20 continuation retains its target.
        if (!weapon.requires_manual_target && weapon.manual_turret_required) {
            if (!weapon.manual_turret || !assignment || !pointable(weapon, {}, target->position)
                || !hardpoint_turret_fire(weapon, *assignment, *target)) return false;
        }
        if (weapon.object_turret_required) {
            const auto& turret = state_.weapons[slot].turret;
            if (!turret || !turret->ready) return false;
        }
        if (ion && target->id != unit_.ion_target && world_.container_of(target->id) != unit_.ion_target) {
            return false;
        }
        const auto local_middle = !weapon.requires_manual_target && weapon.manual_turret && assignment
            ? hardpoint_turret_position(weapon, *assignment, local_midpoint(has_fire_b, bone_a, bone_b)) : local_midpoint(has_fire_b, bone_a, bone_b);
        const auto midpoint = world_point(unit_, local_middle);
        // WWP-47: the object weapon's next muzzle bone, else the unit's origin. The shot leaves it,
        // the lead starts there and the weapon's cone opens about the unit's facing there (WWP-53).
        std::optional<Aim> aim;
        const bool facing_only = own_weapon && weapon.fires_forward;
        if (facing_only) {
            auto point = target->position;
            point.z = take(math::add(point.z, target->profile->ranged_target_z_adjust));
            aim = Aim{point, no_hardpoint}; // OW-04: no target-point selection draw.
        }
        // WWP-49: a team container resolved to one of its craft has no aimed hardpoint; a hardpoint
        // weapon's random craft goes straight to the R-10 aim-point search (WWP-19).
        const bool resolved_craft = target != held;
        // A hardpoint weapon aims at the hardpoint its ship handed it while it stands (T-10), else
        // at the nearest live targetable hardpoint (WWP-16), else the aim-point search. The unit's
        // own weapon aims at the held hardpoint: an ordered one, a squadron craft's, or the one an
        // object without a locomotor or a ship took with its target (T-09, T-10); other shooters
        // take their best hardpoint per shot (WCC-18, G-W3).
        // OR-25: the ordered hardpoint of the ordered target, with no fallback to another point.
        // WSQ-65: a squadron craft's weapons fire at its held hardpoint the same way.
        const bool kept_hardpoint = keeps_hardpoint() && !state_.direct && !unit_.target_prepared;
        const bool held_target = !resolved_craft && target_id == state_.attack_target;
        const TargetHardpoint* aimed = nullptr;
        if (held_target && (state_.direct || unit_.target_prepared)) aimed = standing_hardpoint(*target, state_.attack_hardpoint);
        if (aimed == nullptr && !own_weapon && !resolved_craft && unit_.ship) {
            const auto [handed, handed_hardpoint] = handed_to(profile_.weapons[slot]);
            if (target_id == handed) aimed = surviving_hardpoint(*target, handed_hardpoint);
        }
        if (aimed == nullptr && own_weapon && held_target && kept_hardpoint)
            aimed = surviving_hardpoint(*target, state_.attack_hardpoint);
        if (aimed != nullptr) {
            if (facing_only) aim->hardpoint = aimed->hardpoint; // Keep the target reference, not its aim point.
            else aim = Aim{world_point(*target, aimed->position), aimed->hardpoint};
        }
        // T-09/T-10: the held hardpoint is replaced only through a formation (run()), never per shot.
        if (!aim && !resolved_craft && !(own_weapon && held_target && kept_hardpoint)) {
            // WWP-16/72: the hardpoint distance starts at the shooter's adjusted position.
            auto reference_point = unit_.position;
            reference_point.z = take(math::add(reference_point.z, profile_.ranged_target_z_adjust));
            const auto* chosen = own_weapon ? best_hardpoint(world_.table, &profile_, *target, unit_.position, unit_.priority_override)
                                            : nearest_hardpoint(*target, reference_point);
            if (chosen != nullptr) aim = Aim{world_point(*target, chosen->position), chosen->hardpoint};
            // AB-61: an ion shot at a hardpoint aims at it while it stands (else as above).
            if (ion && unit_.ion_target_hardpoint != no_hardpoint) {
                for (const auto& hardpoint : target->profile->hardpoints) {
                    if (hardpoint.hardpoint != unit_.ion_target_hardpoint || !hardpoint.targetable
                        || hardpoint_destroyed_on(*target, hardpoint.hardpoint)) {
                        continue;
                    }
                    aim = Aim{world_point(*target, hardpoint.position), hardpoint.hardpoint};
                }
            }
        }
        if (!aim && own_weapon) {
            // WWP-50: no hardpoint to aim at: a keyed draw over the target type's Target_Bones (at
            // their bind positions until animated poses exist), else the height-adjusted position
            // (WWP-72). There is no range test in the choice (WWP-43).
            if (!target->profile->target_bones.empty()) {
                const auto& aim_bones = target->profile->target_bones;
                const auto pick = random.uniform(0, static_cast<std::uint32_t>(aim_bones.size() - 1));
                aim = Aim{world_point(*target, aim_bones[pick]), no_hardpoint};
            } else {
                auto point = target->position;
                point.z = take(math::add(point.z, target->profile->ranged_target_z_adjust));
                aim = Aim{point, no_hardpoint};
            }
        }
        if (!aim) {
            aim = choose_aim(weapon, midpoint, *target, random, RangeMetric::spatial);
            if (!aim) return false;
        }
        // W-05 / WWP-21: planar aim distance includes the target's loaded soft radius.
        // LC-29: on land an object weapon has no range test of its own; its squad's reach admits the shot.
        const auto reach = take(math::add(this->fire_reach(weapon), target_soft_radius(world_.motion, *target)));
        if (own_weapon && world_.squad_reach && !planetary_target) {
            if (!in_squad_reach(*target, this->fire_reach(weapon), &weapon)) return false;
        } else if (own_weapon && !planetary_target) {
            // WWP-43, WDF-14/16: the targeting state admits the shot; the weapon tests no range to the craft it aims at.
            // An object turret's readiness above already is that state.
            if (!weapon.object_turret_required && !okay_to_attack(*held, this->fire_reach(weapon))) return false;
        } else if ((!planetary_target || unit_.barrage_point) && !within_range(midpoint, aim->point, reach, RangeMetric::planar)) {
            return false;
        }
        // WWP-20: the inclusive lower bound uses the pre-lead aim point, without target-radius padding.
        if (!own_weapon && weapon.min_range.raw() > 0
            && math::detail::compare(squared(midpoint, aim->point, RangeMetric::planar),
                squared({}, {weapon.min_range, {}, {}}, RangeMetric::planar)) < 0) return false;
        // WWP-47: the weapon takes its next muzzle and advances the index before the launch can fail
        // on its lead or cone (debug build), so a rejected shot still uses its muzzle up.
        if (muzzled) state_.weapons[slot].next_muzzle = static_cast<std::uint32_t>((muzzle_index + 1) % muzzles.size());
        auto origin = muzzled ? muzzles[muzzle_index] : bone_a;
        const bool random_box = !own_weapon && has_fire_b && weapon.randomize_between_fire_bones;
        if (!muzzled && has_fire_b && !random_box && random.uniform(0, 99) >= 50U) origin = bone_b;
        if (!weapon.requires_manual_target && weapon.manual_turret && assignment)
            origin = hardpoint_turret_position(weapon, *assignment, origin);
        if (muzzled && state_.weapons[slot].turret) origin = object_turret_muzzle(weapon, *state_.weapons[slot].turret, origin);
        auto muzzle = world_point(unit_, origin);
        if (random_box) {
            auto other = bone_b;
            if (!weapon.requires_manual_target && weapon.manual_turret && assignment)
                other = hardpoint_turret_position(weapon, *assignment, other);
            other = world_point(unit_, other);
            // WWP-22: three synchronized draws, even for equal bounds, after posing both
            // endpoints. Sampling before their world transform would rotate the box.
            const auto coordinate = [&](const math::Fixed a, const math::Fixed b) {
                constexpr std::uint32_t fraction_max = 32767; // WWP-22: inclusive 15-bit fraction
                const auto fraction = take(math::Fixed::from_ratio(random.uniform(0, fraction_max), fraction_max));
                const auto low = std::min(a, b);
                const auto span = take(math::subtract(std::max(a, b), low));
                return take(math::add(low, take(math::multiply(span, fraction))));
            };
            muzzle.x = coordinate(muzzle.x, other.x);
            muzzle.y = coordinate(muzzle.y, other.y);
            muzzle.z = coordinate(muzzle.z, other.z);
        }
        // WPJ-43: the arc is solved for the target's own height-adjusted position, before lead and scatter and before
        // any of their draws. Without one the weapon does not fire.
        std::optional<GrenadeLob> lob;
        if (is_grenade(weapon)) {
            lob = grenade_lob(*weapon.shot->flight, weapon.shot->speed, muzzle, adjusted_target(*target));
            if (!lob) return false;
        }
        // WPJ-19: a bomb is released along its carrier's own facing, whatever its target; no cone refuses it.
        const bool straight_ahead = facing_only
            || (weapon.shot && weapon.shot->flight && weapon.shot->flight->kind == FlightKind::falling_bomb);
        // WWP-53: the object weapon's cone is tested at its muzzle; the range above stays the unit's.
        const auto cone_origin = muzzled ? muzzle : midpoint;
        // W-10, W-11: the shot leads the target; the weapon must point at the led point.
        const auto led = straight_ahead ? std::optional{aim->point} : lead(weapon, *target, aim->point, muzzle);
        if (!led) return false;
        math::Vec3 scattered{};
        if (straight_ahead) {
            scattered = *led; // OW-04: no intercept, inaccuracy draws or cone rejection.
        } else if (weapon.hardpoint == object_weapon) {
            // DG-24, W-09: the object weapon scatters by the spatial distance from its muzzle to
            // the led point, and its cone is tested on the scattered point.
            const auto spatial = take(math::length(math::Vec3{take(math::subtract(led->x, muzzle.x)),
                take(math::subtract(led->y, muzzle.y)), take(math::subtract(led->z, muzzle.z))}));
            scattered = scatter(weapon, spatial, *target, *led, random);
            if (!pointable(weapon, cone_origin, scattered)) return false;
        } else {
            if (!pointable(weapon, midpoint, *led)) return false;
            const auto planar = take(math::length(math::Vec2{
                take(math::subtract(aim->point.x, midpoint.x)), take(math::subtract(aim->point.y, midpoint.y))}));
            scattered = scatter(weapon, planar, *target, *led, random);
        }
        events_.push_back(CombatEvent{world_.frame, CombatEventKind::weapon_fired, unit_.id, weapon.hardpoint,
            target->id, aim->hardpoint, muzzle, scattered,
            (ion ? (unit_.lucky_held ? fired_lucky_shot : fired_ability_shot)
                 : barrage ? fired_barrage_shot : firepower ? fired_maximum_firepower_shot : alternate ? fired_ability_shot : 0U) | (charged ? fired_charged_shot : 0U)});
        if (muzzled) events_.back().presentation_muzzle = static_cast<std::uint32_t>(muzzle_index);
        events_.back().facing_only = facing_only;
        if (straight_ahead) {
            events_.back().launch = take(math::normalize(take(math::transform_vector(unit_.transform,
                math::Vec3{math::Fixed::from_raw(one_raw), {}, {}}))));
        }
        // RFL-15: a ROCKET (on land an MPTL_ROCKET too) is created facing its firing bone's x axis (the muzzle bone, else the fire
        // bone, posed with its turret), else the unit's facing; the aim stays the scattered point.
        if (weapon.shot && weapon.shot->flight && is_rocket(weapon.shot->flight->kind)) {
            math::Vec3 axis{math::Fixed::from_raw(one_raw), {}, {}};
            if (muzzled) {
                const auto& axes = bones && !bones->muzzle_axes.empty() ? bones->muzzle_axes : weapon.muzzle_axes;
                if (muzzle_index < axes.size() && axes[muzzle_index] != math::Vec3{}) {
                    axis = axes[muzzle_index];
                    if (state_.weapons[slot].turret) axis = object_turret_muzzle(weapon, *state_.weapons[slot].turret, axis, true);
                }
            } else if (!host_origin && weapon.fire_axes) {
                axis = (*weapon.fire_axes)[0];
                if (!weapon.requires_manual_target && weapon.manual_turret && assignment)
                    axis = hardpoint_turret_position(weapon, *assignment, axis, true);
            }
            events_.back().launch = take(math::normalize(take(math::transform_vector(unit_.transform, axis))));
        }
        if (lob) {
            // WPJ-43: yaw toward the scattered point, so scatter turns the shot but keeps its range. The launch carries the
            // velocity over Max_Speed.
            const auto x = take(math::subtract(scattered.x, muzzle.x)), y = take(math::subtract(scattered.y, muzzle.y));
            const auto planar = take(math::length(math::Vec2{x, y}));
            const auto share = take(math::divide(lob->speed, weapon.shot->speed));
            const auto along = take(math::multiply(share, lob->cosine));
            const auto part = [&](const math::Fixed side) { return take(math::multiply(take(math::divide(side, planar)), along)); };
            events_.back().launch = planar.raw() == 0 ? math::Vec3{along, {}, take(math::multiply(share, lob->sine))}
                : math::Vec3{part(x), part(y), take(math::multiply(share, lob->sine))};
        }
        // HPT-04: keep the last fired reference independently of the directed/opportunity target.
        if (!weapon.requires_manual_target && state_.weapons[slot].manual)
            state_.weapons[slot].manual->target = target->id;
        // FS-35: spend inside creation, so the next hardpoint can read ordinary state at zero.
        if (charged) --charged_blast_->shots_remaining;
        // MS-03: the scatter off the led point, taken into the target's frame for a homing
        // projectile to keep.
        const math::Vec3 off{take(math::subtract(scattered.x, led->x)),
            take(math::subtract(scattered.y, led->y)), take(math::subtract(scattered.z, led->z))};
        const auto& m = target->transform.rows;
        const auto column = [&](const std::size_t j) {
            return take(math::add(take(math::add(take(math::multiply(m[0][j], off.x)), take(math::multiply(m[1][j], off.y)))),
                take(math::multiply(m[2][j], off.z))));
        };
        aim_offsets_.push_back(math::Vec3{column(0), column(1), column(2)});
        // W-06: a hardpoint spends its pulse with the shot; the object weapon only the first of a
        // burst, whose later pulses it spends before it tries them (W-06a, service_weapon).
        auto& state = state_.weapons[slot];
        if (weapon.hardpoint != object_weapon || !burst_begun) spend_pulse(weapon, state, random);
        return true;
    }

bool UnitCombat::okay_to_attack(const CombatUnit& held, const math::Fixed distance) {
    // A hardpoint the destination names is the point itself (AT-10): an ion shot's (AB-61), an order's, or the one the
    // squadron's formation attacks (WSQ-41). Else the held object's own position and extent count: a squadron's container,
    // whichever craft the shot resolves to.
    const TargetHardpoint* hardpoint = nullptr;
    if (unit_.ion_held && held.id == unit_.ion_target) hardpoint = standing_hardpoint(held, unit_.ion_target_hardpoint);
    if (hardpoint == nullptr && state_.direct && held.id == state_.attack_target) {
        hardpoint = standing_hardpoint(held, state_.attack_hardpoint);
        if (hardpoint == nullptr) hardpoint = standing_hardpoint(held, unit_.formation_hardpoint);
    }
    const auto point = hardpoint != nullptr ? world_point(held, hardpoint->position) : held.position;
    if (profile_.min_attack_distance.raw() > 0 && within_range(unit_.position, point,
            math::Fixed::from_raw(profile_.min_attack_distance.raw() - 1), RangeMetric::planar)) return false;
    const auto reach = take(target_attack_distance(world_.motion, held, unit_.position, distance, hardpoint != nullptr));
    return within_range(unit_.position, point, reach, RangeMetric::planar);
}

math::Fixed UnitCombat::fire_reach(const WeaponProfile& weapon) {
    if (weapon.hardpoint == object_weapon) {
        // WFR-01: the object weapon reaches the targeting range: its distance x (1 + the fire-range bonus).
        const auto base = unit_.ability_attack_range.value_or(weapon.range);
        if (unit_.range_bonus.raw() == one_raw) return base;
        return take(math::multiply(base, unit_.range_bonus), base);
    }
    if (unit_.fire_range.raw() == one_raw) return weapon.range;
    return take(math::multiply(weapon.range, unit_.fire_range), weapon.range);
}

math::Fixed UnitCombat::delay_factor(const WeaponProfile& weapon) const noexcept {
    // WAB-81 (#7940): the hardpoint's multiplier for the unit's first listed ability (if on) x the unit's weapon
    // delay multiplier x its multiplier for the second (if on). An object weapon reads only the unit-level one.
    if (weapon.hardpoint == object_weapon) return unit_.weapon_delay;
    const auto first = weapon.mode_delay(unit_.mode_ability[0]);
    const auto second = weapon.mode_delay(unit_.mode_ability[1]);
    if (first.raw() == one_raw && second.raw() == one_raw) return unit_.weapon_delay;
    // WAB-65/66: every factor is validated up to max_ability_value_raw; the wide, checked products keep the exact
    // half-away rounding and saturate when limit-sized factors leave Q24 (the frame scaling saturates too).
    const auto times = [](const math::Fixed left, const math::Fixed right) {
        const auto product = ability_product(left, right);
        return product ? product.value() : math::Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
    };
    return times(times(first, unit_.weapon_delay), second);
}

void UnitCombat::spend_pulse(const WeaponProfile& weapon, WeaponState& state, CombatRandom& random) {
        if (state.pulses_left != 0) --state.pulses_left;
        // IS-06: an ion stun's fire rate lengthens a hardpoint's recharge and gaps and shortens its
        // next burst; 1 without a stun changes nothing.
        const bool stunned = weapon.hardpoint != object_weapon && unit_.fire_rate.raw() != math::Fixed::scale;
        const auto object_rate = unit_.object_fire_rate;
        if (state.pulses_left == 0) {
            const auto hundredths = random.uniform(weapon.min_recharge_hundredths, weapon.max_recharge_hundredths);
            auto frames = hundredths * logical_frames_per_second / 100U;
            if (weapon.hardpoint == object_weapon) frames += random.uniform(0, object_recharge_jitter_frames);
            state.countdown = scaled_weapon_delay(frames, delay_factor(weapon), true);
            state.pulses_left = weapon.pulse_count;
            // WAD-38: object weapons divide the full recharge by the mode's rate and
            // truncate the refilled pulse count; their jitter is drawn before scaling.
            if (weapon.hardpoint == object_weapon && object_rate.raw() != math::Fixed::scale) {
                state.countdown = object_rate.raw() > 0
                    ? saturate_u32(static_cast<std::int64_t>(state.countdown) * one_raw / object_rate.raw()) : 0;
                state.pulses_left = scaled_pulses(weapon.pulse_count, std::max<std::int64_t>(0, object_rate.raw()));
            }
            if (stunned) {
                state.countdown = fire_rate_recharge(state.countdown, unit_.fire_rate);
                state.pulses_left = fire_rate_pulses(weapon.pulse_count, unit_.fire_rate);
            }
        } else {
            state.countdown = scaled_weapon_delay(weapon.pulse_delay_frames, delay_factor(weapon), false);
            if (weapon.hardpoint == object_weapon && object_rate.raw() != math::Fixed::scale) {
                state.countdown = object_rate.raw() > 0
                    ? saturate_u32(static_cast<std::int64_t>(state.countdown) * one_raw / object_rate.raw()) : 0;
                if (object_rate.raw() <= 0) state.pulses_left = 0;
            }
            if (stunned) {
                state.countdown = fire_rate_gap(state.countdown, unit_.fire_rate);
                if (unit_.fire_rate.raw() <= 0) state.pulses_left = 0;
            }
        }
    }

void UnitCombat::service_weapon(const std::uint32_t slot) {
        const auto& weapon = profile_.weapons[slot];
        auto& state = state_.weapons[slot];
        // A target that has left the session is dropped at once, whatever the countdown.
        if (state.opportunity.target != invalid_entity_id && world_.find(state.opportunity.target) == nullptr) {
            state.opportunity.target = invalid_entity_id;
        }
        // MC-03: object detachment clears the request independently of weapon readiness.
        if (state.manual && state.manual->target != invalid_entity_id && world_.find(state.manual->target) == nullptr) {
            state.manual->target = invalid_entity_id;
            state.manual->requesting_player = 0;
            state.manual->assigned_frame = 0;
        }
        // MC-06: mechanical service is independent of the weapon's firing disable gates.
        if (weapon.requires_manual_target && state.manual && weapon.manual_turret && !hardpoint_destroyed_on(unit_, weapon.hardpoint)) {
            manual_turret(weapon, *state.manual);
        }
        // FS-12 / FC-10: a closed mount gets neither a refire visit nor an opportunity scan.
        if (weapon.hardpoint != object_weapon && !unit_.deployment_allows(weapon)) {
            state.opportunity.target = invalid_entity_id;
            return;
        }
        if (!weapon_up(weapon)) return;
        if (state.countdown != 0) {
            --state.countdown;
            if (state.countdown != 0) return;
        }
        // The turret's aim gate in attempt() decides each pulse separately.
        // If the hull turns past lock, later pulses still spend their own
        // intervals and recharge is drawn on the actual last pulse.
        if (unit_.barrage_turning && !(unit_.barrage_pivot && weapon.hardpoint == object_weapon
                && weapon.object_turret_required && weapon.object_turret)) return;
        CombatRandom random(world_.seed, world_.frame, unit_.id, slot);
        if (weapon.requires_manual_target) {
            if (!state.manual || state.manual->target == invalid_entity_id) return;
            auto& manual = *state.manual;
            const auto* target = world_.find(manual.target);
            if (target == nullptr) return;
            // WAD-39: state eligibility owns the timeout. Range, fog and cone are later
            // attempt gates and cannot manufacture timeout feedback.
            const bool eligible = weapon.fires_in_mode(unit_.rocket_attack) && unit_.mode_allows(weapon)
                && target->profile != nullptr && !restricted(weapon, *target)
                && (target->durability == nullptr || target->durability->hull.raw() > 0);
            if (!eligible) {
                if (world_.frame > manual.assigned_frame && world_.frame - manual.assigned_frame > 300) {
                    manual_feedback_.push_back({manual.requesting_player, weapon.hardpoint});
                    manual.target = invalid_entity_id;
                    manual.requesting_player = 0;
                    manual.assigned_frame = 0;
                }
                return;
            }
            const auto requesting_player = manual.requesting_player;
            if (attempt(slot, manual.target, random)) {
                if (state.pulses_left == weapon.pulse_count) {
                    manual_fired_.push_back({requesting_player, weapon.manual_cooldown_frames});
                }
                manual.target = invalid_entity_id;
                manual.requesting_player = 0;
                manual.assigned_frame = 0;
            }
            return;
        }
        // W-06a: once its burst has begun, the object weapon spends each later pulse when its
        // countdown runs out, before it looks for a target, whether or not the shot then fires.
        const bool burst_begun = weapon.hardpoint == object_weapon && state.pulses_left != weapon.pulse_count;
        if (burst_begun) spend_pulse(weapon, state, random);
        // FT-07: an idle squadron craft holds fire; its countdowns keep running.
        if (unit_.squadron_idle || !unit_.deployment_allows(weapon)) return;
        if (unit_.body_holds_fire && weapon.hardpoint == object_weapon) return; // LC-31: a begun burst still runs out
        if (weapon.hardpoint == object_weapon) {
            // The unit's own weapon fires at its ship-level target. EN-05: a shot that costs
            // energy waits, with its countdown at zero and its burst unspent, until the pool holds
            // the cost; a unit without a pool never fires it.
            if (!unit_.barrage_point && state_.attack_target == invalid_entity_id) return;
            // WAD-38/EN-05: energy admission uses the projectile selected for this target.
            const auto* lucky = unit_.lucky_held && unit_.ion_armed ? &lucky_shot(weapon, unit_.lucky_holder_type) : nullptr;
            const auto& selected = lucky && lucky->has_value() ? *lucky : !unit_.ion_held && (unit_.barrage_point
                    || (unit_.barrage_target != invalid_entity_id && state_.attack_target == unit_.barrage_target))
                ? weapon.barrage_shot
                : !unit_.ion_held && state_.attack_target == unit_.maximum_firepower_target && weapon.maximum_firepower_shot
                    ? weapon.maximum_firepower_shot : unit_.alternate_projectile ? weapon.ability_shot : weapon.shot;
            const auto cost = selected ? selected->energy_per_shot : math::Fixed{};
            if (cost.raw() > 0) {
                if (world_.damage == nullptr || unit_.durability_profile == nullptr || unit_.durability == nullptr) return;
                auto pool = *unit_.durability;
                pool.energy = math::Fixed::from_raw(pool.energy.raw() - energy_spent_.raw());
                if (!draw_energy(*unit_.durability_profile, *world_.damage, pool, cost)) return;
            }
            const auto victim = unit_.barrage_point ? invalid_entity_id : state_.attack_target;
            if (attempt(slot, victim, random, burst_begun, unit_.barrage_point)) {
                energy_spent_ = math::Fixed::from_raw(energy_spent_.raw() + cost.raw());
            }
            return;
        }
        if (unit_.barrage_point) {
            attempt(slot, invalid_entity_id, random, burst_begun, unit_.barrage_point);
            return;
        }
        // WSQ-47: the team setter also hands an autonomous target to its members' hardpoints.
        // Ordinary ships retain their player-order gate.
        // WWP-05/FD-06: clearing a dead ordered target in ship targeting must
        // not turn this hardpoint's death-frame service into idle opportunity fire.
        const auto held = unit_.combat->attack_target;
        if ((unit_.combat->direct || unit_.target_prepared) && held != invalid_entity_id) {
            const auto* previous = world_.find(held);
            if (previous == nullptr || (previous->durability && previous->durability->hull.raw() <= 0)) return;
        }
        // R-01: an AI owner's quick-recharge hardpoint counts both flags as on.
        const bool forced = weapon.ai_opportunity_forced && unit_.ai_owned;
        auto attack = state_.direct || unit_.target_prepared ? state_.attack_target : invalid_entity_id;
        // T-10: a ship's weapon hardpoint holds the target its ship handed it (A-02: an attack order's, for a
        // hardpoint without opportunity fire while targeting). It fires at it while that is its formation's
        // attack target, or regardless when it may fire when idle; otherwise it holds fire.
        if (const auto handed = handed_to(weapon).first; attack == invalid_entity_id && unit_.ship && handed != invalid_entity_id) {
            const bool formation_target = unit_.ship_formation
                && (handed == state_.attack_target || handed == unit_.order_target);
            if (!formation_target && !weapon.opportunity_when_idle && !forced) return;
            attack = handed;
        }
        if (attack != invalid_entity_id) {
            const auto* target = world_.resolve_target(world_.find(attack), unit_.position);
            if (target == nullptr || restricted(weapon, *target)) return;
        }
        if (attack == invalid_entity_id && !weapon.opportunity_when_idle && !forced) return;
        if (attack != invalid_entity_id && attempt(slot, attack, random)) return;
        if (attack != invalid_entity_id && !weapon.opportunity_when_targeting && !forced) return;
        Opportunity opportunity(*this, slot, random);
        OpportunityGates gates;
        gates.parent_suppressed = unit_.stealth_on || unit_.opportunity_fire_prevented; // R-05, WST-10, POF-02
        const auto outcome = service_opportunity(world_.frame, gates, state.opportunity, opportunity);
        if (outcome.acquired) {
            // The acquisition event goes before the shot that confirmed it.
            events_.insert(events_.end() - 1, CombatEvent{world_.frame, CombatEventKind::target_acquired, unit_.id,
                weapon.hardpoint, state.opportunity.target, no_hardpoint, {}, {}});
        }
    }

} // namespace combat_detail
} // namespace detail
} // namespace eawr::sim::tactical
