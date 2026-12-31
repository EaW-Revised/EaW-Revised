#include "eawr/units/domain_tags.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/units/unit_tables.hpp"
#include "unit_internal.hpp"

#include "eawr/core/gc_profile.hpp"
#include "eawr/core/sha256.hpp"

#include <span>
#include <algorithm>

namespace eawr::units {
namespace {

// Little-endian, length-framed encoding of every loaded value in table order
// (docs/unit-data.md). Absent optionals encode as a 0 byte, present ones as a
// 1 byte followed by the value.
class Encoder final {
public:
    void u8(const std::uint8_t value) { bytes_.push_back(value); }
    void u32(const std::uint32_t value) {
        for (unsigned shift = 0; shift < 32; shift += 8) bytes_.push_back(static_cast<std::uint8_t>(value >> shift));
    }
    void u64(const std::uint64_t value) { i64(static_cast<std::int64_t>(value)); }
    void i64(const std::int64_t value) {
        const auto bits = static_cast<std::uint64_t>(value);
        for (unsigned shift = 0; shift < 64; shift += 8) bytes_.push_back(static_cast<std::uint8_t>(bits >> shift));
    }
    void text(const std::string_view value) {
        u32(static_cast<std::uint32_t>(value.size()));
        for (const char item : value) bytes_.push_back(static_cast<std::uint8_t>(item));
    }
    void flag(const bool value) { u8(value ? 1 : 0); }
    void fixed(const Fixed value) { i64(value.raw()); }
    void fixed(const std::optional<Fixed>& value) {
        flag(value.has_value());
        if (value) fixed(*value);
    }
    void vec3(const Vec3& value) {
        fixed(value.x);
        fixed(value.y);
        fixed(value.z);
    }
    void vec3(const std::optional<Vec3>& value) {
        flag(value.has_value());
        if (value) vec3(*value);
    }
    void texts(const std::vector<std::string>& values) {
        u32(static_cast<std::uint32_t>(values.size()));
        for (const auto& value : values) text(value);
    }
    template <typename T, typename F>
    void each(const std::vector<T>& values, F&& encode) {
        u32(static_cast<std::uint32_t>(values.size()));
        for (const auto& value : values) encode(value);
    }
    [[nodiscard]] std::vector<std::uint8_t> take() { return std::move(bytes_); }

private:
    std::vector<std::uint8_t> bytes_;
};

void encode(Encoder& out, const BonePoint& point) {
    out.text(point.bone);
    out.vec3(point.position);
    out.flag(point.from_attached_model);
    out.flag(point.axes.has_value());
    if (point.axes) {
        for (const auto& axis : *point.axes) out.vec3(axis);
    }
}

void encode(Encoder& out, const Weapon& weapon) {
    out.text(weapon.projectile);
    out.u32(weapon.projectile_index);
    out.fixed(weapon.min_recharge_seconds);
    out.fixed(weapon.max_recharge_seconds);
    out.flag(weapon.pulse_count.has_value());
    if (weapon.pulse_count) out.u32(*weapon.pulse_count);
    out.fixed(weapon.pulse_delay_seconds);
    out.fixed(weapon.range);
    if (weapon.min_range.value_or(Fixed{}) != Fixed{}) {
        out.text("weapon-min-range-v1");
        out.fixed(weapon.min_range);
    }
    if (weapon.fires_forward) {
        out.text("object-weapon-facing-v1");
        out.flag(true);
    }
    out.fixed(weapon.cone_width_degrees);
    out.fixed(weapon.cone_height_degrees);
    out.text(weapon.damage_type);
    out.fixed(weapon.damage);
    out.texts(weapon.category_restrictions);
    out.each(weapon.inaccuracy, [&](const InaccuracyEntry& entry) {
        out.text(entry.category);
        out.fixed(entry.distance);
    });
    out.flag(weapon.opportunity_fire_when_targeting);
    out.flag(weapon.opportunity_fire_when_idle);
    if (!weapon.fire_in_rocket_mode || !weapon.fire_in_normal_mode) {
        out.text("weapon-attack-modes-v1");
        out.flag(weapon.fire_in_rocket_mode);
        out.flag(weapon.fire_in_normal_mode);
    }
    if (!weapon.muzzle_delay_frames.empty()) {
        out.text("MUZZLE-DELAYS-v1");
        out.each(weapon.muzzle_delay_frames, [&](const std::uint32_t frames) { out.u32(frames); });
    }
    if (weapon.holds_fire_moving) out.text("HOLDS-FIRE-MOVING-v1");
    if (weapon.appearance_delay_frames.value_or(0) != 0) {
        out.text("APPEARANCE-DELAY-v1");
        out.u32(*weapon.appearance_delay_frames);
    }
    if (weapon.full_salvo_delay_multiplier) {
        out.text("FULL-SALVO-DELAY-v1");
        out.fixed(*weapon.full_salvo_delay_multiplier);
    }
    // #7940: written only when authored, so a hardpoint without them keeps its identity.
    if (weapon.defend_delay_multiplier || weapon.turbo_delay_multiplier || weapon.power_to_weapons_delay_multiplier
        || !weapon.fire_in_defend_mode || !weapon.fire_in_turbo_mode || !weapon.fire_in_power_to_weapons_mode) {
        out.text("ABILITY-MODE-WEAPON-v1");
        for (const auto* value : {&weapon.defend_delay_multiplier, &weapon.turbo_delay_multiplier,
                &weapon.power_to_weapons_delay_multiplier}) {
            out.flag(value->has_value());
            if (*value) out.fixed(**value);
        }
        out.flag(weapon.fire_in_defend_mode);
        out.flag(weapon.fire_in_turbo_mode);
        out.flag(weapon.fire_in_power_to_weapons_mode);
    }
    if (!weapon.charged_projectile.empty()) {
        out.text("CHARGED-PROJECTILE-v1");
        out.text(weapon.charged_projectile);
        out.u32(weapon.charged_projectile_index);
    }
}

void encode(Encoder& out, const std::optional<Weapon>& weapon) {
    out.flag(weapon.has_value());
    if (weapon) encode(out, *weapon);
}

void encode(Encoder& out, const Hardpoint& hardpoint) {
    out.text(hardpoint.id);
    out.u8(static_cast<std::uint8_t>(hardpoint.type));
    out.text(hardpoint.type_name);
    out.flag(hardpoint.targetable);
    out.flag(hardpoint.destroyable);
    out.fixed(hardpoint.health);
    out.fixed(hardpoint.repair_amount_per_frame);
    out.fixed(hardpoint.repair_cost_per_frame);
    encode(out, hardpoint.weapon);
    out.text(hardpoint.model_to_attach);
    out.text(hardpoint.collision_mesh);
    encode(out, hardpoint.attachment);
    encode(out, hardpoint.fire_a);
    encode(out, hardpoint.fire_b);
    if (hardpoint.randomize_between_fire_bones) out.text("FIRE-BONE-BOX-v1");
    out.text(hardpoint.special_ability_name);
    out.fixed(hardpoint.fighter_bay_flyout_distance);
    out.vec3(hardpoint.bay_axis);
    if (hardpoint.requires_manual_target || hardpoint.manual_is_turret) {
        if (hardpoint.requires_manual_target) {
            out.text("MANUAL-TARGET-v1");
            out.text("MANUAL-CANNON-v1");
            out.fixed(hardpoint.manual_cooldown_seconds);
            out.flag(hardpoint.manual_is_turret);
        } else {
            // HPT-06: ordinary turret mechanics also bind replay/checkpoint content.
            out.text("HARDPOINT-TURRET-v1");
        }
        if (hardpoint.manual_is_turret) {
            encode(out, hardpoint.manual_turret);
            encode(out, hardpoint.manual_barrel);
            out.vec3(hardpoint.manual_rest);
            out.vec3(hardpoint.manual_offset);
            out.fixed(hardpoint.manual_rotate_speed);
            out.fixed(hardpoint.manual_yaw_extent);
            out.fixed(hardpoint.manual_pitch_extent);
        }
    }
}

void encode(Encoder& out, const SpawnEntry& entry) {
    out.text(entry.squadron);
    out.u32(entry.squadron_index);
    out.u32(static_cast<std::uint32_t>(entry.count));
}

void encode(Encoder& out, const SpaceFootprint& footprint) {
    out.flag(footprint.space_obstacle);
    out.fixed(footprint.custom_hard_x);
    out.fixed(footprint.custom_hard_y);
    out.fixed(footprint.custom_soft_radius);
    out.fixed(footprint.obstacle_radius);
    out.fixed(footprint.collision_x);
    out.fixed(footprint.collision_y);
    out.texts(footprint.hazard.behavior);
    out.texts(footprint.hazard.space_behavior);
    out.flag(footprint.hazard.asteroid_field);
    out.flag(footprint.hazard.ion_storm);
    out.flag(footprint.hazard.nebula);
    out.flag(footprint.hazard.impassable_asteroid);
    out.flag(footprint.hazard.asteroid_damage);
    out.flag(footprint.hazard.nebula_service);
    out.vec3(footprint.hazard.obstacle_offset);
    if (footprint.route_box != RouteBoxMode::off) {
        out.text("space-route-box-v1");
        out.u32(static_cast<std::uint32_t>(footprint.route_box));
    }
    if (footprint.special_submit) out.text("special-submit-v1");
    if (footprint.custom_hard_x_deployed || footprint.custom_hard_y_deployed) {
        out.text("hard-extent-deployed-v1");
        out.fixed(footprint.custom_hard_x_deployed);
        out.fixed(footprint.custom_hard_y_deployed);
    }
}

// What a land ability places, throws or summons. The caller has checked that the row holds a payload.
void encode_land_payload(Encoder& out, const Ability& ability) {
    const auto& p = *ability.land_payload;
    out.text("land-payload-v1"); out.u32(static_cast<std::uint32_t>(p.object)); out.u64(p.categories);
    out.fixed(p.min_range); out.fixed(p.max_range); out.fixed(p.trigger_radius);
    out.fixed(p.radius); out.fixed(p.damage);
    out.u32(p.count); out.u32(p.delay); out.u32(p.fuse); out.u32(p.interval);
    if (ability.type == "PROXIMITY_MINES") { out.text("land-mine-field-v1"); out.fixed(p.scatter);
        out.fixed(p.mark_front); out.fixed(p.mark_side); }
    if (p.ropes) {
        out.text("land-troop-ropes-v1");
        for (const auto& rope : *p.ropes) {
            out.fixed(rope.first.x); out.fixed(rope.first.y);
            out.fixed(rope.held.x); out.fixed(rope.held.y);
            out.vec3(rope.release);
        }
    }
}

void encode(Encoder& out, const UnitType& unit) {
    out.text(unit.id);
    out.u8(static_cast<std::uint8_t>(unit.kind));
    out.text(unit.xml_type);
    out.texts(unit.variant_chain);
    out.text(unit.affiliation);
    out.text(unit.model);
    out.text(unit.model_path);
    out.fixed(unit.scale_factor);
    out.fixed(unit.hull);
    out.fixed(unit.shield_points);
    out.fixed(unit.shield_refresh_rate);
    out.fixed(unit.energy_capacity);
    out.fixed(unit.energy_refresh_rate);
    out.text(unit.armor_type);
    out.text(unit.shield_armor_type);
    out.text(unit.damage_type);
    const auto& movement = unit.movement;
    out.fixed(movement.max_speed);
    out.fixed(movement.min_speed);
    out.fixed(movement.max_rate_of_turn);
    out.fixed(movement.max_rate_of_roll);
    out.fixed(movement.bank_turn_angle);
    out.fixed(movement.max_thrust);
    out.fixed(movement.max_lift);
    out.fixed(movement.acceleration);
    out.fixed(movement.deceleration);
    out.text(movement.space_layer);
    out.fixed(movement.layer_z_adjust);
    out.text(unit.targeting_priority_set);
    if (unit.unit_ai) out.text("unit-ai-retaliation-v1"); // WTA-29: effective behavior is content
    // DCL-01: bind the new refusal only where it can change freestore admission.
    // Purchase-template, immobile and special-weapon flags do not change that result.
    if (unit.ai_dummy && !unit.star_base && !unit.planetary_weapon &&
        (unit.kind == UnitKind::squadron || (unit.kind == UnitKind::ship && movement.max_speed && unit.locomotion)))
        out.text("ai-dummy-freestore-v1");
    if (unit.attack_category_restrictions != 0) {
        out.text("unit-ai-category-restrictions-v1");
        out.u64(unit.attack_category_restrictions);
    }
    out.u32(unit.targeting_priority_set_index);
    out.fixed(unit.targeting_max_attack_distance);
    if (unit.targeting_min_attack_distance) {
        out.text("targeting-min-distance-v1");
        out.fixed(unit.targeting_min_attack_distance);
    }
    out.fixed(unit.targeting_stickiness_seconds);
    out.texts(unit.category_mask);
    out.u64(unit.category_bits);
    out.texts(unit.property_flags);
    out.u64(unit.property_bits);
    out.fixed(unit.ai_combat_power);
    out.fixed(unit.fow_reveal_range);
    out.flag(unit.reveal);
    if (unit.dense_fow_multiplier.raw() != Fixed::scale / 2 || unit.multisample_fow
        || unit.fog_box_offset != Vec3{} || unit.team_dense_fow_multiplier.raw() != Fixed::scale / 2) {
        out.text("fog-sampling-v1");
        out.fixed(unit.dense_fow_multiplier);
        out.flag(unit.multisample_fow);
        out.vec3(unit.fog_box_offset);
        out.fixed(unit.team_dense_fow_multiplier);
    }
    out.text(unit.team_type);
    if (unit.team_movement.min_speed) {
        out.text("team-formation-min-speed-v1");
        out.fixed(unit.team_movement.min_speed);
    }
    if (unit.team_movement.max_speed) {
        out.text("team-formation-merge-maximum-v1");
        out.fixed(unit.team_movement.max_speed);
    }
    if (unit.team_movement.deceleration && unit.team_movement.deceleration->raw() != 0) {
        out.text("team-formation-deceleration-v1");
        out.fixed(unit.team_movement.deceleration);
        out.fixed(unit.team_movement.max_speed);
    }
    if (!unit.replenish_team.empty() || unit.redirect_damage_to_teammates) {
        out.text("hero-wingmen-v1"); out.text(unit.replenish_team); out.flag(unit.redirect_damage_to_teammates);
    }
    if (unit.replenish_via_members) out.text("member-replenishment-v1");
    if (unit.ability_team_dispatch && std::any_of(unit.abilities.begin(), unit.abilities.end(), [](const Ability& ability) {
            return ability.active_by_default && ability.type == "INTERDICT";
        })) out.text("team-default-dispatch-v1");
    out.fixed(unit.team_reveal_range);
    if (unit.team_of_one_reveal_range) {
        out.text("team-of-one-reveal-v1");
        out.fixed(unit.team_of_one_reveal_range);
        out.fixed(unit.team_of_one_dense_fow_multiplier);
    }
    out.flag(unit.victory_relevant);
    out.flag(unit.destroyed_with_hardpoints);
    out.flag(unit.shielded);
    if ((unit.passive_missile_shield_radius && unit.passive_missile_shield_radius->raw() > 0)
        || (unit.ranged_target_z_adjust && unit.ranged_target_z_adjust->raw() != 0)) {
        out.text("projectile-defence-v1"); out.fixed(unit.passive_missile_shield_radius);
        out.fixed(unit.ranged_target_z_adjust);
    }
    if (unit.target_stealth_units) out.text("target-stealth-v1");
    if (unit.squashable || unit.squashable_by_supercrusher || !unit.squash_damage_type.empty()) {
        out.text("land-crush-v1");
        out.flag(unit.squashable);
        out.flag(unit.squashable_by_supercrusher);
        out.flag(unit.supercrusher);
        out.text(unit.squash_damage_type);
        out.each(unit.crusher_boxes, [&](const CollisionBounds& box) { out.vec3(box.min); out.vec3(box.max); });
    }
    if (!unit.turns_limited_turrets) out.text("limited-turrets-stay-v1");
    out.flag(unit.powered);
    out.flag(unit.ion_stun_effect);
    if (unit.damage_tracking) out.text("damage-tracking-v1");
    out.flag(unit.collision.has_value());
    if (unit.collision) {
        out.vec3(unit.collision->min);
        out.vec3(unit.collision->max);
    }
    out.each(unit.collision_meshes, [&](const CollisionMesh& mesh) {
        out.text(mesh.name);
        out.flag(mesh.pose_visible);
        out.u32(mesh.hardpoint);
        out.u32(static_cast<std::uint32_t>(mesh.triangles.size()));
        for (const auto triangle : mesh.triangles) {
            for (const auto& corner : triangle) out.vec3(corner);
        }
    });
    out.flag(unit.model_collision_box.has_value());
    if (unit.model_collision_box) {
        out.vec3(unit.model_collision_box->min);
        out.vec3(unit.model_collision_box->max);
    }
    out.fixed(unit.collision_box_modifier);
    out.each(unit.hardpoints, [&](const Hardpoint& hardpoint) { encode(out, hardpoint); });
    encode(out, unit.weapon);
    if (unit.object_turret) {
        out.text("object-turret-v1");
        const auto& turret = *unit.object_turret;
        encode(out, turret.turret);
        encode(out, turret.barrel);
        out.vec3(turret.rest);
        out.fixed(turret.speed);
        out.fixed(turret.rest_delay);
        out.fixed(turret.yaw_extent);
        out.fixed(turret.pitch_extent);
        out.flag(turret.xy_only);
        if (turret.power_up_frames != 0) {
            out.text("object-turret-power-up-v1");
            out.u32(turret.power_up_frames);
        }
    }
    if (!unit.destruction_survivors.empty()) {
        out.text("destruction-survivors-v1");
        out.each(unit.destruction_survivors, [&](const UnitType::DestructionSurvivor& row) {
            out.text(row.type); out.fixed(row.weight); out.u32(row.type_index);
        });
        out.u32(static_cast<std::uint32_t>(unit.survivor_minimum));
        out.u32(static_cast<std::uint32_t>(unit.survivor_maximum));
        out.fixed(unit.survivor_flyout_distance); encode(out, unit.survivor_bay); out.flag(unit.survivor_ejection);
    }
    if (!unit.death_projectiles.empty()) {
        out.text("death-projectiles-v1");
        out.each(unit.death_projectiles, [&](const std::string& projectile) { out.text(projectile); });
        out.each(unit.death_projectile_indices, [&](const std::uint32_t index) { out.u32(index); });
    }
    if (!unit.retreat_self_destruct.empty()) {
        out.text("retreat-self-destruct-v1");
        out.text(unit.retreat_self_destruct);
        out.u32(unit.retreat_self_destruct_index);
    }
    out.each(unit.target_bones, [&](const BonePoint& point) { encode(out, point); });
    if (!unit.muzzle_bones.empty()) {
        out.text("muzzle-bones-v1");
        out.each(unit.muzzle_bones, [&](const BonePoint& point) { encode(out, point); });
    }
    if (unit.deployed_weapon) {
        out.text("deployed-weapon-v1");
        out.each(unit.deployed_weapon->muzzle_bones, [&](const BonePoint& point) { encode(out, point); });
        encode(out, unit.deployed_weapon->turret);
        encode(out, unit.deployed_weapon->barrel);
    }
    if (unit.land_rig.data) {
        const auto& rig = *unit.land_rig.data;
        out.text("land-weapon-pose-v1");
        const auto matrix = [&](const auto& m) { for (const auto& row : m.rows) for (auto v : row) out.fixed(v); };
        matrix(rig.root);
        out.each(rig.local_bind, matrix);
        out.fixed(rig.scale);
        out.fixed(rig.movement_speed);
        out.fixed(rig.walk_speed);
        out.fixed(rig.pivot_speed);
        out.fixed(rig.roll_rate);
        out.fixed(rig.bank_limit);
        out.flag(rig.overlay);
        out.u32(rig.turret);
        out.u32(rig.barrel);
        out.each(rig.parents, [&](auto parent) { out.u32(parent); });
        out.each(rig.muzzles, [&](auto bone) { out.u32(bone); });
        out.each(rig.mounts, [&](const auto& mount) {
            out.u32(mount.a);
            out.u32(mount.b);
            out.u32(mount.yaw);
            out.u32(mount.pitch);
            out.u32(mount.socket);
            matrix(mount.bind);
        });
        const auto encode_clip = [&](const auto& sequence) {
            out.u32(sequence.frames);
            out.fixed(sequence.fps);
            out.each(sequence.tracks, [&](const auto& track) {
                out.flag(track.base);
                out.each(track.keys, [&](const auto& key) {
                    out.vec3(key.translation);
                    out.vec3(key.scale);
                    out.fixed(key.rotation.x);
                    out.fixed(key.rotation.y);
                    out.fixed(key.rotation.z);
                    out.fixed(key.rotation.w);
                });
            });
        };
        for (const auto& sequence : rig.clips) encode_clip(sequence);
        out.each(rig.further_attacks, encode_clip);
    }
    if (unit.deploy_poses) {
        // WDP-01: derived from the DEPLOY/UNDEPLOY clips, so a different clip is a different content identity.
        out.text("deploy-poses-v1");
        out.each(unit.deploy_poses->bones, [&](const std::uint32_t bone) { out.u32(bone); });
        for (const auto* clip : {&unit.deploy_poses->deploy, &unit.deploy_poses->undeploy}) {
            out.u32(clip->frames);
            out.fixed(clip->frames_per_tick);
            out.each(clip->segments, [&](const DeployPoseData::Segment& segment) {
                out.u32(segment.from_frame);
                out.each(segment.points, [&](const Vec3& point) { out.vec3(point); });
            });
        }
    }
    out.each(unit.abilities, [&](const Ability& ability) {
        out.text(ability.type);
        out.text(ability.authored_type);
        out.fixed(ability.expiration_seconds);
        out.fixed(ability.recharge_seconds);
        out.each(ability.modifiers, [&](const ModMultiplier& modifier) {
            out.text(modifier.modifier);
            out.fixed(modifier.value);
        });
        out.flag(ability.supports_autofire);
        if (ability.market_purchase_required) { out.text("market-ability-v1"); out.text(ability.gui_activated_ability_name); }
        if (ability.targeting_max_attack_distance && ability.targeting_max_attack_distance->raw() > 0) {
            out.text("ability-targeting-range-v1");
            out.fixed(ability.targeting_max_attack_distance);
        }
        if (ability.disable_movement) {
            out.text("deployment-lock-v1"); out.flag(true);
        }
        if (ability.active_by_default) { out.text("ability-default-active-v1"); out.flag(true); }
        if (ability.type == "SELF_DESTRUCT") {
            out.text("self-destruct-stop-v1"); out.flag(ability.stop_when_activated);
        }
        if (!ability.modifier_flags.empty()) {
            out.text("ability-modifier-flags-v1");
            out.each(ability.modifier_flags, [&](const ModFlag& flag) {
                out.text(flag.modifier); out.flag(flag.value);
            });
        }
        if (ability.land_payload) encode_land_payload(out, ability);
        if (ability.throw_point) {
            out.text("land-throw-v1");
            for (const auto part : {ability.throw_point->x, ability.throw_point->y, ability.throw_point->z}) out.fixed(part);
        }
        if (!ability.spawned_object.empty()) {
            out.text("hero-spawn-v1"); out.text(ability.spawned_object); out.u32(ability.spawned_projectile_index);
            out.fixed(ability.bomb_countdown_seconds); out.fixed(ability.effective_radius); out.fixed(ability.target_position_z_offset);
        }
        // WHE-61: domain-separate recoverable null-spawn semantics, including an omitted tag.
        // Valid stock spawn encodings keep their existing bytes.
        if (ability.spawned_game_object) out.text("ability-spawn-game-object-v1"); // WFP-02 (#10210)
        else if (ability.spawned_projectile_index == no_index
            && (ability.type == "HARMONIC_BOMB" || ability.type == "WEAKEN_ENEMY"
                || ability.type == "SELF_DESTRUCT" || ability.type == "FOW_REVEAL_PING"
                || ((ability.type == "TARGETED_INVULNERABILITY" || ability.type == "AREA_EFFECT_HEAL")
                    && !ability.spawned_object.empty()))) { // #10843: land rows read no object, their bytes stay
            out.text("unresolved-ability-spawn-v1");
            out.text(ability.spawned_object);
        }
        if (ability.type == "CONCENTRATE_FIRE" || ability.type == "ENERGY_WEAPON" || ability.type == "TRACTOR_BEAM"
            || ability.type == "SUPER_LASER") {
            out.text("concentrate-fire-v1");
            out.fixed(ability.effective_radius);
            out.text(ability.gui_activated_ability_name);
        }
        if (ability.type == "BARRAGE") {
            out.text("BARRAGE-v1");
            out.text(ability.projectile_override);
            out.u32(ability.projectile_index);
            out.fixed(ability.fixed_inaccuracy);
            out.fixed(ability.target_z_offset);
        }
        if (ability.type == "LURE") {
            out.text("LURE-v1");
            out.fixed(ability.effective_radius);
            out.texts(ability.target_types);
            out.fixed(ability.pulse_frequency_seconds);
            out.flag(ability.max_pulses.has_value());
            out.u32(ability.max_pulses.value_or(0));
            out.flag(ability.is_pulsing.value_or(false));
            out.text(ability.lure_particle);
        }
    });
    out.each(unit.team_abilities, [&](const Ability& ability) {
        out.text(ability.type);
        out.fixed(ability.recharge_seconds);
        out.flag(ability.supports_autofire);
        if (ability.active_by_default) { out.text("ability-default-active-v1"); out.flag(true); }
        if (ability.market_purchase_required) { out.text("market-ability-v1"); out.text(ability.gui_activated_ability_name); }
        if (ability.targeting_max_attack_distance && ability.targeting_max_attack_distance->raw() > 0) {
            out.text("ability-targeting-range-v1");
            out.fixed(ability.targeting_max_attack_distance);
        }
        out.text(ability.projectile_override);
        out.u32(ability.projectile_index);
    });
    out.texts(unit.inactive_abilities);
    encode(out, unit.footprint);
    out.flag(unit.spawner.has_value());
    if (unit.spawner) {
        out.each(unit.spawner->starting, [&](const SpawnEntry& entry) { encode(out, entry); });
        out.fixed(unit.spawner->delay_seconds);
        out.each(unit.spawner->reserves, [&](const SpawnEntry& entry) { encode(out, entry); });
        out.flag(unit.spawner->reserves_used);
    }
    out.each(unit.members, [&](const SquadronMember& member) {
        out.text(member.craft);
        out.u32(member.craft_index);
        out.vec3(member.offset);
    });
    // FL-06: only a maximum that changes grouping contributes new content bytes.
    if (unit.members.size() > unit.max_squad_size) {
        out.text("squad-team-maximum-v1");
        out.u32(unit.max_squad_size);
    }
    out.text(unit.lua_script);
    if (const auto& spawner = unit.indigenous_spawner) {
        out.text("indigenous-spawner-v1");
        out.texts(spawner->units);
        out.text(spawner->pack);
        out.u32(static_cast<std::uint32_t>(spawner->quantity));
        out.fixed(spawner->delay_seconds); out.fixed(spawner->radius); out.fixed(spawner->chance); out.fixed(spawner->leash);
        out.flag(spawner->packs);
    }
    out.fixed(unit.strafe_distance);
    out.fixed(unit.guard_chase_range);
    out.fixed(unit.idle_chase_range);
    if (unit.autonomous_move_extension_vs_attacker) {
        out.text("retaliation-divert-extension-v1");
        out.fixed(unit.autonomous_move_extension_vs_attacker);
    }
    out.fixed(unit.attack_move_response_range);
    out.fixed(unit.formation_error_tolerance);
    out.fixed(unit.out_of_combat_defense);
    // #530: production and income (v5).
    const auto& production = unit.production;
    out.each(production.buildable, [&](const BuildGroup& group) {
        out.text(group.faction);
        out.texts(group.types);
    });
    out.fixed(production.build_cost_multiplayer);
    if (!production.buildable_campaign.empty() || production.build_cost_campaign) {
        out.text("campaign-production-v1");
        out.each(production.buildable_campaign, [&](const BuildGroup& group) {
            out.text(group.faction);
            out.texts(group.types);
        });
        out.fixed(production.build_cost_campaign);
    }
    out.fixed(production.build_time_seconds);
    out.text(production.production_queue);
    out.flag(production.population_value.has_value() || production.space_override_population_value.has_value());
    out.u32(population_in_space(production.population_value, production.space_override_population_value));
    out.fixed(production.reinforcement_prevention_radius);
    out.each(production.income, [&](const IncomeStream& stream) {
        out.text(stream.name);
        out.fixed(stream.base_value);
        out.fixed(stream.interval_seconds);
        out.flag(stream.split_with_allies);
        out.flag(stream.full_amount_to_everyone);
        out.flag(stream.initially_enabled);
        out.text(stream.activation_style);
        out.flag(stream.split_favors_owner);
        out.fixed(stream.owner_income_percentage);
    });
    out.each(production.income_bonuses, [&](const IncomeBonus& bonus) {
        out.text(bonus.name);
        out.fixed(bonus.additive);
        out.fixed(bonus.multiplier);
        out.text(bonus.target_source);
        out.flag(bonus.initially_enabled);
        out.text(bonus.activation_style);
    });
    // WPR-22/33/51/52: gameplay content, including absent versus zero limits.
    for (const auto limit : {production.lifetime_player, production.current_player,
             production.lifetime_allies, production.current_allies}) {
        out.flag(limit.has_value());
        if (limit) out.u32(*limit);
    }
    out.texts(production.prerequisites);
    out.text(production.next_level);
    out.flag(production.upgrade_object);
    out.flag(production.level_up);
    out.flag(production.increments_tech);
    out.text(production.removes_previous);
    out.each(production.combat_bonuses, [&](const CombatBonus& bonus) {
        out.u32(bonus.stacking_category);
        out.texts(bonus.types);
        out.texts(bonus.categories);
        // The fire-range slot is hashed only when authored, so tables without it keep their identity.
        for (std::size_t slot = 0; slot < 6; ++slot) out.fixed(bonus.percentages[slot]);
        if (bonus.percentages[6].raw() != 0) out.fixed(bonus.percentages[6]);
        if (bonus.ability_recharge != Fixed{}) {
            out.text("land-ability-recharge-v1");
            out.fixed(bonus.ability_recharge);
        }
        if (bonus.apply_to_self) out.text("command-bonus-creation-self-v1");
    });
    out.fixed(unit.follow_distance);
}

void encode_core_table_rows(Encoder& out, const UnitTables& tables) {
    out.text("eawr-unit-tables-v8");
    out.each(tables.units, [&](const UnitType& unit) { encode(out, unit); });
    out.each(tables.obstacles, [&](const ObstacleType& obstacle) {
        out.text(obstacle.id);
        out.text(obstacle.xml_type);
        out.text(obstacle.space_layer);
        out.fixed(obstacle.scale_factor);
        out.text(obstacle.model_path);
        encode(out, obstacle.footprint);
        if (obstacle.footprint.hazard.impassable_asteroid) {
            out.text("solid-obstacle-model-v1");
            out.flag(obstacle.collision.has_value());
            if (obstacle.collision) {
                out.vec3(obstacle.collision->min);
                out.vec3(obstacle.collision->max);
            }
            out.flag(obstacle.model_collision_box.has_value());
            if (obstacle.model_collision_box) {
                out.vec3(obstacle.model_collision_box->min);
                out.vec3(obstacle.model_collision_box->max);
            }
            out.each(obstacle.collision_meshes, [&](const CollisionMesh& mesh) {
                out.text(mesh.name); out.flag(mesh.pose_visible); out.u32(mesh.hardpoint);
                out.u32(static_cast<std::uint32_t>(mesh.triangles.size()));
                for (const auto triangle : mesh.triangles) {
                    for (const auto& corner : triangle) out.vec3(corner);
                }
            });
        }
    });
    out.each(tables.projectiles, [&](const Projectile& projectile) {
        out.text(projectile.id);
        out.fixed(projectile.damage);
        out.text(projectile.damage_type);
        out.fixed(projectile.max_speed);
        out.fixed(projectile.max_rate_of_turn);
        out.fixed(projectile.max_flight_distance);
        out.text(projectile.category);
        out.flag(projectile.does_shield_damage);
        out.flag(projectile.does_energy_damage);
        out.flag(projectile.does_hitpoint_damage);
        out.fixed(projectile.energy_per_shot);
        out.fixed(projectile.ai_combat_power);
        out.flag(projectile.ion_stun);
        out.fixed(projectile.ion_stun_duration);
        out.fixed(projectile.ion_stun_speed_reduction);
        out.fixed(projectile.ion_stun_shot_rate_reduction);
        out.flag(projectile.ion_stun_stack_duration);
        out.fixed(projectile.ion_stun_radius);
        out.fixed(projectile.blast.damage);
        out.fixed(projectile.blast.radius);
        out.flag(projectile.blast.dropoff);
        out.u32(static_cast<std::uint32_t>(projectile.blast.tiers));
        out.u32(static_cast<std::uint32_t>(projectile.blast.max_victims));
        out.text(projectile.blast_immune_faction);
        out.fixed(projectile.blast.max_delay);
        if (projectile.damage_delay.raw() > 0) {
            out.text("projectile-damage-delay-v1"); out.fixed(projectile.damage_delay);
        }
        if (projectile.damages_random_hardpoints) out.text("projectile-random-hardpoints-v1");
        if (projectile.weaken.on_detonation) {
            const auto& weaken = projectile.weaken;
            out.text("hero-weaken-v1"); out.fixed(weaken.radius); out.fixed(weaken.take_damage_increase);
            out.fixed(weaken.cause_damage_reduction); out.u32(weaken.duration_frames); out.u64(weaken.categories);
            out.text(weaken.status_effect);
        }
        if (projectile.invulnerability.on_detonation) { // #10843: conditional, so tables without it keep their bytes
            const auto& invulnerability = projectile.invulnerability;
            out.text("projectile-invulnerability-v1"); out.fixed(invulnerability.radius); out.u32(invulnerability.duration_frames);
            out.u32(invulnerability.max_targets); out.u64(invulnerability.categories); out.text(invulnerability.status_effect); out.u32(invulnerability.status_frames);
        }
        if (projectile.heal.on_detonation) {
            const auto& heal = projectile.heal;
            out.text("projectile-instant-heal-v1"); out.fixed(heal.radius); out.fixed(heal.health_increase);
            out.u64(heal.categories); out.text(heal.status_effect); out.u32(heal.status_frames);
        }
        if (projectile.combat_mod.enabled) {
            const auto& mod = projectile.combat_mod;
            out.text("projectile-combat-mod-v1"); out.u32(mod.stat); out.fixed(mod.value);
            out.u32(mod.duration_frames); out.u64(mod.categories); out.u32(mod.key); out.text(projectile.combat_mod_effect);
        }
        if (projectile.acceleration_per_frame.value_or(Fixed{}).raw() != 0) { // WPJ-08: absent and zero encode alike
            out.text("projectile-acceleration-v1"); out.fixed(projectile.acceleration_per_frame);
        }
        // RFL-01..08: conditional extension leaves tables without flight inputs byte-identical.
        if (projectile.max_lifetime || projectile.explode_at_target_radius.value_or(false)
            || projectile.rocket_curve_distance || projectile.rocket_curve_offset || projectile.rocket_straight_distance) {
            out.text("RFL1");
            out.fixed(projectile.max_lifetime);
            out.flag(projectile.explode_at_target_radius.value_or(false));
            out.fixed(projectile.rocket_curve_distance);
            out.fixed(projectile.rocket_curve_offset);
            out.fixed(projectile.rocket_straight_distance);
        }
        if (projectile.target_point_on_terrain) out.text("RFL2");
        if (projectile.grenade_gravity || projectile.grenade_gravity_mod || projectile.grenade_lobs_slower) {
            out.text("projectile-grenade-v1");
            out.fixed(projectile.grenade_gravity);
            out.fixed(projectile.grenade_gravity_mod);
            out.flag(projectile.grenade_lobs_slower);
        }
        if (projectile.grenade_sticks) out.text("projectile-grenade-sticks-v1");
        if (projectile.bomb_fall_rate) {
            out.text("projectile-bomb-fall-v1");
            out.fixed(projectile.bomb_fall_rate);
        }
    });
    out.each(tables.priority_sets, [&](const TargetingPrioritySet& set) {
        out.text(set.id);
        out.each(set.attack_priorities, [&](const PriorityEntry& entry) {
            out.text(entry.name);
            out.fixed(entry.weight);
            out.u32(static_cast<std::uint32_t>(entry.match));
            out.u64(entry.bits);
        });
        out.texts(set.hard_point_priorities);
        out.texts(set.category_exclusions);
        out.texts(set.property_exclusions);
        out.texts(set.unit_exclusions);
        out.texts(set.hard_point_exclusions);
        out.u64(set.category_exclusion_bits);
        out.u64(set.property_exclusion_bits);
    });
    const auto values = [&](const EnumValue& value) {
        out.text(value.name);
        out.u64(value.value);
    };
    out.each(tables.categories, values);
    out.each(tables.properties, values);
    const bool weapon_walk = std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& type) {
        return type.land_rig.data && type.land_rig.data->clips[sim::tactical::LandWeaponAnimation::walk].frames;
    });
    for (const auto& constant : tables.land_animation_constants) {
        if (constant.tag == "IdleWalkBlendTime"
            || (weapon_walk && (constant.tag == "WalkAnimationCutoff" || constant.tag == "MoveBlendTime"))) {
            out.text(constant.tag);
            out.fixed(constant.value);
        }
    }
    out.each(tables.constants.scalars, [&](const NamedConstant& constant) {
        out.text(constant.tag);
        out.fixed(constant.value);
        out.text(constant.text);
    });
    out.each(tables.constants.damage_to_armor, [&](const DamageToArmor& row) {
        out.text(row.damage_type);
        out.text(row.armor_type);
        out.fixed(row.multiplier);
    });
}

