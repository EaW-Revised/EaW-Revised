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

// The event is also the immutable selection used when launching after the fire phase.
ProjectileProfileKind fired_projectile_kind(const std::uint32_t outcome) noexcept {
    if (outcome & fired_lucky_shot) return ProjectileProfileKind::lucky_shot;
    if (outcome & fired_ability_shot) return ProjectileProfileKind::ability;
    if (outcome & fired_barrage_shot) return ProjectileProfileKind::barrage;
    if (outcome & fired_maximum_firepower_shot) return ProjectileProfileKind::maximum_firepower;
    if (outcome & fired_charged_shot) return ProjectileProfileKind::charged_blast;
    return ProjectileProfileKind::ordinary;
}

const std::optional<ShotProfile>& fired_projectile(const WeaponProfile& weapon, const ProjectileProfileKind kind,
    const TypeId holder) noexcept {
    if (kind == ProjectileProfileKind::lucky_shot) return lucky_shot(weapon, holder);
    if (kind == ProjectileProfileKind::ability) return weapon.ability_shot;
    if (kind == ProjectileProfileKind::barrage) return weapon.barrage_shot;
    if (kind == ProjectileProfileKind::maximum_firepower) return weapon.maximum_firepower_shot;
    if (kind == ProjectileProfileKind::charged_blast && weapon.charged_shot) return weapon.charged_shot;
    return weapon.shot;
}

namespace {
// WDP-09: the projectile slot picks the marker even if an ability overrides
// the payload. A single projectile cycles its markers independently.
ActiveWeapon select_weapon(const CombatProfile& profile, const WeaponProfile& weapon, const bool alternate,
    const std::uint32_t override_flags = 0, const TypeId holder = {}, const WeaponBonePose* bones = nullptr,
    const std::uint32_t next = 0, const bool garrison = false) noexcept {
    ActiveWeapon gun;
    const bool body = weapon.hardpoint == object_weapon;
    gun.weapon = &weapon;
    gun.outcome = body && alternate && !override_flags ? fired_ability_shot : override_flags;
    const auto& shot = fired_projectile(weapon, fired_projectile_kind(gun.outcome), holder);
    gun.shot = shot ? &*shot : nullptr;
    // WAD-31: a missing override or SPECIAL shot cannot produce an event.
    gun.available = shot || (!weapon.special && !gun.outcome);
    gun.range = weapon.range;
    gun.scatter_range = weapon.range;
    gun.bones = bones;
    if (body && !garrison) gun.muzzles = bones ? bones->muzzles : weapon.muzzles;
    if (!gun.muzzles.empty()) {
        gun.ordinal = next % gun.muzzles.size();
        gun.marker = profile.projectile_selects_muzzle && gun.muzzles.size() > 1
            ? static_cast<std::size_t>(alternate) : gun.ordinal;
    }
    return gun;
}
} // namespace

ActiveWeapon body_weapon(const CombatProfile* attacker, const bool alternate) noexcept {
    if (attacker) {
        for (const auto& weapon : attacker->weapons)
            if (weapon.hardpoint == object_weapon) return select_weapon(*attacker, weapon, alternate);
    }
    return {};
}

