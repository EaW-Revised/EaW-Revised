#include "eawr/sim/tactical/combat.hpp"
#include "eawr/sim/tactical/abilities.hpp"

#include "../math/wide.hpp"
#include "../replay_internal.hpp"
#include "combat_internal.hpp"
#include "motion_internal.hpp"
#include "rocket_internal.hpp"
#include "tactical_internal.hpp"

#include "eawr/sim/math/geometry.hpp"
#include "eawr/sim/math/trig.hpp"

#include <algorithm>
#include <bit>
#include <cstdlib>
#include <functional>
#include <limits>
#include <string>
#include <utility>

namespace eawr::sim::tactical {

const std::optional<ShotProfile>& lucky_shot(const WeaponProfile& weapon, const TypeId holder) noexcept {
    const auto found = std::lower_bound(weapon.lucky_shots.begin(), weapon.lucky_shots.end(), holder,
        [](const HolderShotProfile& entry, const TypeId type) { return entry.holder < type; });
    static const std::optional<ShotProfile> empty;
    return found != weapon.lucky_shots.end() && found->holder == holder ? found->shot : empty;
}

namespace {

constexpr std::int64_t one_raw = math::Fixed::scale;

[[nodiscard]] constexpr std::uint64_t mix64(std::uint64_t value) noexcept {
    value += 0x9e3779b97f4a7c15ULL;
    value = (value ^ (value >> 30U)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27U)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31U);
}

[[nodiscard]] bool within_distance(const math::Fixed value, const std::int64_t limit_units) noexcept {
    const auto limit = limit_units * one_raw;
    return value.raw() >= -limit && value.raw() <= limit;
}

[[nodiscard]] bool point_in_bounds(const math::Vec3& point) noexcept {
    return within_distance(point.x, max_combat_distance) && within_distance(point.y, max_combat_distance)
        && within_distance(point.z, max_combat_distance);
}

} // namespace

const CombatProfile* CombatTable::find(const TypeId type_id) const noexcept {
    const auto found = std::lower_bound(profiles.begin(), profiles.end(), type_id,
        [](const CombatProfile& profile, const TypeId id) { return profile.type_id < id; });
    return found != profiles.end() && found->type_id == type_id ? &*found : nullptr;
}

std::optional<std::uint32_t> CombatTable::find_priority_set(const std::string_view name) const noexcept {
    const auto same = [](const std::string_view left, const std::string_view right) noexcept {
        return left.size() == right.size() && std::equal(left.begin(), left.end(), right.begin(), [](const char a, const char b) {
            const auto lower = [](const char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; };
            return lower(a) == lower(b);
        });
    };
    for (std::size_t index = 0; index < priority_set_ids.size(); ++index)
        if (same(priority_set_ids[index], name)) return static_cast<std::uint32_t>(index);
    return std::nullopt;
}

const CombatProfile* CombatTable::find_target_type(const TypeId type_id) const noexcept {
    if (const auto* active = find(type_id)) return active;
    const auto found = std::lower_bound(retaliation_team_types.begin(), retaliation_team_types.end(), type_id,
        [](const CombatProfile& profile, const TypeId id) { return profile.type_id < id; });
    return found != retaliation_team_types.end() && found->type_id == type_id ? &*found : nullptr;
}

const TargetFootprint* CombatTable::footprint(const TypeId type_id) const noexcept {
    const auto found = std::lower_bound(footprints.begin(), footprints.end(), type_id,
        [](const TargetFootprint& entry, const TypeId id) { return entry.type_id < id; });
    return found != footprints.end() && found->type_id == type_id ? &*found : nullptr;
}

const CombatProfile* CombatTable::find_avoidance_type(const TypeId type_id) const noexcept {
    const auto found = std::lower_bound(avoidance_obstacles.begin(), avoidance_obstacles.end(), type_id,
        [](const CombatProfile& profile, const TypeId id) { return profile.type_id < id; });
    if (found != avoidance_obstacles.end() && found->type_id == type_id) return &*found;
    return find_target_type(type_id);
}