void encode_capture_lifecycle_extensions(Encoder& out, const UnitTables& tables) {
    // WPR-12: retain existing Normal identities; alternate credit rules bind replays.
    if (tables.ai_credit_multiplier != Fixed::from_raw(Fixed::scale)) {
        out.text("AI-CREDITS-v1");
        out.fixed(tables.ai_credit_multiplier);
    }
    // PU-15: stock bills at queue time and keeps its identity; content billed as it builds binds it.
    if (tables.constants.pay_as_you_go) out.text("PAY-AS-YOU-GO-v1");
    // WAD-14: collision eligibility matters even in content without live capture points.
    // WCC-25: bind nondefault suitability content without changing default-only fixtures.
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) {
            return !unit.valid_target || unit.special_weapon;
        })) {
        out.text("ship-suitability-v1");
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id);
            out.flag(unit.valid_target);
            out.flag(unit.special_weapon);
            out.flag(unit.star_base);
        });
    }
    out.text("BLAST-COLLISION-v1");
    out.each(tables.units, [&](const UnitType& unit) {
        out.text(unit.id);
        out.flag(unit.living_projectile_collision);
    });
    // WBP-01: the optional live-pad content extension leaves tables without capture points unchanged.
    // LE-LOADER: a land table also binds its build pads, which need no capture point; so does a campaign space scene (WGT-84).
    if (std::any_of(tables.units.begin(), tables.units.end(), [&](const UnitType& unit) {
            return unit.capture_point || ((tables.domain == sim::tactical::BattleDomain::land || tables.campaign_scene) && unit.build_pad); })) {
        out.text("PADS-v1");
        out.fixed(tables.pad_ai_build_multiplier);
        out.each(tables.pad_neutral_factions, [&](const std::uint64_t faction) { out.u64(faction); });
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id);
            out.flag(unit.capture_point);
            out.flag(unit.build_pad);
            out.flag(unit.under_construction);
            out.flag(unit.living_projectile_collision);
            out.flag(unit.influences_capture);
            out.flag(unit.ownership_sticks);
            out.flag(unit.community_property);
            out.flag(unit.construction_blocker);
            out.flag(unit.child_persists);
            // LC-92: space pads without capture previously had neither field in PADS-v1.
            // Keep those two absent slots for existing save and replay identities.
            const bool proximity_only = tables.domain == sim::tactical::BattleDomain::space && unit.build_pad && !unit.capture_point;
            out.fixed(proximity_only ? std::nullopt : unit.capture_radius);
            out.fixed(proximity_only ? std::nullopt : unit.capture_seconds);
            out.text(unit.constructed_type);
            encode(out, unit.build_attachment);
        });
        if (tables.domain == sim::tactical::BattleDomain::land) {
            out.text("land-pad-prebuilt-v1");
            out.each(tables.units, [&](const UnitType& unit) { out.flag(unit.respects_prebuilt_base); });
        }
        // WBP-02/07: stock noncapture obstacles use both defaults. Bind mod opt-outs
        // when present without changing the stock identity for these additional reads.
        if (std::any_of(tables.obstacles.begin(), tables.obstacles.end(), [](const ObstacleType& obstacle) {
                return !obstacle.influences_capture || !obstacle.construction_blocker || obstacle.living_projectile_collision;
            })) {
            out.text("pad-obstacle-candidates-v1");
            out.each(tables.obstacles, [&](const ObstacleType& obstacle) {
                out.text(obstacle.id);
                out.flag(obstacle.influences_capture);
                out.flag(obstacle.construction_blocker);
                out.flag(obstacle.living_projectile_collision);
            });
        }
    }
    // WAB-54: only authored force-sensitive content adds this extension.
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) { return unit.force_sensitive; })) {
        out.text("hunt-force-sensitive-v1");
        out.each(tables.units, [&](const UnitType& unit) { out.text(unit.id); out.flag(unit.force_sensitive); });
    }
    // SAE-02: bind station-level perceptions without changing profiles that have no station.
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) { return unit.base_level != 0; })) {
        out.text("ai-station-levels-v1");
        out.each(tables.units, [&](const UnitType& unit) { out.text(unit.id); out.u32(unit.base_level); });
    }
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) {
            return unit.destroy_when_child_dies || unit.pad_rebuild_seconds || unit.tactical_respawn_seconds;
        })) {
        // WHZ-52/WBP-27/28: bind authored lifecycle content to replay identity.
        out.text("pad-lifecycle-v1");
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id);
            out.flag(unit.destroy_when_child_dies);
            out.fixed(unit.pad_rebuild_seconds);
            out.fixed(unit.tactical_respawn_seconds);
        });
    }
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) { return unit.tactical_sale; })) {
        out.text("pad-sale-v1");
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id);
            out.flag(unit.tactical_sale);
            out.fixed(unit.tactical_sell_percentage);
        });
    }
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) {
            return std::any_of(unit.production.income_bonuses.begin(), unit.production.income_bonuses.end(),
                [](const IncomeBonus& bonus) { return !bonus.target_source.empty(); });
        })) {
        out.text("income-modifiers-v1");
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id);
            out.each(unit.production.income_bonuses, [&](const IncomeBonus& bonus) {
                out.fixed(bonus.interval_multiplier);
                out.text(bonus.activation_style);
                out.u32(bonus.stacking_category);
                out.flag(bonus.all_allied_sources);
                out.flag(bonus.reverse);
            });
        });
    }
}

