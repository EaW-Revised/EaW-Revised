#include "unit_tables_decode.hpp"
#include "eawr/units/type_defaults.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/core/load_profile.hpp"

#include "eawr/data/retail_values.hpp"
#include "eawr/assets/assets.hpp"
#include "eawr/sim/math/geometry.hpp"

#include <algorithm>
#include <array>
#include <utility>

namespace eawr::units::unit_tables_detail {
namespace {

// LC-31: whether the start reads this host's fire permissions (load_land_fire_deployment), so that a session can close each
// mount by the host's form: it holds the DEPLOY ability, or it unfolds by itself. The mounts load before the abilities.
bool deployment_gated(Object& host, const UnitType& unit) {
    for (const auto* list : host.ability_lists("Unit_Abilities_Data")) for (const auto& node : list->children) {
        if (!iequals(node.name, "Unit_Ability")) continue;
        for (const auto& child : node.children)
            if (iequals(child.name, "Type") && iequals(trim(child.raw_text), "DEPLOY")) return true;
    }
    const auto walk = number(host.text("Max_Dist_Walk_While_Deployed"));
    return unit.locomotion && boolean(host.text("Deploys")).value_or(false)
        && boolean(host.text("Auto_Deploys")).value_or(false) && walk && *walk > Fixed{};
}

} // namespace

bool Loader::land_mount_ready(const Hardpoint& mount, const Weapon& weapon) {
    // Validate frames against this host. A missing named muzzle must not silently become a hull-origin shot.
    const auto missing = [](const BonePoint& bone) { return !bone.bone.empty() && !bone.position; };
    const bool placed = !input_.land_mounts_without_bones;
    if (placed && (missing(mount.fire_a) || missing(mount.fire_b) || missing(mount.attachment))) return false;
    if (placed && mount.manual_is_turret && (!mount.attachment.axes || !mount.manual_turret.axes || missing(mount.manual_barrel)))
        return false;
    if (mount.manual_is_turret && (!mount.manual_rotate_speed || !mount.manual_yaw_extent || !mount.manual_pitch_extent)) return false;
    if (!weapon.pulse_count || *weapon.pulse_count == 0 || !weapon.range || *weapon.range <= Fixed{}
        || weapon.min_range.value_or(Fixed{}) < Fixed{} || weapon.min_range.value_or(Fixed{}) > *weapon.range
        || !weapon.min_recharge_seconds || !weapon.max_recharge_seconds
        || *weapon.min_recharge_seconds < Fixed{} || *weapon.max_recharge_seconds < *weapon.min_recharge_seconds
        || weapon.pulse_delay_seconds.value_or(Fixed{}) < Fixed{}
        || !weapon.cone_width_degrees || *weapon.cone_width_degrees < Fixed{}
        || !weapon.cone_height_degrees || *weapon.cone_height_degrees < Fixed{} || weapon.projectile.empty()) return false;
    // The game-object namespace also holds units and effects. The projectile loader requires both damage flags,
    // but their decoded bool values alone cannot distinguish absent from an explicit No.
    auto shot = resolve(*input_.catalog, weapon.projectile, data::Category::game_object, mount.id, "Fire_Projectile_Type", report_);
    if (!shot) return false;
    if (!iequals(shot->effective->type_name, "Projectile")
        || !flag(*shot, "Projectile_Does_Shield_Damage", true).has_value()
        || !flag(*shot, "Projectile_Does_Hitpoint_Damage", true).has_value()) {
        report_.missing(mount.id, "Fire_Projectile_Type", weapon.projectile, "expected a projectile with damage flags");
        return false;
    }
    return true;
}

void Loader::load_hardpoint(const std::string& id, UnitType& unit, const Frames* owner, Object* land_host) {
    core::load_profile::Scope unit_hardpoint_scope(core::load_profile::Phase::unit_hardpoint);
        auto object = resolve(*input_.catalog, id, data::Category::hardpoint, unit.id, "hardpoint", report_);
        Hardpoint hardpoint;
        hardpoint.id = id;
        if (!object) {
            if (!land_host) unit.hardpoints.push_back(std::move(hardpoint));
            return;
        }
        record_layers(*object);
        hardpoint.id = object->effective->object_id;
        const auto& owner_id = hardpoint.id;
        hardpoint.type_name = upper(object->text("Type"));
        if (hardpoint.type_name.empty()) {
            report_.missing(owner_id, "Type", {}, "required tag is absent");
        } else {
            for (const auto& [name, type] : hardpoint_types) {
                if (hardpoint.type_name == name) hardpoint.type = type;
            }
            if (hardpoint.type == HardpointType::unknown) {
                report_.missing(owner_id, "Type", hardpoint.type_name, "unknown hardpoint type");
            }
        }
        // An attachment can take damage even if it supplies no automatic weapon.
        const auto automatic_land_mount = [&]() {
            // Only ordinary automatic guns. A shield, ability attachment or manual slot has no land fire service.
            if (!is_weapon(hardpoint.type) || hardpoint.type == HardpointType::weapon_special
                || !object->text("Special_Ability_Name").empty()) return false;
            if (object->single("Requires_Manual_Target_Assignment")
                && flag(*object, "Requires_Manual_Target_Assignment", false) != false) return false;
            // Do not turn complementary deployed and mobile guns into simultaneous weapons. A host whose form is known in
            // the battle opens and closes each mount by itself (the SPMA-T's small guns, the Dark Trooper III's launchers).
            // On any other host only a mount with the body's own deployment policy fires, together with the body.
            const auto deployed = flag(*object, "Fire_When_Deployed", false);
            const auto mobile = flag(*object, "Fire_When_Undeployed", false);
            if ((!deployed && object->single("Fire_When_Deployed")) || (!mobile && object->single("Fire_When_Undeployed"))) return false;
            if (deployed == false && mobile == false) return false;
            if ((deployed == false || mobile == false) && !deployment_gated(*land_host, unit)
                && (!unit.weapon
                    || deployed != flag(*land_host, "Fire_Weapon_When_Deployed", false)
                    || mobile != flag(*land_host, "Fire_Weapon_When_Undeployed", false))) {
                report_.note(unit.id, "HardPoints", owner_id, "mount requires independent deployment gating");
                return false;
            }
            return true;
        };
        const bool load_weapon = !land_host || automatic_land_mount();
        hardpoint.targetable = flag(*object, "Is_Targetable", !land_host).value_or(false);
        hardpoint.destroyable = (!land_host || unit.hull)
            && flag(*object, "Is_Destroyable", !land_host).value_or(false);
        if (land_host && !hardpoint.destroyable) {
            if (!load_weapon) return;
            hardpoint.targetable = false;
        }
        if (hardpoint.destroyable) {
            const auto* health = object->single("Health");
            hardpoint.health = health ? number(health->raw_text) : std::optional<Fixed>{Fixed{}};
            if (!hardpoint.health) {
                // HD-06 / AU-82: retail reads the leading number and ignores trailing text, so a stray
                // character inside the text keeps the number before it. A number too large for the fixed range
                // keeps its largest value (LSL-P1). With no leading number the slot takes zero and starts destroyed.
                const auto leading = data::retail::leading_number(health->raw_text);
                const auto parsed = data::retail::float_value(health->raw_text);
                std::string effective = "0";
                bool keeps_number = false;
                if (leading && leading->trailing_text && leading->value.raw() >= 0) {
                    hardpoint.health = leading->value;
                    effective = fixed_decimal(leading->value);
                    keeps_number = true;
                } else if (!leading && parsed && parsed->value.raw() > 0) {
                    hardpoint.health = parsed->value;
                    effective = fixed_decimal(parsed->value);
                    keeps_number = true;
                } else {
                    hardpoint.health = Fixed{};
                }
                HardpointHealthDefault recovered{unit.id, hardpoint.id, trim(health->raw_text),
                    health->source.logical_path, health->source.layer_id, health->source.line, effective, keeps_number};
                add_health_default(std::move(recovered));
                report_.note(owner_id, "Health", trim(health->raw_text),
                    !keeps_number ? "HD-06: malformed hardpoint Health uses zero; the slot starts destroyed and cannot fire"
                        : "HD-06 / AU-82: read as the retail float parse does; trailing text after the hardpoint Health number is "
                          "ignored and a number beyond the fixed range saturates");
            }
        } else if (!land_host) {
            hardpoint.health = object->fixed("Health", report_, hardpoint.targetable);
        }
        if (!land_host || hardpoint.destroyable) {
            object->record_sources(unit.economy_sources, {"Health", "Repair_Amount_Per_Frame", "Repair_Cost_Per_Frame"},
                                   unit.hardpoints.size());
            hardpoint.repair_amount_per_frame = object->fixed("Repair_Amount_Per_Frame", report_, false);
            hardpoint.repair_cost_per_frame = object->fixed("Repair_Cost_Per_Frame", report_, false);
        }
        hardpoint.model_to_attach = object->text("Model_To_Attach");
        if (!land_host || hardpoint.destroyable) {
            hardpoint.collision_mesh = object->text("Collision_Mesh");
            hardpoint.special_ability_name = object->text("Special_Ability_Name");
        }
        if (!land_host) {
            hardpoint.requires_manual_target = flag(*object, "Requires_Manual_Target_Assignment", false).value_or(false);
        }
        const auto turret = flag(*object, "Is_Turret", false);
        hardpoint.manual_is_turret = load_weapon && turret.value_or(false);
        if (!land_host) {
            hardpoint.allows_special_weapon_use = flag(*object, "Allows_Special_Weapon_Use", false).value_or(false);
            hardpoint.fighter_bay_flyout_distance = object->fixed("Fighter_Bay_Flyout_Distance", report_, false);
        }

        hardpoint.attachment = point(object->text("Attachment_Bone"), owner, owner_id, "Attachment_Bone");
        if (!load_weapon || (land_host && !turret && object->single("Is_Turret"))) {
            if (hardpoint.destroyable) unit.hardpoints.push_back(std::move(hardpoint));
            return;
        }
        if (hardpoint.type == HardpointType::fighter_bay && owner != nullptr && hardpoint.attachment.position) {
            if (const auto index = bone_index(*owner->model, hardpoint.attachment.bone)) {
                const auto& frame = owner->frames[*index];
                hardpoint.bay_axis = Vec3{frame.rows[0][0], frame.rows[1][0], frame.rows[2][0]};
            }
        }
        std::string attached;
        std::optional<std::size_t> attach_bone;
        if (owner != nullptr && !hardpoint.model_to_attach.empty() && hardpoint.attachment.position) {
            attached = model_path(hardpoint.model_to_attach);
            attach_bone = bone_index(*owner->model, hardpoint.attachment.bone);
        }
        const bool attached_turret = hardpoint.manual_is_turret && !hardpoint.requires_manual_target
            && !hardpoint.model_to_attach.empty();
        hardpoint.fire_a = point(object->text("Fire_Bone_A"), owner, owner_id, "Fire_Bone_A", attached, attach_bone, attached_turret);
        hardpoint.fire_b = point(object->text("Fire_Bone_B"), owner, owner_id, "Fire_Bone_B", attached, attach_bone, attached_turret);
        hardpoint.randomize_between_fire_bones = flag(*object, "Randomize_Between_Fire_Bones", false).value_or(true);

        if (hardpoint.requires_manual_target) {
            hardpoint.manual_cooldown_seconds = object->fixed("Manual_Hardpoint_Firing_Cooldown_Secs", report_, false);
        }
        // HPT-01: ordinary weapon hardpoints own the same authored turret geometry.
        {
            if (hardpoint.manual_is_turret) {
                hardpoint.manual_turret = point(object->text("Turret_Bone_Name"), owner, owner_id,
                    "Turret_Bone_Name", attached, attach_bone, attached_turret);
                hardpoint.manual_barrel = point(object->text("Barrel_Bone_Name"), owner, owner_id,
                    "Barrel_Bone_Name", attached, attach_bone, attached_turret);
                hardpoint.manual_rotate_speed = object->fixed("Turret_Rotate_Speed", report_, false);
                hardpoint.manual_yaw_extent = object->fixed("Turret_Rotate_Extent_Degrees", report_, false);
                hardpoint.manual_pitch_extent = object->fixed("Turret_Elevate_Extent_Degrees", report_, false);
                const auto angle = [&](const std::string_view tag) {
                    const auto value = object->text(tag);
                    return retail_vec3(report_, owner_id, tag, value);
                };
                hardpoint.manual_rest = angle("Turret_Rest_Angle");
                hardpoint.manual_offset = angle("Turret_Rotation_Offset");
            }
        }

        // WAD-31: projectile-free SPECIAL is an attachment/durability interface,
        // with no invented projectile or required recharge/cone records.
        if (is_weapon(hardpoint.type) && (hardpoint.type != HardpointType::weapon_special
            || !object->text("Fire_Projectile_Type").empty())) {
            Weapon weapon;
            weapon.projectile = object->text("Fire_Projectile_Type");
            if (weapon.projectile.empty()) {
                report_.missing(owner_id, "Fire_Projectile_Type", {}, "weapon hardpoint names no projectile");
            }
            if (!land_host) {
                want_projectile(weapon.projectile);
                weapon.charged_projectile = object->text("Blast_Ability_Fire_Projectile_Type");
                if (!weapon.charged_projectile.empty()) want_projectile(weapon.charged_projectile);
            }
            weapon.min_recharge_seconds = object->fixed("Fire_Min_Recharge_Seconds", report_, true);
            weapon.max_recharge_seconds = object->fixed("Fire_Max_Recharge_Seconds", report_, true);
            weapon.pulse_count = count(*object, "Fire_Pulse_Count", true, land_host != nullptr);
            weapon.pulse_delay_seconds = object->fixed("Fire_Pulse_Delay_Seconds", report_, false);
            weapon.appearance_delay_frames = count(*object, "Projectile_Appearance_Delay_Frames", false);
            weapon.full_salvo_delay_multiplier = object->fixed("Full_Salvo_Weapon_Delay_Multiplier", report_, false);
            weapon.defend_delay_multiplier = object->fixed("Defend_Mode_Weapon_Delay_Multiplier", report_, false);
            weapon.turbo_delay_multiplier = object->fixed("Turbo_Mode_Weapon_Delay_Multiplier", report_, false);
            weapon.power_to_weapons_delay_multiplier =
                object->fixed("Power_To_Weapons_Mode_Weapon_Delay_Multiplier", report_, false);
            weapon.range = object->fixed("Fire_Range_Distance", report_, true);
            weapon.min_range = object->fixed("Fire_Min_Range_Distance", report_, false);
            weapon.cone_width_degrees = object->fixed("Fire_Cone_Width", report_, true);
            weapon.cone_height_degrees = object->fixed("Fire_Cone_Height", report_, true);
            weapon.damage_type = object->text("Damage_Type");
            weapon.damage = object->fixed("Projectile_Damage", report_, false);
            weapon.category_restrictions = mask(object->text("Fire_Category_Restrictions"));
            // ML-53: a name outside the loaded category dictionary is reported and contributes no bit.
            for (std::size_t index = 0; index < weapon.category_restrictions.size(); ++index) {
                const auto& name = weapon.category_restrictions[index];
                const auto known = std::any_of(tables_.categories.begin(), tables_.categories.end(),
                    [&](const EnumValue& value) { return iequals(value.name, name); });
                const auto repeated = std::any_of(weapon.category_restrictions.begin(),
                    weapon.category_restrictions.begin() + static_cast<std::ptrdiff_t>(index),
                    [&](const std::string& earlier) { return iequals(earlier, name); });
                if (!known && !repeated) {
                    report_.missing(owner_id, "Fire_Category_Restrictions", name,
                        "unknown category; name ignored (ML-53)");
                }
            }
            weapon.inaccuracy = inaccuracy(*object, "Fire_Inaccuracy_Distance");
            // Both default to yes in FoC's hardpoint data (#74, space-damage DG-35).
            weapon.opportunity_fire_when_targeting =
                flag(*object, "Allow_Opportunity_Fire_When_Targeting", false).value_or(true);
            weapon.opportunity_fire_when_idle = flag(*object, "Allow_Opportunity_Fire_When_Idle", false).value_or(true);
            const auto rocket = flag(*object, "Fire_When_In_Rocket_Attack_Mode", false);
            const auto normal = flag(*object, "Fire_When_In_Normal_Attack_Mode", false);
            weapon.fire_in_rocket_mode = rocket.value_or(true);
            weapon.fire_in_normal_mode = normal.value_or(true);
            weapon.fire_in_defend_mode = flag(*object, "Fire_When_In_Defend_Mode", false).value_or(true);
            weapon.fire_in_turbo_mode = flag(*object, "Fire_When_In_Turbo_Mode", false).value_or(true);
            weapon.fire_in_power_to_weapons_mode =
                flag(*object, "Fire_When_In_Power_To_Weapons_Mode", false).value_or(true);
            if (land_host) {
                if ((!rocket && object->single("Fire_When_In_Rocket_Attack_Mode"))
                    || (!normal && object->single("Fire_When_In_Normal_Attack_Mode"))
                    || !land_mount_ready(hardpoint, weapon)) {
                    report_.missing(unit.id, "HardPoints", owner_id, "invalid land weapon mount or projectile class");
                    if (hardpoint.destroyable) unit.hardpoints.push_back(std::move(hardpoint));
                    return;
                }
                want_projectile(weapon.projectile);
            }
            hardpoint.weapon = std::move(weapon);
        }
        object->note_duplicates(report_);
        unit.hardpoints.push_back(std::move(hardpoint));
    }

std::vector<SpawnEntry> Loader::spawn_list(Object& object, const std::string_view tag, const bool enqueue_squadrons) {
        std::vector<SpawnEntry> result;
        for (const auto* node : object.list(tag, report_)) {
            const auto row = tokens(node->raw_text);
            // AU-82: each occurrence reads its first type and count pair only.
            const auto value = row.size() >= 2
                ? read_integer(row[1], report_, object.effective->object_id, tag) : std::nullopt;
            if (row.size() > 2) {
                report_.note(object.effective->object_id, std::string(tag), trim(node->raw_text),
                             "only the first type and count pair of an occurrence is read (AU-82)");
            }
            if (!value) {
                if (row.size() < 2) report_.missing(object.effective->object_id, std::string(tag), trim(node->raw_text),
                                "expected squadron, count");
                continue;
            }
            result.push_back({row[0], no_index, *value});
            if (enqueue_squadrons) enqueue(row[0], UnitKind::squadron);
        }
        return result;
    }

void Loader::load_spawner(Object& object, UnitType& unit) {
        bool spawns = false;
        for (const auto& token : tokens(object.text("SpaceBehavior"))) spawns = spawns || iequals(token, "SPAWN_SQUADRON");
        const bool has_list = !object.list("Starting_Spawned_Units_Tech_0", report_).empty();
        if (!spawns) {
            if (has_list) report_.note(unit.id, "Starting_Spawned_Units_Tech_0", {}, "list present without SPAWN_SQUADRON");
            return;
        }
        // FL-24: a negative starting count reads as 0; a negative reserve stays unlimited (FL-02).
        const auto starting_list = [&](const std::string& tag) {
            auto rows = spawn_list(object, tag, true);
            for (auto& row : rows) {
                if (row.count >= 0) continue;
                report_.note(unit.id, tag, row.squadron + ", " + std::to_string(row.count),
                    "a negative starting count is read as 0; the entry launches nothing (FL-24)");
                row.count = 0;
            }
            return rows;
        };
        Spawner spawner;
        spawner.starting = starting_list("Starting_Spawned_Units_Tech_0");
        spawner.delay_seconds = object.fixed("Spawned_Squadron_Delay_Seconds", report_, true);
        spawner.reserves = spawn_list(object, "Reserve_Spawned_Units_Tech_0", input_.campaign_scene);
        spawner.campaign_starting[0] = spawner.starting;
        spawner.campaign_reserves[0] = spawner.reserves;
        for (unsigned tech = 1; tech < 6; ++tech) {
            spawner.campaign_starting[tech] = starting_list("Starting_Spawned_Units_Tech_" + std::to_string(tech));
            spawner.campaign_reserves[tech] = spawn_list(object, "Reserve_Spawned_Units_Tech_" + std::to_string(tech), true);
        }
        if (!input_.campaign_scene && std::all_of(spawner.campaign_starting.begin(), spawner.campaign_starting.end(),
                [](const auto& tier) { return tier.empty(); })) {
            report_.missing(unit.id, "Starting_Spawned_Units_Tech_0", {}, "SPAWN_SQUADRON without a starting list");
        }
        unit.spawner = std::move(spawner);
    }

void Loader::load_abilities(Object& object, UnitType& unit) {
    core::load_profile::Scope unit_abilities_scope(core::load_profile::Phase::unit_abilities);
        load_unit_abilities(object, unit);
        load_nested_abilities(object, unit);
    }