core::Result<void> validate_combat(const CombatTable& table) {
    const auto invalid = [](const std::string& message) {
        return core::Result<void>::failure(detail::diagnostic(diagnostic_codes::invalid_setup, "combat table: " + message));
    };
    if (!std::is_sorted(table.unit_ai_types.begin(), table.unit_ai_types.end())
        || std::adjacent_find(table.unit_ai_types.begin(), table.unit_ai_types.end()) != table.unit_ai_types.end()) {
        return invalid("unit-AI types must be strictly ascending");
    }
    TypeId previous_team_type{};
    for (const auto& team : table.retaliation_team_types) {
        if (team.type_id <= previous_team_type || table.find(team.type_id) || !team.weapons.empty())
            return invalid("retaliation team metadata must be strictly ascending and have no active combat profile");
        previous_team_type = team.type_id;
    }
    if (!std::is_sorted(table.pad_neutral_factions.begin(), table.pad_neutral_factions.end())
        || std::adjacent_find(table.pad_neutral_factions.begin(), table.pad_neutral_factions.end())
            != table.pad_neutral_factions.end()) {
        return invalid("neutral capture factions must be strictly ascending");
    }
    if (std::adjacent_find(table.land_scattering_factions.begin(), table.land_scattering_factions.end(), std::greater_equal<>{})
            != table.land_scattering_factions.end()) {
        return invalid("factions that scatter from crushers must be strictly ascending");
    }
    const auto distance_ok = [](const math::Fixed value) {
        return value.raw() >= 0 && value.raw() <= max_combat_distance * one_raw;
    };
    // Authored ranges are scalars, not coordinates or per-frame geometry steps.
    const auto range_ok = [](const math::Fixed value) { return value.raw() >= 0; };
    const auto cone_ok = [](const math::Fixed value) { return value.raw() >= 0 && value.raw() <= 720 * one_raw; };
    if (!distance_ok(table.melee_cutoff)) return invalid("melee cutoff out of range");
    for (std::size_t index = 0; index < table.footprints.size(); ++index) {
        const auto& footprint = table.footprints[index];
        if ((index != 0 && table.footprints[index - 1].type_id >= footprint.type_id)
            || !distance_ok(footprint.radius) || !distance_ok(footprint.x_extent) || !distance_ok(footprint.y_extent)
            || !distance_ok(footprint.deployed_bow_extent.value_or(math::Fixed{}))
            || !distance_ok(footprint.deployed_beam_extent.value_or(math::Fixed{}))) {
            return invalid("invalid target footprint");
        }
    }
    // W-07: fire-cone projection accepts the supplied axes without a pairwise orthogonality
    // gate. The binder normalizes each axis; retain those length/component safety checks.
    // Articulated turret frames retain their separate orthogonality contract.
    const auto axes_ok = [](const std::optional<std::array<math::Vec3, 3>>& axes,
                           const bool require_orthogonal = true) {
        if (!axes) return true;
        const auto small = [](const math::Fixed value) { return std::llabs(value.raw()) <= 2 * one_raw; };
        if (!std::all_of(axes->begin(), axes->end(),
                [&](const math::Vec3& axis) { return small(axis.x) && small(axis.y) && small(axis.z); })) {
            return false;
        }
        const auto near = [&](const std::size_t left, const std::size_t right, const std::int64_t expected) {
            const auto product = math::dot((*axes)[left], (*axes)[right]);
            return product && std::llabs(product.value().raw() - expected) <= frame_tolerance_raw;
        };
        return near(0, 0, one_raw) && near(1, 1, one_raw) && near(2, 2, one_raw)
            && (!require_orthogonal || (near(0, 1, 0) && near(0, 2, 0) && near(1, 2, 0)));
    };
    for (std::size_t set = 0; set < table.priority_sets.size(); ++set) {
        const auto& rows = table.priority_sets[set].rows;
        for (std::size_t row = 1; row < rows.size(); ++row) {
            if (rows[row - 1].type_id >= rows[row].type_id) {
                return invalid("priority set " + std::to_string(set) + " rows must strictly increase");
            }
        }
    }
    for (const auto* profiles : {&table.profiles, &table.avoidance_obstacles})
    for (std::size_t index = 0; index < profiles->size(); ++index) {
        const auto& profile = (*profiles)[index];
        const auto name = "type " + std::to_string(profile.type_id) + ": ";
        if (profile.destruction_survivors) {
            math::Fixed total;
            if (profile.destruction_survivors->choices.size() > max_units)
                return invalid(name + "too many destruction survivor choices");
            for (const auto& choice : profile.destruction_survivors->choices) {
                if (choice.members.size() > max_units || (choice.company && choice.create_team && choice.max_squad_size == 0))
                    return invalid(name + "invalid destruction survivor company size");
                const auto sum = math::add(total, choice.weight);
                if (choice.weight.raw() < 0 || !sum) return invalid(name + "invalid destruction survivor weights");
                total = sum.value();
            }
        }
        if (!distance_ok(profile.fire_inaccuracy_fixed_radius)) {
            return invalid(name + "fixed inaccuracy radius out of range");
        }
        if (!distance_ok(profile.passive_missile_shield_radius)
            || std::llabs(profile.ranged_target_z_adjust.raw()) > max_combat_distance * one_raw) {
            return invalid(name + "projectile defence radius or height out of range");
        }
        if (index != 0 && (*profiles)[index - 1].type_id >= profile.type_id) {
            return invalid("type IDs must strictly increase");
        }
        if (profile.priority_set && *profile.priority_set >= table.priority_sets.size()) {
            return invalid(name + "unknown priority set");
        }
        if (profile.max_attack_distance && !range_ok(*profile.max_attack_distance)) {
            return invalid(name + "attack distance out of range");
        }
        if (profile.weapons.size() > max_weapons_per_type) {
            return invalid(name + "too many weapons (" + std::to_string(profile.weapons.size()) + ", at most "
                + std::to_string(max_weapons_per_type) + ")");
        }
        if (profile.planetary_weapon && (!profile.special_weapon || profile.star_base
            || profile.planetary_weapon->index >= 2 || profile.planetary_weapon->target_action >= 2
            || profile.planetary_weapon->recharge_frames > 108000 || profile.planetary_weapon->recharge_seconds.raw() < 0
            || profile.planetary_weapon->recharge_seconds.raw() > 3600 * one_raw
            || profile.planetary_weapon->pulse_delay_frames > 108000 || profile.weapons.size() != 1
            || profile.weapons.front().hardpoint != object_weapon))
            return invalid(name + "invalid planetary weapon profile");
        if (profile.tactical_super_weapon) {
            // TSW-01..05: distances, speeds and the sequence frame counts are non-negative and bounded like the other
            // timings (an hour of frames, a coordinate-sized distance).
            const auto& tsw = *profile.tactical_super_weapon;
            if (tsw.attack_distance.raw() < 0 || !range_ok(tsw.attack_distance) || tsw.max_speed.raw() < 0
                || tsw.max_thrust.raw() < 0 || !range_ok(tsw.max_speed) || !range_ok(tsw.max_thrust)
                || tsw.power_up_frames > 108000 || tsw.attack_anim_frames > 108000 || tsw.debris_delay_frames > 108000
                || tsw.post_destruction_wait_frames > 108000)
                return invalid(name + "invalid tactical super weapon profile");
        }
        for (const auto& weapon : profile.weapons) {
            if ((weapon.hardpoint != object_weapon && weapon.hardpoint >= max_hardpoints_per_type)
                || !range_ok(weapon.range) || !cone_ok(weapon.cone_width) || !cone_ok(weapon.cone_height)
                || weapon.min_recharge_hundredths > weapon.max_recharge_hundredths
                || weapon.max_recharge_hundredths > max_recharge_hundredths || weapon.pulse_count == 0
                || weapon.spawn_limit_frames > max_recharge_hundredths * logical_frames_per_second / 100U
                || weapon.pulse_delay_frames > max_recharge_hundredths || !point_in_bounds(weapon.fire_a)
                || !point_in_bounds(weapon.fire_b) || !axes_ok(weapon.fire_axes, false)
                || weapon.manual_cooldown_frames > 108000
                || weapon.full_salvo_delay.raw() < 0 || weapon.full_salvo_delay.raw() > max_ability_value_raw
                || weapon.defend_delay.raw() < 0 || weapon.defend_delay.raw() > max_ability_value_raw
                || weapon.turbo_delay.raw() < 0 || weapon.turbo_delay.raw() > max_ability_value_raw
                || weapon.power_to_weapons_delay.raw() < 0
                || weapon.power_to_weapons_delay.raw() > max_ability_value_raw
                || weapon.ai_combat_power.raw() < 0 || weapon.ai_combat_power.raw() > max_weapon_combat_power * one_raw) {
                return invalid(name + "invalid weapon " + std::to_string(weapon.hardpoint));
            }
            if (!weapon.muzzles.empty() && (weapon.hardpoint != object_weapon || weapon.muzzles.size() > 100
                    || !std::all_of(weapon.muzzles.begin(), weapon.muzzles.end(), point_in_bounds))) {
                return invalid(name + "invalid muzzle bones of weapon " + std::to_string(weapon.hardpoint));
            }
            // RFL-15: muzzle axes are absent or one per muzzle, each zero or unit length.
            const auto launch_axis_ok = [](const math::Vec3& axis) {
                if (axis == math::Vec3{}) return true;
                const auto small = [](const math::Fixed value) { return std::llabs(value.raw()) <= one_raw; };
                const auto product = math::dot(axis, axis);
                return small(axis.x) && small(axis.y) && small(axis.z) && product
                    && std::llabs(product.value().raw() - one_raw) <= frame_tolerance_raw;
            };
            if ((!weapon.muzzle_axes.empty() && weapon.muzzle_axes.size() != weapon.muzzles.size())
                || !std::all_of(weapon.muzzle_axes.begin(), weapon.muzzle_axes.end(), launch_axis_ok)) {
                return invalid(name + "invalid muzzle bones of weapon " + std::to_string(weapon.hardpoint));
            }
            if (weapon.muzzle_delays.size() > weapon.muzzles.size() || std::any_of(weapon.muzzle_delays.begin(), weapon.muzzle_delays.end(),
                    [](const std::uint32_t frames) { return frames > max_appearance_delay_frames; }))
                return invalid(name + "invalid muzzle bones of weapon " + std::to_string(weapon.hardpoint));
            if (weapon.deployed) {
                const auto& bones = *weapon.deployed;
                if (weapon.hardpoint != object_weapon || bones.muzzles.size() != weapon.muzzles.size()
                    || bones.object_turret.has_value() != weapon.object_turret.has_value()
                    || (!bones.muzzle_axes.empty() && bones.muzzle_axes.size() != bones.muzzles.size())
                    || !std::all_of(bones.muzzles.begin(), bones.muzzles.end(), point_in_bounds)
                    || !std::all_of(bones.muzzle_axes.begin(), bones.muzzle_axes.end(), launch_axis_ok)
                    || (bones.object_turret && (!point_in_bounds(bones.object_turret->pivot) || !axes_ok(bones.object_turret->axes)
                        || (bones.object_turret->barrel && (!point_in_bounds(bones.object_turret->barrel_pivot)
                            || !axes_ok(bones.object_turret->barrel_axes))))))
                    return invalid(name + "invalid muzzle bones of deployed weapon " + std::to_string(weapon.hardpoint));
            }
            if (weapon.object_turret) {
                const auto& turret = *weapon.object_turret;
                if (!weapon.object_turret_required || weapon.hardpoint != object_weapon
                    || weapon.object_turret_rest_delay.raw() < 0 || weapon.object_turret_rest_delay.raw() > 3600 * one_raw
                    || weapon.object_turret_power_up_frames > max_object_turret_power_up_frames
                    || !point_in_bounds(turret.pivot) || !axes_ok(turret.axes)
                    || !cone_ok(turret.speed) || !cone_ok(turret.yaw_extent) || !cone_ok(turret.pitch_extent)
                    || !within_distance(turret.rest.y, 720) || !within_distance(turret.rest.z, 720)
                    || (turret.barrel && (!point_in_bounds(turret.barrel_pivot) || !axes_ok(turret.barrel_axes))))
                    return invalid(name + "invalid object turret");
            }
            if (weapon.manual_turret) {
                const auto& turret = *weapon.manual_turret;
                const auto angles_ok = [&](const math::Vec3& angles) {
                    return within_distance(angles.x, 720) && within_distance(angles.y, 720)
                        && within_distance(angles.z, 720);
                };
                // Authored geometry may be inert: only the weapon flags create turret state.
                // Its presence still requires the same valid geometry.
                if (weapon.hardpoint == object_weapon || !point_in_bounds(turret.pivot)
                    || !point_in_bounds(turret.coordinate_pivot) || !axes_ok(turret.axes)
                    || !axes_ok(turret.coordinate_axes) || !angles_ok(turret.rest) || !angles_ok(turret.offset)
                    || !cone_ok(turret.speed)
                    // HPT-10: the manual-assignment extent contract does not bound ordinary turrets.
                    || (weapon.requires_manual_target && (!within_distance(turret.yaw_extent, 720)
                        || !within_distance(turret.pitch_extent, 720)))
                    || (turret.barrel && (!point_in_bounds(turret.barrel_pivot) || !axes_ok(turret.barrel_axes)))) {
                    return invalid(name + "invalid manual turret of weapon " + std::to_string(weapon.hardpoint));
                }
            }
            std::vector<const std::optional<ShotProfile>*> shots{&weapon.shot, &weapon.ability_shot, &weapon.barrage_shot, &weapon.maximum_firepower_shot, &weapon.charged_shot};
            TypeId previous_holder{};
            for (const auto& override : weapon.lucky_shots) {
                if (override.holder <= previous_holder || !override.shot) return invalid(name + "invalid holder projectile override");
                previous_holder = override.holder;
                shots.push_back(&override.shot);
            }
            for (const auto* candidate : shots) {
                if (!*candidate) continue;
                const auto& shot = **candidate;
                const auto weapon_name = weapon.hardpoint == object_weapon ? std::string("object weapon")
                    : "hardpoint " + std::to_string(weapon.hardpoint);
                if (shot.flight) {
                    if (const auto reason = flight_profile_error(*shot.flight); !reason.empty())
                        return invalid(name + "projectile of " + weapon_name + ": " + std::string(reason));
                    if (shot.homing && is_rocket(shot.flight->kind))
                        return invalid(name + "projectile of " + weapon_name + ": ROCKET cannot use homing guidance");
                }
                const auto damage_ok = shot.damage.raw() >= 0 && shot.damage.raw() <= max_hit_damage * one_raw;
                const auto& blast = shot.blast;
                const auto blast_ok = blast.damage.raw() >= 0 && blast.damage.raw() <= max_hit_damage * one_raw
                    && distance_ok(blast.radius) && blast.tiers >= 0 && blast.tiers <= 1024
                    && blast.max_delay.raw() >= 0 && blast.max_delay.raw() <= 3600 * one_raw;
                const auto inaccuracy_ok = std::all_of(shot.inaccuracy.begin(), shot.inaccuracy.end(),
                    [&](const InaccuracyRow& row) { return distance_ok(row.distance); });
                if (shot.damage_delay.raw() > 3600 * one_raw || shot.appearance_delay_frames > max_appearance_delay_frames || !damage_ok || !blast_ok || shot.speed.raw() <= 0 || !distance_ok(shot.speed) || !range_ok(shot.max_travel)
                    || !within_distance(shot.acceleration, max_combat_distance) || !cone_ok(shot.turn_rate)
                    || !inaccuracy_ok || (shot.ion_stun && !valid_ion_stun(*shot.ion_stun))) {
                    return invalid(name + "invalid projectile of " + weapon_name);
                }
            }
        }
        for (const auto* authored_box : {&profile.collision, &profile.model_collision_box}) {
            if (!*authored_box) continue;
            const auto& box = **authored_box;
            if (!point_in_bounds(box.min) || !point_in_bounds(box.max) || box.max.x < box.min.x
                || box.max.y < box.min.y || box.max.z < box.min.z) {
                return invalid(name + "invalid collision box");
            }
        }
        // DG-36: meshes need a box to gate them, vertices within max_combat_distance and a well-formed
        // tree (children after their parent, leaves inside the triangle list).
        if (!profile.meshes.empty() && (!profile.collision || !profile.mesh_bounds)) {
            return invalid(name + "collision meshes need a collision box and mesh bounds");
        }
        const auto in_mesh_extent = [](const math::Vec3& point) {
            const auto limit = max_combat_distance * one_raw;
            return point.x.raw() >= -limit && point.x.raw() <= limit
                && point.y.raw() >= -limit && point.y.raw() <= limit
                && point.z.raw() >= -limit && point.z.raw() <= limit;
        };
        if (profile.dome.has_value() != profile.dome_bounds.has_value()
            || (profile.dome_bounds && (!in_mesh_extent(profile.dome_bounds->min) || !in_mesh_extent(profile.dome_bounds->max)))
            || (profile.dome && (profile.dome->hardpoint != no_hardpoint || profile.dome->source_hardpoint != no_hardpoint)))
            return invalid(name + "invalid base shield dome");
        std::vector<const CollisionMesh*> checked;
        checked.reserve(profile.meshes.size() + 1);
        for (const auto& mesh : profile.meshes) checked.push_back(&mesh);
        if (profile.dome) checked.push_back(&*profile.dome);
        for (std::size_t checked_index = 0; checked_index < checked.size(); ++checked_index) {
            const auto& mesh = *checked[checked_index];
            if (mesh.triangles.empty() || mesh.nodes.empty()
                || (mesh.hardpoint != no_hardpoint && mesh.hardpoint >= max_hardpoints_per_type)
                || (mesh.source_hardpoint != no_hardpoint && mesh.source_hardpoint >= max_hardpoints_per_type)) {
                return invalid(name + "invalid collision mesh");
            }
            const auto mesh_name = name + "collision mesh " + std::to_string(checked_index) + ": ";
            for (const auto& triangle : mesh.triangles) {
                for (const auto* point : {&triangle.a, &triangle.b, &triangle.c})
                    for (const auto coordinate : {point->x, point->y, point->z})
                        if (coordinate.raw() < -max_combat_distance * one_raw
                            || coordinate.raw() > max_combat_distance * one_raw)
                            return invalid(mesh_name + "coordinate raw " + std::to_string(coordinate.raw())
                                + " exceeds cap " + std::to_string(max_combat_distance) + " units (DG-36)");
            }
            if (mesh.grid_exponent > 6 || mesh.grid_exponent != collision_grid_exponent({mesh.nodes[0].min, mesh.nodes[0].max}))
                return invalid(mesh_name + "invalid derived grid exponent");
            const auto grid_limit = (max_mesh_extent * one_raw) << mesh.grid_exponent;
            const auto in_grid = [grid_limit](const math::Vec3& point) {
                return point.x.raw() >= -grid_limit && point.x.raw() <= grid_limit
                    && point.y.raw() >= -grid_limit && point.y.raw() <= grid_limit
                    && point.z.raw() >= -grid_limit && point.z.raw() <= grid_limit;
            };
            for (const auto& triangle : mesh.triangles)
                if (!in_grid(triangle.a) || !in_grid(triangle.b) || !in_grid(triangle.c))
                    return invalid(mesh_name + "vertices exceed derived grid extent");
            for (std::size_t slot = 0; slot < mesh.nodes.size(); ++slot) {
                const auto& node = mesh.nodes[slot];
                const bool leaf_ok = node.count > 0 && node.first <= mesh.triangles.size()
                    && node.count <= mesh.triangles.size() - node.first;
                const bool inner_ok = node.count == 0 && node.first > slot && node.second > slot
                    && node.first < mesh.nodes.size() && node.second < mesh.nodes.size();
                if ((!leaf_ok && !inner_ok) || !in_grid(node.min) || !in_grid(node.max)) {
                    return invalid(name + "invalid collision mesh tree");
                }
            }
        }
        // #669 (DG-39): each aimed route names the hull or a hardpoint within the limit.
        if (profile.hardpoint_meshes.size() > max_hardpoints_per_type
            || profile.aimed_routes.size() > max_hardpoints_per_type
            || std::any_of(profile.aimed_routes.begin(), profile.aimed_routes.end(), [](const std::uint32_t route) {
                   return route != no_hardpoint && route >= max_hardpoints_per_type;
               })) {
            return invalid(name + "invalid aimed hardpoint route");
        }
        if (profile.sphere_modifier && (!profile.collision || profile.sphere_modifier->raw() <= one_raw
                                           || profile.sphere_modifier->raw() > max_sphere_modifier * one_raw)) {
            return invalid(name + "invalid collision sphere");
        }
        if (profile.mesh_bounds) {
            const auto& box = *profile.mesh_bounds;
            if (!in_mesh_extent(box.min) || !in_mesh_extent(box.max) || box.max.x < box.min.x
                || box.max.y < box.min.y || box.max.z < box.min.z) {
                return invalid(name + "invalid mesh bounds");
            }
        }
        for (const auto& bone : profile.target_bones) {
            if (!point_in_bounds(bone)) return invalid(name + "target bone out of range");
        }
        for (const auto& hardpoint : profile.hardpoints) {
            if (hardpoint.hardpoint >= max_hardpoints_per_type || !point_in_bounds(hardpoint.position)) {
                return invalid(name + "invalid target hardpoint");
            }
        }
    }
    // A shot that may meet a mesh moves at most max_mesh_extent units a frame (the segment test's bound).
    const bool meshes = std::any_of(table.profiles.begin(), table.profiles.end(),
        [](const CombatProfile& profile) { return !profile.meshes.empty(); });
    CombatTable death_payloads;
    for (const auto& profile : table.profiles) {
        if (!profile.death_projectiles.empty() || profile.retreat_explosion) {
            if (!within_distance(profile.ranged_target_z_adjust, max_combat_distance))
                return invalid("death projectile height adjustment out of range");
            CombatProfile payload;
            payload.type_id = profile.type_id;
            // RP-09: the retreat explosion is validated with the death payloads, as one more created projectile.
            auto shots = profile.death_projectiles;
            if (profile.retreat_explosion) shots.push_back(*profile.retreat_explosion);
            for (const auto& shot : shots) {
                if (meshes && shot.speed.raw() > max_mesh_extent * one_raw)
                    return invalid("death projectile speed exceeds collision mesh bound");
                WeaponProfile weapon;
                weapon.shot = shot;
                payload.weapons.push_back(std::move(weapon));
            }
            death_payloads.profiles.push_back(std::move(payload));
        }
        for (const auto& weapon : profile.weapons) {
            if (meshes && weapon.shot && weapon.shot->speed.raw() > max_mesh_extent * one_raw) {
                return invalid("type " + std::to_string(profile.type_id) + ": a shot faster than "
                    + std::to_string(max_mesh_extent) + " units a frame with collision meshes");
            }
        }
    }
    // WNO-29: death payloads pass the same projectile validation as ordinary weapons.
    return death_payloads.profiles.empty() ? core::Result<void>::success() : validate_combat(death_payloads);
}