void encode_projectile_hero_extensions(Encoder& out, const UnitTables& tables) {
    // WAB-70..73: bind authored buzz-droid content without changing profiles that omit it.
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) {
            return unit.buzz_droids || unit.team_buzz_droids;
        })) {
        out.text("buzz-droids-v1");
        const auto droids = [&](const std::optional<BuzzDroids>& buzz) {
            out.flag(buzz.has_value());
            if (!buzz) return;
            out.text(buzz->name);
            if (buzz->market_purchase_required) out.text("market-ability-v1");
            for (const auto& value : {buzz->min_range, buzz->max_range, buzz->chase_radius, buzz->damage_radius,
                     buzz->enemy_damage_per_second, buzz->own_damage_per_second, buzz->activation_seconds})
                out.fixed(value);
            out.text(buzz->object_type);
        };
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id);
            droids(unit.buzz_droids);
            droids(unit.team_buzz_droids);
            out.u64(unit.special_weapon_targets);
        });
    }
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) { return unit.cluster_bomb.has_value(); })) {
        out.text("cluster-bomb-v1");
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id); out.flag(unit.cluster_bomb.has_value());
            if (!unit.cluster_bomb) return;
            const auto& cluster = *unit.cluster_bomb;
            out.text(cluster.name); out.text(cluster.bomb_type); out.u8(static_cast<std::uint8_t>(cluster.style));
            out.u32(cluster.projectile_index); out.u32(cluster.count); out.fixed(cluster.detonation_seconds);
            if (cluster.projectile_index == no_index) out.text("unresolved-cluster-spawn-v1");
        });
    }
    if (std::any_of(tables.projectiles.begin(), tables.projectiles.end(), [](const Projectile& shot) { return shot.reveal_range.has_value(); })) {
        out.text("projectile-reveal-v1");
        out.each(tables.projectiles, [&](const Projectile& shot) {
            out.text(shot.id); out.fixed(shot.reveal_range);
            if (shot.reveal_range) out.fixed(shot.dense_reveal_multiplier);
        });
    }
    // EN-08: bind the optional engine-disable content without changing profiles that omit it.
    if (std::any_of(tables.projectiles.begin(), tables.projectiles.end(), [](const Projectile& projectile) {
            return projectile.disables_engines_when_power_drained;
        })) {
        out.text("engine-disable-v1");
        out.each(tables.projectiles, [&](const Projectile& projectile) {
            out.text(projectile.id);
            out.flag(projectile.disables_engines_when_power_drained);
            out.fixed(projectile.disable_engines_duration);
        });
    }
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) {
            return !unit.company_members.empty();
        })) {
        out.text("hero-deployment-v1");
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id);
            out.flag(unit.named_hero);
            out.flag(unit.generic_hero);
            out.flag(unit.team_named_hero);
            out.flag(unit.team_generic_hero);
            out.text(unit.company_transport);
            out.text(unit.deployed_space_type);
            out.flag(unit.creates_carried_heroes);
            out.each(unit.company_members, [&](const UnitType::CompanyMember& member) {
                out.text(member.type);
                out.flag(member.named_hero);
                out.flag(member.generic_hero);
                out.text(member.unique_space_unit);
            });
        });
    }
    // WTA-36: bind the AI's hero answer without changing tables that author no space special weapon.
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) {
            return unit.special_weapon_in_space;
        })) {
        out.text("special-weapon-in-space-v1");
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id);
            out.flag(unit.special_weapon_in_space);
        });
    }
}