    // #530 (docs/behaviour/space-purchasing.md PU-10 to PU-21, PU-31): what a station builds for
    // each faction, and what a type costs, takes and counts in a skirmish.
void Loader::load_production(Object& object, UnitType& unit) {
    core::load_profile::Scope unit_production_scope(core::load_profile::Phase::unit_production);
        if (input_.campaign_scene || input_.domain == sim::tactical::BattleDomain::land)
            unit.bounty_sp = object.fixed("Override_Bounty_SP", report_, false);
        unit.bounty_mp = object.fixed("Override_Bounty_MP", report_, false);
        auto& production = unit.production;
        const auto list = tokens(object.text("Tactical_Buildable_Objects_Multiplayer"));
        for (const auto& token : list) {
            const auto* definition = input_.catalog->find(token, data::Category::faction);
            if (definition != nullptr && iequals(definition->type_name, "Faction")) {
                production.buildable.push_back(BuildGroup{definition->id, {}});
            } else if (production.buildable.empty()) {
                report_.missing(unit.id, "Tactical_Buildable_Objects_Multiplayer", token, "type before any faction");
            } else {
                production.buildable.back().types.push_back(token);
            }
        }
        production.build_cost_multiplayer = object.fixed("Tactical_Build_Cost_Multiplayer", report_, false);
        // WGT-26: campaign menus are independent of multiplayer menus.
        for (const auto& token : tokens(object.text("Tactical_Buildable_Objects_Campaign"))) {
            const auto* definition = input_.catalog->find(token, data::Category::faction);
            if (definition != nullptr && iequals(definition->type_name, "Faction")) {
                production.buildable_campaign.push_back(BuildGroup{definition->id, {}});
            } else if (production.buildable_campaign.empty()) {
                report_.missing(unit.id, "Tactical_Buildable_Objects_Campaign", token, "type before any faction");
            } else production.buildable_campaign.back().types.push_back(token);
        }
        production.build_cost_campaign = object.fixed("Tactical_Build_Cost_Campaign", report_, false);
        production.build_time_seconds = object.whole("Tactical_Build_Time_Seconds", report_, false);
        production.production_queue = object.text("Tactical_Production_Queue");
        // WPR-33 and WPR-22: production limits and completion side effects.
        production.lifetime_player = count(object, "Build_Limit_Lifetime_Per_Player", false, true);
        production.current_player = count(object, "Build_Limit_Current_Per_Player", false, true);
        production.lifetime_allies = count(object, "Build_Limit_Lifetime_For_All_Allies", false, true);
        production.current_allies = count(object, "Build_Limit_Current_For_All_Allies", false, true);
        production.prerequisites = tokens(object.text("Tactical_Build_Prerequisites"));
        production.next_level = trim(object.text("Next_Level_Base"));
        production.upgrade_object = iequals(unit.xml_type, "UpgradeObject") || has_behavior(object, "DUMMY_UPGRADE");
        production.increments_tech = flag(object, "Tactical_Build_Increments_Tech_Level", false).value_or(false);
        production.loss_lowers_tech = flag(object, "Tactical_Destruction_Decrements_Tech_Level", false).value_or(false);
        const auto previous_upgrade = trim(object.text("Previous_Upgrade_Level_Type"));
        production.next_upgrade = trim(object.text("Next_Upgrade_Level_Type"));
        if (flag(object, "Destroy_Previous_Upgrade_Level", false).value_or(true)) {
            production.removes_previous = previous_upgrade;
        }
        // WPR-50/52: load the authored station chain and every menu entry, once.
        for (const auto& group : production.buildable) for (const auto& name : group.types) production_ids_.push_back(name);
        for (const auto& group : production.buildable_campaign) for (const auto& name : group.types) production_ids_.push_back(name);
        if (!production.next_level.empty()) production_ids_.push_back(production.next_level);
        production.population_value = count(object, "Population_Value", false);
        production.space_override_population_value = count(object, "Space_Override_Population_Value", false, true);
        production.reinforcement_prevention_radius = object.fixed("Reinforcement_Prevention_Radius", report_, false);
    }

void Loader::load_planetary_weapon(Object& object, UnitType& unit) {
    // WSW-01/14/21: this hidden source uses object firing data, not ground
    // locomotion, durability or muzzle/appearance data in the space simulation.
    UnitType::PlanetaryWeapon special;
    special.index = count(object, "Special_Weapon_Index", true).value_or(no_index);
    special.target_action = count(object, "Special_Weapon_Target_Action_Index", true).value_or(no_index);
    special.valid_targets = enum_bits(tables_.categories, mask(object.text("Special_Weapon_Valid_Targets")),
        unit.id, "Special_Weapon_Valid_Targets", report_);
    unit.planetary_weapon = special;
    mask_flags(object, unit);
    unit.movement.layer_z_adjust = object.fixed("Layer_Z_Adjust", report_, false);
    unit.targeting_max_attack_distance = object.fixed("Targeting_Max_Attack_Distance", report_, false);
    unit.damage_type = object.text("Damage_Type");
    unit.ai_combat_power = object.fixed("AI_Combat_Power", report_, false);
    unit.has_space_evaluator = flag(object, "Has_Space_Evaluator", false).value_or(false);
    Weapon weapon;
    const auto projectiles = tokens(object.text("Projectile_Types"));
    if (projectiles.empty()) report_.missing(unit.id, "Projectile_Types", {}, "planetary source needs a projectile");
    else { weapon.projectile = projectiles.front(); want_projectile(weapon.projectile); }
    weapon.min_recharge_seconds = object.fixed("Projectile_Fire_Recharge_Seconds", report_, true);
    weapon.max_recharge_seconds = weapon.min_recharge_seconds;
    weapon.pulse_count = count(object, "Projectile_Fire_Pulse_Count", true);
    weapon.pulse_delay_seconds = object.fixed("Projectile_Fire_Pulse_Delay_Seconds", report_, true);
    weapon.damage_type = unit.damage_type;
    weapon.damage = object.fixed("Projectile_Damage", report_, false);
    weapon.inaccuracy = inaccuracy(object, "Targeting_Fire_Inaccuracy");
    // WSW-45: the source's unauthored object turret extents default to 360/180.
    // No land guard here, unlike read_object_weapon: this is the source of a space battle's bombardment (its SpaceBehavior is
    // SPECIAL_WEAPON), so a facing-only source takes the same OW-04 path as any space object weapon.
    weapon.fires_forward = flag(object, "Fires_Forward", false).value_or(false);
    if (!weapon.fires_forward) {
        weapon.cone_width_degrees = object.fixed("Turret_Rotate_Extent_Degrees", report_, false)
            .value_or(Fixed::from_raw(360 * Fixed::scale));
        weapon.cone_height_degrees = object.fixed("Turret_Elevate_Extent_Degrees", report_, false)
            .value_or(Fixed::from_raw(180 * Fixed::scale));
    }
    unit.weapon = std::move(weapon);
}

void Loader::read_object_turret(Object& object, UnitType& unit, const Frames* model) {
    auto& turret = unit.object_turret.emplace(UnitType::ObjectTurret{});
    turret.turret = point(object.text("Turret_Bone_Name"), model, unit.id, "Turret_Bone_Name");
    turret.barrel = point(object.text("Barrel_Bone_Name"), model, unit.id, "Barrel_Bone_Name");
    turret.speed = object.fixed("Turret_Rotate_Speed", report_, true);
    // FC-61, EFSB-06: the stock-unauthored delay defaults to two seconds.
    turret.rest_delay = object.fixed("Turret_Rotate_To_Rest_Delay_Sec", report_, false)
        .value_or(sim::tactical::default_object_turret_rest_delay);
    // WSW-45: type defaults apply when these extents are unauthored.
    turret.yaw_extent = object.fixed("Turret_Rotate_Extent_Degrees", report_, false)
        .value_or(Fixed::from_raw(360 * Fixed::scale));
    turret.pitch_extent = object.fixed("Turret_Elevate_Extent_Degrees", report_, false)
        .value_or(Fixed::from_raw(180 * Fixed::scale));
    turret.xy_only = flag(object, "Turret_XY_Only", false).value_or(false);
    const auto authored = object.text("Turret_Rest_Angle");
    if (!authored.empty()) turret.rest = retail_vec3(report_, unit.id, "Turret_Rest_Angle", authored);
    if (flag(object, "Requires_Base_Power", false).value_or(false)) turret.power_up_frames = turret_power_up_frames(unit, object);
}

void Loader::read_object_weapon(Object& object, UnitType& unit, const Frames* model, const bool object_damage) {
    const auto projectiles = tokens(object.text("Projectile_Types"));
    if (projectiles.empty()) return;
    // WLAB-19, WLAB-71 (#3239): a land body keeps the number of its projectile types and the second one (SWAP_WEAPONS and the
    // permanent swap pick the index 0 or 1); a space object keeps the first only.
    const bool land = input_.domain == sim::tactical::BattleDomain::land;
    if (projectiles.size() > (land ? 2U : 1U)) {
        report_.note(unit.id, "Projectile_Types", object.text("Projectile_Types"),
            land ? "several types; the first two are loaded" : "several types; the first is loaded");
    }
    if (land) {
        unit.projectile_type_count = static_cast<std::uint32_t>(projectiles.size());
        if (projectiles.size() > 1) {
            unit.alternate_projectile = projectiles[1];
            want_projectile(unit.alternate_projectile);
        }
    }
    Weapon weapon;
    weapon.projectile = projectiles.front();
    want_projectile(weapon.projectile);
    weapon.min_recharge_seconds = object.fixed("Projectile_Fire_Recharge_Seconds", report_, true);
    weapon.max_recharge_seconds = weapon.min_recharge_seconds;
    weapon.pulse_count = count(object, "Projectile_Fire_Pulse_Count", true);
    weapon.pulse_delay_seconds = object.fixed("Projectile_Fire_Pulse_Delay_Seconds", report_, true);
    weapon.damage_type = unit.damage_type;
    // WLAB-18 (#3239): a land object weapon fires only in the attack modes it authors (both default to Yes). The mode is the
    // active ROCKET_ATTACK slot of the holder, read by the shared weapon gate (WRA-02); a space object keeps firing in both.
    if (land) {
        weapon.fire_in_rocket_mode = flag(object, "Fire_Weapon_When_In_Rocket_Attack_Mode", false).value_or(true);
        weapon.fire_in_normal_mode = flag(object, "Fire_Weapon_When_In_Normal_Attack_Mode", false).value_or(true);
        // WWP-54: one delay per muzzle bone. A bone beyond the list has none.
        for (const auto& row : tokens(object.text("Projectile_Appearance_Delay_Frames"))) {
            const auto frames = data::retail::integer_value(row);
            if (!frames) report_.note(unit.id, "Projectile_Appearance_Delay_Frames", row, "not a number; this muzzle has no delay");
            weapon.muzzle_delay_frames.push_back(static_cast<std::uint32_t>(
                std::clamp<std::int64_t>(frames ? frames->value : 0, 0, sim::tactical::max_appearance_delay_frames)));
        }
        while (!weapon.muzzle_delay_frames.empty() && weapon.muzzle_delay_frames.back() == 0) weapon.muzzle_delay_frames.pop_back();
    }
    // LS shoot PR 1: a land object authors its own Projectile_Damage; a positive value replaces the
    // projectile row's damage in the shot profile (space object weapons take the row's).
    if (object_damage) weapon.damage = object.fixed("Projectile_Damage", report_, false);
    // DG-24: the object weapon's scatter rows are the type's Targeting_Fire_Inaccuracy; a
    // unit's Fire_Inaccuracy_Distance (every FoC fighter authors it) feeds only hardpoints.
    weapon.inaccuracy = inaccuracy(object, "Targeting_Fire_Inaccuracy");
    // W-09: Fires_Forward defaults to no; absent extents default to 360/180 degrees
    // (debug build, OW-01, OW-02). Authored extents are compared whole.
    const bool fires_forward = flag(object, "Fires_Forward", false).value_or(false);
    weapon.fires_forward = !land && fires_forward; // Land firing keeps its separate integration.
    if (!fires_forward) {
        weapon.cone_width_degrees = object.fixed("Turret_Rotate_Extent_Degrees", report_, false)
            .value_or(Fixed::from_raw(360 * Fixed::scale));
        weapon.cone_height_degrees = object.fixed("Turret_Elevate_Extent_Degrees", report_, false)
            .value_or(Fixed::from_raw(180 * Fixed::scale));
    }
    unit.weapon = std::move(weapon);
    // WWP-47: enumerate the muzzle bones in turn; the first absent suffix ends the list, and an
    // absent _00 leaves it empty (the shot then leaves the unit's origin). Not reported as
    // unresolved: many object weapons author no muzzle bone.
    const auto prefix_tokens = tokens(object.text("Muzzle_Bone_Name"));
    const std::string prefix = prefix_tokens.empty() ? std::string{"MUZZLEA"} : prefix_tokens.front();
    for (std::uint32_t suffix = 0; model != nullptr && suffix < 100; ++suffix) {
        const auto name = prefix + (suffix < 10 ? "_0" : "_") + std::to_string(suffix);
        if (!bone_index(*model->model, name)) break;
        unit.muzzle_bones.push_back(point(name, model, unit.id, "Muzzle_Bone_Name"));
    }
}

void Frames::append_collision(const sim::math::Mat3x4& base, const std::uint32_t hardpoint, std::vector<CollisionMesh>& out) const {
    // Variants and repeated attachments often share the whole transform. Keep the
    // exact Q24 matrix as key. The slot belongs to the consuming unit, so only
    // the immutable indexed triangle buffers are shared between the output rows.
    const std::lock_guard lock(collision_mutex);
    const auto [at, inserted] = collision.try_emplace(base.rows);
    if (inserted) append_collision_meshes(*model, frames, base, no_index, at->second);
    for (const auto& mesh : at->second) {
        out.push_back(mesh);
        out.back().hardpoint = hardpoint;
    }
}

void Loader::load_body(Object& object, UnitType& unit) {
    core::load_profile::Scope unit_body_scope(core::load_profile::Phase::unit_body);
        unit.creates_team = flag(object, "Create_Team", false).value_or(false);
        // V-03/WSQ-05a: the same container as a squadron's, for a craft that flies alone.
        if (unit.creates_team && unit.kind == UnitKind::craft && input_.domain == sim::tactical::BattleDomain::space) {
            auto name = object.text("Create_Team_Type");
            if (name.empty()) name = "Team";
            if (input_.catalog->find(name, data::Category::game_object) != nullptr) {
                if (auto team = resolve(*input_.catalog, name, data::Category::game_object, unit.id, "Create_Team_Type", report_)) {
                    record_layers(*team);
                    if (has_reveal(*team)) unit.team_of_one_reveal_range = team->fixed(domain_tag(input_.domain, DomainTag::reveal_range), report_, true);
                    unit.team_of_one_dense_fow_multiplier = team->fixed("Dense_FOW_Reveal_Range_Multiplier", report_, false)
                        .value_or(Fixed::from_raw(Fixed::scale / 2));
                }
            }
        }
        const bool station = unit.kind == UnitKind::station;
        // WBP-01/13/18: live space obstacles have durability and sensors, but no locomotor.
        const bool mobile = !station && !has_behavior(object, "SPACE_OBSTACLE");
        unit.model = object.text("Space_Model_Name");
        const Frames* model = nullptr;
        if (unit.model.empty()) {
            report_.missing(unit.id, "Space_Model_Name", {}, "required tag is absent");
            settle(); // no bones, so no attached model either
        } else {
            unit.model_path = model_path(unit.model);
            model = frames(unit.model_path, unit.id, helper_ && attaches_new_model(unit.id));
            if (model == nullptr) unit.model_path.clear();
        }
        // DS-01..03/07/11: every space body, whatever its class. SecondaryStructure and the ground classes keep
        // their own gaps; a land table still reads the two first assigned classes only.
        const bool survivor_source = iequals(unit.xml_type, "SpaceUnit") || iequals(unit.xml_type, "SpecialStructure")
            || (input_.domain == sim::tactical::BattleDomain::space && !iequals(unit.xml_type, "SecondaryStructure")
                && !lower(unit.xml_type).starts_with("ground"));
        if (survivor_source) {
            const auto choices = tokens(object.text("Destruction_Survivors"));
            for (std::size_t index = 0; index + 1 < choices.size(); index += 2) {
                const auto weight = data::retail::float_value(choices[index + 1]);
                if (!weight || weight->value.raw() < 0) {
                    report_.missing(unit.id, "Destruction_Survivors", choices[index + 1], "expected a nonnegative weight");
                    continue;
                }
                unit.destruction_survivors.push_back({choices[index], weight->value});
                auto target = resolve(*input_.catalog, choices[index], data::Category::game_object,
                    unit.id, "Destruction_Survivors", report_);
                if (target) {
                    record_layers(*target);
                    // DS-05: a type lacking a model for this mode fails placement. Do not
                    // load its land body as a space dependency, or discard its probability.
                    if (!tokens(target->text("Squadron_Units")).empty() || !trim(target->text("Space_Model_Name")).empty())
                        enqueue(choices[index], UnitKind::ship);
                }
            }
            if (choices.size() % 2 != 0)
                report_.missing(unit.id, "Destruction_Survivors", choices.back(), "expected type, weight pairs");
            if (!unit.destruction_survivors.empty()) {
                unit.survivor_minimum = static_cast<std::int32_t>(
                    object.integer("Minimum_Destruction_Survivor_Count", report_, false).value_or(1));
                unit.survivor_maximum = static_cast<std::int32_t>(
                    object.integer("Maximum_Destruction_Survivor_Count", report_, false).value_or(1));
                const auto distances = tokens(object.text("Spawned_Squadron_Location_Flyout_Distances"));
                if (!distances.empty()) {
                    if (const auto value = data::retail::float_value(distances.front())) unit.survivor_flyout_distance = value->value;
                    else report_.missing(unit.id, "Spawned_Squadron_Location_Flyout_Distances", distances.front(), "expected a distance");
                }
                const auto bones = tokens(object.text("Spawned_Squadron_Location_Bones"));
                if (!bones.empty()) unit.survivor_bay = point(bones.front(), model, unit.id, "Spawned_Squadron_Location_Bones");
            }
        }
        if (placement_index_) {
            // Only survivors above and the spawner below add unit types from a space body.
            // Keep their original order. Geometry and hardpoints belong to the authoritative pass.
            load_spawner(object, unit);
            return;
        }
        if (has_behavior(object, "TURRET")) read_object_turret(object, unit, model);
        unit.scale_factor = object.fixed("Scale_Factor", report_, false);
        unit.hull = object.fixed("Tactical_Health", report_, true);
        unit.shield_points = object.fixed("Shield_Points", report_, station || mobile);
        const bool shielded = unit.shield_points && unit.shield_points->raw() > 0;
        unit.shield_refresh_rate = object.fixed("Shield_Refresh_Rate", report_, shielded);
        unit.energy_capacity = object.fixed("Energy_Capacity", report_, false);
        unit.energy_refresh_rate = object.fixed("Energy_Refresh_Rate", report_, false);
        unit.armor_type = object.text("Armor_Type");
        if (unit.armor_type.empty()) report_.missing(unit.id, "Armor_Type", {}, "required tag is absent");
        unit.shield_armor_type = object.text("Shield_Armor_Type");
        // WPR-54: the debug-build type constructor defaults this name before XML parsing.
        if (unit.shield_armor_type.empty()) unit.shield_armor_type = "Shield_Default";
        unit.damage_type = object.text("Damage_Type");

        auto& movement = unit.movement;
        movement.max_speed = object.fixed("Max_Speed", report_, mobile);
        movement.min_speed = object.fixed("Min_Speed", report_, false);
        movement.max_rate_of_turn = object.fixed("Max_Rate_Of_Turn", report_, mobile);
        movement.max_rate_of_roll = object.fixed("Max_Rate_Of_Roll", report_, false);
        movement.bank_turn_angle = object.fixed("Bank_Turn_Angle", report_, false);
        movement.max_thrust = object.fixed("Max_Thrust", report_, false);
        movement.max_lift = object.fixed("Max_Lift", report_, false);
        movement.acceleration = object.fixed("OverrideAcceleration", report_, false);
        movement.deceleration = object.fixed("OverrideDeceleration", report_, false);
        movement.space_layer = object.text(domain_tag(input_.domain, DomainTag::layer));
        if (input_.campaign_scene) {
            unit.campaign_ship_class = trim(object.text("Ship_Class"));
            unit.campaign_hyperspace = flag(object, "Hyperspace", false).value_or(false);
        }
        unit.footprint = read_footprint(object, model);
        movement.layer_z_adjust = object.fixed("Layer_Z_Adjust", report_, false);
        if (has_behavior(object, "TACTICAL_SUPER_WEAPON")) {
            // TSW-01: the debug build's type constructor leaves the distances and the height adjust at zero and sets the
            // match-target-height flag on (debug build, 2026-11-13); an authored tag overrides each.
            UnitType::TacticalSuperWeapon weapon;
            weapon.start_distance = object.fixed("TSW_Start_Distance_From_Target", report_, false).value_or(Fixed{});
            weapon.attack_distance = object.fixed("TSW_Attack_Distance_From_Target", report_, false).value_or(Fixed{});
            weapon.z_adjust = object.fixed("TSW_Z_Adjust_Relative_To_Target_Pos", report_, false).value_or(Fixed{});
            weapon.start_pos_match_target_z = flag(object, "TSW_Start_Pos_Match_Targets_Z", false).value_or(true);
            // TSW-02..TSW-05: the sequence timings (a later slice services the frames from power-up on).
            weapon.power_up_countdown_seconds = object.fixed("TSW_Power_Up_Countdown_Seconds", report_, false).value_or(Fixed{});
            weapon.attack_clip_seconds = object.fixed("TSW_Attack_Anim_Duration_Seconds", report_, false).value_or(Fixed{});
            weapon.explosion_debris_creation_frame_delay = object.fixed("TSW_Explosion_Debris_Creation_Frame_Delay", report_, false).value_or(Fixed{});
            weapon.post_destruction_wait_frames = object.fixed("TSW_Post_Destruction_Wait_Frames", report_, false).value_or(Fixed{});
            unit.tactical_super_weapon = weapon;
        }

        unit.targeting_priority_set = object.text("Targeting_Priority_Set");
        if (unit.targeting_priority_set.empty()) {
            if (mobile) report_.missing(unit.id, "Targeting_Priority_Set", {}, "required tag is absent");
        } else {
            want_priority_set(unit.targeting_priority_set);
        }
        unit.targeting_max_attack_distance = object.fixed("Targeting_Max_Attack_Distance", report_, station || mobile);
        unit.targeting_min_attack_distance = object.fixed("Targeting_Min_Attack_Distance", report_, false);
        unit.targeting_stickiness_seconds = object.fixed("Targeting_Stickiness_Time_Threshold", report_, false);
        unit.strafe_distance = object.fixed("Strafe_Distance", report_, false);
        unit.spin_away_on_death = flag(object, "Spin_Away_On_Death", false).value_or(false);
        if (unit.spin_away_on_death) {
            unit.spin_away_chance = object.fixed("Spin_Away_On_Death_Chance", report_, true);
            unit.spin_away_time = object.fixed("Spin_Away_On_Death_Time", report_, true);
        }
        unit.out_of_combat_defense = object.fixed("Out_Of_Combat_Defense_Adjustment", report_, false);
        unit.follow_distance = object.fixed("Minimum_Follow_Distance", report_, false);
        if (unit.kind == UnitKind::craft) {
            unit.guard_chase_range = object.fixed("Guard_Chase_Range", report_, false);
            unit.idle_chase_range = object.fixed("Idle_Chase_Range", report_, false);
            unit.attack_move_response_range = object.fixed("Attack_Move_Response_Range", report_, false);
        }
        if (mask_flags(object, unit).empty()) report_.missing(unit.id, "CategoryMask", {}, "required tag is absent");
        unit.ai_combat_power = object.fixed("AI_Combat_Power", report_, station || mobile);
        unit.has_space_evaluator = flag(object, "Has_Space_Evaluator", false).value_or(false);
        unit.base_level = count(object, "Base_Level", false).value_or(0);
        if (unit.star_base) {
            // SAE-02: only level metadata is needed for the AI's surviving-station query;
            // predecessor references do not add physical unit or model entries.
            std::set<std::string> seen{lower(unit.id)};
            std::string previous_name = trim(object.text("Prev_Level_Base"));
            while (!previous_name.empty()) {
                if (!seen.insert(lower(previous_name)).second) {
                    report_.missing(unit.id, "Prev_Level_Base", previous_name, "reference cycle");
                    break;
                }
                auto previous = resolve(*input_.catalog, previous_name, data::Category::game_object,
                    unit.id, "Prev_Level_Base", report_);
                if (!previous) break;
                record_layers(*previous);
                unit.previous_base_levels.push_back(count(*previous, "Base_Level", false).value_or(0));
                previous_name = trim(previous->text("Prev_Level_Base"));
            }
        }
        unit.fow_reveal_range = object.fixed(domain_tag(input_.domain, DomainTag::reveal_range), report_, has_reveal(object));
        unit.reveal = has_reveal(object);
        unit.force_sensitive = flag(object, "Is_Force_Sensitive", false).value_or(false);
        unit.target_stealth_units = flag(object, "Target_Stealth_Units", false).value_or(false); // WST-07
        unit.dense_fow_multiplier = object.fixed("Dense_FOW_Reveal_Range_Multiplier", report_, false)
            .value_or(Fixed::from_raw(Fixed::scale / 2));
        unit.multisample_fow = flag(object, "Multisample_FOW_Check", false).value_or(false);
        unit.fog_box_offset.x = object.fixed("Custom_Hard_XExtent_Offset", report_, false).value_or(Fixed{});
        unit.fog_box_offset.y = object.fixed("Custom_Hard_YExtent_Offset", report_, false).value_or(Fixed{});
        load_selection(object, unit);
        // LSL-02 / MV-01: a type that flies keeps the type default for a speed or turn rate it omits. Pads, obstacles and
        // markers have no space locomotor and stay without one.
        if (input_.domain == sim::tactical::BattleDomain::space && !station && unit.cancels_hyperspace) {
            if (!movement.max_speed) movement.max_speed = type_default_max_speed;
            if (!movement.max_rate_of_turn) movement.max_rate_of_turn = type_default_max_rate_of_turn;
        }
        // #74: the shield behaviour, and what projectiles hit.
        unit.shielded = has_behavior(object, "SHIELDED");
        unit.passive_missile_shield_radius = object.fixed("Passive_Missile_Shield_Radius", report_, false);
        unit.ranged_target_z_adjust = object.fixed("Ranged_Target_Z_Adjust", report_, false);
        unit.fire_inaccuracy_fixed_radius = object.fixed("Targeting_Fire_Inaccuracy_Fixed_Radius", report_, false);
        unit.powered = has_behavior(object, "POWERED"); // #361: the energy pool
        // BP-01: space objects only. Stock ground turrets carry the tag and reach the space tables through their build
        // links, but have no space behaviour or model, so they never stand in a space battle.
        if (input_.domain == sim::tactical::BattleDomain::space
            && (!tokens(object.text("SpaceBehavior")).empty() || !trim(object.text("Space_Model_Name")).empty()))
            unit.requires_base_power = flag(object, "Requires_Base_Power", false).value_or(false);
        unit.ion_stun_effect = has_behavior(object, "ION_STUN_EFFECT"); // #561: IS-02
        unit.damage_tracking = has_behavior(object, "DAMAGE_TRACKING"); // WCC-82
        if (model != nullptr) {
            unit.collision = collision_bounds(*model->model, model->frames);
            unit.model_collision_box = collision_bounds(*model->model, model->frames, true);
        }
        const auto victory = flag(object, "Victory_Relevant", station);
        unit.victory_relevant = victory.value_or(false);
        unit.destroyed_with_hardpoints =
            flag(object, "Should_Be_Destroyed_When_All_Hardpoints_Destroyed", false).value_or(true);

        for (const auto& id : tokens(object.text("HardPoints"))) load_hardpoint(id, unit, model);
        // #536 (DG-36): what a projectile hits, the model's collidable meshes and then each
        // hardpoint's attached model's, placed at its attachment bone.
        unit.collision_box_modifier = object.fixed("Collision_Box_Modifier", report_, false);
        unit.mouse_collide_sphere_radius = object.fixed("Mouse_Collide_Override_Sphere_Radius", report_, false);
        unit.hides_when_built_on = flag(object, "Hides_When_Built_On", false).value_or(false);
        unit.visible_to_enemies_when_empty = flag(object, "Visible_To_Enemies_When_Empty", false).value_or(false);
        unit.gui_row = count(object, "GUI_Row", false).value_or(0);
        if (model != nullptr) {
            model->append_collision(sim::math::identity_matrix(), no_index, unit.collision_meshes);
            std::optional<CollisionBounds> attached_box;
            for (std::uint32_t index = 0; index < unit.hardpoints.size(); ++index) {
                const auto& hardpoint = unit.hardpoints[index];
                if (hardpoint.model_to_attach.empty() || !hardpoint.attachment.position) continue;
                const auto bone = bone_index(*model->model, hardpoint.attachment.bone);
                const auto* attached = bone ? frames(model_path(hardpoint.model_to_attach), unit.id) : nullptr;
                if (attached == nullptr) continue;
                attached->append_collision(model->frames[*bone], index, unit.collision_meshes);
                add_attached_bounds(*attached->model, attached->frames, model->frames[*bone], attached_box);
            }
            // #10434: the original's model box takes the attached models in, so what reads the box sees them
            // (SSU-13's ring step; DG-41, an owner that authors no collision shape of its own), and so do the
            // footprint's hard extents, read from the same box (AV-05).
            if (attached_box) {
                include_bounds(unit.collision, *attached_box);
                if (const auto extents = collision_half_extents(*model->model, model->frames, attached_box)) {
                    unit.footprint.collision_x = extents->first;
                    unit.footprint.collision_y = extents->second;
                }
            }
        }
        if (fixes_) unit.footprint.route_box = fixes_->resolve(object.effective->chain, unit, input_.domain);
        if (model != nullptr) {
            const auto& bones = model->model->bones;
            for (std::size_t index = 0; index < bones.size() && index < model->frames.size(); ++index)
                unit.bone_rests.emplace_back(bones[index].name, translation(model->frames[index]));
        }
        for (const auto& bone : tokens(object.text("Target_Bones"))) {
            unit.target_bones.push_back(point(bone, model, unit.id, "Target_Bones"));
        }

        read_object_weapon(object, unit, model, false);
        const bool armed = unit.weapon || std::any_of(unit.hardpoints.begin(), unit.hardpoints.end(),
            [](const Hardpoint& hardpoint) { return hardpoint.weapon.has_value(); });
        if (!armed && unit.kind == UnitKind::craft) {
            report_.missing(unit.id, "weapon", {}, "craft has neither Projectile_Types nor a weapon hardpoint");
        }
        load_spawner(object, unit);
    }

void Loader::load_squadron(Object& object, UnitType& unit) {
    core::load_profile::Scope unit_body_scope(core::load_profile::Phase::unit_body);
        // FL-06: nonpositive maxima do not make progress in debug-build creation.
        // Refuse them at validation rather than inventing a fallback or hanging.
        if (const auto* node = object.single("Max_Squad_Size")) {
            // LSA-P1: a signed integer tag; the retail integer parse (`2.5` reads 2, text reads 0, overflow saturates).
            const auto maximum = read_integer(node->raw_text, report_, unit.id, "Max_Squad_Size");
            if (!maximum || *maximum <= 0) {
                report_.missing(unit.id, "Max_Squad_Size", trim(node->raw_text), "type skipped: expected a positive signed 32-bit team size");
                unit.max_squad_size = 0;
                return;
            } else unit.max_squad_size = static_cast<std::uint32_t>(*maximum);
        }
        // L-2 / WHE-SQ-01: this authored flag defaults to yes, independent of member names.
        unit.homogeneous = flag(object, "Is_Homogeneous", false).value_or(true);
        unit.footprint = read_footprint(object, nullptr);
        std::vector<std::string> members;
        // ML-26: retain every authored variant occurrence, or inherit when all are placeholders.
        for (const auto* node : data::retail::list(object.layers, "Squadron_Units",
                                                 data::retail::ListRule::replace_by_variant_all)) {
            for (auto& id : tokens(node->raw_text)) members.push_back(std::move(id));
        }
        if (members.empty()) report_.missing(unit.id, "Squadron_Units", {}, "squadron has no members");
        std::vector<Vec3> offsets;
        for (const auto* node : object.list("Squadron_Offsets", report_)) {
            const auto row = tokens(node->raw_text);
            std::array<std::optional<Fixed>, 3> values{};
            for (std::size_t index = 0; index < 3 && index < row.size(); ++index)
                values[index] = real(unit.id, "Squadron_Offsets", row[index]);
            if (row.size() != 3 || !values[0] || !values[1] || !values[2]) {
                report_.missing(unit.id, "Squadron_Offsets", trim(node->raw_text), "expected x, y, z");
                continue;
            }
            offsets.push_back({*values[0], *values[1], *values[2]});
        }
        // FM-10: slots beyond the authored offsets use zero when binding motion.
        if (offsets.size() > members.size()) {
            report_.note(unit.id, "Squadron_Offsets", std::to_string(offsets.size()), "more offsets than members");
        }
        for (std::size_t index = 0; index < members.size(); ++index) {
            unit.members.push_back({members[index], no_index,
                                    index < offsets.size() ? std::optional<Vec3>(offsets[index]) : std::nullopt});
            enqueue(members[index], UnitKind::craft);
        }
        mask_flags(object, unit);
        load_team(object, unit);
        unit.guard_chase_range = object.fixed("Guard_Chase_Range", report_, false);
        unit.idle_chase_range = object.fixed("Idle_Chase_Range", report_, false);
        unit.autonomous_move_extension_vs_attacker = object.fixed("Autonomous_Move_Extension_Vs_Attacker", report_, false);
        unit.attack_move_response_range = object.fixed("Attack_Move_Response_Range", report_, false);
        unit.formation_error_tolerance = object.fixed("Squadron_Formation_Error_Tolerance", report_, false);
    }