CombatRandom::CombatRandom(
    const std::uint64_t seed, const std::uint64_t frame, const EntityId unit, const std::uint32_t slot) noexcept
    : key_(mix64(seed ^ mix64(frame ^ mix64(unit ^ mix64(0x656177722d636f6dULL ^ slot))))) {}

std::uint32_t CombatRandom::uniform(const std::uint32_t low, const std::uint32_t high) noexcept {
    const auto value = mix64(key_ + static_cast<std::uint64_t>(count_) * 0xd1b54a32d192ed03ULL);
    ++count_;
    if (high <= low) {
        return low;
    }
    const auto span = static_cast<std::uint64_t>(high - low) + 1U;
    return low + static_cast<std::uint32_t>(value % span);
}

std::int64_t CombatRandom::symmetric_raw(const std::int64_t magnitude) noexcept {
    const auto value = mix64(key_ + static_cast<std::uint64_t>(count_) * 0xd1b54a32d192ed03ULL);
    ++count_;
    if (magnitude <= 0) {
        return 0;
    }
    const auto span = static_cast<std::uint64_t>(magnitude) * 2U + 1U;
    return static_cast<std::int64_t>(value % span) - magnitude;
}

CombatState initial_combat(
    const CombatProfile& profile, const std::uint64_t seed, const std::uint64_t frame, const EntityId unit) {
    CombatState state;
    // FC-06: targeting initialization puts the first scan one scan period after creation.
    CombatRandom first_scan(seed, frame, unit, first_scan_slot);
    state.next_scan_frame = frame + logical_frames_per_second + first_scan.uniform(0, logical_frames_per_second / 2U);
    state.weapons.reserve(profile.weapons.size());
    for (std::uint32_t slot = 0; slot < profile.weapons.size(); ++slot) {
        const auto& weapon = profile.weapons[slot];
        CombatRandom random(seed, frame, unit, spawn_slot_flag | slot);
        // Retail spawn rule: a countdown in [0, trunc(max recharge seconds x fps)].
        const auto limit = weapon.spawn_limit_frames.value_or(detail::recharge_frames(weapon.max_recharge_hundredths));
        WeaponState weapon_state;
        weapon_state.countdown = random.uniform(0, limit);
        weapon_state.pulses_left = weapon.pulse_count;
        if (weapon.object_turret_required) {
            weapon_state.turret.emplace(WeaponState::TurretState{}); // FC-60: fresh current/desired angles are zero.
        }
        if (weapon.requires_manual_target || weapon.manual_turret_required) {
            weapon_state.manual.emplace();
            if (weapon.manual_turret) {
                auto& manual = *weapon_state.manual;
                manual.yaw = manual.desired_yaw = weapon.manual_turret->rest.z;
                manual.pitch = manual.desired_pitch = weapon.manual_turret->rest.y;
            }
        }
        state.weapons.push_back(weapon_state);
    }
    return state;
}