namespace combat_detail {

UnitCombat::UnitCombat(const CombatWorld& world, const CombatUnit& unit)
        : world_(world), unit_(unit), profile_(*unit.profile), state_(*unit.combat), charged_blast_(unit.charged_blast) {
    if (!unit_.weapon_clock || !profile_.land_rig.data || profile_.land_rig.data->turret == LandWeaponAnimation::absent) return;
    // Match the object turret published in the snapshot, once per owner.
    for (std::size_t i = 0; i < state_.weapons.size() && i < profile_.weapons.size(); ++i)
        if (state_.weapons[i].turret && profile_.weapons[i].object_turret) owner_turret_slot_ = i;
}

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
            // The object turret can move between target selection and weapon service.
            socket_slot_ = object_weapon;
        }
        // OR-23: an ordered hardpoint lasts while the order's target stands and so does it; then
        // the unit goes back to picking the target's nearest hardpoint (OR-24). WSQ-65: a squadron
        // craft's held hardpoint lasts the same way.
        // T-09/T-10: an object without a locomotor, or a ship, keeps the hardpoint it took with its
        // scanned target until it is destroyed.
        if (state_.attack_hardpoint != no_hardpoint) {
            const bool kept = keeps_hardpoint() && !state_.direct && !unit_.target_prepared;
            const auto* ordered = (state_.direct || unit_.target_prepared || kept) && state_.attack_target != invalid_entity_id
                ? resolved_from_hull(state_.attack_target)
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

math::Vec3 UnitCombat::land_bank(math::Vec3 point) {
    if (unit_.weapon_clock->roll != math::Fixed{}) {
        const auto trig = math::sin_cos_turn(math::Fixed::from_raw(unit_.weapon_clock->roll.raw() / 360));
        const auto y = take(math::subtract(take(math::multiply(point.y, trig.cosine)),
            take(math::multiply(point.z, trig.sine))));
        point.z = take(math::add(take(math::multiply(point.y, trig.sine)), take(math::multiply(point.z, trig.cosine))));
        point.y = y;
    }
    return point;
}

// Sample the same clip, transition and firing layer for a marker and for an
// attached model's coordinate frame. Visit only ancestors of the selected joint.
template<class Apply>
bool UnitCombat::land_chain(std::uint32_t joint, const Apply& apply) {
    using Rig = LandWeaponAnimation;
    using math::Fixed;
    using math::Vec3;
    const auto& rig = *profile_.land_rig.data;
    const auto& clock = *unit_.weapon_clock;
    const bool deployed = unit_.fire_form == CombatUnit::FireForm::deployed;
    const auto& clip = deployed ? rig.clips[Rig::deploy] : rig.sequence(clock.clip, clock.variant);
    if (!clip.frames && (deployed || rig.local_bind.empty())) return false;
    auto cursor_at_shot = clock.cursor;
    if (clip.frames && (deployed || clock.clip == Rig::start || clock.clip >= Rig::left_begin
            || (clock.clip >= Rig::stop1 && clock.clip <= Rig::stop4))) {
        const auto end = Fixed::from_integer(clip.frames - 1U).value();
        cursor_at_shot = deployed ? end : std::min(cursor_at_shot, end);
    }
    const auto one = Fixed::from_raw(one_raw);
    const auto mul = [&](Fixed a, Fixed b) { return take(math::multiply(a, b)); };
    const auto mix = [&](const Rig::Key& a, const Rig::Key& b, Fixed weight) {
        const auto lerp = [&](Fixed x, Fixed y) {
            return take(math::add(x, mul(weight, take(math::subtract(y, x)))));
        };
        const auto vec = [&](Vec3 x, Vec3 y) { return Vec3{lerp(x.x, y.x), lerp(x.y, y.y), lerp(x.z, y.z)}; };
        const bool flip = take(math::dot(a.rotation, b.rotation)).raw() < 0;
        const auto q = [&](Fixed x, Fixed y) { return lerp(x, flip ? Fixed::from_raw(-y.raw()) : y); };
        const auto& x = a.rotation;
        const auto& y = b.rotation;
        return Rig::Key{vec(a.translation, b.translation), vec(a.scale, b.scale),
            take(math::normalize(math::Quat{q(x.x,y.x), q(x.y,y.y), q(x.z,y.z), q(x.w,y.w)}))};
    };
    const auto sample = [&](const Rig::Sequence& seq, std::uint32_t bone, Fixed cursor) {
        const auto& keys = seq.tracks[bone].keys;
        if (keys.size() == 1) return keys.front();
        const auto frame = static_cast<std::size_t>(cursor.floor_to_integer()) % keys.size();
        const auto weight = Fixed::from_raw(cursor.raw() % one_raw);
        return weight == Fixed{} ? keys[frame] : mix(keys[frame], keys[(frame + 1) % keys.size()], weight);
    };
    const auto& layer = rig.sequence(Rig::attack, clock.variant);
    const auto elapsed = clock.last_shot && world_.frame >= clock.last_shot ? world_.frame - clock.last_shot + 1
        : std::numeric_limits<std::uint64_t>::max();
    const auto step = static_cast<std::uint64_t>(layer.fps.raw() / (logical_frames_per_second / 3U));
    const auto duration = static_cast<std::uint64_t>(layer.frames ? layer.frames - 1U : 0U) * one_raw;
    const bool overlay = rig.overlay && duration && step && elapsed <= (duration - 1) / step;
    std::size_t remaining = rig.parents.size();
    const auto& prior_clip = rig.sequence(clock.outgoing, clock.prior_variant);
    const auto available = [](const Rig::Sequence& sequence, std::uint32_t bone) {
        return bone < sequence.tracks.size() && !sequence.tracks[bone].keys.empty();
    };
    for (; joint != Rig::absent; joint = rig.parents[joint]) {
        if (!remaining-- || joint >= rig.parents.size() || (overlay && !available(layer, joint))) return false;
        Rig::Key key;
        if (overlay && !layer.tracks[joint].base) {
            key = sample(layer, joint, Fixed::from_raw(static_cast<std::int64_t>(elapsed * step)));
        } else if (!clip.frames && joint < rig.local_bind.size()) {
            apply(joint, rig.local_bind[joint], Vec3{one, one, one});
            continue;
        } else {
            if (!available(clip, joint)) return false;
            key = sample(clip, joint, cursor_at_shot);
            if (!deployed && clock.blend > Fixed{} && prior_clip.frames) {
                if (!available(prior_clip, joint)) return false;
                key = mix(key, sample(prior_clip, joint, clock.prior), clock.blend);
            }
        }
        apply(joint, take(math::to_matrix(key.rotation, key.translation)), key.scale);
    }
    return true;
}

// HPT-07: the child owns its own gun angles. Only the owner's turret can
// rotate the socket, and only if its joints occur on this socket's path.
const math::Mat3x4* UnitCombat::land_socket(const WeaponProfile& weapon) {
    using Rig = LandWeaponAnimation;
    using math::Fixed;
    if (!unit_.weapon_clock || !profile_.land_rig.data) return nullptr;
    const auto& rig = *profile_.land_rig.data;
    const auto slot = weapon.hardpoint;
    if (slot >= rig.mounts.size() || rig.mounts[slot].socket == Rig::absent || rig.scale <= Fixed{}) return nullptr;
    if (socket_slot_ == slot) return &socket_frame_;
    Fixed yaw{}, pitch{};
    if (owner_turret_slot_) {
        const auto i = *owner_turret_slot_;
        const auto& pose = *state_.weapons[i].turret;
        yaw = pose.yaw;
        if (!object_turret(profile_.weapons[i]).xy_only) pitch = pose.pitch;
    }
    auto frame = math::identity_matrix();
    const auto rotate = [&](Fixed angle, bool vertical) {
        if (angle == Fixed{}) return;
        const auto trig = math::sin_cos_turn(Fixed::from_raw(angle.raw() / 360));
        auto rotation = math::identity_matrix();
        const auto other = vertical ? 2U : 1U;
        rotation.rows[0][0] = rotation.rows[other][other] = trig.cosine;
        rotation.rows[0][other] = vertical ? trig.sine : take(math::subtract({}, trig.sine));
        rotation.rows[other][0] = vertical ? take(math::subtract({}, trig.sine)) : trig.sine;
        frame = take(math::compose(rotation, frame));
    };
    const auto elevate = rig.barrel == Rig::absent ? rig.turret : rig.barrel;
    const auto apply = [&](std::uint32_t joint, math::Mat3x4 local, math::Vec3 scale) {
        if (joint == elevate) rotate(pitch, true);
        if (joint == rig.turret) rotate(yaw, false);
        for (auto& row : local.rows) {
            row[0] = take(math::multiply(row[0], scale.x));
            row[1] = take(math::multiply(row[1], scale.y));
            row[2] = take(math::multiply(row[2], scale.z));
        }
        frame = take(math::compose(local, frame));
    };
    if (!land_chain(rig.mounts[slot].socket, apply)) return nullptr;
    socket_frame_ = take(math::compose(rig.root, frame));
    socket_slot_ = slot;
    return &socket_frame_;
}

math::Vec3 UnitCombat::land_attachment_point(const WeaponProfile& weapon, math::Vec3 point, const bool direction) {
    using math::Fixed;
    using math::Vec3;
    const auto* frame = land_socket(weapon);
    if (!frame) return unit_.weapon_clock ? land_bank(point) : point;
    // Undo the bind socket once. The input may already include child yaw and pitch.
    const auto& rig = *profile_.land_rig.data;
    const auto& m = rig.mounts[weapon.hardpoint].bind.rows;
    const auto local = [&](Fixed v, std::size_t row) {
        return direction ? v : take(math::subtract(take(math::divide(v, rig.scale)), m[row][3]));
    };
    const Vec3 delta{local(point.y, 0), local(take(math::subtract({}, point.x)), 1), local(point.z, 2)};
    const auto project = [&](std::size_t col) {
        const Vec3 axis{m[0][col], m[1][col], m[2][col]};
        return take(math::divide(take(math::dot(axis, delta)), take(math::dot(axis, axis))));
    };
    const Vec3 offset{project(0), project(1), project(2)};
    const auto v = take(direction ? math::transform_vector(*frame, offset) : math::transform_point(*frame, offset));
    return land_model_point(v, direction);
}

math::Vec3 UnitCombat::land_model_point(const math::Vec3 v, const bool direction) {
    const auto scale = direction ? math::Fixed::from_raw(one_raw) : profile_.land_rig.data->scale;
    const math::Vec3 placed{take(math::multiply(take(math::subtract({}, v.y)), scale)),
        take(math::multiply(v.x, scale)), take(math::multiply(v.z, scale))};
    return land_bank(direction ? take(math::normalize(placed)) : placed);
}

// Evaluate just the selected chain. A turret's extra rotation acts in the local
// joint before the clip's parent transforms, including a moving chassis.
math::Vec3 UnitCombat::land_weapon_point(const WeaponProfile& weapon, const std::size_t muzzle,
    const bool second, const math::Vec3 fallback, const math::Fixed yaw, const math::Fixed pitch, const bool direction) {
    using Rig = LandWeaponAnimation;
    using math::Fixed;
    using math::Vec3;
    if (!unit_.weapon_clock) return fallback;
    if (!profile_.land_rig.data) return land_bank(fallback);
    const auto& rig = *profile_.land_rig.data;
    const auto one = Fixed::from_raw(one_raw);
    const auto mul = [&](Fixed a, Fixed b) { return take(math::multiply(a, b)); };
    const auto apply = [&](const math::Mat3x4& frame, Vec3 v) {
        return take(direction ? math::transform_vector(frame, v) : math::transform_point(frame, v));
    };
    const std::array<Vec3, 3> basis{Vec3{one, {}, {}}, Vec3{{}, one, {}}, Vec3{{}, {}, one}};
    auto point = direction ? basis[0] : Vec3{};
    auto joint = Rig::absent, turn = rig.turret, elevate = rig.barrel;
    if (weapon.hardpoint == object_weapon) {
        if (muzzle >= rig.muzzles.size()) return land_bank(fallback);
        joint = rig.muzzles[muzzle];
        if (elevate == Rig::absent) elevate = turn;
    } else {
        if (weapon.hardpoint >= rig.mounts.size()) return land_bank(fallback);
        const auto& mount = rig.mounts[weapon.hardpoint];
        joint = second ? mount.b : mount.a;
        if (mount.socket != Rig::absent && (joint == Rig::absent || joint == mount.socket))
            return land_attachment_point(weapon, fallback, direction);
        turn = mount.yaw;
        elevate = mount.pitch;
    }
    if (joint == Rig::absent) return land_bank(fallback);
    const auto visit = [&](std::uint32_t bone, const math::Mat3x4& local, Vec3 scale) {
        if (bone == elevate) point = manual_rotate(point, {}, basis, pitch, true, direction);
        if (bone == turn) point = manual_rotate(point, {}, basis, yaw, false, direction);
        point = apply(local, {mul(point.x, scale.x), mul(point.y, scale.y), mul(point.z, scale.z)});
    };
    if (!land_chain(joint, visit)) return land_bank(fallback);
    return land_model_point(apply(rig.root, point), direction);
}

const WeaponBonePose* UnitCombat::posed_bones(const std::uint32_t slot) const noexcept {
    // WDP-07: a deployed land unit holds the last frame of its DEPLOY clip.
    if (unit_.fire_form == CombatUnit::FireForm::deployed && slot < profile_.weapons.size() && profile_.weapons[slot].deployed)
        return &*profile_.weapons[slot].deployed;
    if (!unit_.deploy_pose || unit_.profile == nullptr || !unit_.profile->deploy_poses) return nullptr;
    const auto* segment = deploy_pose_segment(*unit_.profile->deploy_poses, *unit_.deploy_pose, world_.frame);
    return segment != nullptr && slot < segment->weapons.size() ? &segment->weapons[slot] : nullptr;
}

// WDP-05/09. Resolve both ends before taking the midpoint. Scans never
// choose a barrel or sample the box between the ends.
UnitCombat::FirePoints UnitCombat::fire_points(const WeaponProfile& weapon,
    const WeaponBonePose* bones, const ManualWeaponState* pose) {
    if (weapon.hardpoint == object_weapon && unit_.fires_from_garrison) return {};
    FirePoints points;
    points.a = bones ? bones->fire_a : weapon.fire_a;
    points.b = bones ? bones->fire_b : weapon.fire_b;
    const bool turn = weapon.manual_turret && pose && !weapon.requires_manual_target;
    const auto endpoint = [&](math::Vec3 point, bool second) {
        if (turn) point = hardpoint_turret_position(weapon, *pose, point);
        if (weapon.hardpoint == object_weapon || !unit_.weapon_clock) return point;
        return land_weapon_point(weapon, 0, second, point,
            pose ? pose->yaw : math::Fixed{}, pose ? pose->pitch : math::Fixed{});
    };
    // Keep the original rounding order for an unanimated swivel.
    if (turn && !unit_.weapon_clock)
        points.middle = hardpoint_turret_position(weapon, *pose, local_midpoint(weapon.has_fire_b, points.a, points.b));
    points.a = endpoint(points.a, false);
    if (weapon.has_fire_b) points.b = endpoint(points.b, true);
    if (!turn || unit_.weapon_clock) points.middle = local_midpoint(weapon.has_fire_b, points.a, points.b);
    return points;
}

ActiveWeapon UnitCombat::active_weapon(const std::uint32_t slot, const EntityId target) {
    const auto& weapon = profile_.weapons[slot];
    // AB-66, WLK-02, WAD-35/38: preserve the priority of explicit overrides
    // and the independent charged-shot budget. No scan spends a shot.
    const bool charged = charged_blast_ && charged_blast_->shots_remaining != 0;
    const bool ion = unit_.ion_held && unit_.ion_armed
        && (unit_.lucky_held ? lucky_shot(weapon, unit_.lucky_holder_type) : weapon.ability_shot).has_value();
    std::uint32_t flags = charged ? fired_charged_shot : 0U;
    if (ion) flags |= unit_.lucky_held ? fired_lucky_shot : fired_ability_shot;
    else if (unit_.barrage_point || (target != invalid_entity_id && target == unit_.barrage_target))
        flags |= fired_barrage_shot;
    else if (target != invalid_entity_id && target == unit_.maximum_firepower_target && weapon.maximum_firepower_shot)
        flags |= fired_maximum_firepower_shot;
    const auto next = slot < state_.weapons.size() ? state_.weapons[slot].next_muzzle : 0U;
    auto gun = select_weapon(profile_, weapon, unit_.alternate_projectile, flags, unit_.lucky_holder_type,
        posed_bones(slot), next, unit_.fires_from_garrison);
    gun.ion = ion;
    gun.range = fire_reach(weapon);
    gun.scatter_range = weapon.hardpoint == object_weapon ? unit_.ability_attack_range.value_or(weapon.range) : gun.range;
    return gun;
}

// WWP-47/53, WDP-09: preview and launch use the same posed marker, with
// the caller supplying either the preview angles or the live turret angles.
math::Vec3 UnitCombat::object_origin(const ActiveWeapon& gun, const WeaponState::TurretState& pose) {
    if (gun.muzzles.empty()) return domain_ == BattleDomain::land ? body_origin() : unit_.position;
    const auto& weapon = *gun.weapon;
    const auto muzzle = object_turret_muzzle(weapon, pose, gun.muzzles[gun.marker]);
    const auto pitch = weapon.object_turret && !object_turret(weapon).xy_only ? pose.pitch : math::Fixed{};
    return world_point(unit_, land_weapon_point(weapon, gun.marker, false, muzzle, pose.yaw, pitch));
}

bool UnitCombat::attempt(const std::uint32_t slot, const EntityId target_id, CombatRandom& random,
    const bool burst_begun, const CombatUnit* planetary_target) {
        const auto& mode_weapon = profile_.weapons[slot];
        if (!unit_.deployment_allows(mode_weapon) || !mode_weapon.fires_in_mode(unit_.rocket_attack)) return false;
        if (!unit_.mode_allows(mode_weapon)) return false; // WAB-81 (#7940): entry 0, then entry 1
        if (!unit_.weapons_enabled) return false; // WR-44/46: covers direct/manual/burst fire too
        // WAD-34, FD-54: these gates read the budget after each earlier successful attempt.
        if (charged_blast_ && charged_blast_->charge_remaining != 0) return false;
        const auto gun = active_weapon(slot, target_id);
        if (!gun.available) return false;
        const bool charged = (gun.outcome & fired_charged_shot) != 0;
        if (charged && !mode_weapon.special) return false;
        const bool ion = gun.ion;
        if (unit_.ion_held && !ion) {
            // WLK-02: only a team hardpoint suppresses its ordinary fallback.
            const auto parent = world_.container_of(unit_.id);
            if (!unit_.lucky_held || (mode_weapon.hardpoint != object_weapon
                && parent != invalid_entity_id && parent != unit_.id)) return false;
        }
        // EN-05: check the selected shot before consuming a muzzle or any draws.
        const auto cost = mode_weapon.hardpoint == object_weapon && (!planetary_target || unit_.barrage_point)
            && gun.shot ? gun.shot->energy_per_shot : math::Fixed{};
        if (cost.raw() > 0) {
            if (world_.damage == nullptr || unit_.durability_profile == nullptr || unit_.durability == nullptr) return false;
            auto pool = *unit_.durability;
            pool.energy = math::Fixed::from_raw(pool.energy.raw() - energy_spent_.raw());
            if (!draw_energy(*unit_.durability_profile, *world_.damage, pool, cost)) return false;
        }
        const auto& authored = *gun.weapon;
        const auto& assignment = state_.weapons[slot].manual;
        std::optional<WeaponProfile> posed;
        if (authored.requires_manual_target && assignment && authored.manual_turret) {
            posed = manual_pose(authored, *assignment);
        }
        const auto& weapon = posed ? *posed : authored;
        const auto* bones = gun.bones;
        const auto& muzzles = gun.muzzles;
        // LG-MUZZLE: a garrison supplies the origin for an occupant's own gun until host gun bones are available.
        const bool host_origin = unit_.fires_from_garrison && weapon.hardpoint == object_weapon;
        const bool has_fire_b = weapon.has_fire_b && !host_origin;
        if (weapon.requires_manual_target && (!assignment || assignment->target != target_id)) return false;
        // WWP-49: only a parent with ordinary targeting substitutes its centre for the next
        // muzzle. A team's target metadata alone is not an ordinary combat binding.
        // A hardpoint weapon takes a random craft of the team each attempt (WWP-19).
        const bool own_weapon = weapon.hardpoint == object_weapon;
        const bool muzzled = !muzzles.empty();
        const auto muzzle_index = gun.marker;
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
        const auto points = fire_points(weapon, bones, assignment ? &*assignment : nullptr);
        const auto midpoint = world_point(unit_, points.middle);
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
        const auto reach = take(math::add(gun.range, target_soft_radius(world_.motion, *target)));
        if (own_weapon && world_.squad_reach && !planetary_target) {
            if (!in_squad_reach(*target, gun.range, gun)) return false;
        } else if (own_weapon && !planetary_target) {
            // WWP-43, WDF-14/16: the targeting state admits the shot; the weapon tests no range to the craft it aims at.
            // An object turret's readiness above already is that state.
            if (!weapon.object_turret_required && !okay_to_attack(*held, gun.range)) return false;
        } else if ((!planetary_target || unit_.barrage_point) && !within_range(midpoint, aim->point, reach, RangeMetric::planar)) {
            return false;
        }
        // WWP-20: the inclusive lower bound uses the pre-lead aim point, without target-radius padding.
        if (!own_weapon && weapon.min_range.raw() > 0
            && math::detail::compare(squared(midpoint, aim->point, RangeMetric::planar),
                squared({}, {weapon.min_range, {}, {}}, RangeMetric::planar)) < 0) return false;
        // WWP-47: the weapon takes its next muzzle and advances the index before the launch can fail
        // on its lead or cone (debug build), so a rejected shot still uses its muzzle up.
        if (muzzled) state_.weapons[slot].next_muzzle = static_cast<std::uint32_t>((gun.ordinal + 1) % muzzles.size());
        const bool random_box = !own_weapon && has_fire_b && weapon.randomize_between_fire_bones;
        const bool second = !muzzled && has_fire_b && !random_box && random.uniform(0, 99) >= 50U;
        const auto& turret = state_.weapons[slot].turret;
        auto muzzle = own_weapon && (muzzled || domain_ == BattleDomain::land)
            ? object_origin(gun, turret.value_or(WeaponState::TurretState{}))
            : world_point(unit_, second ? points.b : points.a);
        std::array<std::uint16_t, 3> box_draws{};
        if (random_box) {
            const auto other = world_point(unit_, points.b);
            // WWP-22: three synchronized draws, even for equal bounds, after posing both
            // endpoints. Sampling before their world transform would rotate the box.
            std::size_t component = 0;
            const auto coordinate = [&](const math::Fixed a, const math::Fixed b) {
                constexpr std::uint32_t fraction_max = 32767; // WWP-22: inclusive 15-bit fraction
                const auto draw = random.uniform(0, fraction_max);
                box_draws[component++] = static_cast<std::uint16_t>(draw);
                const auto fraction = take(math::Fixed::from_ratio(draw, fraction_max));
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
        if (gun.is_grenade()) {
            lob = gun.lob(muzzle, adjusted_target(*target));
            if (!lob) return false;
        }
        // WPJ-19: a bomb is released along its carrier's own facing, whatever its target; no cone refuses it.
        const bool straight_ahead = gun.straight_ahead();
        // W-10, W-11: the shot leads the target; the weapon must point at the led point.
        const auto led = straight_ahead ? std::optional{aim->point} : lead(gun, *target, aim->point, muzzle);
        if (!led) return false;
        math::Vec3 scattered{};
        if (straight_ahead) {
            scattered = *led; // OW-04: no intercept, inaccuracy draws or cone rejection.
        } else if (weapon.hardpoint == object_weapon) {
            // DG-24, W-09: the object weapon scatters by the spatial distance from its muzzle to
            // the led point, and its cone is tested on the scattered point.
            const auto spatial = take(math::length(math::Vec3{take(math::subtract(led->x, muzzle.x)),
                take(math::subtract(led->y, muzzle.y)), take(math::subtract(led->z, muzzle.z))}));
            scattered = scatter(gun, spatial, *target, *led, random);
            // WWP-53, WDP-09: the cone opens at the launch point even without a muzzle marker.
            if (!object_cone(gun, muzzle, scattered)) return false;
        } else {
            if (!pointable(weapon, midpoint, *led)) return false;
            const auto planar = take(math::length(math::Vec2{
                take(math::subtract(aim->point.x, midpoint.x)), take(math::subtract(aim->point.y, midpoint.y))}));
            scattered = scatter(gun, planar, *target, *led, random);
        }
        events_.push_back(CombatEvent{world_.frame, CombatEventKind::weapon_fired, unit_.id, weapon.hardpoint,
            target->id, aim->hardpoint, muzzle, scattered, gun.outcome});
        if (domain_ == BattleDomain::land && !own_weapon) {
            events_.back().presentation_b = second;
            if (random_box) events_.back().presentation_box = box_draws;
        }
        if (muzzled) events_.back().presentation_muzzle = static_cast<std::uint32_t>(muzzle_index);
        events_.back().facing_only = facing_only;
        if (straight_ahead) {
            events_.back().launch = take(math::normalize(take(math::transform_vector(unit_.transform,
                math::Vec3{math::Fixed::from_raw(one_raw), {}, {}}))));
        }
        // RFL-15: a ROCKET (on land an MPTL_ROCKET too) is created facing its firing bone's x axis (the muzzle bone, else the fire
        // bone, posed with its turret), else the unit's facing; the aim stays the scattered point.
        if (gun.shot && gun.shot->flight && is_rocket(gun.shot->flight->kind)) {
            math::Vec3 axis{math::Fixed::from_raw(one_raw), {}, {}};
            if (muzzled) {
                const auto& axes = bones && !bones->muzzle_axes.empty() ? bones->muzzle_axes : weapon.muzzle_axes;
                if (muzzle_index < axes.size() && axes[muzzle_index] != math::Vec3{}) {
                    axis = axes[muzzle_index];
                    if (turret) axis = object_turret_muzzle(weapon, *turret, axis, true);
                }
            } else if (!host_origin && weapon.fire_axes) {
                axis = (*weapon.fire_axes)[0];
                if (!weapon.requires_manual_target && weapon.manual_turret && assignment)
                    axis = hardpoint_turret_position(weapon, *assignment, axis, true);
            }
            if (unit_.weapon_clock && !host_origin && (!own_weapon || muzzled)) {
                math::Fixed yaw{}, pitch{};
                if (muzzled && turret && weapon.object_turret) {
                    yaw = turret->yaw;
                    if (!object_turret(weapon).xy_only) pitch = turret->pitch;
                } else if (weapon.manual_turret && assignment) {
                    yaw = assignment->yaw;
                    pitch = assignment->pitch;
                }
                axis = land_weapon_point(weapon, muzzle_index, second, axis, yaw, pitch, true);
            }
            events_.back().launch = take(math::normalize(take(math::transform_vector(unit_.transform, axis))));
        }
        if (lob) {
            // WPJ-43: yaw toward the scattered point, so scatter turns the shot but keeps its range. The launch carries the
            // velocity over Max_Speed.
            const auto x = take(math::subtract(scattered.x, muzzle.x)), y = take(math::subtract(scattered.y, muzzle.y));
            const auto planar = take(math::length(math::Vec2{x, y}));
            const auto share = take(math::divide(lob->speed, gun.shot->speed));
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
        energy_spent_ = math::Fixed::from_raw(energy_spent_.raw() + cost.raw());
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
            const auto frames = weapon.hardpoint == object_weapon
                ? recharge_frames(hundredths) + random.uniform(0, object_recharge_jitter_frames)
                : hundredths * logical_frames_per_second / 100U;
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
            // UA-04: targeting must first settle the standing gun into its
            // firing stance. Recharge still runs during that transition.
            if (unit_.weapon_clock && profile_.land_rig.data && !profile_.land_rig.data->overlay
                && !unit_.fires_from_garrison && !unit_.barrage_point
                && profile_.land_rig.data->clips[LandWeaponAnimation::attack_idle].frames) {
                using Rig = LandWeaponAnimation;
                const auto& clock = *unit_.weapon_clock;
                if (clock.clip == Rig::idle || clock.clip == Rig::move || clock.clip == Rig::walk) return;
                if ((clock.clip == Rig::attack_idle || clock.clip == Rig::attack) && clock.blend > math::Fixed{}
                    && clock.outgoing != Rig::attack_idle && clock.outgoing != Rig::attack) return;
            }
            // The unit's own weapon fires at its ship-level target or its marked point.
            if (!unit_.barrage_point && state_.attack_target == invalid_entity_id) return;
            const auto victim = unit_.barrage_point ? invalid_entity_id : state_.attack_target;
            attempt(slot, victim, random, burst_begun, unit_.barrage_point);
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
            const auto* target = resolved_from_hull(attack);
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