    // CategoryMask and Property_Flags, as names and as enum bits (#270). Returns the categories.
const std::vector<std::string>& Loader::mask_flags(Object& object, UnitType& unit) {
        unit.category_mask = mask(object.text("CategoryMask"));
        unit.category_bits = enum_bits(tables_.categories, unit.category_mask, unit.id, "CategoryMask", report_);
        if (const auto restrictions = mask(object.text("Attack_Category_Restrictions")); !restrictions.empty())
            unit.attack_category_restrictions = enum_bits(tables_.categories, restrictions, unit.id, "Attack_Category_Restrictions", report_);
        // WAB-73: the buzz-droid victim filter reads the droid type's own mask.
        if (const auto targets = mask(object.text("Special_Weapon_Valid_Targets")); !targets.empty())
            unit.special_weapon_targets = enum_bits(tables_.categories, targets, unit.id, "Special_Weapon_Valid_Targets", report_);
        unit.property_flags = mask(object.text("Property_Flags"));
        unit.property_bits = enum_bits(tables_.properties, unit.property_flags, unit.id, "Property_Flags", report_);
        return unit.category_mask;
    }

    // #271: a squadron reveals through the team container it spawns.
void Loader::load_team(Object& object, UnitType& unit) {
        unit.team_type = object.text("Create_Team_Type");
        if (unit.team_type.empty()) unit.team_type = "Team";
        unit.ai_dummy = false; // DCL-01: the purchase-template flag never describes the runtime team
        auto team = resolve(*input_.catalog, unit.team_type, data::Category::game_object, unit.id, "Create_Team_Type", report_);
        // SOS-01: an unresolved team stays an unresolved row and attaches no object
        // script; the purchase type's own Lua_Script is not substituted (no retail
        // fallback is established).
        if (!team) return;
        record_layers(*team);
        unit.team_type = team->effective->object_id;
        unit.team_movement.max_speed = team->fixed("Max_Speed", report_, false);
        unit.team_movement.min_speed = team->fixed("Min_Speed", report_, false);
        unit.team_movement.deceleration = team->fixed("OverrideDeceleration", report_, false);
        unit.lua_script = team->text("Lua_Script"); // SOS-01/19: inherited runtime attachment; a blank override keeps the parent's (ML-24)
        unit.unit_ai = has_behavior(*team, "UNIT_AI"); // WTA-29: the runtime container, not the purchase template
        unit.ai_dummy = flag(*team, "Is_Dummy", false).value_or(false); // DCL-01: the runtime team, not the purchase type
        // WBP-51: the runtime squadron object is this team, not the purchase template.
        // Its craft retain their own effective collision flags.
        unit.living_projectile_collision = flag(*team, "Collidable_By_Projectile_Living", false).value_or(false);
        unit.team_named_hero = flag(*team, "Is_Named_Hero", false).value_or(false);
        unit.team_generic_hero = flag(*team, "Is_Generic_Hero", false).value_or(false);
        // WSQ-60: the container owns its hull; the team's craft do not contribute to it.
        unit.team_hull = team->fixed("Tactical_Health", report_, false).value_or(Fixed::from_raw(100 * Fixed::scale));
        unit.team_shield_points = team->fixed("Shield_Points", report_, false);
        load_selection(*team, unit);
        if (has_reveal(*team)) unit.team_reveal_range = team->fixed(domain_tag(input_.domain, DomainTag::reveal_range), report_, true);
        unit.team_dense_fow_multiplier = team->fixed("Dense_FOW_Reveal_Range_Multiplier", report_, false)
            .value_or(Fixed::from_raw(Fixed::scale / 2));
        // AB-60 (#561): a team ability's data lives on the team container.
        UnitType container;
        container.id = unit.team_type;
        load_abilities(*team, container);
        unit.team_abilities = std::move(container.abilities);
        unit.team_special_abilities = std::move(container.special_abilities);
        unit.healing_blobs.insert(unit.healing_blobs.end(), container.healing_blobs.begin(), container.healing_blobs.end());
        unit.team_buzz_droids = std::move(container.buzz_droids);
        team->note_duplicates(report_);
    }

void Loader::load_selection(Object& object, UnitType& unit) {
        const auto selection_behavior = [&](const std::string_view behavior) {
            const auto domain_list = input_.domain == sim::tactical::BattleDomain::land
                ? std::string_view{"LandBehavior"} : std::string_view{"SpaceBehavior"};
            for (const auto tag : {std::string_view{"Behavior"}, domain_list})
                for (const auto& token : tokens(object.text(tag)))
                    if (iequals(token, behavior)) return true;
            return false;
        };
        // WSU-21: behaviour presence, independent of authored or current speed.
        unit.selectable = selection_behavior("SELECTABLE");
        // SEL-MOD-01: selection denial is separate from behavior-based mouse/bar/reticle admission.
        unit.selection_denied = flag(object, "Not_Really_Selectable", false).value_or(false);
        // WSU-13/50: presentation admission is independent of ownership and maximum hull.
        const bool impassable = flag(object, "Is_Impassable_Asteroid", false).value_or(false);
        const bool living_contact = flag(object, "Collidable_By_Projectile_Living", false).value_or(false);
        const bool valid_target = flag(object, "Is_Valid_Target", false).value_or(true);
        const bool generic_hero = flag(object, "Is_Generic_Hero", false).value_or(false);
        const bool named_hero = flag(object, "Is_Named_Hero", false).value_or(false);
        unit.mouse_sensitive = unit.selectable || selection_behavior("TACTICAL_BUILD_OBJECTS")
            || selection_behavior("DUMMY_TOOLTIP") || impassable || (living_contact && valid_target);
        unit.bar_admitted = unit.selectable || unit.under_construction
            || selection_behavior("SPAWN_INDIGENOUS_UNITS") || generic_hero || named_hero;
        unit.cancels_hyperspace = selection_behavior("SIMPLE_SPACE_LOCOMOTOR")
            || selection_behavior("FIGHTER_LOCOMOTOR");
        unit.locomotion = unit.cancels_hyperspace || selection_behavior("TEAM_LOCOMOTOR");
        unit.decoration = flag(object, "Is_Decoration", false).value_or(false);
    }

void Loader::load_deploy_poses(Object& object, UnitType& unit) {
    // WDP-01..03: a shot leaves the weapon bone as it stands when the shot is made, so a type whose SPOILER_LOCK plays
    // DEPLOY and UNDEPLOY clips shows its weapon bones where those clips put them.
    if (input_.filesystem == nullptr || unit.model_path.empty()) return;
    if (std::none_of(unit.abilities.begin(), unit.abilities.end(),
            [](const Ability& ability) { return iequals(ability.type, "SPOILER_LOCK"); })) return;
    // UA-06: the drawn S-foils turn at this rate, whether or not a clip moves a weapon bone.
    const auto rate = object.fixed("Deployment_Anim_Rate", report_, false).value_or(Fixed::from_raw(Fixed::scale));
    unit.deployment_anim_rate = rate;
    std::vector<std::uint32_t> wanted;
    const auto want = [&](const BonePoint& point) {
        if (point.position && !point.from_attached_model && point.owner_bone_index) wanted.push_back(*point.owner_bone_index);
    };
    for (const auto& bone : unit.muzzle_bones) want(bone);
    for (const auto& hardpoint : unit.hardpoints) {
        if (!hardpoint.weapon) continue;
        want(hardpoint.fire_a.position ? hardpoint.fire_a : hardpoint.attachment);
        if (!hardpoint.fire_b.bone.empty()) want(hardpoint.fire_b);
    }
    std::sort(wanted.begin(), wanted.end());
    wanted.erase(std::unique(wanted.begin(), wanted.end()), wanted.end());
    if (wanted.empty()) return;
    const Frames* model = frames(unit.model_path, unit.id);
    if (model == nullptr) return;
    // The clip files follow the presentation's naming: `<dir>/<model or override stem>_<type>_00.ala`, lower case.
    const std::string path_text = lower(unit.model_path);
    const auto slash = path_text.rfind('/');
    const std::string directory = slash == std::string::npos ? std::string{} : path_text.substr(0, slash + 1);
    const auto stem_of = [](std::string name) {
        if (const auto cut = name.rfind('/'); cut != std::string::npos) name.erase(0, cut + 1);
        if (const auto dot = name.rfind('.'); dot != std::string::npos) name.resize(dot);
        return name;
    };
    std::string base = stem_of(path_text);
    if (const auto override_name = trim(object.text("Space_Model_Anim_Override_Name")); !override_name.empty()) base = stem_of(lower(override_name));
    if (base.empty()) return;
    const std::string deploy_path = directory + base + "_deploy_00.ala";
    const std::string undeploy_path = directory + base + "_undeploy_00.ala";
    if (!input_.filesystem->stat(deploy_path) || !input_.filesystem->stat(undeploy_path)) {
        // A modder who relies on the clips to move a weapon bone sees why nothing moves: both files must sit beside the model.
        report_.note(unit.id, "SPOILER_LOCK", deploy_path + " / " + undeploy_path,
            "WDP-01: a DEPLOY/UNDEPLOY clip pair is missing beside the model; its weapon bones keep their bind points");
        return;
    }
    DeployPoseData data;
    data.bones = wanted;
    std::vector<Vec3> bind;
    for (const auto bone : wanted) bind.push_back(translation(model->frames[bone]));
    // Below the packed clips' own rounding a bone has not moved (a 16-bit rotation turned about a long lever).
    constexpr std::int64_t noise_raw = Fixed::scale / 16;
    bool moved = false;
    const auto near_bind = [&](const std::vector<Vec3>& points) {
        for (std::size_t index = 0; index < points.size(); ++index) {
            const std::array<std::int64_t, 3> gaps{points[index].x.raw() - bind[index].x.raw(),
                points[index].y.raw() - bind[index].y.raw(), points[index].z.raw() - bind[index].z.raw()};
            for (const auto gap : gaps) {
                if (gap > noise_raw || gap < -noise_raw) return false;
            }
        }
        return true;
    };
    const std::array<std::pair<const std::string*, DeployPoseData::Clip*>, 2> clips{{{&deploy_path, &data.deploy}, {&undeploy_path, &data.undeploy}}};
    for (const auto& [path_ptr, clip_out] : clips) {
        const std::string& path = *path_ptr;
        auto clip = assets::load_animation(*input_.filesystem, path);
        if (!clip) {
            report_.note(unit.id, "SPOILER_LOCK", path, "WDP-01: clip is not loadable; its weapon bones keep their bind points");
            return;
        }
        const auto& animation = clip.value();
        report_.input({path, animation.source.source_id, animation.source.layer_id, input_.digest ? input_.digest(path) : std::string{}});
        if (!assets::clip_fits_skeleton(*model->model, animation)) {
            report_.note(unit.id, "SPOILER_LOCK", path,
                "WDP-01: clip does not fit the skeleton (UA-14); its weapon bones keep their bind points");
            return;
        }
        // The shown frames are 0 .. playable-1: the clip holds its last playable frame.
        clip_out->frames = animation.playable_frame_count;
        const auto clip_fps = clip_frames_per_second(animation);
        if (!clip_fps) {
            report_.note(unit.id, "SPOILER_LOCK", path, "WDP-01: clip rate is not representable; its weapon bones keep their bind points");
            return;
        }
        const auto per_second = sim::math::multiply(rate, *clip_fps);
        const auto per_tick = per_second ?sim::math::divide(per_second.value(),
            Fixed::from_raw(static_cast<std::int64_t>(sim::tactical::logical_frames_per_second) * Fixed::scale))
            : core::Result<Fixed>::failure(per_second.error());
        if (!per_tick || animation.playable_frame_count == 0) {
            report_.note(unit.id, "SPOILER_LOCK", path, "WDP-01: clip rate is not representable; its weapon bones keep their bind points");
            return;
        }
        clip_out->frames_per_tick = per_tick.value();
        auto shown = clip_pose_points(*model->model, animation, wanted);
        if (!shown) {
            report_.note(unit.id, "SPOILER_LOCK", path, "WDP-01: clip pose is not representable in Q24; its weapon bones keep their bind points");
            return;
        }
        for (std::uint32_t frame = 0; frame < shown->size(); ++frame) {
            auto& points = (*shown)[frame];
            if (!clip_out->segments.empty() && clip_out->segments.back().points == points) continue;
            if (!near_bind(points)) moved = true;
            clip_out->segments.push_back({frame, std::move(points)});
        }
    }
    if (moved) unit.deploy_poses = std::move(data);
}

} // namespace eawr::units::unit_tables_detail

namespace eawr::units {
core::Result<Fixed> tactical_bribe_cost(const UnitType& briber, const UnitType& target,
    const std::optional<bool> corrupted_location) {
    const auto one = Fixed::from_raw(Fixed::scale);
    const auto price = target.tactical_bribe_cost.value_or(Fixed{});
    if (price <= one) return core::Result<Fixed>::success(Fixed{});
    if (!corrupted_location) return core::Result<Fixed>::success(price);
    return sim::math::multiply(price, (*corrupted_location
        ? briber.bribe_corrupted_modifier : briber.bribe_uncorrupted_modifier).value_or(one));
}
} // namespace eawr::units