std::string_view to_string(const CombatEventKind kind) noexcept {
    switch (kind) {
    case CombatEventKind::target_acquired: return "target_acquired";
    case CombatEventKind::weapon_fired: return "weapon_fired";
    case CombatEventKind::projectile_hit: return "projectile_hit";
    case CombatEventKind::projectile_expired: return "projectile_expired";
    case CombatEventKind::point_defence_zap: return "point_defence_zap";
    case CombatEventKind::heal_pulse: return "heal_pulse";
    case CombatEventKind::combat_modifier_applied: return "combat_modifier_applied";
    case CombatEventKind::sourced_damage: return "sourced_damage";
    }
    return "unknown";
}

std::uint32_t deploy_pose_frame(const DeployPoseClip& clip, const DeployPoseState& state, const std::uint64_t tick) noexcept {
    // The clip holds its last playable frame, so a later tick changes nothing: cap the elapsed frames first.
    constexpr std::uint64_t elapsed_cap = 1'000'000;
    const std::uint64_t elapsed = std::min(tick > state.since ? tick - state.since : std::uint64_t{0}, elapsed_cap);
    const auto per_tick = static_cast<std::uint64_t>(std::max<std::int64_t>(clip.frames_per_tick.raw(), 0));
    const std::uint64_t frame = state.start_frame + elapsed * per_tick / static_cast<std::uint64_t>(math::Fixed::scale);
    const std::uint64_t last = clip.frames > 0 ? clip.frames - 1 : 0;
    return static_cast<std::uint32_t>(std::min(frame, last));
}