void encode_special_ability_extensions(Encoder& out, const UnitTables& tables) {
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) {
            return !unit.special_abilities.empty() || !unit.team_special_abilities.empty();
        })) {
        out.text("nested-special-abilities-v1");
        const auto special = [&](const sim::tactical::SpecialAbilityProfile& profile) {
            out.text(profile.name); out.u8(static_cast<std::uint8_t>(profile.kind));
            out.u8(static_cast<std::uint8_t>(profile.style));
            out.flag(profile.initially_enabled.has_value());
            if (profile.initially_enabled) out.flag(*profile.initially_enabled);
            out.flag(profile.causes_despawn); out.u32(profile.service_interval);
            if (profile.market_purchase_required) out.text("market-ability-v1");
            if (profile.kind == sim::tactical::SpecialAbilityKind::sensor_jamming) {
                out.text("sensor-jamming-v1"); out.u32(profile.jamming_duration_frames);
            }
            if (profile.kind == sim::tactical::SpecialAbilityKind::enable_radar) {
                out.text("station-radar-v1"); out.flag(profile.affects_all_allies);
            }
            out.each(profile.filter.applicable_types, [&](const auto id) { out.u64(id); });
            out.u64(profile.filter.applicable_categories);
            out.each(profile.filter.excluded_types, [&](const auto id) { out.u64(id); });
            out.u64(profile.filter.excluded_categories);
            if (profile.kind == sim::tactical::SpecialAbilityKind::force_healing) {
                out.text("space-healing-v1");
                out.fixed(profile.heal_range); out.fixed(profile.heal_percent); out.fixed(profile.heal_amount);
                out.u32(profile.heal_interval_frames); out.flag(profile.single_target_heal);
                out.text(profile.heal_sfx); out.text(profile.heal_particle); out.texts(profile.heal_target_bones);
                out.text(profile.heal_lightning); out.text(profile.heal_owner_bone);
                if (!profile.heal_owner_particle.empty()) {
                    out.text("healing-owner-particle-v1"); out.text(profile.heal_owner_particle);
                }
                for (const auto channel : profile.heal_target_colour) out.fixed(channel);
                for (const auto channel : profile.heal_owner_colour) out.fixed(channel);
                out.u32(profile.heal_target_light_frames); out.u32(profile.heal_owner_light_frames);
                out.u32(profile.heal_target_light_pulses); out.u32(profile.heal_owner_light_pulses);
                if (profile.heal_target_light_kind != sim::tactical::HealingLightKind::color_flash
                    || profile.heal_owner_light_kind != sim::tactical::HealingLightKind::color_flash) {
                    out.text("space-healing-light-kind-v1");
                    out.u32(static_cast<std::uint32_t>(profile.heal_target_light_kind));
                    out.u32(static_cast<std::uint32_t>(profile.heal_owner_light_kind));
                    if (profile.heal_target_light_kind == sim::tactical::HealingLightKind::two_way_pulse)
                        for (const auto channel : profile.heal_target_colour2) out.fixed(channel);
                    if (profile.heal_owner_light_kind == sim::tactical::HealingLightKind::two_way_pulse)
                        for (const auto channel : profile.heal_owner_colour2) out.fixed(channel);
                }
            }
            if (profile.kind == sim::tactical::SpecialAbilityKind::concentrate_fire) {
                out.text("concentrate-fire-v1");
                out.fixed(profile.target_damage_increase);
                out.fixed(profile.target_speed_decrease);
                out.u32(profile.concentrate_stacking_category);
            }
            if (profile.kind == sim::tactical::SpecialAbilityKind::energy_weapon
                || profile.kind == sim::tactical::SpecialAbilityKind::tractor_beam) {
                out.text("hero-beam-v1");
                out.fixed(profile.beam_min_range);
                out.fixed(profile.beam_max_range);
                out.fixed(profile.damage_per_frame);
                out.fixed(profile.target_speed_decrease);
                out.u32(profile.concentrate_stacking_category);
                out.u64(profile.doubled_speed_categories);
                out.text(profile.beam_owner_particle);
                out.text(profile.beam_owner_bone);
            }
            if (profile.kind == sim::tactical::SpecialAbilityKind::super_laser) {
                out.text("super-laser-v2");
                out.fixed(profile.beam_min_range); out.fixed(profile.beam_max_range);
                out.fixed(profile.damage_per_frame); out.u32(profile.fire_delay_frames);
                out.flag(profile.laser_face_target); out.flag(profile.laser_can_turn);
                out.fixed(profile.laser_turn_rate); out.fixed(profile.laser_firing_cone); out.fixed(profile.laser_fire_frame);
                out.u32(profile.laser_anim_sub_index); out.u32(profile.laser_continuation_frames);
                out.u32(profile.attack_clip_frames); out.fixed(profile.attack_clip_fps);
                for (const auto channel : profile.leech_colour) out.u8(channel);
                out.fixed(profile.leech_beam_width); out.u32(profile.leech_beam_frames);
                out.text(profile.beam_owner_particle); out.text(profile.beam_owner_bone); out.text(profile.leech_texture);
            }
            if (profile.kind == sim::tactical::SpecialAbilityKind::stealth) {
                out.text("stealth-v1");
                out.fixed(profile.stealth_transition);
                for (const auto channel : profile.stealth_colour) out.u8(channel);
            }
            if (profile.charged_blast) {
                out.text("CHARGED-BLAST-v1");
                out.u32(profile.charged_blast->charge_frames);
                out.fixed(profile.charged_blast->damage_multiplier);
                out.text(profile.charged_blast->charging_effect);
                out.text(profile.charged_blast->charged_effect);
                out.text(profile.charged_blast->activate_sfx);
            }
            if (profile.kind == sim::tactical::SpecialAbilityKind::leech_shields) {
                out.text("leech-shields-v1");
                out.fixed(profile.beam_min_range); out.fixed(profile.beam_max_range);
                out.fixed(profile.damage_per_frame); out.fixed(profile.leech_damage_bonus);
                out.u32(profile.leech_duration_frames); out.u32(profile.leech_beam_frames);
                for (const auto channel : profile.leech_colour) out.u8(channel);
                out.fixed(profile.leech_beam_width); out.text(profile.beam_owner_bone);
                out.text(profile.leech_texture); out.text(profile.leech_lightning); out.text(profile.leech_effect);
            }
            if (profile.kind == sim::tactical::SpecialAbilityKind::corrupt_systems) {
                out.text("corrupt-systems-v1");
                out.fixed(profile.corrupt_min_range); out.fixed(profile.corrupt_max_range);
                out.fixed(profile.corrupt_drain_per_frame); out.fixed(profile.corrupt_inaccuracy);
                out.u32(profile.corrupt_duration_frames);
                out.text(profile.corrupt_target_particle); out.text(profile.corrupt_owner_particle);
                out.text(profile.corrupt_activate_sfx);
            }
            if (profile.kind == sim::tactical::SpecialAbilityKind::absorb_blaster) {
                out.text("absorb-blaster-v1");
                out.fixed(profile.absorb_chance);
                out.fixed(profile.absorb_percentage);
                out.fixed(profile.absorb_amount);
                out.text(profile.absorb_activate_sfx);
            }
            if (profile.kind == sim::tactical::SpecialAbilityKind::redirect_blaster) {
                out.text("redirect-blaster-v1");
                out.fixed(profile.redirect_chance);
                out.fixed(profile.block_chance);
                out.fixed(profile.reaction_arc);
                out.fixed(profile.max_redirect_angle);
                out.flag(profile.turn_to_face_unblockable);
                out.text(profile.redirect_activate_sfx);
            }
            if (profile.kind == sim::tactical::SpecialAbilityKind::laser_defense) {
                out.text("laser-defense-v1");
                out.u32(profile.defence_duration_frames);
                out.u32(profile.defence_look_frames);
                out.u32(profile.defence_beam_frames);
                out.fixed(profile.defence_radius);
                out.fixed(profile.defence_min_travel);
                out.u32(profile.defence_categories);
                for (const auto channel : profile.defence_colour) out.u8(channel);
                out.fixed(profile.defence_beam_width);
                out.texts(profile.defence_bones);
                out.text(profile.defence_beam_texture);
                out.text(profile.defence_lightning_effect);
                out.text(profile.defence_zap_sfx);
            }
        };
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id);
            out.each(unit.special_abilities, special);
            out.each(unit.team_special_abilities, special);
        });
    }
}