const DeployPoseSegment* deploy_pose_segment(const DeployPoseTable& table, const DeployPoseState& state, const std::uint64_t tick) noexcept {
    const auto& clip = state.on ? table.deploy : table.undeploy;
    if (clip.segments.empty()) return nullptr;
    const auto frame = deploy_pose_frame(clip, state, tick);
    const auto after = std::upper_bound(clip.segments.begin(), clip.segments.end(), frame,
        [](const std::uint32_t value, const DeployPoseSegment& segment) { return value < segment.from_frame; });
    return after == clip.segments.begin() ? &clip.segments.front() : &*(after - 1);
}

DeployPoseState deploy_pose_switch(const DeployPoseTable& table, const std::optional<DeployPoseState>& current, const bool on,
    const std::uint64_t tick) noexcept {
    std::uint32_t start = 0;
    if (current) {
        const auto& running = current->on ? table.deploy : table.undeploy;
        const auto frame = deploy_pose_frame(running, *current, tick);
        start = running.frames > frame + 1U ? running.frames - frame - 1U : 0U;
    }
    return DeployPoseState{on, tick, start};
}

namespace {

// A positive value as a single-precision one: m x 2^e with 2^23 <= m < 2^24 (m 0 for zero).
struct Binary32 {
    std::uint64_t m{};
    int e{};
};

// The single-precision value nearest num x 2^a / den (num, den > 0), ties to even (ADR-010).
[[nodiscard]] Binary32 nearest_binary32(const std::uint64_t num, const std::uint64_t den, const int a) noexcept {
    using namespace math::detail;
    if (num == 0 || den == 0) return {};
    int shift = 24 + static_cast<int>(std::bit_width(den)) - static_cast<int>(std::bit_width(num));
    for (;;) {
        const UInt192 numerator = shift >= 0 ? shift_left_u64(num, static_cast<unsigned>(shift)) : from_u64(num);
        const UInt192 denominator = shift >= 0 ? from_u64(den) : shift_left_u64(den, static_cast<unsigned>(-shift));
        UInt192 quotient, remainder;
        divide(numerator, denominator, quotient, remainder);
        const auto q = quotient.limb[0];
        if (quotient.limb[1] != 0 || quotient.limb[2] != 0 || q >= (std::uint64_t{1} << 24U)) { --shift; continue; }
        if (q < (std::uint64_t{1} << 23U)) { ++shift; continue; }
        Binary32 out{q, a - shift};
        UInt192 twice = remainder;
        static_cast<void>(add_magnitude(twice, remainder));
        const int side = compare(twice, denominator);
        if (side > 0 || (side == 0 && (out.m & 1U) != 0)) ++out.m;
        if (out.m == (std::uint64_t{1} << 24U)) { out.m >>= 1U; ++out.e; }
        return out;
    }
}

} // namespace