void encode_production_campaign_extensions(Encoder& out, const UnitTables& tables) {
    // L2b: only a land table writes the flight layer; a space table's identity ignores every land row it carries.
    const auto tracked = [](const auto& row) { return row.flight_bounds.has_value(); };
    if (tables.domain == sim::tactical::BattleDomain::land
        && (std::any_of(tables.units.begin(), tables.units.end(), tracked)
            || std::any_of(tables.land_static_objects.begin(), tables.land_static_objects.end(), tracked))) {
        out.text("land-flight-layer-v1");
        const auto encode = [&](const auto& row) {
            const auto& box = row.flight_bounds;
            out.flag(box.has_value());
            if (!box) return;
            out.text(row.id);
            out.fixed(box->half_x); out.fixed(box->half_y); out.fixed(box->top); out.fixed(box->scale);
        };
        out.each(tables.units, encode);
        out.each(tables.land_static_objects, encode);
    }
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) { return unit.land_obstacle; })) {
        out.text("land-obstacle-v1");
        out.each(tables.units, [&](const UnitType& unit) { out.text(unit.id); out.flag(unit.land_obstacle); });
    }
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) {
            return unit.requires_base_power || unit.provides_base_power;
        })) {
        out.text("base-power-v1");
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id); out.flag(unit.requires_base_power); out.flag(unit.provides_base_power);
        });
    }
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) { return unit.production.weatherproof; })) {
        out.text("weatherproof-v1");
        out.each(tables.units, [&](const UnitType& unit) { out.text(unit.id); out.flag(unit.production.weatherproof); });
    }
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) { return unit.production.loss_lowers_tech; })) {
        out.text("tech-loss-v1"); // WPR-87
        out.each(tables.units, [&](const UnitType& unit) { out.text(unit.id); out.flag(unit.production.loss_lowers_tech); });
    }
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) {
            return !unit.production.retreat_prevention.empty();
        })) {
        out.text("retreat-prevention-v1");
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id);
            out.each(unit.production.retreat_prevention, [&](const Production::RetreatPrevention& ability) {
                out.text(ability.name); out.flag(ability.enabled);
            });
        });
    }
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) {
            return !unit.production.upgrade_object && !unit.production.combat_bonuses.empty();
        })) {
        out.text("hero-command-bonuses-v1");
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id);
            if (unit.production.upgrade_object) { out.u32(0); return; }
            out.each(unit.production.combat_bonuses, [&](const CombatBonus& bonus) {
                out.text(bonus.name); out.flag(bonus.enabled); out.text(bonus.specific_faction);
                out.each(bonus.excluded_containers, [&](const auto id) { out.u64(id); });
                out.each(bonus.filter.applicable_types, [&](const auto id) { out.u64(id); });
                out.u64(bonus.filter.applicable_categories);
                out.each(bonus.filter.excluded_types, [&](const auto id) { out.u64(id); });
                out.u64(bonus.filter.excluded_categories);
            });
        });
    }
    // WRB-05: an upgrade's Enable_Ability rows, bound as an extension for closures that have any.
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) {
            return !unit.production.ability_enables.empty();
        })) {
        out.text("ability-enables-v1");
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id);
            out.each(unit.production.ability_enables, [&](const AbilityEnable& enable) {
                out.text(enable.ability_name);
                out.texts(enable.types);
                out.texts(enable.categories);
                out.flag(enable.all_allies);
            });
        });
    }
    // WSL-49: bound only for closures with a garrison upgrade.
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) {
            return !unit.production.garrison_upgrades.empty();
        })) {
        out.text("garrison-upgrades-v1");
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id);
            out.each(unit.production.garrison_upgrades, [&](const auto& garrison) {
                out.texts(garrison.units);
                out.flag(garrison.all_allies);
            });
        });
    }
    // DG-24: bound only when a type has an effective fixed scatter radius, so older identities keep.
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) {
            return unit.fire_inaccuracy_fixed_radius.value_or(Fixed{}).raw() > 0;
        })) {
        out.text("fixed-scatter-radius-v1");
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id);
            out.fixed(unit.fire_inaccuracy_fixed_radius.value_or(Fixed{}));
        });
    }
    // WWP-72: zero and omission have identical aim behavior. Preserve older identities for
    // closures without an effective adjustment; bind nonzero adjustments as an extension.
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) {
            return unit.ranged_target_z_adjust.value_or(Fixed{}).raw() != 0;
        })) {
        out.text("height-adjusted-aim-v1");
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id);
            out.fixed(unit.ranged_target_z_adjust.value_or(Fixed{}));
        });
    }
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) { return unit.planetary_weapon.has_value(); })) {
        out.text("planetary-weapons-v1");
        for (const auto& unit : tables.units) {
            if (!unit.planetary_weapon) continue;
            out.text(unit.id);
            out.u32(unit.planetary_weapon->index);
            out.u32(unit.planetary_weapon->target_action);
            out.u64(unit.planetary_weapon->valid_targets);
        }
    }
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) { return unit.tactical_super_weapon.has_value(); })) {
        out.text("tactical-super-weapons-v2");
        for (const auto& unit : tables.units) {
            if (!unit.tactical_super_weapon) continue;
            out.text(unit.id);
            out.fixed(unit.tactical_super_weapon->start_distance);
            out.fixed(unit.tactical_super_weapon->attack_distance);
            out.fixed(unit.tactical_super_weapon->z_adjust);
            out.flag(unit.tactical_super_weapon->start_pos_match_target_z);
            out.fixed(unit.tactical_super_weapon->power_up_countdown_seconds);
            out.fixed(unit.tactical_super_weapon->attack_clip_seconds);
            out.fixed(unit.tactical_super_weapon->explosion_debris_creation_frame_delay);
            out.fixed(unit.tactical_super_weapon->post_destruction_wait_frames);
        }
    }
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) {
        return !unit.special_unlocks.empty() || unit.consume_after_special_fire;
    })) {
        out.text("special-unlocks-v1");
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id); out.flag(unit.consume_after_special_fire);
            out.each(unit.special_unlocks, [&](const UnitType::SpecialUnlock& unlock) {
                out.flag(unlock.enable); out.flag(unlock.all_allies); out.flag(unlock.reverse);
            });
        });
    }
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) {
        return std::any_of(unit.hardpoints.begin(), unit.hardpoints.end(),
            [](const Hardpoint& hardpoint) { return hardpoint.allows_special_weapon_use; });
    })) {
        out.text("hardpoint-special-weapon-v1");
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id);
            out.each(unit.hardpoints, [&](const Hardpoint& hardpoint) { out.flag(hardpoint.allows_special_weapon_use); });
        });
    }
    // WST-03: cloak-duration modifiers bind as an extension, so closures without one keep their identity.
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) {
            return !unit.production.stealth_duration_bonuses.empty();
        })) {
        out.text("stealth-duration-modifiers-v1");
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id);
            out.each(unit.production.stealth_duration_bonuses, [&](const StealthDurationBonus& bonus) {
                out.u32(bonus.stacking_category);
                out.fixed(bonus.multiplier);
                out.flag(bonus.all_allies);
            });
        });
    }
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const auto& unit) {
            return unit.tactical_bribe_cost || unit.bribe_corrupted_modifier || unit.bribe_uncorrupted_modifier;
        })) {
        out.text("tactical-bribe-cost-v1");
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id); out.fixed(unit.tactical_bribe_cost);
            out.fixed(unit.bribe_corrupted_modifier); out.fixed(unit.bribe_uncorrupted_modifier);
        });
    }
    if (!tables.campaign_scene && std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) {
            return std::any_of(unit.production.battlefield_bonuses.begin(), unit.production.battlefield_bonuses.end(),
                [](const BattlefieldBonus& bonus) { return bonus.reveal_delta != Fixed{}; });
        })) {
        // WBR-01: absent/neutral rows add no marker to ordinary stock closures.
        out.text("space-player-reveal-v1");
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id);
            out.each(unit.production.battlefield_bonuses, [&](const BattlefieldBonus& bonus) {
                out.text(bonus.name); out.u32(bonus.category); out.fixed(bonus.reveal_delta);
                out.flag(bonus.all_allies); out.flag(bonus.enabled);
            });
        });
    }
    if (!tables.campaign_scene && std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) {
            return std::any_of(unit.production.battlefield_bonuses.begin(), unit.production.battlefield_bonuses.end(),
                [](const BattlefieldBonus& bonus) {
                    return bonus.stealth_delta != Fixed{} || bonus.capture_delta != Fixed{} || bonus.special_weapons || bonus.reverse;
                });
        })) {
        // WBR-02..04: the other source-owned player ledgers bind as an extension of the reveal rows above.
        out.text("space-player-effects-v1");
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id);
            out.each(unit.production.battlefield_bonuses, [&](const BattlefieldBonus& bonus) {
                out.text(bonus.name); out.fixed(bonus.stealth_delta); out.fixed(bonus.capture_delta);
                out.flag(bonus.special_weapons); out.flag(bonus.reverse);
            });
        });
    }
    // WBR-04/05: the rows above already carry these fields. The marker separates content whose modifiers end or switch during
    // a battle from recordings and saves made when they did not.
    if (!tables.campaign_scene && tables.domain == sim::tactical::BattleDomain::space
        && std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) {
            return std::any_of(unit.production.battlefield_bonuses.begin(), unit.production.battlefield_bonuses.end(),
                [&](const BattlefieldBonus& bonus) { return bonus.reverse || !bonus.enabled || detail::hardpoint_switches(unit, bonus); });
        })) out.text("space-player-switches-v1");
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) {
            return std::any_of(unit.production.battlefield_bonuses.begin(), unit.production.battlefield_bonuses.end(),
                [](const BattlefieldBonus& bonus) { return bonus.deploy_delta != Fixed{}; });
        })) {
        out.text("land-deploy-time-v1"); // LR5-10
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id);
            out.each(unit.production.battlefield_bonuses,
                [&](const BattlefieldBonus& bonus) { out.fixed(bonus.deploy_delta); });
        });
    }
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) {
            return std::any_of(unit.production.battlefield_bonuses.begin(), unit.production.battlefield_bonuses.end(),
                [](const BattlefieldBonus& bonus) { return bonus.spares_landed_squads; });
        })) {
        out.text("land-landing-vulnerability-v1"); // LR5-23
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id);
            out.each(unit.production.battlefield_bonuses,
                [&](const BattlefieldBonus& bonus) { out.flag(bonus.spares_landed_squads); });
        });
    }
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) {
            return std::any_of(unit.production.battlefield_bonuses.begin(), unit.production.battlefield_bonuses.end(),
                [](const BattlefieldBonus& bonus) { return bonus.base_shield_upgrade; });
        })) {
        out.text("land-base-shield-upgrade-v1"); // LBS-01
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id);
            out.each(unit.production.battlefield_bonuses,
                [&](const BattlefieldBonus& bonus) { out.flag(bonus.base_shield_upgrade); });
        });
    }
    // Land only: a space battle reads neither field, so its identity and its recordings stay as they were.
    if (tables.domain == sim::tactical::BattleDomain::land
        && std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) {
            return unit.consume_after_bombard || std::any_of(unit.production.battlefield_bonuses.begin(),
                unit.production.battlefield_bonuses.end(), [](const BattlefieldBonus& bonus) { return bonus.planetary_bombardment; });
        })) {
        out.text("land-bombard-card-v1"); // LC-68
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id); out.flag(unit.consume_after_bombard);
            out.each(unit.production.battlefield_bonuses,
                [&](const BattlefieldBonus& bonus) { out.flag(bonus.planetary_bombardment); });
        });
    }
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) {
            return unit.consume_after_bombing || std::any_of(unit.production.battlefield_bonuses.begin(),
                unit.production.battlefield_bonuses.end(), [](const BattlefieldBonus& bonus) { return bonus.bombing_runs; });
        })) {
        out.text("land-bombing-card-v1"); // LC-61
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id); out.flag(unit.consume_after_bombing);
            out.each(unit.production.battlefield_bonuses,
                [&](const BattlefieldBonus& bonus) { out.flag(bonus.bombing_runs); });
        });
    }
    if (!tables.campaign_scene && tables.domain == sim::tactical::BattleDomain::land
        && std::any_of(tables.units.begin(), tables.units.end(),
            [](const UnitType& unit) { return !unit.production.bounties.empty(); })) {
        out.text("land-bounty-v1"); // WGCH-164: card rows and multiplayer victim values
        for (const auto& row : tables.constants.bounty_mp) { out.u64(row.category); out.fixed(row.value); }
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id); out.fixed(unit.bounty_mp);
            out.each(unit.production.bounties, [&](const Production::Bounty& row) {
                out.fixed(row.percentage); out.u32(static_cast<std::uint32_t>(row.category)); out.flag(row.all_allies);
                out.each(row.factions, [&](const auto& faction) { out.text(faction); });
            });
        });
    }
    if (tables.campaign_scene) {
        out.text("campaign-salvage-v1"); out.flag(tables.campaign_multiplayer);
        for (const auto* list : {&tables.constants.bounty_sp, &tables.constants.bounty_mp})
            out.each(*list, [&](const auto& row) { out.u64(row.category); out.fixed(row.value); });
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id); out.fixed(unit.bounty_sp); out.fixed(unit.bounty_mp);
            out.each(unit.production.bounties, [&](const Production::Bounty& row) {
                out.fixed(row.percentage); out.u32(static_cast<std::uint32_t>(row.category)); out.flag(row.all_allies);
                out.each(row.factions, [&](const auto& faction) { out.text(faction); });
            });
        });
        if (!tables.campaign_multiplayer && tables.domain == sim::tactical::BattleDomain::space) {
            out.text("campaign-capture-countdown-v1"); // WHZ-40: also marks battles that take the default
            out.fixed(tables.constants.space_capture_countdown);
        }
        out.text("campaign-space-scene-v2");
        out.each(tables.campaign_ability_locks, [&](const CampaignAbilityLock& lock) {
            out.u32(lock.player); out.text(lock.type); out.text(lock.name); out.flag(lock.enabled);
        });
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id); out.text(unit.campaign_ship_class); out.flag(unit.campaign_hyperspace);
            out.each(unit.production.battlefield_bonuses, [&](const BattlefieldBonus& bonus) {
                out.text(bonus.name); out.u32(bonus.category); out.fixed(bonus.defence); out.fixed(bonus.reveal_delta);
                out.flag(bonus.all_allies); out.flag(bonus.enabled);
            });
            if (unit.spawner) for (unsigned tech = 0; tech < 6; ++tech) {
                out.each(unit.spawner->campaign_starting[tech], [&](const SpawnEntry& entry) { encode(out, entry); });
                out.each(unit.spawner->campaign_reserves[tech], [&](const SpawnEntry& entry) { encode(out, entry); });
            }
        });
    }
}

} // namespace