std::uint32_t planetary_recharge_frames(const PlanetaryWeaponProfile& weapon, const std::uint32_t instances) noexcept {
    if (instances <= 1U) return weapon.recharge_frames;
    const auto raw = weapon.recharge_seconds.raw();
    if (raw <= 0) return 0;
    // seconds / count, then x 30 (the frame rate), then + 0.5, each rounded to single precision; then truncated.
    const auto share = nearest_binary32(static_cast<std::uint64_t>(raw), instances, -24);
    const auto frames = nearest_binary32(share.m * 30U, 1, share.e);
    Binary32 sum;
    if (frames.e >= 0) {
        sum = nearest_binary32((frames.m << static_cast<unsigned>(frames.e + 1)) + 1U, 2, 0);
    } else if (frames.e > -62) {
        const auto scale = static_cast<unsigned>(-frames.e);
        sum = nearest_binary32(frames.m + (std::uint64_t{1} << (scale - 1U)), 1, frames.e);
    } else {
        return 0; // below 2^-38: the half rounds back to 0.5
    }
    const auto truncated = sum.e >= 0 ? sum.m << static_cast<unsigned>(sum.e)
        : (sum.e > -64 ? sum.m >> static_cast<unsigned>(-sum.e) : 0U);
    return static_cast<std::uint32_t>(std::min<std::uint64_t>(truncated, std::numeric_limits<std::uint32_t>::max()));
}