std::vector<std::uint8_t> canonical_encoding(const UnitTables& tables) {
    Encoder out;
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) {
        return !unit.production.income.empty() || !unit.production.income_bonuses.empty();
    })) out.text("income-activation-sharing-v1"); // PU-08/09: changed production encoding
    encode_core_table_rows(out, tables);
    encode_capture_lifecycle_extensions(out, tables);
    encode_projectile_hero_extensions(out, tables);
    encode_special_ability_extensions(out, tables);
    encode_production_campaign_extensions(out, tables);
    if (!tables.campaign_scene && tables.domain == sim::tactical::BattleDomain::space
        && std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) {
            if (!unit.spawner) return false;
            for (unsigned tech = 1; tech < 6; ++tech)
                if (!unit.spawner->campaign_starting[tech].empty() || !unit.spawner->campaign_reserves[tech].empty()) return true;
            return false;
        })) {
        out.text("space-garrison-tiers-v1");
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id);
            out.flag(unit.spawner.has_value());
            if (unit.spawner) for (unsigned tech = 1; tech < 6; ++tech) {
                out.each(unit.spawner->campaign_starting[tech], [&](const SpawnEntry& entry) { encode(out, entry); });
                out.each(unit.spawner->campaign_reserves[tech], [&](const SpawnEntry& entry) { encode(out, entry); });
            }
        });
    }
    // SSU-09: which loaded units are lookup-only binds as a trailing record; tables without any keep their bytes.
    if (!tables.script_named.empty()) {
        out.text("script-named-types-v1");
        out.each(tables.script_named, [&](const std::string& id) { out.text(id); });
    }
    // BF-2: a land table binds its domain as a trailing record; space tables keep their bytes.
    if (tables.domain != sim::tactical::BattleDomain::space) {
        out.text("land-domain-variants-v1");
        out.u32(static_cast<std::uint32_t>(tables.domain));
    }
    // L2a: land company profiles bind as a trailing record only when a land load produced some.
    for (const auto& unit : tables.units) if (unit.spawn_attack) {
        const auto& p = *unit.spawn_attack;
        out.text("land-spawn-attack-v1"); out.text(unit.id); out.u32(static_cast<std::uint32_t>(p.object));
        out.fixed(p.min_range); out.fixed(p.max_range); out.fixed(p.trigger_radius);
        out.fixed(p.damage); out.fixed(p.radius); out.u32(p.delay); out.u32(p.interval);
    }
    if (tables.domain == sim::tactical::BattleDomain::land && !tables.land_companies.empty()) {
        out.text("land-companies-v8");
        out.text("land-tail-format-2");
        out.each(tables.land_companies, [&](const LandCompany& company) {
            out.text(company.id);
            out.text(company.xml_type);
            out.text(company.transport);
            out.flag(company.landing.present); out.text(company.landing.type); out.text(company.landing.model);
            out.fixed(company.landing.hover_offset); out.flag(company.landing.use_bounds_z); out.flag(company.landing.valid_target);
            out.fixed(company.landing.half_x); out.fixed(company.landing.half_y);
            out.u32(company.landing.landing_clip_frames); out.u32(company.landing.takeoff_clip_frames);
            out.fixed(company.landing.landing_clip_fps); out.fixed(company.landing.takeoff_clip_fps);
            out.flag(company.population_value.has_value()); out.u32(company.population_value.value_or(0));
            out.flag(company.direct_object);
            out.flag(company.max_squad_size.has_value());
            out.u32(company.max_squad_size.value_or(0));
            out.text(company.team_type);
            out.flag(company.team_type_authored);
            out.text(company.team_locomotor); out.fixed(company.team_formation_spacing);
            if (company.team_prediction_interval) { out.text("team-prediction"); out.fixed(company.team_prediction_interval); }
            out.fixed(company.team_max_speed);
            out.u8(static_cast<std::uint8_t>(company.team_collision_class)); out.fixed(company.team_max_jiggle);
            out.u32(company.container_occupation_width);
            out.fixed(company.formation_spacing);
            out.each(company.locomotion, [&](const LandLocomotionData& value) {
                out.fixed(value.acceleration); out.fixed(value.deceleration);
                out.fixed(value.rate_of_turn); out.fixed(value.stopped_rate_of_turn);
                out.fixed(value.scale_factor); out.fixed(value.soft_radius); out.u32(value.occupation_width);
                out.fixed(value.hard_x); out.fixed(value.hard_y);
                out.fixed(value.collision_x); out.fixed(value.collision_y);
                out.fixed(value.formation_spacing); out.u8(static_cast<std::uint8_t>(value.collision_class));
                if (value.prediction_interval) { out.text("member-prediction"); out.fixed(value.prediction_interval); }
                out.u8(static_cast<std::uint8_t>(value.formation_grouping));
                out.fixed(value.min_speed_fraction_for_turn); out.fixed(value.close_enough_angle);
                out.fixed(value.secondary_angle); out.fixed(value.secondary_min);
                out.fixed(value.secondary_max); out.fixed(value.secondary_in_place);
                out.flag(value.walk_transition); out.flag(value.has_pre_turn_animation);
                out.fixed(value.movement_animation_speed); out.flag(value.start_clip_read);
                out.u32(value.start_clip_frames); out.fixed(value.start_clip_fps);
                if (value.stride_frames[1]) {
                    out.fixed(value.stopped_rate_of_turn);
                    if (value.has_pre_turn_animation) {
                        out.fixed(value.rotation_animation_speed);
                        for (const auto frames : value.pivot_frames) out.u32(frames);
                        for (const auto rate : value.pivot_fps) out.fixed(rate);
                    }
                    for (const auto frames : value.stride_frames) out.u32(frames);
                    for (const auto rate : value.stride_fps) out.fixed(rate);
                }
            });
            out.each(company.members, [&](const LandCompanyMember& member) {
                out.text(member.type);
                out.u8(static_cast<std::uint8_t>(member.kind));
                out.text(member.locomotor);
                out.text(member.movement_class);
                out.flag(member.create_team);
                out.flag(member.named_hero);
                out.flag(member.generic_hero);
                out.flag(member.stay_in_transport);
                out.text(member.unique_ground_unit);
                out.fixed(member.max_speed);
            });
        });
    }
    // #10877: keep the old bytes for tables without ordinary land clearance, including jump-only offsets.
    if (tables.domain == sim::tactical::BattleDomain::land) {
        const auto has_spans = [](const LandCompany& company) {
            return std::any_of(company.locomotion.begin(), company.locomotion.end(),
                [](const LandLocomotionData& row) { return row.overall_length || row.overall_width; });
        };
        if (std::any_of(tables.land_companies.begin(), tables.land_companies.end(), has_spans)) {
            out.text("land-ground-pose-v1");
            out.each(tables.land_companies, [&](const LandCompany& company) {
                out.each(company.locomotion, [&](const LandLocomotionData& row) {
                    out.fixed(row.overall_length); out.fixed(row.overall_width);
                });
            });
        }
        const auto has_clearance = [](const LandCompany& company) {
            return std::any_of(company.locomotion.begin(), company.locomotion.end(),
                [](const LandLocomotionData& row) { return row.clearance.has_value(); });
        };
        if (std::any_of(tables.land_companies.begin(), tables.land_companies.end(), has_clearance)) {
            out.text("land-member-clearance-v1");
            out.each(tables.land_companies, [&](const LandCompany& company) {
                out.each(company.locomotion, [&](const LandLocomotionData& row) { out.fixed(row.clearance); });
            });
        }
        // PL-02: a console spawn is tried with the model's box where it lies, so its centre is simulation content.
        const auto off_centre = [](const LandCompany& company) {
            return std::any_of(company.locomotion.begin(), company.locomotion.end(),
                [](const LandLocomotionData& row) { return row.collision_centre_x != Fixed{} || row.collision_centre_y != Fixed{}; });
        };
        if (std::any_of(tables.land_companies.begin(), tables.land_companies.end(), off_centre)) {
            out.text("land-model-box-centre-v1");
            out.each(tables.land_companies, [&](const LandCompany& company) {
                out.each(company.locomotion, [&](const LandLocomotionData& row) {
                    out.fixed(row.collision_centre_x); out.fixed(row.collision_centre_y);
                });
            });
        }
        // LR5-14: keep the old bytes for tables in which every unit walks off its transport.
        const auto stays_put = [](const LandCompany& company) {
            return std::any_of(company.locomotion.begin(), company.locomotion.end(),
                [](const LandLocomotionData& row) { return !row.reinforcements_move; });
        };
        if (std::any_of(tables.land_companies.begin(), tables.land_companies.end(), stays_put)) {
            out.text("land-reinforcements-move-v1");
            out.each(tables.land_companies, [&](const LandCompany& company) {
                out.each(company.locomotion, [&](const LandLocomotionData& row) { out.flag(row.reinforcements_move); });
            });
        }
        const auto has_loiter = [](const LandCompany& company) {
            return std::any_of(company.locomotion.begin(), company.locomotion.end(),
                [](const LandLocomotionData& row) { return row.strafe_distance.has_value() || row.loiter_speed.has_value(); });
        };
        if (std::any_of(tables.land_companies.begin(), tables.land_companies.end(), has_loiter)) {
            out.text("land-flyer-loiter-v7");
            out.each(tables.units, [&](const UnitType& unit) {
                out.fixed(unit.ranged_target_z_adjust.value_or(Fixed::from_raw(6 * Fixed::scale)));
            });
            out.each(tables.land_companies, [&](const LandCompany& company) {
                out.each(company.locomotion, [&](const LandLocomotionData& row) {
                    out.fixed(row.loiter_speed); out.fixed(row.strafe_distance); out.fixed(row.prepare_strafe_height); out.fixed(row.flight_lift);
                });
            });
        }
    }
    // LR4-05/06 (#6993): what a producer's menu charges for a company is gameplay content. A trailing record, written only when a
    // company authors a purchase row, so a table without one keeps its bytes.
    if (tables.domain == sim::tactical::BattleDomain::land) {
        const auto purchasable = [](const LandCompany& company) {
            const auto& production = company.production;
            return production.build_cost_multiplayer || production.build_time_seconds || !production.production_queue.empty()
                || production.lifetime_player || production.current_player || production.lifetime_allies
                || production.current_allies || !production.prerequisites.empty();
        };
        if (std::any_of(tables.land_companies.begin(), tables.land_companies.end(), purchasable)) {
            out.text("land-company-production-v1");
            for (const auto& company : tables.land_companies) {
                if (!purchasable(company)) continue;
                const auto& production = company.production;
                out.text(company.id);
                out.fixed(production.build_cost_multiplayer);
                out.fixed(production.build_time_seconds);
                out.text(production.production_queue);
                for (const auto limit : {production.lifetime_player, production.current_player,
                         production.lifetime_allies, production.current_allies}) {
                    out.flag(limit.has_value());
                    if (limit) out.u32(*limit);
                }
                out.texts(production.prerequisites);
            }
        }
    }
    // G-01: containment inputs are part of the land content identity.
    if (tables.domain == sim::tactical::BattleDomain::land) {
        out.text("land-garrison-v2");
        // LC-53: identify the structure rows in the same team, member and static order.
        std::vector<std::uint32_t> structures;
        std::uint32_t ordinal{};
        const auto garrison = [&](const LandGarrisonData& row) {
            if (row.structure) structures.push_back(ordinal);
            ++ordinal;
            out.flag(row.entrant); out.flag(row.host); out.flag(row.hovering);
            out.texts(row.categories); out.u32(row.value); out.u32(row.slots); out.u32(row.guns);
            out.fixed(row.radius); out.fixed(row.enter_distance); out.fixed(row.exit_distance); out.fixed(row.scale);
            out.each(row.bones, [&](const BonePoint& bone) { encode(out, bone); });
        };
        out.each(tables.land_companies, [&](const LandCompany& company) {
            out.text(company.id); garrison(company.team_garrison);
            out.each(company.member_garrisons, [&](const LandGarrisonData& row) { garrison(row); });
        });
        out.each(tables.land_static_objects, [&](const LandStaticObject& row) {
            out.text(row.id); garrison(row.garrison);
        });
        if (!structures.empty()) {
            out.text("land-garrison-structures-v1");
            out.each(structures, [&](std::uint32_t index) { out.u32(index); });
        }
    }
    if (!tables.land_scattering_factions.empty()) {
        out.text("land-scatter-factions-v1");
        out.each(tables.land_scattering_factions, [&](const std::uint64_t faction) { out.u64(faction); });
    }
    if (tables.domain == sim::tactical::BattleDomain::land && !tables.land_movement_classes.empty()) {
        out.text("land-movement-classes-v1");
        out.each(tables.land_movement_classes, [&](const LandTraversalDefinition& value) {
            out.text(value.name);
            out.each(value.passabilities, [&](const std::string& name) { out.text(name); });
        });
    }
    if (tables.domain == sim::tactical::BattleDomain::land && !tables.land_static_objects.empty()) {
        out.text("land-static-objects-v6");
        out.each(tables.land_static_objects, [&](const LandStaticObject& row) {
            out.flag(row.hq_victory_relevant);
            out.flag(row.victory_relevant); out.flag(row.land_victory_relevant);
            out.text(row.id); out.text(row.xml_type); out.text(row.proxy_type); out.flag(row.land_obstacle);
            out.fixed(row.width); out.fixed(row.height); out.fixed(row.x_offset); out.fixed(row.y_offset);
            out.flag(row.fine_tune.has_value()); out.flag(row.fine_tune.value_or(false));
            out.flag(row.collision_class.has_value());
            out.u32(row.collision_class ? static_cast<std::uint32_t>(*row.collision_class) : 0U); // LE-OCCUPY
            out.text(row.secondary_passability); out.text(row.override_passability);
            out.each(row.behaviors, [&](const std::string& behavior) { out.text(behavior); });
            out.text(row.model_path); out.fixed(row.scale_factor); out.flag(row.model_present);
            out.flag(row.collision_bounds.has_value());
            if (row.collision_bounds) { out.vec3(row.collision_bounds->min); out.vec3(row.collision_bounds->max); }
            out.each(row.collision_meshes, [&](const CollisionMesh& mesh) {
                out.text(mesh.name);
                out.u32(static_cast<std::uint32_t>(mesh.triangles.size()));
                for (const auto& triangle : mesh.triangles)
                    for (const auto& corner : triangle) out.vec3(corner);
            });
            // LS reinforcement (#5894): the capture, capacity and reinforcement rows.
            out.flag(row.reinforcement_point); out.flag(row.capture_point); out.flag(row.energy_pool);
            out.flag(row.hide_when_fogged); out.flag(row.dummy_tooltip);
            out.flag(row.immune_to_damage); out.flag(row.valid_target);
            out.flag(row.influences_capture); out.flag(row.ownership_sticks); out.text(row.affiliation);
            out.fixed(row.reinforcement_enabling_radius); out.fixed(row.reinforcement_prevention_radius);
            out.fixed(row.capture_radius); out.fixed(row.capture_seconds);
            out.u64(static_cast<std::uint64_t>(row.additional_population_capacity));
        });
        if (std::any_of(tables.land_static_objects.begin(), tables.land_static_objects.end(),
                [](const auto& row) { return row.domination_relevant; })) {
            out.text("land-domination-points-v1");
            out.each(tables.land_static_objects, [&](const auto& row) { out.flag(row.domination_relevant); });
        }
        if (std::any_of(tables.land_static_objects.begin(), tables.land_static_objects.end(),
                [](const auto& row) { return !row.lua_script.empty(); })) {
            out.text("land-object-scripts-v1");
            out.each(tables.land_static_objects, [&](const auto& row) { out.text(row.lua_script); });
        }
    }
    // LS shoot PR 1: the rows of a land body that the core unit encoding does not carry. Space tables never write it.
    if (tables.domain == sim::tactical::BattleDomain::land && !tables.units.empty()) {
        out.text("land-combat-rows-v2");
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id); out.flag(unit.dead_projectile_collision); out.flag(unit.influences_capture);
            out.texts(unit.death_clones); out.fixed(unit.death_fade_time); out.fixed(unit.death_persistence_duration);
        });
    }
    // WLAB-01, WLAB-03, WLAB-11 (#3238): the ability rows of the land bodies and of the companies and their containers
    // that the core unit encoding does not carry (the GUI_Activated_Ability_Name binding, the company rows). Written only
    // when some land row authors an ability, so a land table without any keeps its bytes.
    if (tables.domain == sim::tactical::BattleDomain::land
        && (std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) { return !unit.abilities.empty(); })
            || std::any_of(tables.land_companies.begin(), tables.land_companies.end(), [](const LandCompany& company) {
                   return !company.abilities.empty() || !company.team_abilities.empty(); }))) {
        out.text("land-ability-rows-v1");
        const auto row = [&](const Ability& ability) {
            out.text(ability.type); out.text(ability.gui_activated_ability_name);
            if (ability.type == "MAXIMUM_FIREPOWER") {
                out.text(ability.projectile_override); out.u32(ability.projectile_index);
            }
            if (ability.shield_flare) {
                out.text("shield-flare-v1"); out.fixed(ability.shield_flare->radius);
                out.fixed(ability.shield_flare->max_damage); out.fixed(ability.shield_flare->charge_seconds);
            }
            out.fixed(ability.expiration_seconds); out.fixed(ability.recharge_seconds);
            out.each(ability.modifiers, [&](const ModMultiplier& modifier) { out.text(modifier.modifier); out.fixed(modifier.value); });
            out.flag(ability.supports_autofire);
        };
        out.each(tables.units, [&](const UnitType& unit) {
            out.text(unit.id);
            out.each(unit.abilities, row);
        });
        out.each(tables.land_companies, [&](const LandCompany& company) {
            out.text(company.id);
            out.each(company.abilities, row);
            out.each(company.team_abilities, row);
        });
    }
    // WLAB-70: a squad lays its mines from the container's row, so the companies' and containers' payloads count as well.
    // Written only when some company row holds one, so a land table without any keeps its bytes.
    if (tables.domain == sim::tactical::BattleDomain::land) {
        const auto holds = [](const Ability& ability) { return ability.land_payload.has_value(); };
        if (std::any_of(tables.land_companies.begin(), tables.land_companies.end(), [&](const LandCompany& company) {
                return std::any_of(company.abilities.begin(), company.abilities.end(), holds)
                    || std::any_of(company.team_abilities.begin(), company.team_abilities.end(), holds); })) {
            out.text("land-company-payload-v1");
            const auto row = [&](const Ability& ability) {
                out.text(ability.type); out.flag(ability.land_payload.has_value());
                if (ability.land_payload) encode_land_payload(out, ability);
            };
            out.each(tables.land_companies, [&](const LandCompany& company) {
                out.text(company.id); out.each(company.abilities, row); out.each(company.team_abilities, row);
            });
        }
    }
    // WLAB-15 (#3239): STIM_PACK's self-damage share. Written only when some land row authors one, so a land table without
    // any keeps its bytes.
    if (tables.domain == sim::tactical::BattleDomain::land) {
        const auto authors = [](const Ability& ability) { return ability.damage_percent_when_activated.has_value(); };
        const bool any = std::any_of(tables.units.begin(), tables.units.end(), [&](const UnitType& unit) {
                             return std::any_of(unit.abilities.begin(), unit.abilities.end(), authors); })
            || std::any_of(tables.land_companies.begin(), tables.land_companies.end(), [&](const LandCompany& company) {
                   return std::any_of(company.abilities.begin(), company.abilities.end(), authors)
                       || std::any_of(company.team_abilities.begin(), company.team_abilities.end(), authors); });
        if (any) {
            out.text("land-ability-activation-damage-v1");
            const auto row = [&](const Ability& ability) { out.text(ability.type); out.fixed(ability.damage_percent_when_activated); };
            out.each(tables.units, [&](const UnitType& unit) { out.text(unit.id); out.each(unit.abilities, row); });
            out.each(tables.land_companies, [&](const LandCompany& company) {
                out.text(company.id); out.each(company.abilities, row); out.each(company.team_abilities, row);
            });
        }
    }
    // AB-73, WLAB-82: an ability's authored armor type, in either domain. Written only when some row authors one.
    {
        const auto authors = [](const Ability& ability) { return !ability.armor_type.empty(); };
        const auto lists = [&](const auto& rows) { return std::any_of(rows.begin(), rows.end(), authors); };
        if (std::any_of(tables.units.begin(), tables.units.end(),
                [&](const UnitType& unit) { return lists(unit.abilities) || lists(unit.team_abilities); })
            || std::any_of(tables.land_companies.begin(), tables.land_companies.end(),
                [&](const LandCompany& company) { return lists(company.abilities) || lists(company.team_abilities); })) {
            out.text("ability-armor-type-v1");
            const auto row = [&](const Ability& ability) { out.text(ability.type); out.text(ability.armor_type); };
            out.each(tables.units, [&](const UnitType& unit) {
                out.text(unit.id); out.each(unit.abilities, row); out.each(unit.team_abilities, row);
            });
            out.each(tables.land_companies, [&](const LandCompany& company) {
                out.text(company.id); out.each(company.abilities, row); out.each(company.team_abilities, row);
            });
        }
    }
    // WLAB-16 (#3239): the locomotor names of the land types that use several. Written only when some land row does.
    if (tables.domain == sim::tactical::BattleDomain::land && std::any_of(tables.units.begin(), tables.units.end(),
            [](const UnitType& unit) { return unit.uses_multiple_locomotors; })) {
        out.text("land-locomotor-names-v1");
        out.each(tables.units, [&](const UnitType& unit) {
            if (!unit.uses_multiple_locomotors) return;
            out.text(unit.id); out.text(unit.primary_locomotor_name); out.text(unit.secondary_locomotor_name);
        });
    }
    // WLAB-16 (#7084): the jet-pack flight tags of the land types that author them. Written only when some land row does.
    if (tables.domain == sim::tactical::BattleDomain::land && std::any_of(tables.units.begin(), tables.units.end(),
            [](const UnitType& unit) { return unit.land_jump.has_value(); })) {
        out.text("land-jump-v1");
        out.each(tables.units, [&](const UnitType& unit) {
            if (!unit.land_jump) return;
            out.text(unit.id); out.fixed(unit.land_jump->alternate_max_speed); out.fixed(unit.land_jump->max_lift);
            out.fixed(unit.land_jump->hover_offset); out.fixed(unit.land_jump->alternate_rate_of_turn);
        });
    }
    // WLAB-19, WLAB-71 (#3239): the land types with more than one projectile type (their count and second projectile) and the
    // nested permanent weapon swap. Written only when some land row has either, so a land table without any keeps its bytes.
    if (tables.domain == sim::tactical::BattleDomain::land && std::any_of(tables.units.begin(), tables.units.end(),
            [](const UnitType& unit) { return unit.projectile_type_count > 1 || unit.permanent_weapon_swap.has_value(); })) {
        out.text("land-weapon-swap-v1");
        out.each(tables.units, [&](const UnitType& unit) {
            if (unit.projectile_type_count <= 1 && !unit.permanent_weapon_swap) return;
            out.text(unit.id); out.u32(unit.projectile_type_count); out.text(unit.alternate_projectile);
            out.flag(unit.permanent_weapon_swap.has_value());
            if (!unit.permanent_weapon_swap) return;
            out.text(unit.permanent_weapon_swap->name); out.u32(unit.permanent_weapon_swap->weapon_index);
            out.flag(unit.permanent_weapon_swap->initially_enabled); out.flag(unit.permanent_weapon_swap->automatic);
            if (unit.permanent_weapon_swap->market_purchase_required) out.text("market-ability-v1");
        });
    }
    // WLAB-08 (#3238): the Force-disabling carriers of a land table (the behaviour's authored radius). Written only when some
    // land row is one, so a land table without any keeps its bytes. The window constant is a game constant scalar.
    if (tables.domain == sim::tactical::BattleDomain::land
        && std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) { return unit.force_disable_range.has_value(); })) {
        out.text("land-force-disablers-v1");
        out.each(tables.units, [&](const UnitType& unit) {
            if (!unit.force_disable_range) return;
            out.text(unit.id); out.fixed(unit.force_disable_range);
        });
    }
    // LBS-01: the land base shield rows. Written only when some land row has one.
    if (tables.domain == sim::tactical::BattleDomain::land
        && std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) { return unit.base_shield.has_value(); })) {
        out.text("land-base-shields-v1");
        out.each(tables.units, [&](const UnitType& unit) {
            if (!unit.base_shield) return;
            out.text(unit.id); out.fixed(unit.base_shield->radius);
            out.flag(unit.base_shield->always_off); out.flag(unit.base_shield->requires_power);
            out.u32(static_cast<std::uint32_t>(unit.base_shield->dome.triangles.size()));
            for (const auto triangle : unit.base_shield->dome.triangles)
                for (const auto& corner : triangle) out.vec3(corner);
        });
    }
    // LBS-07: the land rows a raised enemy base shield acts on. Written only when some land row has the behaviour.
    if (tables.domain == sim::tactical::BattleDomain::land
        && std::any_of(tables.units.begin(), tables.units.end(), [](const UnitType& unit) { return unit.affected_by_shield; })) {
        out.text("land-shield-affected-v1");
        out.each(tables.units, [&](const UnitType& unit) {
            if (!unit.affected_by_shield) return;
            out.text(unit.id); out.text(unit.base_shield_penetration_particle);
        });
    }
    // LC-86 (#6183): the fog inputs of the placed static rows. Written only when a row reveals or samples, so a land table whose
    // statics never reveal keeps its bytes.
    if (tables.domain == sim::tactical::BattleDomain::land && std::any_of(tables.land_static_objects.begin(),
            tables.land_static_objects.end(), [](const LandStaticObject& row) { return row.fog.reveal || row.fog.multisample; })) {
        out.text("land-static-reveal-v1");
        out.each(tables.land_static_objects, [&](const LandStaticObject& row) {
            out.text(row.id); out.flag(row.fog.reveal); out.fixed(row.fog.range); out.fixed(row.fog.dense_multiplier);
            out.flag(row.fog.multisample); out.fixed(row.fog.box_x_offset); out.fixed(row.fog.box_y_offset);
            out.fixed(row.fog.custom_hard_x); out.fixed(row.fog.custom_hard_y);
            out.fixed(row.collision_half_x); out.fixed(row.collision_half_y);
        });
    }
    return out.take();
}

std::array<std::uint8_t, 32> content_identity(const UnitTables& tables) {
    std::optional<gc_profile::Scope> phase; // #9742: diagnostic counters only
    phase.emplace(gc_profile::Phase::id_encode);
    const auto bytes = canonical_encoding(tables);
    phase.emplace(gc_profile::Phase::id_sha);
    return core::sha256(std::span<const std::uint8_t>(bytes));
}

} // namespace eawr::units