namespace detail {

void append_combat(std::vector<std::uint8_t>& bytes, const CombatState& state) {
    sim::detail::append_u64(bytes, state.attack_target);
    // #531: bit 1 is the direct flag; an ordered hardpoint rides above it (index plus one), so a
    // session without a hardpoint order hashes as before.
    sim::detail::append_u32(bytes,
        (state.direct ? 1U : 0U) | (state.attack_hardpoint == no_hardpoint ? 0U : (state.attack_hardpoint + 1U) << 1U));
    sim::detail::append_u32(bytes, static_cast<std::uint32_t>(state.weapons.size()));
    sim::detail::append_u64(bytes, state.next_scan_frame);
    for (const auto& weapon : state.weapons) {
        sim::detail::append_u64(bytes, weapon.opportunity.target);
        sim::detail::append_u64(bytes, weapon.opportunity.last_scan_frame);
        sim::detail::append_u32(bytes, weapon.countdown);
        sim::detail::append_u32(bytes, weapon.pulses_left);
    }
    // WWP-47: the round-robin muzzle index follows as (weapon index + 1, index) pairs, only for a
    // weapon past its first muzzle, so a session without muzzle state hashes as before.
    for (std::size_t slot = 0; slot < state.weapons.size(); ++slot) {
        if (state.weapons[slot].next_muzzle == 0) continue;
        sim::detail::append_u32(bytes, static_cast<std::uint32_t>(slot + 1));
        sim::detail::append_u32(bytes, state.weapons[slot].next_muzzle);
    }
    // T-10: a weapon handoff or a missing formation follows a zero (never a muzzle pair's first
    // word), so a unit without either hashes as before.
    if (state.handed_target != invalid_entity_id || state.handed_hardpoint != no_hardpoint || state.formationless) {
        sim::detail::append_u32(bytes, 0U);
        sim::detail::append_u64(bytes, state.handed_target);
        sim::detail::append_u32(bytes, state.handed_hardpoint == no_hardpoint ? 0U : state.handed_hardpoint + 1U);
        sim::detail::append_u32(bytes, state.formationless ? 1U : 0U);
    }
    // A-02: an attack order's handoff follows an all-ones word (never a muzzle pair's first word),
    // so a unit without one hashes as before.
    if (state.ordered_split || state.ordered_target != invalid_entity_id || state.ordered_hardpoint != no_hardpoint) {
        sim::detail::append_u32(bytes, 0xffffffffU);
        sim::detail::append_u32(bytes, state.ordered_split ? 1U : 0U);
        sim::detail::append_u64(bytes, state.ordered_target);
        sim::detail::append_u32(bytes, state.ordered_hardpoint == no_hardpoint ? 0U : state.ordered_hardpoint + 1U);
    }
}

void append_combat_event(std::vector<std::uint8_t>& bytes, const CombatEvent& event) {
    sim::detail::append_u64(bytes, event.tick);
    sim::detail::append_u32(bytes, static_cast<std::uint32_t>(event.kind));
    sim::detail::append_u32(bytes, event.weapon);
    sim::detail::append_u64(bytes, event.shooter);
    sim::detail::append_u64(bytes, event.target);
    sim::detail::append_u32(bytes, event.target_hardpoint);
    sim::detail::append_u32(bytes, event.outcome);
    for (const auto& point : {event.origin, event.aim}) {
        sim::detail::append_i64(bytes, point.x.raw());
        sim::detail::append_i64(bytes, point.y.raw());
        sim::detail::append_i64(bytes, point.z.raw());
    }
}


} // namespace detail
} // namespace eawr::sim::tactical
