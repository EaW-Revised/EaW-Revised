#include "unit_tables_decode.hpp"
#include "eawr/core/load_profile.hpp"

#include "eawr/assets/assets.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/sim/tactical/frame_time.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <limits>
#include <unordered_set>
#include <charconv>
#include <string_view>

namespace eawr::units::unit_tables_detail {

// A behaviour in the object's land or shared behaviour list.
bool land_behavior(Object& object, const std::string_view behavior) {
    for (const auto tag : {"LandBehavior", "Behavior"}) {
        for (const auto& name : tokens(object.text(tag))) {
            if (iequals(name, behavior)) return true;
        }
    }
    return false;
}

namespace {

// LR13-17, LR5-09: the first variant of a model's clip of one type (MOVESTART, LAND, TAKEOFF), `<directory>/<model stem or anim override stem>_movestart_00.ala` (the naming
// rule of every clip, docs/behaviour/unit-animation.md).
std::string clip_path(const std::string& model, std::string_view anim_override, const std::string_view type) {
    if (!model.ends_with(".alo")) return {};
    const auto slash = model.rfind('/');
    const auto directory = slash == std::string::npos ? std::string{} : model.substr(0, slash + 1);
    auto base = model.substr(directory.size(), model.size() - directory.size() - 4);
    if (!anim_override.empty()) {
        std::string name = lower(trim(anim_override));
        std::replace(name.begin(), name.end(), '\\', '/');
        if (const auto cut = name.rfind('/'); cut != std::string::npos) name.erase(0, cut + 1);
        if (name.ends_with(".alo")) name.resize(name.size() - 4);
        if (!name.empty()) base = std::move(name);
    }
    return directory + base + "_" + std::string(type) + "_00.ala";
}

// LC-08: the authored movement classes. Infantry has its own; the other ground classes move vehicles.
bool vehicle_movement_class(const std::string_view movement_class) {
    for (const auto name : {"Wheeled", "Tracked", "Walker", "Hover", "LargeWalker"}) {
        if (iequals(movement_class, name)) return true;
    }
    return false;
}

LandObjectKind land_kind(const std::string_view xml_type, const bool hero, const std::string_view movement_class) {
    if (hero || iequals(xml_type, "HeroUnit") || iequals(xml_type, "GenericHeroUnit")) return LandObjectKind::hero;
    if (detail::land_structure_class(xml_type)) return LandObjectKind::structure;
    if (iequals(xml_type, "GroundInfantry")) return LandObjectKind::infantry;
    if (iequals(xml_type, "GroundVehicle")) return LandObjectKind::vehicle;
    if (iequals(movement_class, "Infantry")) return LandObjectKind::infantry;
    if (vehicle_movement_class(movement_class)) return LandObjectKind::vehicle;
    return LandObjectKind::other;
}

std::string locomotor_behavior(Object& object) {
    for (const auto tag : {"LandBehavior", "Behavior"}) {
        for (const auto& name : tokens(object.text(tag))) {
            if (upper(name).ends_with("_LOCOMOTOR")) return name;
        }
    }
    return {};
}

// LR6-16: a building can occupy multiple layers, independently of its ground mask.
bool flight_obstacle(Object& object) {
    if (!land_behavior(object, "SPACE_OBSTACLE")) return false;
    for (const auto& layer : mask(object.text("Space_Layer")))
        if (iequals(layer, "Corvette")) return true;
    return false;
}

std::optional<LandFlightBounds> flight_bounds(const Frames& model, std::optional<Fixed> scale,
    std::optional<Fixed> custom_x, std::optional<Fixed> custom_y) {
    std::optional<CollisionBounds> bounds;
    add_attached_bounds(*model.model, model.frames, sim::math::identity_matrix(), bounds);
    if (!bounds) return std::nullopt;
    const auto extents = collision_half_extents(*model.model, model.frames);
    const auto x = custom_x.value_or(Fixed{}) > Fixed{} ? *custom_x : extents ? extents->first : Fixed{};
    const auto y = custom_y.value_or(Fixed{}) > Fixed{} ? *custom_y : extents ? extents->second : Fixed{};
    if (x <= Fixed{} || y <= Fixed{}) return std::nullopt;
    return LandFlightBounds{x, y, bounds->max.z, scale.value_or(Fixed::from_raw(Fixed::scale))};
}

// LC-16, WLEN-36. ML-24 resolves the sequence through variant placeholders.
// The static-only loader has a catalog but no VFS. Resolve names in the combined land tables.
void read_surface_selector(Object& object, UnitTables& tables, Report& report) {
    using State = sim::tactical::LandSurfaceState;
    const auto* node = object.single("SurfaceFX_Name");
    const bool enabled = land_behavior(object, "SURFACE_FX");
    if (!node && !enabled) return;
    LandSurfaceSelector selector;
    selector.surface_fx = enabled;
    if (node) {
        if (node->children.empty()) selector.names = tokens(node->raw_text);
        selector.state = selector.names.empty() ? State::malformed : State::authored;
        if (selector.names.empty())
            report.note(object.effective->object_id, node->name, trim(node->raw_text), "malformed surface profile sequence");
    }
    tables.land_surface_selectors.try_emplace(lower(object.effective->object_id), std::move(selector));
}

} // namespace

bool land_ground_object(Object& object) {
    const auto hero = boolean(object.text("Is_Named_Hero")).value_or(false) || boolean(object.text("Is_Generic_Hero")).value_or(false);
    if (land_kind(object.effective->type_name, hero, trim(object.text("MovementClass"))) != LandObjectKind::other) return true;
    return !trim(object.text("Land_Model_Name")).empty() && trim(object.text("Space_Model_Name")).empty();
}

bool land_pad_object(Object& object) {
    return land_behavior(object, "TACTICAL_BUILD_OBJECTS") || land_behavior(object, "TACTICAL_UNDER_CONSTRUCTION");
}

LandRevealInputs Loader::read_land_reveal(Object& object) {
    LandRevealInputs fog;
    fog.reveal = land_behavior(object, "REVEAL");
    fog.range = object.fixed(domain_tag(input_.domain, DomainTag::reveal_range), report_, false);
    if (fog.reveal && !fog.range) fog.range = Fixed{};
    fog.dense_multiplier = object.fixed("Dense_FOW_Reveal_Range_Multiplier", report_, false)
        .value_or(Fixed::from_raw(Fixed::scale / 2));
    fog.multisample = flag(object, "Multisample_FOW_Check", false).value_or(false);
    fog.box_x_offset = object.fixed("Custom_Hard_XExtent_Offset", report_, false).value_or(Fixed{});
    fog.box_y_offset = object.fixed("Custom_Hard_YExtent_Offset", report_, false).value_or(Fixed{});
    // The fog box half extents follow the authored hard extents (the same retail float parse as the footprint).
    fog.custom_hard_x = object.retail_float("Custom_Hard_XExtent", report_);
    fog.custom_hard_y = object.retail_float("Custom_Hard_YExtent", report_);
    return fog;
}

void Loader::load_land_body(Object& object, UnitType& unit) {
    load_land_body(object, unit, false);
}

void Loader::load_land_body(Object& object, UnitType& unit, const bool landing_target) {
    core::load_profile::Scope unit_body_scope(core::load_profile::Phase::unit_body);
    // Shared combat profile classification; the land session supplies its own locomotion.
    unit.kind = UnitKind::ship;
    // WLEN-57: a scripted secondary structure need not have a build menu. Its capture
    // profile comes from the static row. A starting entry names a company or a body.
    const bool placed = !landing_target
        && std::any_of(obstacle_ids_.begin(), obstacle_ids_.end(), [&](const auto& id) { return iequals(id, unit.id); });
    if (placed) unit.lua_script = trim(object.text("Lua_Script"));
    if (!unit.lua_script.empty()) {
        unit.capture_point = land_behavior(object, "CAPTURE_POINT");
        if (land_behavior(object, "SPAWN_SQUADRON")) {
            Spawner spawner;
            spawner.starting = spawn_list(object, "Starting_Spawned_Units_Tech_0", false);
            for (const auto& entry : spawner.starting) {
                if (entry.count <= 0) continue;
                auto spawn = resolve(*input_.catalog, entry.squadron, data::Category::game_object, unit.id,
                    "Starting_Spawned_Units_Tech_0", report_);
                if (!spawn) continue;
                const auto& type = spawn->effective->type_name;
                const bool company = lower(type).ends_with("company");
                if (!company && (iequals(type, "UpgradeObject") || detail::land_structure_class(type) || !land_ground_object(*spawn)
                        || land_pad_object(*spawn) || land_behavior(*spawn, "LAND_OBSTACLE")
                        || land_behavior(*spawn, "CAPTURE_POINT") || land_behavior(*spawn, "REINFORCEMENT_POINT")
                        || locomotor_behavior(*spawn).empty())) continue;
                // LC-01: the queue decodes a real company or the physical body.
                // A body may already be queued as a member and still need its own binding.
                enqueue(spawn->effective->object_id, UnitKind::ship);
                if (!company && !land_release_roots_.contains(lower(spawn->effective->object_id)))
                    load_land_company(*spawn, true);
            }
            unit.spawner = std::move(spawner);
        }
    }
    if (placed && land_behavior(object, "SPAWN_INDIGENOUS_UNITS")) load_indigenous_spawner(object, unit);
    // WSU-10/13/21: the land body also publishes the authored selection and pick flags.
    if (!landing_target) load_selection(object, unit); // landing reads selection before the hostile target gate
    unit.locomotion = !locomotor_behavior(object).empty();
    read_surface_selector(object, tables_, report_);
    unit.movement.max_speed = object.retail_float("Max_Speed", report_);
    unit.mouse_collide_sphere_radius = object.fixed("Mouse_Collide_Override_Sphere_Radius", report_, false);
    unit.valid_target = flag(object, "Is_Valid_Target", false).value_or(true);
    unit.influences_capture = flag(object, "Influences_Capture_Point", false).value_or(true);
    unit.named_hero = flag(object, "Is_Named_Hero", false).value_or(false);
    unit.generic_hero = flag(object, "Is_Generic_Hero", false).value_or(false);
    unit.script_on_type = flag(object, "Execute_Script_On_Type", false).value_or(false);
    unit.living_projectile_collision = flag(object, "Collidable_By_Projectile_Living", false).value_or(false);
    unit.dead_projectile_collision = flag(object, "Collidable_By_Projectile_Dead", false).value_or(false);
    // The domain selector names the model tag; a land object without one simply has no model.
    unit.model = object.text(domain_tag(input_.domain, DomainTag::model_name));
    const Frames* model = nullptr;
    if (!unit.model.empty()) {
        unit.model_path = model_path(unit.model);
        model = frames(unit.model_path, unit.id);
        if (model == nullptr) unit.model_path.clear();
    }
    unit.scale_factor = object.retail_float("Scale_Factor", report_); // LSL-P1
    // Durability: a positive Tactical_Health makes a damageable type; anything else leaves no row.
    const auto hull = object.fixed("Tactical_Health", report_, false);
    if (hull && hull->raw() > 0) unit.hull = hull;
    else if (hull) report_.note(unit.id, "Tactical_Health", trim(object.text("Tactical_Health")), "non-positive health; the type has no durability row");
    // LC-21 belongs to the potential victim, independently of its weapons and SurfaceFX profiles.
    if (const auto factor = object.fixed("Surface_Type_Cover_Damage_Shield", report_, false))
        unit.land_cover_damage_factor = *factor;
    unit.shielded = land_behavior(object, "SHIELDED");
    // LC-93 / WBP-30..31: a completed structure can sell without having a build menu of its own.
    unit.tactical_sale = detail::land_structure_class(unit.xml_type) && land_behavior(object, "TACTICAL_SELL")
        && !land_behavior(object, "TACTICAL_UNDER_CONSTRUCTION");
    if (unit.tactical_sale) unit.tactical_sell_percentage = object.fixed("Tactical_Sell_Percentage", report_, false);
    // WLAB-08: a Force-disabling carrier names its radius. The behaviour without a positive range scans nothing and has no row.
    if (!landing_target && land_behavior(object, "DISABLE_FORCE_ABILITIES")) {
        const auto range = object.fixed("Disable_Force_Abilities_Range", report_, false);
        if (range && range->raw() > 0) unit.force_disable_range = range;
        else report_.note(unit.id, "Disable_Force_Abilities_Range", trim(object.text("Disable_Force_Abilities_Range")),
            "DISABLE_FORCE_ABILITIES without a positive range disables nothing; the type has no Force-disabling row");
    }
    if (!landing_target && land_behavior(object, "BASE_SHIELD")) {
        UnitType::BaseShield shield;
        shield.radius = object.retail_float("Base_Shield_Radius", report_).value_or(Fixed{});
        shield.always_off = flag(object, "Base_Shield_Always_Off", false).value_or(false);
        shield.requires_power = flag(object, "Shield_Requires_Base_Power", false).value_or(true);
        if (model != nullptr) shield.dome = dome_mesh(*model->model, model->frames);
        unit.base_shield = std::move(shield);
    }
    if (!landing_target && land_behavior(object, "AFFECTED_BY_SHIELD")) {
        unit.affected_by_shield = true;
        unit.base_shield_penetration_particle = trim(object.text("Base_Shield_Penetration_Particle"));
    }
    // WLAB-16: the locomotor names of a type that uses several (JET_PACK switches to the secondary one).
    unit.uses_multiple_locomotors = !landing_target && flag(object, "Uses_Multiple_Locomotors", false).value_or(false);
    if (unit.uses_multiple_locomotors) {
        unit.primary_locomotor_name = trim(object.text("Primary_Locomotor_Name"));
        unit.secondary_locomotor_name = trim(object.text("Secondary_Locomotor_Name"));
        // WLAB-16 (#7084): the jet-pack flight tags. The row needs a positive Alternate_Max_Speed; an unauthored lift or hover is zero.
        if (const auto alternate = object.retail_float("Alternate_Max_Speed", report_); alternate && alternate->raw() > 0) {
            UnitType::LandJump jump;
            jump.alternate_max_speed = *alternate;
            jump.max_lift = object.retail_float("Max_Lift", report_).value_or(Fixed{});
            jump.hover_offset = object.retail_float("Hover_Offset", report_).value_or(Fixed{});
            jump.alternate_rate_of_turn = object.retail_float("Alternate_Max_Rate_Of_Turn", report_);
            unit.land_jump = jump;
        }
    }
    // EN-01, EN-05: a POWERED type has the energy pool its object weapon draws from; without it that gun never fires.
    unit.powered = land_behavior(object, "POWERED");
    unit.land_obstacle = land_behavior(object, "LAND_OBSTACLE");
    unit.requires_base_power = flag(object, "Requires_Base_Power", false).value_or(false); // BP-01
    unit.energy_capacity = object.fixed("Energy_Capacity", report_, false);
    unit.energy_refresh_rate = object.fixed("Energy_Refresh_Rate", report_, false);
    unit.shield_points = object.fixed("Shield_Points", report_, false);
    const bool shielded = unit.shielded && unit.shield_points && unit.shield_points->raw() > 0;
    unit.shield_refresh_rate = object.fixed("Shield_Refresh_Rate", report_, shielded);
    unit.armor_type = object.text("Armor_Type");
    unit.shield_armor_type = object.text("Shield_Armor_Type");
    // WPR-54: the debug-build type constructor defaults this name before XML parsing.
    if (unit.shield_armor_type.empty()) unit.shield_armor_type = "Shield_Default";
    if (!landing_target) {
        unit.damage_type = object.text("Damage_Type");
        // Only a shooter requests its own priority set. A landing target must not change set order.
        unit.targeting_priority_set = object.text("Targeting_Priority_Set");
        if (!unit.targeting_priority_set.empty() && std::none_of(priority_ids_.begin(), priority_ids_.end(),
                [&](const std::string& id) { return iequals(id, unit.targeting_priority_set); }))
            priority_ids_.push_back(unit.targeting_priority_set);
        unit.targeting_max_attack_distance = object.fixed("Targeting_Max_Attack_Distance", report_, false);
        unit.targeting_min_attack_distance = object.fixed("Targeting_Min_Attack_Distance", report_, false);
        unit.targeting_stickiness_seconds = object.fixed("Targeting_Stickiness_Time_Threshold", report_, false);
        unit.idle_chase_range = object.fixed("Idle_Chase_Range", report_, false);
        unit.guard_chase_range = object.fixed("Guard_Chase_Range", report_, false);
        unit.attack_move_response_range = object.fixed("Attack_Move_Response_Range", report_, false);
    }
    mask_flags(object, unit);
    unit.ranged_target_z_adjust = object.fixed("Ranged_Target_Z_Adjust", report_, false);
    // WWP-72: the debug-build type constructor starts at 6 before XML parsing; an authored zero stays zero.
    if (!unit.ranged_target_z_adjust) unit.ranged_target_z_adjust = Fixed::from_raw(6 * Fixed::scale);
    // LC-86: the reveal behaviour (land or shared list) and the object's authored reveal inputs. The debug build's
    // type constructor defaults the range to 0 (the reveal then floors it at 10) and the dense multiplier to 0.5.
    const auto fog = read_land_reveal(object);
    unit.reveal = fog.reveal;
    unit.fow_reveal_range = fog.range;
    unit.weather_category = trim(object.text("Weather_Category")); // WLEN-15
    unit.target_stealth_units = flag(object, "Target_Stealth_Units", false).value_or(false);
    // LC-23..25. The debug build initializes the damage type before applying XML overrides.
    unit.squashable = flag(object, "Is_Squashable", false).value_or(false);
    unit.squashable_by_supercrusher = flag(object, "Is_Squashable_By_Supercrusher", false).value_or(false);
    if (land_behavior(object, "SQUASH")) {
        unit.supercrusher = flag(object, "Is_Supercrusher", false).value_or(false);
        unit.squash_damage_type = object.text("Squash_Damage_Type");
        if (unit.squash_damage_type.empty()) unit.squash_damage_type = "Damage_Crush";
        if (model) unit.crusher_boxes = crusher_bounds(*model->model, model->frames);
    }
    unit.turns_limited_turrets = flag(object, "Should_Cause_Limited_Turrets_To_Turn", false).value_or(true);
    unit.dense_fow_multiplier = fog.dense_multiplier;
    unit.multisample_fow = fog.multisample;
    unit.fog_box_offset.x = fog.box_x_offset;
    unit.fog_box_offset.y = fog.box_y_offset;
    // Projectile contact: the authored footprint rows, then the model's collision bounds and meshes.
    unit.footprint = read_footprint(object, model);
    if (model != nullptr) {
        if (flight_obstacle(object))
            unit.flight_bounds = flight_bounds(*model, unit.scale_factor, unit.footprint.custom_hard_x, unit.footprint.custom_hard_y);
        unit.collision = collision_bounds(*model->model, model->frames);
        if (landing_target) unit.model_collision_box = collision_bounds(*model->model, model->frames, true);
        append_collision_meshes(*model->model, model->frames, sim::math::identity_matrix(), no_index, unit.collision_meshes);
    }
    // WWP-50: shots without an aimed hardpoint go for these bones; without them for the position plus Ranged_Target_Z_Adjust,
    // which on a stock AT-AT lies between the legs, below its body.
    for (const auto& bone : tokens(object.text("Target_Bones"))) unit.target_bones.push_back(point(bone, model, unit.id, "Target_Bones"));
    if (landing_target) return; // No projectile closure, weapons or death effects for the protected target role.
    read_object_weapon(object, unit, model, true);
    if (unit.weapon && land_behavior(object, "TURRET")) read_object_turret(object, unit, model);
    else if (unit.weapon && model != nullptr && input_.filesystem) {
        const auto clip = clip_path(unit.model_path, object.text("Land_Model_Anim_Override_Name"), "attack");
        unit.weapon->holds_fire_moving = !clip.empty() && static_cast<bool>(input_.filesystem->stat(clip));
    }
    // The host owns its object weapon once. Distinct mounts can share a projectile and still fire independently.
    std::unordered_set<std::string, NameHash, NameEqual> mounts;
    for (const auto& id : tokens(object.text("HardPoints"))) {
        const auto slot = unit.hardpoints.size();
        if (mounts.insert(id).second) load_hardpoint(id, unit, model, &object);
        // Keep the XML slot number in weapon events even across shields, duplicates and invalid links.
        if (unit.hardpoints.size() == slot) unit.hardpoints.emplace_back().id = id;
    }
    if (std::any_of(unit.hardpoints.begin(), unit.hardpoints.end(), [](const auto& part) { return part.destroyable; })) {
        unit.destroyed_with_hardpoints =
            flag(object, "Should_Be_Destroyed_When_All_Hardpoints_Destroyed", false).value_or(true);
        // DG-36: keep the original slot as mesh owner so a destroyed attachment stops colliding.
        // DG-41: a skeleton-only host needs the union of its attached meshes as a box.
        const bool derive_bounds = !unit.collision;
        for (std::uint32_t slot = 0; model && slot < unit.hardpoints.size(); ++slot) {
            const auto& part = unit.hardpoints[slot];
            if (!part.destroyable || part.model_to_attach.empty() || !part.attachment.position) continue;
            const auto bone = bone_index(*model->model, part.attachment.bone);
            const auto* attached = bone ? frames(model_path(part.model_to_attach), unit.id) : nullptr;
            if (!attached) continue;
            const auto first = unit.collision_meshes.size();
            attached->append_collision(model->frames[*bone], slot, unit.collision_meshes);
            if (!derive_bounds) continue;
            for (auto i = first; i < unit.collision_meshes.size(); ++i) {
                for (const auto& p : unit.collision_meshes[i].triangles.vertices()) {
                    if (!unit.collision) unit.collision = CollisionBounds{p, p};
                    auto& box = *unit.collision;
                    box.min = {std::min(box.min.x, p.x), std::min(box.min.y, p.y), std::min(box.min.z, p.z)};
                    box.max = {std::max(box.max.x, p.x), std::max(box.max.y, p.y), std::max(box.max.z, p.z)};
                }
            }
        }
    }
    // Death presentation rows (Q4: selection and persistence rules stay unverified until a capture).
    for (const auto* node : object.list("Death_Clone", report_)) unit.death_clones.push_back(trim(node->raw_text));
    // WLAB-70: a mine's Death_Explosions names a projectile. It is created for the mine's owner like a Death_Projectiles entry.
    if (land_behavior(object, "PROXIMITY_MINE"))
        for (auto& id : tokens(object.text("Death_Explosions"))) {
            if (names_game_object_class(id)) continue; // an effect is the viewer's
            want_projectile(id);
            unit.death_projectiles.push_back(std::move(id));
        }
    unit.death_fade_time = object.fixed("Death_Fade_Time", report_, false);
    unit.death_persistence_duration = object.fixed("Death_Persistence_Duration", report_, false);
    // WLAB-34: only the named user-input handler on a physical thief can board a vehicle.
    if (!landing_target) {
        unit.vehicle_thief_inside_clone = trim(object.text("Vehicle_Thief_Inside_Clone"));
        if (!unit.vehicle_thief_inside_clone.empty() && !iequals(unit.vehicle_thief_inside_clone, unit.id))
            enqueue(unit.vehicle_thief_inside_clone, UnitKind::ship);
    }
    // WLAB-20, LR11-04: only a physical holder with the behaviour can run Hunt.
    // A company declaration cannot confer the behaviour on its members.
    unit.force_sensitive = flag(object, "Is_Force_Sensitive", false).value_or(false);
    unit.stunnable = land_behavior(object, "STUNNABLE");
    unit.destroy_stunned_over_water = flag(object, "Destroy_When_Stunned_Over_Water", false).value_or(false);
    // LR11-38: both rates default to 1. UNVERIFIED: an absent targeting flag reads yes. An absent stop flag reads yes (WLEN-52).
    if (flag(object, "Is_Combustible", false).value_or(false)) {
        const auto one = Fixed::from_raw(Fixed::scale);
        unit.burning = sim::tactical::LandBurnRule{
            std::max(object.fixed("Burning_Damage_Per_Second", report_, false).value_or(one), Fixed{}),
            std::max(object.fixed("On_Fire_Speed_Modifier", report_, false).value_or(one), Fixed{}),
            flag(object, "Targeting_Allowed_When_Burning", true).value_or(true),
            flag(object, "Can_Indigenous_Unit_Stop", false).value_or(true),
            !iequals(locomotor_behavior(object), "LAND_TEAM_INFANTRY_LOCOMOTOR")};
    }
    if (land_behavior(object, "INDIGENOUS_UNIT"))
        unit.wander = sim::tactical::LandWanderRule{flag(object, "Can_Indigenous_Unit_Stop", false).value_or(true)};
    // WLEN-48: the start death explosion is one entry of the list; only an object with the EXPLOSION behaviour scares.
    if (const auto blasts = tokens(object.text("Death_Explosions")); !blasts.empty()) {
        sim::tactical::LandDeathBlast blast;
        blast.count = static_cast<std::uint32_t>(blasts.size());
        Report probe;
        for (std::uint32_t i = 0; i < blast.count; ++i) {
            auto source = resolve(*input_.catalog, blasts[i], data::Category::game_object, unit.id, "Death_Explosions", probe);
            if (source && land_behavior(*source, "EXPLOSION")) blast.fleeing.push_back(i);
        }
        if (!blast.fleeing.empty()) unit.death_blast = std::move(blast);
    }
    unit.earthquake_target = land_behavior(object, "EARTHQUAKE_TARGET");
    unit.telekinesis_target = land_behavior(object, "TELEKINESIS_TARGET");
    load_unit_abilities(object, unit);
    if (model != nullptr) {
        load_weapon_animation(object, unit, *model);
        load_standing_weapon(object, unit, *model);
        load_deployed_weapon(object, unit, *model);
    }
    // #11920. During the first fourteen samples, logical XY is the
    // projection of the initial attachment. Release uses the penultimate
    // playable pose, followed by a short free descent.
    if (model && input_.filesystem) for (auto& ability : unit.abilities) {
        if (!ability.land_payload || ability.drop_attachments.size() != 3) continue;
        const auto path = clip_path(unit.model_path, object.text("Land_Model_Anim_Override_Name"), "troopdrop");
        if (path.empty() || !input_.filesystem->stat(path)) continue;
        const auto clip = assets::load_animation(*input_.filesystem, path);
        if (!clip || !assets::clip_fits_skeleton(*model->model, clip.value())) continue;
        std::vector<std::uint32_t> wanted;
        for (const auto& name : ability.drop_attachments) {
            const auto bind = point(name, model, unit.id, "Owner_Attachment_Bone");
            if (bind.owner_bone_index) wanted.push_back(static_cast<std::uint32_t>(*bind.owner_bone_index));
        }
        if (wanted.size() != 3) continue;
        const auto poses = clip_pose_points(*model->model, clip.value(), wanted);
        if (!poses || poses->size() != 15) continue;
        const auto scale = unit.scale_factor.value_or(Fixed::from_raw(Fixed::scale));
        sim::tactical::LandPayloadProfile::Ropes ropes{};
        bool ok = true;
        for (std::size_t n = 0; n < ropes.size(); ++n) {
            const auto& start = poses->front()[n];
            const auto& release = (*poses)[poses->size() - 2][n];
            const auto& held = poses->back()[n];
            auto& rope = ropes[n];
            ok = ok && sim::math::try_multiply(start.x, scale, rope.first.x)
                && sim::math::try_multiply(start.y, scale, rope.first.y)
                && sim::math::try_multiply(held.x, scale, rope.held.x)
                && sim::math::try_multiply(held.y, scale, rope.held.y)
                && sim::math::try_multiply(release.x, scale, rope.release.x)
                && sim::math::try_multiply(release.y, scale, rope.release.y)
                && sim::math::try_multiply(release.z, scale, rope.release.z);
        }
        if (!ok) continue;
        ability.land_payload->ropes = ropes;
        const auto& source = clip.value().source;
        report_.input({path, source.source_id, source.layer_id, input_.digest ? input_.digest(path) : std::string{}});
    }
    if (!landing_target) {
        unit.conversion_replacement = trim(object.text("Conversion_Ability_Changes_To_Enemy"));
        unit.converted_die_seconds = object.fixed("Converted_To_Enemy_Die_Time_Seconds", report_, false);
        if (!unit.conversion_replacement.empty() && !iequals(unit.conversion_replacement, unit.id))
            enqueue(unit.conversion_replacement, UnitKind::ship);
        for (const auto& ability : unit.abilities) {
            if (ability.type == "AREA_EFFECT_CONVERT" && !ability.spawned_object.empty()) {
                auto projectile = resolve(*input_.catalog, ability.spawned_object, data::Category::game_object,
                    unit.id, "Spawned_Object_Type", report_);
                if (!projectile || !flag(*projectile, "Projectile_Convert_Enemy_On_Detonation", false).value_or(false)) continue;
                const auto radius = projectile->fixed("Projectile_Convert_Enemy_Radius", report_, false);
                const auto categories = enum_bits(tables_.categories,
                    mask(projectile->text("Projectile_Convert_Enemy_Targets_Category_Mask")), ability.spawned_object,
                    "Projectile_Convert_Enemy_Targets_Category_Mask", report_);
                if (radius && radius->raw() > 0 && categories)
                    unit.conversion_blast = UnitType::ConversionBlast{*radius, categories};
            }
            if (ability.type != "TACTICAL_BRIBE" || ability.gui_activated_ability_name.empty()) continue;
            for (const auto* list : object.ability_lists("Abilities")) for (const auto& node : list->children) {
                if (!iequals(node.name, "Tactical_Bribe_Ability")) continue;
                const AbilityFields read{node};
                if (!iequals(read("Activation_Style"), "User_Input")) continue;
                for (const auto& attribute : node.attributes) {
                    if (!iequals(attribute.name, "Name") || !iequals(attribute.value, ability.gui_activated_ability_name)) continue;
                    data::tag_trace::used_attribute(node, attribute.name);
                    const auto low = real(unit.id, "Activation_Min_Range", read("Activation_Min_Range"));
                    const auto high = real(unit.id, "Activation_Max_Range", read("Activation_Max_Range"));
                    if (low && high && *low <= *high) unit.land_bribe = std::pair{*low, *high};
                }
            }
        }
    }
    if (!landing_target) for (const auto* list : object.ability_lists("Abilities")) for (const auto& node : list->children) {
        const bool cable = iequals(node.name, "Cable_Ability");
        if (!cable && !iequals(node.name, "Force_Confuse_Ability")) continue;
        const AbilityFields read{node};
        if (!iequals(read("Activation_Style"), "User_Input")) continue;
        UnitType::CrowdControl rule;
        for (const auto& attribute : node.attributes) if (iequals(attribute.name, "Name")) {
            data::tag_trace::used_attribute(node, attribute.name);
            rule.name = trim(attribute.value);
        }
        if (rule.name.empty() || std::none_of(unit.abilities.begin(), unit.abilities.end(), [&](const auto& slot) {
            return slot.type == (cable ? "CABLE_ATTACK" : "FORCE_CONFUSE") && iequals(slot.gui_activated_ability_name, rule.name);
        })) continue;
        rule.targets = tokens(read("Applicable_Unit_Types"));
        rule.categories = enum_bits(tables_.categories, mask(read("Applicable_Unit_Categories")),
            unit.id, "Applicable_Unit_Categories", report_);
        const auto field = [&](std::string_view key) { return real(unit.id, key, read(key)).value_or(Fixed{}); };
        const auto count_frames = [&](std::string_view key, std::uint32_t rate) {
            const auto raw = std::max<std::int64_t>(0, field(key).raw());
            const auto count = static_cast<std::uint64_t>(raw / Fixed::scale) * rate
                + static_cast<std::uint64_t>(raw % Fixed::scale) * rate / Fixed::scale;
            return static_cast<std::uint32_t>(std::min<std::uint64_t>(count, std::numeric_limits<std::uint32_t>::max()));
        };
        if (cable) {
            rule.minimum = field("Activation_Min_Range");
            rule.maximum = field("Activation_Max_Range");
            rule.chance = field("Activation_Chance");
            rule.drop = count_frames("Drop_Phase_Duration", 1);
            rule.pull = count_frames("Pull_Phase_Duration", 1);
            rule.duration = count_frames("Paralyze_Phase_Duration", 1);
            rule.length_fraction = field("Cable_Length_Fraction");
            rule.end_speed_fraction = field("Cable_End_Speed_Fraction");
            rule.cancel_on_move = boolean(read("Terminate_Effect_On_Move_Command")).value_or(false);
            if (rule.maximum >= rule.minimum && rule.chance.raw() > 0) unit.cable = std::move(rule);
        } else {
            rule.maximum = field("Confuse_Range");
            rule.duration = sim::tactical::truncated_frames(field("Confuse_Time_In_Secs"), std::numeric_limits<std::uint32_t>::max());
            rule.travel_seconds = std::max(Fixed{}, field("Confuse_Travel_Time_In_Secs"));
            if (rule.maximum.raw() > 0 && rule.duration) unit.confusion = std::move(rule);
        }
    }
    if (!landing_target && land_behavior(object, "VEHICLE_THIEF")) {
        for (const auto* list : object.ability_lists("Abilities")) for (const auto& node : list->children) {
            if (!iequals(node.name, "Vehicle_Thief_Ability")) continue;
            const AbilityFields read{node};
            if (!iequals(read("Activation_Style"), "User_Input")) continue;
            UnitType::VehicleThief rule;
            for (const auto& attribute : node.attributes) if (iequals(attribute.name, "Name")) {
                data::tag_trace::used_attribute(node, attribute.name);
                rule.name = trim(attribute.value);
            }
            if (rule.name.empty() || std::none_of(unit.abilities.begin(), unit.abilities.end(), [&](const auto& slot) {
                    return slot.type == "CAPTURE_VEHICLE" && iequals(slot.gui_activated_ability_name, rule.name);
                })) continue;
            const auto field = [&](std::string_view key) { return real(unit.id, key, read(key)); };
            const auto minimum = field("Activation_Min_Range"), maximum = field("Activation_Max_Range");
            const auto chance = field("Activation_Chance");
            rule.targets = tokens(read("Applicable_Unit_Types"));
            if (!minimum || !maximum || !chance || *minimum > *maximum || rule.targets.empty()) {
                report_.note(unit.id, node.name, rule.name, "missing or invalid vehicle theft targeting parameters");
                continue;
            }
            rule.minimum = *minimum;
            rule.maximum = *maximum;
            rule.chance = *chance;
            unit.vehicle_thief = std::move(rule);
        }
    }
    load_land_attacks(object, unit);
    load_land_ability_sounds(object, unit);
    for (auto& row : unit.abilities) {
        if (row.type != "HUNT" || land_behavior(object, "HUNT")) continue;
        // Keep the authored spelling and list position (AB-20). Later modes
        // must not gain a multiplier slot when this kind cannot be bound.
        row.type.clear();
        report_.note(unit.id, "Unit_Abilities_Data", "HUNT", "land Hunt requires the HUNT behaviour on the holder");
    }
}

LandGarrisonData Loader::land_garrison(Object& object) {
    LandGarrisonData row;
    row.entrant = land_behavior(object, "GARRISON_UNIT");
    row.hovering = land_behavior(object, "GARRISON_HOVER");
    row.structure = land_behavior(object, "GARRISON_STRUCTURE");
    row.host = row.hovering || row.structure || land_behavior(object, "GARRISON_VEHICLE");
    if (!row.entrant && !row.host) return row;
    row.categories = mask(object.text("Garrison_Category"));
    row.value = count(object, "Garrison_Value", false).value_or(1);
    row.slots = count(object, "Num_Garrison_Slots", false).value_or(0);
    row.guns = count(object, "Num_Garrison_Guns", false).value_or(0);
    row.radius = object.fixed("Garrison_Radius", report_, false).value_or(Fixed{});
    row.enter_distance = object.fixed("Garrison_Enter_Dist", report_, false).value_or(Fixed{});
    row.exit_distance = object.fixed("Garrison_Exit_Dist", report_, false).value_or(Fixed{});
    row.scale = object.retail_float("Scale_Factor", report_).value_or(row.scale);
    const auto names = tokens(object.text("Garrison_Bone_Names"));
    const auto model_name = names.empty() ? std::string{} : trim(object.text("Land_Model_Name"));
    const auto* model = model_name.empty() ? nullptr : frames(model_path(model_name), object.effective->object_id);
    for (const auto& bone : names)
        row.bones.push_back(point(bone, model, object.effective->object_id, "Garrison_Bone_Names"));
    return row;
}

LandCompanyMember Loader::land_member(Object& object) {
    LandCompanyMember member;
    member.type = object.effective->object_id;
    member.named_hero = flag(object, "Is_Named_Hero", false).value_or(false);
    member.generic_hero = flag(object, "Is_Generic_Hero", false).value_or(false);
    member.movement_class = trim(object.text("MovementClass"));
    member.kind = land_kind(object.effective->type_name, member.named_hero || member.generic_hero, member.movement_class);
    member.locomotor = locomotor_behavior(object);
    member.create_team = flag(object, "Create_Team", false).value_or(false);
    member.unique_ground_unit = trim(object.text("Unique_Ground_Unit"));
    if (iequals(member.unique_ground_unit, "None")) member.unique_ground_unit.clear(); // WAR-83
    member.max_speed = object.retail_float("Max_Speed", report_); // LSL-P1; absent = LSL-02 type default
    member.stay_in_transport = flag(object, "Stay_In_Transport_During_Ground_Battle", false).value_or(false);
    return member;
}

void Loader::load_damage_stages(Object& object, UnitType& unit) {
    // WBS-01/02: the two lists pair by position. A type without them never changes its alternate.
    const auto thresholds = tokens(object.text("Land_Damage_Thresholds"));
    const auto alternates = tokens(object.text("Land_Damage_Alternates"));
    unit.damage_stage_sfx = tokens(object.text("Land_Damage_SFX"));
    if (thresholds.size() != alternates.size()) {
        report_.note(unit.id, "Land_Damage_Alternates", {}, "count differs from Land_Damage_Thresholds: no damage stages");
        return;
    }
    for (std::size_t index = 0; index < thresholds.size(); ++index) {
        const auto health = number(thresholds[index]);
        const auto alternate = read_integer(alternates[index], report_, unit.id, "Land_Damage_Alternates");
        if (health && alternate && *alternate >= 0)
            unit.damage_stages.push_back({*health, static_cast<std::uint32_t>(*alternate)});
    }
}

void Loader::load_pad_proximity(Object& object, UnitType& unit) {
    // LC-92 (debug build): the "new construction allowed here" test reads the TYPE's capture radius whether or not the
    // object is a capture point, and the type constructor defaults the radius to 200 and the transition time to 2.
    auto radius = object.fixed("Capture_Point_Radius", report_, false);
    if (!radius) report_.note(unit.id, "Capture_Point_Radius", {}, "absent on a build pad: the type constructor default 200 applies (LC-92)");
    // xml-fallback: Capture_Point_Radius
    unit.capture_radius = radius.value_or(Fixed::from_raw(200 * Fixed::scale));
    auto transition = object.fixed("Capture_Point_Transition_Time_Seconds", report_, false);
    if (!transition) report_.note(unit.id, "Capture_Point_Transition_Time_Seconds", {}, "absent on a build pad: the type constructor default 2 applies (unused by a pad that does not capture)");
    // xml-fallback: Capture_Point_Transition_Time_Seconds
    unit.capture_seconds = transition.value_or(Fixed::from_raw(2 * Fixed::scale));
}

void Loader::load_land_pad(Object& object, UnitType& unit) {
    // LE-LOADER: the pad behaviours come from the land or shared behaviour list. A pad needs no CAPTURE_POINT (stock faction pads
    // and structure pads have none), so the capture inputs are read for every build pad, not only for capture points.
    unit.capture_point = land_behavior(object, "CAPTURE_POINT");
    unit.build_pad = land_behavior(object, "TACTICAL_BUILD_OBJECTS");
    unit.under_construction = land_behavior(object, "TACTICAL_UNDER_CONSTRUCTION");
    unit.hides_when_built_on = flag(object, "Hides_When_Built_On", false).value_or(false);
    unit.visible_to_enemies_when_empty = flag(object, "Visible_To_Enemies_When_Empty", false).value_or(false);
    unit.affiliation = object.text("Affiliation");
    // WBP-02/07/50: the capture candidate flags, with the same defaults as the space path.
    unit.influences_capture = flag(object, "Influences_Capture_Point", false).value_or(true);
    unit.construction_blocker = !land_behavior(object, "BASE_SHIELD") && !land_behavior(object, "DUMMY_GROUND_STRUCTURE");
    if (unit.capture_point) {
        unit.capture_radius = object.fixed("Capture_Point_Radius", report_, true);
        unit.capture_seconds = object.fixed("Capture_Point_Transition_Time_Seconds", report_, true);
        unit.ownership_sticks = flag(object, "Ownership_Sticks", false).value_or(false);
    } else if (unit.build_pad) {
        load_pad_proximity(object, unit);
    }
    if (unit.under_construction) {
        unit.constructed_type = trim(object.text("Tactical_Buildable_Constructed"));
        if (!unit.constructed_type.empty()) enqueue(unit.constructed_type, UnitKind::ship);
    }
    if (unit.build_pad) {
        unit.respects_prebuilt_base = flag(object, "Respects_Skirmish_Pre_Build_Bases_Option", false).value_or(true);
        unit.child_persists = flag(object, "Tactically_Built_Child_Object_Persists", false).value_or(true);
        unit.destroy_when_child_dies = flag(object, "Destroy_When_Child_Dies", false).value_or(false);
        unit.pad_rebuild_seconds = object.fixed("Minimum_Time_Before_Pad_Can_Build_Again", report_, false);
    }
    // The menu, price, time and queue rows (Tactical_Buildable_Objects_*, Tactical_Build_Cost_*, Tactical_Build_Time_Seconds ...).
    load_production(object, unit);
    if (unit.build_pad) {
        for (const auto& group : unit.production.buildable) {
            for (const auto& child : group.types) enqueue(child, UnitKind::ship);
        }
        const auto attachment = trim(object.text("Tactical_Build_Attachment_Bone_Name"));
        if (!attachment.empty() && !unit.model_path.empty()) {
            unit.build_attachment = point(attachment, frames(unit.model_path, unit.id), unit.id,
                "Tactical_Build_Attachment_Bone_Name");
        }
    }
}

void Loader::load_land_static(Object& object) {
    if (std::any_of(tables_.land_static_objects.begin(), tables_.land_static_objects.end(),
        [&](const auto& row) { return iequals(row.id, object.effective->object_id); })) return;
    LandStaticObject row;
    read_surface_selector(object, tables_, report_);
    row.garrison = land_garrison(object);
    row.id = object.effective->object_id; row.xml_type = object.effective->type_name;
    row.lua_script = trim(object.text("Lua_Script")); // SOS-01 (#9238)
    row.hide_when_fogged = land_behavior(object, "HIDE_WHEN_FOGGED");
    row.dummy_tooltip = land_behavior(object, "DUMMY_TOOLTIP");
    row.immune_to_damage = flag(object, "Immune_To_Damage", false).value_or(false);
    row.valid_target = flag(object, "Is_Valid_Target", false).value_or(true);
    row.has_land_evaluator = flag(object, "Has_Land_Evaluator", false).value_or(false);
    row.hq_victory_relevant = flag(object, "HQ_Win_Condition_Relevant", false).value_or(false);
    row.victory_relevant = flag(object, "Victory_Relevant", false).value_or(false);
    row.land_victory_relevant = flag(object, "Land_Victory_Relevant", false).value_or(false);
    for (const auto tag : {"Behavior", "LandBehavior"})
        for (const auto& behavior : tokens(object.text(tag))) {
            row.behaviors.push_back(behavior);
            if (iequals(behavior, "LAND_OBSTACLE")) row.land_obstacle = true;
            if (iequals(behavior, "REINFORCEMENT_POINT")) row.reinforcement_point = true;
            if (iequals(behavior, "CAPTURE_POINT")) row.capture_point = true;
            if (iequals(behavior, "ENERGY_POOL")) row.energy_pool = true;
        }
    // LC-44/45/48/49/52: the reinforcement, capacity and capture rows of any placed type.
    row.influences_capture = flag(object, "Influences_Capture_Point", false).value_or(true);
    row.living_projectile_collision = flag(object, "Collidable_By_Projectile_Living", false).value_or(false); // WBP-50
    row.affiliation = trim(object.text("Affiliation"));
    row.reinforcement_enabling_radius = object.fixed("Reinforcement_Enabling_Radius", report_, false);
    row.reinforcement_prevention_radius = object.fixed("Reinforcement_Prevention_Radius", report_, false);
    if (row.capture_point) {
        row.domination_relevant = flag(object, "Control_Point_Domination_Condition_Relevant", false).value_or(false);
        // Debug build (U1, out/ls/pad-loader-retail.md): the type constructor sets the capture radius to 200 and the transition time to
        // 2 for every object type, so an authored CAPTURE_POINT that omits either tag (the stock Secondary_* structures) keeps those.
        auto radius = object.fixed("Capture_Point_Radius", report_, false);
        if (!radius) report_.note(row.id, "Capture_Point_Radius", {}, "absent on a capture point: the type constructor default 200 applies");
        // xml-fallback: Capture_Point_Radius
        row.capture_radius = radius.value_or(Fixed::from_raw(200 * Fixed::scale));
        auto transition = object.fixed("Capture_Point_Transition_Time_Seconds", report_, false);
        if (!transition) report_.note(row.id, "Capture_Point_Transition_Time_Seconds", {}, "absent on a capture point: the type constructor default 2 applies");
        // xml-fallback: Capture_Point_Transition_Time_Seconds
        row.capture_seconds = transition.value_or(Fixed::from_raw(2 * Fixed::scale));
        row.ownership_sticks = flag(object, "Ownership_Sticks", false).value_or(false);
    }
    if (const auto* node = object.single("Additional_Population_Capacity")) {
        if (const auto capacity = data::retail::integer_value(node->raw_text)) row.additional_population_capacity = capacity->value;
    }
    // LC-86 (#6183): every placed static candidate reads its fog inputs, obstacle or not (a build pad reveals without being
    // an obstacle), with the same tags and defaults as a land body.
    row.fog = read_land_reveal(object);
    if (input_.model && flight_obstacle(object)) {
        const auto path = trim(object.text("Land_Model_Name"));
        if (!path.empty()) {
            if (const auto* model = frames(model_path(path), row.id))
                row.flight_bounds = flight_bounds(*model, object.retail_float("Scale_Factor", report_),
                    row.fog.custom_hard_x, row.fog.custom_hard_y);
        }
    }
    // LE-OCCUPY: the authored collision class of any placed static candidate (WLPA-73 names; an unknown name leaves it absent).
    if (const auto* node = object.single("UnitCollisionClass")) {
        const auto name = trim(node->raw_text);
        if (const auto parsed = parse_land_collision_class(name)) row.collision_class = *parsed;
        else report_.note(row.id, "UnitCollisionClass", name, "not a collision class name; none stays (LSL-06)");
    }
    if (row.land_obstacle) {
        row.proxy_type = trim(object.text("Obstacle_Proxy_Type"));
        row.secondary_passability = trim(object.text("SecondaryOccupationPassability"));
        row.override_passability = trim(object.text("OverridePassability"));
        Object* geometry = &object;
        auto proxy = row.proxy_type.empty() ? std::optional<Object>{} : resolve(*input_.catalog,
            row.proxy_type, data::Category::game_object, row.id, "Obstacle_Proxy_Type", report_);
        if (proxy) { record_layers(*proxy); geometry = &*proxy; }
        // LSL-P1: retail float parse for every static geometry tag.
        row.width = geometry->retail_float("Obstacle_Width", report_);
        row.height = geometry->retail_float("Obstacle_Height", report_);
        row.x_offset = geometry->retail_float("Obstacle_X_Offset", report_);
        row.y_offset = geometry->retail_float("Obstacle_Y_Offset", report_);
        if (geometry->single("Fine_Tune_Occupied_Passability"))
            row.fine_tune = flag(*geometry, "Fine_Tune_Occupied_Passability", false);
        row.scale_factor = geometry->retail_float("Scale_Factor", report_);
        row.model_path = model_path(trim(geometry->text("Land_Model_Name")));
        if (!trim(geometry->text("Land_Model_Name")).empty() && input_.model) {
            if (const auto* model = frames(row.model_path, geometry->effective->object_id)) {
                row.model_present = true;
                auto bounds = prepare_galactic_collision_bounds(*model->model);
                if (!bounds) report_.missing(row.id, "Land_Model_Name", row.model_path, bounds.error().message);
                else row.collision_bounds = bounds.value();
                // LC-89: the fog box falls back to the model's collision half extents, as a unit's does.
                if (const auto extents = collision_half_extents(*model->model, model->frames)) {
                    row.collision_half_x = extents->first;
                    row.collision_half_y = extents->second;
                }
                append_collision_meshes(*model->model, model->frames, sim::math::identity_matrix(), no_index, row.collision_meshes);
            }
        }
        if (proxy) {
            const auto original_model = trim(object.text("Land_Model_Name"));
            // WLPA-64: proxy collision uses the original instance transform and requires its model.
            row.model_present = row.model_present && !original_model.empty()
                && frames(model_path(original_model), object.effective->object_id) != nullptr;
        }
        geometry->note_duplicates(report_);
    }
    object.note_duplicates(report_);
    tables_.land_static_objects.push_back(std::move(row));
}

namespace {
std::string movestart_clip_path(const std::string& model, const std::string_view anim_override) {
    return clip_path(model, anim_override, "movestart");
}
} // namespace

// WLPA-06: the size classes are "None" (the type default) and "1x1". Any other name changes nothing, so a variant keeps the class
// of its base. No ground cell admits "None".
static std::uint32_t occupation_width(Object& object, const std::string& owner, Report& report) {
    static_cast<void>(object.single("OccupationStyle")); // the tag is read, whatever its value
    auto width = land_occupation_none;
    for (const auto* node : data::retail::list(object.layers, "OccupationStyle", data::retail::ListRule::append)) {
        const auto name = trim(node->raw_text);
        if (iequals(name, "1x1")) width = 1;
        else if (iequals(name, "None")) width = land_occupation_none;
        else report.note(owner, "OccupationStyle", name, "not a size class (None, 1x1); the value before it stays (WLPA-06)");
    }
    if (width != land_occupation_none) return width;
    const auto locomotor = locomotor_behavior(object);
    // Aircraft do not ask the ground, and a type without a locomotor does not move.
    if (locomotor.empty() || iequals(locomotor, "FLYING_LOCOMOTOR") || iequals(locomotor, "LANDBOMBER_LOCOMOTOR")) return 0;
    report.note(owner, "OccupationStyle", {}, "no size class: no ground cell admits this type, so it cannot move (WLPA-06); author 1x1");
    return width;
}

namespace {
// `point` where one pose of the whole skeleton puts it. A point without a bone in the model stays.
BonePoint posed_point(BonePoint point, const std::vector<sim::math::Mat3x4>& pose) {
    if (point.position && point.owner_bone_index && *point.owner_bone_index < pose.size()) {
        const auto& frame = pose[*point.owner_bone_index];
        point.position = translation(frame);
        point.axes = axes(frame);
    }
    return point;
}
} // namespace

// Land shots need the local transforms on the selected bone's ancestry, including
// the socket of a separately modelled gun. Meshes and unrelated tracks stay out.
void Loader::load_weapon_animation(Object& object, UnitType& unit, const Frames& model) {
    using Rig = sim::tactical::LandWeaponAnimation;
    if (!input_.filesystem || model.frames.empty() || (unit.muzzle_bones.empty() && unit.hardpoints.empty())) return;
    auto rig = std::make_shared<Rig>();
    rig->root = model.frames.front();
    rig->scale = unit.scale_factor.value_or(Fixed::from_raw(Fixed::scale));
    rig->movement_speed = object.retail_float("Movement_Animation_Speed", report_).value_or(Fixed{});
    rig->walk_speed = object.retail_float("Walk_Animation_Speed", report_).value_or(Fixed{});
    const auto stopped = object.retail_float("Stopped_Rate_Of_Turn", report_);
    const auto rotation = object.retail_float("Rotation_Animation_Speed", report_);
    if (stopped && rotation && *stopped > Fixed{} && *rotation > Fixed{}) {
        if (const auto ratio = sim::math::divide(*stopped, *rotation)) rig->pivot_speed = ratio.value();
    }
    // LR6-22. These are the same flight inputs as the land renderer. LR6-15: an absent tag has the type default.
    const bool flies = iequals(locomotor_behavior(object), "FLYING_LOCOMOTOR"); // only a flyer banks
    const auto bank = object.retail_float("Bank_Turn_Angle", report_);
    if (!bank) {
        if (flies) report_.note(object.effective->object_id, "Bank_Turn_Angle", {}, "LR6-15: absent on a flyer: the type default 70 applies");
    }
    rig->bank_limit = bank.value_or(Fixed::from_integer(70).value()); // xml-fallback: Bank_Turn_Angle
    const auto roll = object.retail_float("Max_Rate_Of_Roll", report_);
    if (!roll && flies) report_.note(object.effective->object_id, "Max_Rate_Of_Roll", {}, "LR6-15: absent on a flyer: the type default 2 applies");
    rig->roll_rate = roll.value_or(Fixed::from_integer(2).value());
    rig->overlay = flag(object, "Attack_Animation_Is_Overlay", false).value_or(false);
    std::vector<std::uint32_t> indices(model.frames.size(), Rig::absent), bones;
    const auto add = [&](const BonePoint& point) {
        if (!point.owner_bone_index || *point.owner_bone_index >= indices.size() || !point.position) return Rig::absent;
        auto at = *point.owner_bone_index;
        while (at && at < indices.size() && indices[at] == Rig::absent) {
            indices[at] = static_cast<std::uint32_t>(bones.size());
            bones.push_back(at);
            at = static_cast<std::uint32_t>(model.model->bones[at].parent);
        }
        return indices[*point.owner_bone_index];
    };
    for (const auto& point : unit.muzzle_bones) if (point.position) rig->muzzles.push_back(add(point));
    if (unit.object_turret) {
        rig->turret = add(unit.object_turret->turret);
        rig->barrel = add(unit.object_turret->barrel);
    }
    for (const auto& hp : unit.hardpoints) {
        auto& mount = rig->mounts.emplace_back();
        if (!hp.weapon) continue;
        mount.a = add(hp.fire_a.position ? hp.fire_a : hp.attachment);
        mount.b = add(hp.fire_b);
        mount.yaw = add(hp.manual_turret);
        mount.pitch = add(hp.manual_barrel);
        if (hp.fire_a.from_attached_model || hp.fire_b.from_attached_model || hp.manual_turret.from_attached_model) {
            mount.socket = add(hp.attachment);
            if (mount.socket != Rig::absent) mount.bind = model.frames[*hp.attachment.owner_bone_index];
        }
    }
    if (bones.empty()) return;
    for (const auto index : bones) {
        const auto parent = model.model->bones[index].parent;
        rig->parents.push_back(parent > 0 ? indices[static_cast<std::size_t>(parent)] : Rig::absent);
    }
    constexpr std::array<std::string_view, Rig::count> names{"idle", "move", "walkmove", "movestart", "move_endone",
        "move_endtwo", "move_endthree", "move_endfour", "attack", "attackidle",
        "turnl_begin", "turnl", "turnl_half", "turnl_quarter", "turnl_end",
        "turnr_begin", "turnr", "turnr_half", "turnr_quarter", "turnr_end", "deploy"};
    const auto stem = object.text("Land_Model_Anim_Override_Name");
    bool loaded = false;
    const auto read = [&](const std::string& path) -> std::optional<Rig::Sequence> {
        const auto animation = assets::load_animation(*input_.filesystem, path);
        if (!animation || !assets::clip_fits_skeleton(*model.model, animation.value())) return {};
        const auto& clip = animation.value();
        const auto fps = clip_frames_per_second(clip);
        if (!fps || *fps <= Fixed{} || !clip.playable_frame_count) return {};
        Rig::Sequence sequence;
        sequence.frames = clip.playable_frame_count;
        sequence.fps = *fps;
        // UA-14: track order, independent of the embedded track name and index.
        for (const auto index : bones) {
            const auto& track = clip.tracks[index - 1];
            if (track.samples.size() < sequence.frames) return {};
            auto& channel = sequence.tracks.emplace_back();
            channel.base = track.rests_in_base_pose;
            for (std::uint32_t frame = 0; frame < sequence.frames; ++frame) {
                const auto key = animation_key(track.samples[frame]);
                if (!key) break;
                channel.keys.push_back(*key);
            }
            if (channel.keys.size() != sequence.frames) return {};
            if (std::all_of(channel.keys.begin(), channel.keys.end(), [&](const auto& k) { return k == channel.keys.front(); }))
                channel.keys = std::vector<Rig::Key>{channel.keys.front()};
        }
        const auto& source = clip.source;
        report_.input({path, source.source_id, source.layer_id, input_.digest ? input_.digest(path) : std::string{}});
        return sequence;
    };
    for (std::size_t kind = 0; kind < names.size(); ++kind) {
        auto path = clip_path(unit.model_path, stem, names[kind]);
        if (path.empty()) continue;
        for (unsigned variant = 0; variant < (kind == Rig::attack ? 100U : 1U); ++variant) {
            path[path.size() - 6] = static_cast<char>('0' + variant / 10);
            path[path.size() - 5] = static_cast<char>('0' + variant % 10);
            if (!input_.filesystem->stat(path)) break;
            auto sequence = read(path);
            if (!sequence) continue;
            if (rig->clips[kind].frames) rig->further_attacks.push_back(std::move(*sequence));
            else rig->clips[kind] = std::move(*sequence);
            loaded = true;
        }
    }
    // A procedural parent still moves its children on a skeleton without an idle clip.
    const bool mounted = rig->turret != Rig::absent && std::any_of(rig->mounts.begin(), rig->mounts.end(),
        [](const Rig::Mount& mount) { return mount.socket != Rig::absent; });
    if (!rig->clips[Rig::idle].frames && (mounted || (rig->overlay && rig->clips[Rig::attack].frames))) {
        for (const auto index : bones) {
            auto& local = rig->local_bind.emplace_back();
            for (std::size_t row = 0; row < 3; ++row) {
                for (std::size_t column = 0; column < 4; ++column) {
                    const auto value = bone_value(model.model->bones[index], row, column, rounded_model(model.model->source));
                    if (!value) return;
                    local.rows[row][column] = value.value();
                }
            }
        }
    }
    if (loaded || mounted || iequals(locomotor_behavior(object), "FLYING_LOCOMOTOR")) unit.land_rig.data = std::move(rig);
}

// WDP-08: a gun that never moves stands in its IDLE clip, so it fires from those bones. Only a clip that holds its weapon
// bones still is read; one that moves them leaves the bind points.
void Loader::load_standing_weapon(Object& object, UnitType& unit, const Frames& model) {
    if (!unit.weapon || input_.filesystem == nullptr || unit.muzzle_bones.empty() || !locomotor_behavior(object).empty()) return;
    const auto path = clip_path(unit.model_path, object.text("Land_Model_Anim_Override_Name"), "idle");
    if (path.empty() || !input_.filesystem->stat(path)) return;
    const auto clip = assets::load_animation(*input_.filesystem, path);
    if (!clip || !assets::clip_fits_skeleton(*model.model, clip.value())) return;
    std::vector<std::uint32_t> bones;
    const auto want = [&](const BonePoint& point) {
        if (point.position && point.owner_bone_index) bones.push_back(*point.owner_bone_index);
    };
    for (const auto& bone : unit.muzzle_bones) want(bone);
    if (unit.object_turret) { want(unit.object_turret->turret); want(unit.object_turret->barrel); }
    const auto shown = clip_pose_points(*model.model, clip.value(), bones);
    const auto pose = clip_end_frames(*model.model, clip.value());
    if (!shown || !pose || std::any_of(shown->begin(), shown->end(), [&](const auto& row) { return row != shown->back(); })) return;
    const auto& source = clip.value().source;
    report_.input({path, source.source_id, source.layer_id, input_.digest ? input_.digest(path) : std::string{}});
    for (auto& bone : unit.muzzle_bones) bone = posed_point(std::move(bone), *pose);
    if (unit.object_turret) {
        unit.object_turret->turret = posed_point(std::move(unit.object_turret->turret), *pose);
        unit.object_turret->barrel = posed_point(std::move(unit.object_turret->barrel), *pose);
    }
}

// WDP-07: the bones a deployed body fires from. The clip is the one the stationary deployment plays (LR13-19).
void Loader::load_deployed_weapon(Object& object, UnitType& unit, const Frames& model) {
    if (!unit.weapon || input_.filesystem == nullptr
        || (!flag(object, "Auto_Deploys", false).value_or(false)
            && std::none_of(unit.abilities.begin(), unit.abilities.end(), [](const Ability& ability) { return ability.type == "DEPLOY"; }))
        || !flag(object, "Deploys", false).value_or(false)) return;
    const auto path = clip_path(unit.model_path, object.text("Land_Model_Anim_Override_Name"), "deploy");
    if (path.empty() || !input_.filesystem->stat(path)) return;
    const auto clip = assets::load_animation(*input_.filesystem, path);
    const auto last = clip && assets::clip_fits_skeleton(*model.model, clip.value())
        ? clip_end_frames(*model.model, clip.value()) : std::nullopt;
    if (!last) {
        report_.note(unit.id, "DEPLOY", path, "WDP-07: clip is not usable; the deployed weapon keeps its bind points");
        return;
    }
    const auto& source = clip.value().source;
    report_.input({path, source.source_id, source.layer_id, input_.digest ? input_.digest(path) : std::string{}});
    const auto posed = [&](const BonePoint& point) { return posed_point(point, *last); };
    UnitType::DeployedWeapon deployed;
    for (const auto& bone : unit.muzzle_bones) deployed.muzzle_bones.push_back(posed(bone));
    if (unit.object_turret) {
        deployed.turret = posed(unit.object_turret->turret);
        deployed.barrel = posed(unit.object_turret->barrel);
    }
    const bool moved = deployed.muzzle_bones != unit.muzzle_bones
        || (unit.object_turret && (deployed.turret != unit.object_turret->turret || deployed.barrel != unit.object_turret->barrel));
    if (moved) unit.deployed_weapon = std::move(deployed);
}

std::uint32_t Loader::land_ability_clip_frames(const UnitType& unit, Object& object, const std::string_view kind,
    const bool almost_finished, const std::uint32_t authored_frame) const {
    if (!input_.filesystem) return 0;
    const auto path = clip_path(unit.model_path, object.text("Land_Model_Anim_Override_Name"), kind);
    if (path.empty()) return 0;
    const auto clip = assets::load_animation(*input_.filesystem, path);
    if (!clip || clip.value().playable_frame_count == 0) return 0;
    const auto fps = clip_frames_per_second(clip.value());
    if (!fps || fps->raw() <= 0) return 0;
    // LR11-21, WLAB-56: throw at 3x speed, strictly past the integer halfway frame.
    // UNVERIFIED: missing throw clip keeps the zero-frame launch fallback.
    const bool sword = !almost_finished && kind == "sword_throw";
    const auto playable = clip.value().playable_frame_count;
    // LR13-17, WLAB-66: at normal playback the toss releases one clip frame before the held pose (FS-55).
    // An authored event frame counts on the same clip.
    const auto frames = authored_frame ? authored_frame : almost_finished ? (playable > 2 ? playable - 2 : 0) : (sword ? playable / 2 + 1 : playable);
    const auto elapsed = static_cast<std::uint64_t>(frames) * Fixed::scale * sim::tactical::logical_frames_per_second;
    const auto step = static_cast<std::uint64_t>(fps->raw()) * (sword ? sim::tactical::LandAttackProfile::sword_throw_rate : 1U);
    return static_cast<std::uint32_t>(std::min<std::uint64_t>(
        elapsed / step + (elapsed % step != 0), sim::tactical::max_ability_frames));
}

std::uint32_t Loader::turret_power_up_frames(const UnitType& unit, Object& object) const {
    if (!input_.filesystem) return 0;
    const auto stem = object.text(input_.domain == sim::tactical::BattleDomain::land
        ? "Land_Model_Anim_Override_Name" : "Space_Model_Anim_Override_Name");
    // The power-up clip only follows the power-down clip, so a model without the latter never waits.
    const auto down = clip_path(unit.model_path, stem, "powerdown"), up = clip_path(unit.model_path, stem, "powerup");
    if (down.empty() || !input_.filesystem->stat(down) || !input_.filesystem->stat(up)) return 0;
    const auto clip = assets::load_animation(*input_.filesystem, up);
    if (!clip || clip.value().playable_frame_count == 0) return 0;
    const auto fps = clip_frames_per_second(clip.value());
    if (!fps || fps->raw() <= 0) return 0;
    // FS-55: the clip is over once it stands on its last shown frame. The service that asks for it always waits.
    const auto last = static_cast<std::uint64_t>(clip.value().playable_frame_count - 1) * Fixed::scale
        * sim::tactical::logical_frames_per_second;
    const auto step = static_cast<std::uint64_t>(fps->raw());
    return static_cast<std::uint32_t>(std::clamp<std::uint64_t>(last / step + (last % step != 0), 1,
        sim::tactical::max_object_turret_power_up_frames));
}

std::optional<Vec3> Loader::land_throw_point(const UnitType& unit, Object& object, const std::string& bone,
    const std::string_view kind, const std::uint32_t frame) {
    const auto* model = unit.model_path.empty() ? nullptr : frames(unit.model_path, unit.id);
    const auto held = point(bone, model, unit.id, "Grenade_Spawn_Bone");
    const auto placed = [&](const std::optional<Vec3>& at) { return at ? unit_frame_point(*at, unit.scale_factor) : std::nullopt; };
    if (!held.position || !held.owner_bone_index || !input_.filesystem || kind.empty()) return placed(held.position);
    const auto path = clip_path(unit.model_path, object.text("Land_Model_Anim_Override_Name"), kind);
    if (path.empty() || !input_.filesystem->stat(path)) return placed(held.position);
    const auto clip = assets::load_animation(*input_.filesystem, path);
    const auto shown = clip ? clip_pose_points(*model->model, clip.value(), {*held.owner_bone_index}) : std::nullopt;
    if (!shown || shown->empty()) return placed(held.position);
    const auto& source = clip.value().source;
    report_.input({path, source.source_id, source.layer_id, input_.digest ? input_.digest(path) : std::string{}});
    return placed((*shown)[std::min<std::size_t>(frame, shown->size() - 1)].front());
}

LandLocomotionData Loader::land_locomotion(Object& object) {
    LandLocomotionData member;
    // LR6-01/15, WLAB-16: a secondary flight behaviour can precede the walker in the list.
    // Only the ordinary locomotor selects a standing clearance. Neither Air nor MovementClass does.
    const auto multiple = flag(object, "Uses_Multiple_Locomotors", false).value_or(false);
    const auto ordinary = locomotor_behavior(object);
    if (!multiple || iequals(ordinary, trim(object.text("Primary_Locomotor_Name")))) {
        if (iequals(ordinary, "FLYING_LOCOMOTOR")) {
            member.clearance = object.retail_float("Hover_Offset", report_);
            member.flight_lift = object.retail_float("Max_Lift", report_);
            if (!member.flight_lift) report_.note(object.effective->object_id, "Max_Lift", {},
                "LR6-15: absent lift uses the ordinary aircraft type default");
            member.loiter_speed = object.retail_float("Min_Speed", report_);
            member.prepare_strafe_height = object.retail_float("Prepare_Strafe_Height", report_);
            const auto strafe = object.retail_float("Strafe_Distance", report_);
            if (!strafe) report_.note(object.effective->object_id, "Strafe_Distance", {},
                "absent on a flyer: the type constructor default 300 applies (FA-03)");
            member.strafe_distance = strafe.value_or(Fixed::from_raw(300 * Fixed::scale)); // xml-fallback: Strafe_Distance
        } else if (iequals(ordinary, "WALK_LOCOMOTOR")) {
            member.clearance = object.retail_float("Hover_Height", report_);
            member.overall_length = object.retail_float("Overall_Length", report_);
            member.overall_width = object.retail_float("Overall_Width", report_);
        }
    }
    member.occupation_width = occupation_width(object, object.effective->object_id, report_);
    // LSL-P1: the retail float parse; the authored value is kept as parsed, its meaning applies in the adapter.
    member.acceleration = object.retail_float("OverrideAcceleration", report_);
    member.deceleration = object.retail_float("OverrideDeceleration", report_);
    member.rate_of_turn = object.retail_float("Max_Rate_Of_Turn", report_);
    if (iequals(ordinary, "WALK_LOCOMOTOR") && iequals(trim(object.text("MovementClass")), "Hover")
        && flag(object, "UseSecondaryFacing", false).value_or(false)) {
        member.secondary_angle = object.retail_float("SecondaryTurnAngle", report_);
        member.secondary_min = object.retail_float("MinSecondaryTurnROTCoefficient", report_);
        member.secondary_max = object.retail_float("MaxSecondaryTurnROTCoefficient", report_);
        member.secondary_in_place = object.retail_float("SecondaryTurnInPlaceROTCoefficient", report_);
    }
    member.stopped_rate_of_turn = object.retail_float("Stopped_Rate_Of_Turn", report_);
    member.scale_factor = object.retail_float("Scale_Factor", report_);
    member.soft_radius = object.retail_float("Custom_Soft_Footprint_Radius", report_);
    member.hard_x = object.retail_float("Custom_Hard_XExtent", report_);
    member.hard_y = object.retail_float("Custom_Hard_YExtent", report_);
    member.formation_spacing = object.retail_float("FormationSpacing", report_);
    member.prediction_interval = object.retail_float("MovementPredictionInterval", report_);
    member.min_speed_fraction_for_turn = object.retail_float("Min_Speed_Fraction_For_Turn", report_);
    member.close_enough_angle = object.retail_float("Close_Enough_Angle_For_Move_Start", report_);
    // WLPA-73: an engine-fixed name set; absent = None. LSL-06: an unknown name fails only that key, so the
    // class keeps its None default and the loader leaves a note.
    if (const auto* node = object.single("UnitCollisionClass")) {
        const auto name = trim(node->raw_text);
        if (const auto parsed = parse_land_collision_class(name)) member.collision_class = *parsed;
        else report_.note(object.effective->object_id, "UnitCollisionClass", name, "not a collision class name; None stays (LSL-06)");
    }
    // LMF-02: FormationGrouping; absent = Standard. A name outside the two the stock data uses keeps Standard and leaves a note.
    if (const auto* node = object.single("FormationGrouping")) {
        const auto name = trim(node->raw_text);
        if (iequals(name, "Solo")) member.formation_grouping = LandFormationGrouping::solo;
        else if (!iequals(name, "Standard")) report_.note(object.effective->object_id, "FormationGrouping", name, "not a grouping name this build reads; Standard stays (LMF-02)");
    }
    member.reinforcements_move = flag(object, "Should_Reinforcements_Move", false).value_or(true);
    member.walk_transition = flag(object, "Walk_Transition", false).value_or(false);
    member.has_pre_turn_animation = flag(object, "Has_Pre_Turn_Anim", false).value_or(false);
    member.movement_animation_speed = object.retail_float("Movement_Animation_Speed", report_);
    member.walk_animation_speed = object.retail_float("Walk_Animation_Speed", report_);
    member.crouch_animation_speed = object.retail_float("Crouch_Animation_Speed", report_);
    member.rotation_animation_speed = object.retail_float("Rotation_Animation_Speed", report_);
    member.max_rate_of_roll = object.retail_float("Max_Rate_Of_Roll", report_);
    member.bank_turn_angle = object.retail_float("Bank_Turn_Angle", report_);
    const auto model_name = trim(object.text("Land_Model_Name"));
    if (member.walk_transition && input_.filesystem && !model_name.empty()) {
        // LR13-17: a Walk_Transition member starts through its MOVESTART clip; a model without the clip has none to wait for.
        member.start_clip_read = true;
        const auto path = movestart_clip_path(model_path(model_name), object.text("Land_Model_Anim_Override_Name"));
        if (!path.empty()) {
            if (const auto clip = assets::load_animation(*input_.filesystem, path)) {
                member.start_clip_frames = clip.value().stored_frame_count;
                member.start_clip_fps = clip_frames_per_second(clip.value()).value_or(Fixed{});
            }
        }
        if (iequals(ordinary, "WALK_LOCOMOTOR")) {
            constexpr std::string_view clips[]{"move", "move_endone", "move_endtwo", "move_endthree", "move_endfour"};
            for (std::size_t i = 0; i < std::size(clips); ++i) {
                const auto asset = clip_path(model_path(model_name), object.text("Land_Model_Anim_Override_Name"), clips[i]);
                if (asset.empty()) break;
                const auto clip = assets::load_animation(*input_.filesystem, asset);
                if (!clip || !clip.value().playable_frame_count) break;
                const auto fps = clip_frames_per_second(clip.value()).value_or(Fixed{});
                if (fps <= Fixed{}) break;
                member.stride_frames[i] = clip.value().playable_frame_count;
                member.stride_fps[i] = fps;
            }
            if (member.has_pre_turn_animation) {
                constexpr std::string_view turns[]{"turnl_begin", "turnl", "turnl_half", "turnl_quarter", "turnl_end",
                    "turnr_begin", "turnr", "turnr_half", "turnr_quarter", "turnr_end"};
                for (std::size_t i = 0; i < std::size(turns); ++i) {
                    const auto asset = clip_path(model_path(model_name), object.text("Land_Model_Anim_Override_Name"), turns[i]);
                    if (asset.empty()) continue;
                    const auto clip = assets::load_animation(*input_.filesystem, asset);
                    if (!clip || !clip.value().playable_frame_count) continue;
                    const auto fps = clip_frames_per_second(clip.value()).value_or(Fixed{});
                    if (fps <= Fixed{}) continue;
                    member.pivot_frames[i] = clip.value().playable_frame_count;
                    member.pivot_fps[i] = fps;
                }
            }
        }
    }
    if (!model_name.empty()) {
        if (const auto* model = frames(model_path(model_name), object.effective->object_id)) {
            if (const auto box = collision_plan_box(*model->model, model->frames)) {
                member.collision_x = box->half_x;
                member.collision_y = box->half_y;
                member.collision_centre_x = box->centre_x;
                member.collision_centre_y = box->centre_y;
            }
        }
    }
    return member;
}

// WLAB-42: the bolts of Force lightning end on the bodies its victims leave, and the cast ends with the last of them. UA-07,
// UA-08, UA-13, UA-17 say which body a death leaves and for how long. Only a body that leaves before the longest lightning clip
// ends matters, so any other type keeps no value, and tables without such a clip read nothing here.
void Loader::load_lightning_bodies() {
    std::uint32_t longest = 0;
    for (const auto& unit : tables_.units)
        for (const auto& attack : unit.land_attacks)
            if (attack.kind == sim::tactical::AbilityKind::force_lightning) longest = std::max(longest, attack.cast_frames);
    if (longest == 0) return;
    Report probe; // the types report their own tags when they load
    std::optional<Fixed> infantry_persistence;
    if (const auto constants = data::load_document(*input_.filesystem, "data/xml/gameconstants.xml"))
        for (const auto& node : constants.value().root.children)
            if (iequals(node.name, "Override_Death_Persistence_Duration") && !data::retail::is_placeholder(node.raw_text)) {
                data::tag_trace::used(&node);
                infantry_persistence = units::detail::real(probe, "GameConstants", node.name, node.raw_text);
            }
    // Whole frames, the half rounded up; no more than `longest`, which already means that the body outlasts every cast.
    const auto frames_of = [&](const Fixed seconds) -> std::uint32_t {
        if (seconds.raw() <= 0) return 0;
        if (seconds.raw() / Fixed::scale > longest / sim::tactical::logical_frames_per_second) return longest;
        const auto ticks = (seconds.raw() * sim::tactical::logical_frames_per_second + Fixed::scale / 2) / Fixed::scale;
        return static_cast<std::uint32_t>(std::min<std::int64_t>(ticks, longest));
    };
    // UA-08: the original's own fade time, a quarter of a second, for a body whose type names none.
    constexpr auto default_fade = Fixed::from_raw(Fixed::scale / 4);
    // The frames the body of type `id` stays, at most `longest`.
    const auto stay = [&](const std::string& id, const UnitType& victim) -> std::uint32_t {
        auto body = resolve(*input_.catalog, id, data::Category::game_object, victim.id, "Death_Clone", probe);
        if (!body) return longest;
        auto persistence = body->fixed("Death_Persistence_Duration", probe, false);
        const bool infantry = std::any_of(victim.category_mask.begin(), victim.category_mask.end(),
            [](const auto& name) { return iequals(name, "Infantry"); });
        if (infantry && infantry_persistence) persistence = infantry_persistence;
        const auto fade = tokens(body->text("Death_Explosions_End")).empty()
            ? frames_of(body->fixed("Death_Fade_Time", probe, false).value_or(default_fade)) : 0U;
        // Without a persistence it never leaves by itself.
        const auto rest = !persistence || persistence->raw() < 0 ? longest : std::min(frames_of(*persistence) + fade, longest);
        const bool removed = boolean(body->text("Remove_Upon_Death")).value_or(false); // at once, unless its clip plays
        if (rest == longest && !removed) return longest;
        const auto model = body->text(domain_tag(input_.domain, DomainTag::model_name));
        auto clip = lower(trim(body->text("Specific_Death_Anim_Type")));
        if (clip.empty()) clip = "die";
        // The original draws one variant unless the type names one. The draw is not part of the battle state, so the longest counts.
        const auto named = read_integer(body->text("Specific_Death_Anim_Index"), probe, id, "Specific_Death_Anim_Index");
        const bool fixed_variant = named && *named >= 0 && *named != 0xffff;
        bool plays = false;
        std::uint32_t played = 0;
        auto path = model.empty() ? std::string{} : clip_path(model_path(model), body->text("Land_Model_Anim_Override_Name"), clip);
        for (std::uint32_t variant = 0; !path.empty() && variant < 100; ++variant) {
            const auto digits = path.size() - 6; // "00.ala"
            path[digits] = static_cast<char>('0' + variant / 10);
            path[digits + 1] = static_cast<char>('0' + variant % 10);
            if (!input_.filesystem->stat(path)) break;
            if (fixed_variant && static_cast<std::uint32_t>(*named) != variant) continue;
            const auto source = assets::load_animation(*input_.filesystem, path);
            const auto fps = source ? clip_frames_per_second(source.value()) : std::nullopt;
            if (!fps || fps->raw() <= 0) continue;
            plays = true;
            const auto elapsed = static_cast<std::uint64_t>(source.value().playable_frame_count) * Fixed::scale
                * sim::tactical::logical_frames_per_second;
            const auto step = static_cast<std::uint64_t>(fps->raw());
            played = std::max(played, static_cast<std::uint32_t>(std::min<std::uint64_t>(elapsed / step + (elapsed % step != 0), longest)));
        }
        return removed && !plays ? 0U : std::min(played + rest, longest);
    };
    for (auto& unit : tables_.units) {
        std::vector<std::string> bodies;
        for (const auto damage : {sim::tactical::damage_kind_name(sim::tactical::DamageKind::force_lightning), std::string_view("Damage_Misc")}) {
            for (const auto& entry : unit.death_clones) {
                const auto comma = entry.find(',');
                if (comma == std::string::npos || !iequals(trim(entry.substr(0, comma)), damage)) continue;
                if (auto type = trim(entry.substr(comma + 1)); !type.empty()) bodies.push_back(std::move(type));
            }
            if (!bodies.empty()) break;
        }
        if (bodies.empty()) bodies.push_back(unit.id);
        // Of several alternatives the original draws one; the longest never frees a caster too soon.
        std::uint32_t frames = 0;
        for (const auto& id : bodies) frames = std::max(frames, stay(id, unit));
        if (frames < longest) unit.lightning_body_frames = frames;
    }
}

// LR7-01/04/05/13/14/27. Read each side of a record on its own: the other hero can arrive with another load.
// The XML path is the database entry point. Pairings and animation kinds come from it.
void Loader::load_land_duels() {
    constexpr auto path = "data/xml/heroclash.xml";
    if (!input_.filesystem->stat(path)) return;
    auto document = data::load_document(*input_.filesystem, path);
    if (!document) {
        report_.missing("Hero_Clashes", "file", path, document.error().message);
        return;
    }
    const auto& file = document.value();
    report_.input({file.source.logical_path, file.source.source_id, file.source.layer_id, file.input_sha256});
    data::tag_trace::document(file.root);
    std::uint32_t record = 0;
    for (const auto& node : file.root.children) {
        if (!iequals(node.name, "Hero_Clash")) continue;
        const auto index = record++;
        const auto text = [&](std::string_view key) -> std::string {
            for (const auto& field : node.children) if (iequals(field.name, key)) {
                data::tag_trace::used(field);
                return std::string(trim(field.raw_text));
            }
            return {};
        };
        if (!iequals(text("Clash_Type"), "Melee_Duel")) continue;
        UnitTables::Duel duel;
        duel.heroes = {text("First_Hero_Type"), text("Second_Hero_Type")};
        duel.win_speech = {text("First_Hero_Win_Speech"), text("Second_Hero_Win_Speech")};
        auto& rule = duel.rule;
        std::array<const UnitType*, 2> units{tables_.find(duel.heroes[0]), tables_.find(duel.heroes[1])};
        if (!units[0] && !units[1]) continue;
        bool valid = true;
        const auto number = [&](std::string_view key) {
            const auto value = Fixed::from_decimal(text(key));
            if (value && value.value() >= Fixed{}) return value.value();
            valid = false;
            return Fixed{};
        };
        rule.range = number("Clash_Range");
        rule.spacing = number("Combat_Distance");
        rule.amount = number("Damage_Amount");
        rule.percentage = number("Damage_Percentage");
        rule.multipliers = {number("First_Hero_Damage_Multiplier"), number("Second_Hero_Damage_Multiplier")};
        rule.weights[0] = number("First_Hero_Win_Exchange_Chance");
        rule.weights[1] = number("Second_Hero_Win_Exchange_Chance");
        if (rule.weights[0].raw() > Fixed::scale - rule.weights[1].raw()) valid = false;
        if (valid) rule.weights[2] = Fixed::from_raw(Fixed::scale - rule.weights[0].raw() - rule.weights[1].raw());
        rule.names[0] = {text("First_Hero_Win_Anim_Type"), text("Second_Hero_Lose_Anim_Type")};
        rule.names[1] = {text("First_Hero_Lose_Anim_Type"), text("Second_Hero_Win_Anim_Type")};
        rule.names[2] = {text("First_Hero_Draw_Anim_Type"), text("Second_Hero_Draw_Anim_Type")};
        for (auto& pair : rule.names) for (auto& name : pair) name = upper(name);
        for (const auto weight : rule.weights) if (weight.raw() == Fixed::scale) valid = false;
        for (std::uint32_t side = 0; side < units.size(); ++side) {
            if (!units[side]) continue;
            UnitTables::DuelSide row{index, side, valid, duel};
            if (valid) row.valid = load_land_duel_side(*units[side], side, row.duel.rule);
            row.duel.heroes[side] = units[side]->id;
            tables_.land_duel_sides.push_back(std::move(row));
        }
    }
    for (auto& row : register_land_duels(tables_))
        report_.missing(std::move(row.owner), std::move(row.field), std::move(row.value), std::move(row.reason));
}

bool Loader::load_land_duel_side(const UnitType& unit, const std::size_t side, sim::tactical::LandDuelRule& rule) {
    auto object = resolve(*input_.catalog, unit.id, data::Category::game_object, unit.id, "Hero_Clash", report_);
    if (!object || !(unit.named_hero || unit.generic_hero)) return false;
    for (std::size_t outcome = 0; outcome < rule.names.size(); ++outcome) {
        if (!rule.weights[outcome].raw()) continue;
        const auto base = clip_path(unit.model_path, object->text("Land_Model_Anim_Override_Name"),
            lower(rule.names[outcome][side]));
        if (base.empty()) return false;
        auto& clips = rule.exchanges[outcome];
        for (std::size_t n = 0;; ++n) {
            const auto name = base.substr(0, base.size() - 6) + (n < 10 ? "0" : "") + std::to_string(n) + ".ala";
            if (!input_.filesystem->stat(name)) break;
            const auto clip = assets::load_animation(*input_.filesystem, name);
            if (!clip || !clip.value().playable_frame_count) return false;
            const auto fps = clip_frames_per_second(clip.value());
            if (!fps || fps->raw() <= 0) return false;
            clips.push_back({clip.value().playable_frame_count, *fps});
        }
        if (clips.empty()) return false;
    }
    return true;
}

void Loader::load_land_movement_classes() {
    // Engine table path, like the category/property enum paths; its classes and memberships are data.
    auto document = data::load_document(*input_.filesystem, "data/xml/movementclasstypedefs.xml");
    if (!document) {
        report_.missing("MovementClassType", "file", "data/xml/movementclasstypedefs.xml", document.error().message);
        return;
    }
    const auto& value = document.value();
    report_.input({value.source.logical_path, value.source.source_id, value.source.layer_id, value.input_sha256});
    data::tag_trace::document(value.root);
    if (!iequals(value.root.name, "MovementClassType")) {
        report_.missing("MovementClassType", "root", value.root.name, "expected MovementClassType");
        return;
    }
    for (const auto& child : value.root.children) {
        data::tag_trace::used(child);
        std::string text = child.raw_text;
        std::replace(text.begin(), text.end(), '|', ' ');
        auto names = tokens(text);
        const auto duplicate = std::any_of(tables_.land_movement_classes.begin(), tables_.land_movement_classes.end(),
            [&](const auto& row) { return iequals(row.name, child.name); });
        if (names.empty() || duplicate) {
            report_.missing("MovementClassType", child.name, trim(child.raw_text), "empty or duplicate movement class");
            continue;
        }
        tables_.land_movement_classes.push_back({child.name, std::move(names)});
    }
}

// LR4-05/06 (#6993): the rows a producer's menu reads for a company: the same tags and readings as an ordinary type's
// production row (load_production), without its menu, successor chain or income, which a company does not use on land.
void Loader::load_land_company_production(Object& object, Production& production) {
    production.build_cost_multiplayer = object.fixed("Tactical_Build_Cost_Multiplayer", report_, false);
    production.build_time_seconds = object.whole("Tactical_Build_Time_Seconds", report_, false);
    production.production_queue = object.text("Tactical_Production_Queue");
    production.lifetime_player = count(object, "Build_Limit_Lifetime_Per_Player", false, true);
    production.current_player = count(object, "Build_Limit_Current_Per_Player", false, true);
    production.lifetime_allies = count(object, "Build_Limit_Lifetime_For_All_Allies", false, true);
    production.current_allies = count(object, "Build_Limit_Current_For_All_Allies", false, true);
    production.prerequisites = tokens(object.text("Tactical_Build_Prerequisites"));
}

// LR5-02/03/05/09/18 (#6219): the landing transport of a company. Company_Transport_Unit names the transport; its
// Landing_Transport_Variant, when it authors one, is the type that lands. A transport that does not resolve leaves the company
// without landing data (the sim then lands it without a transport object, as before).
LandLandingData Loader::land_landing(Object& company_object, const std::string& company_id, Object* cargo) {
    LandLandingData landing;
    const auto name = trim(company_object.text("Company_Transport_Unit"));
    if (name.empty()) return landing;
    auto transport = resolve(*input_.catalog, name, data::Category::game_object, company_id, "Company_Transport_Unit", report_);
    if (!transport) return landing;
    record_layers(*transport);
    std::optional<Object> variant;
    if (const auto variant_name = trim(transport->text("Landing_Transport_Variant")); !variant_name.empty()) {
        if (auto resolved = resolve(*input_.catalog, variant_name, data::Category::game_object, company_id,
                "Landing_Transport_Variant", report_)) {
            record_layers(*resolved);
            variant = std::move(*resolved);
        }
    }
    Object& lander = variant ? *variant : *transport;
    landing.present = true;
    landing.type = lander.effective->object_id;
    landing.hover_offset = lander.retail_float("Hover_Offset", report_).value_or(Fixed{});
    landing.use_bounds_z = flag(lander, "Use_Transported_Object_Bounds_For_Landing_Z", false).value_or(true);
    // LR5-03, LZ-01: raise the hover floor for the cargo, then create the lander on its own layer.
    if (cargo && landing.use_bounds_z) {
        const auto name_on_land = trim(cargo->text("Land_Model_Name"));
        if (!name_on_land.empty()) {
            if (const auto* body = frames(model_path(name_on_land), cargo->effective->object_id)) {
                auto bounds = collision_bounds(*body->model, body->frames, true);
                if (!bounds) bounds = collision_bounds(*body->model, body->frames);
                const auto scale = cargo->retail_float("Scale_Factor", report_).value_or(Fixed::from_raw(Fixed::scale));
                Fixed top;
                if (bounds && sim::math::try_multiply(bounds->max.z, scale, top))
                    landing.hover_offset = std::max(landing.hover_offset, top);
            }
        }
    }
    const auto layer = lander.retail_float("Layer_Z_Adjust", report_).value_or(Fixed{});
    Fixed adjusted;
    if (sim::math::try_add(landing.hover_offset, layer, adjusted)) landing.hover_offset = adjusted;
    else report_.missing(landing.type, "Layer_Z_Adjust", {}, "landing height out of range");
    landing.valid_target = flag(lander, "Is_Valid_Target", false).value_or(true);
    const auto model_name = trim(lander.text("Land_Model_Name"));
    if (!model_name.empty()) {
        landing.model = model_path(model_name);
        if (const auto* model = frames(landing.model, lander.effective->object_id)) {
            if (const auto extents = collision_half_extents(*model->model, model->frames)) {
                landing.half_x = extents->first;
                landing.half_y = extents->second;
            }
        }
        if (input_.filesystem) {
            const auto read_clip = [&](const std::string_view type, std::uint32_t& count, Fixed& fps) {
                const auto path = clip_path(landing.model, lander.text("Land_Model_Anim_Override_Name"), type);
                if (path.empty()) return;
                const auto clip = assets::load_animation(*input_.filesystem, path);
                if (!clip) {
                    report_.note(lander.effective->object_id, "Land_Model_Name", landing.model,
                        "no readable " + std::string(type) + " clip (LR5-05 fallback: no " + std::string(type) + " phase)");
                    return;
                }
                const auto rate = clip_frames_per_second(clip.value());
                const auto frames_in_clip = clip.value().playable_frame_count != 0 ? clip.value().playable_frame_count
                                                                                 : clip.value().stored_frame_count;
                if (!rate || rate->raw() <= 0) return;
                count = frames_in_clip; fps = *rate;
            };
            read_clip("land", landing.landing_clip_frames, landing.landing_clip_fps);
            read_clip("takeoff", landing.takeoff_clip_frames, landing.takeoff_clip_fps);
        }
    }
    const auto [contact, first] = landing_contacts_.try_emplace(landing.type);
    if (first) {
        load_landing_target(lander, landing);
        contact->second = landing.contact;
    } else landing.contact = contact->second;
    lander.note_duplicates(report_);
    if (variant) transport->note_duplicates(report_);
    return landing;
}

// WGT-103..106: a placed spawner's list. A body gets the placement-only company of a scripted release; a company type loads as
// an ordinary company. The debug build's defaults stand for absent tags.
void Loader::load_indigenous_spawner(Object& object, UnitType& unit) {
    IndigenousSpawner spawner;
    for (const auto* node : object.list("Spawned_Indigenous_Units_Type", report_)) {
        if (data::retail::is_placeholder(node->raw_text)) continue;
        for (const auto& id : tokens(node->raw_text)) {
            auto spawn = resolve(*input_.catalog, id, data::Category::game_object, unit.id, "Spawned_Indigenous_Units_Type", report_);
            if (!spawn) {
                spawner.units.push_back(id);
                continue;
            }
            const auto& name = spawn->effective->object_id;
            spawner.units.push_back(name);
            const auto& type = spawn->effective->type_name;
            const bool company = lower(type).ends_with("company");
            if (!company && (iequals(type, "UpgradeObject") || detail::land_structure_class(type) || !land_ground_object(*spawn)
                    || land_pad_object(*spawn) || land_behavior(*spawn, "LAND_OBSTACLE")
                    || locomotor_behavior(*spawn).empty())) continue;
            enqueue(name, UnitKind::ship);
            if (!company && !land_release_roots_.contains(lower(name))) load_land_company(*spawn, true);
        }
    }
    if (const auto pack = trim(object.text("Spawned_Indigenous_Pack_Type")); !data::retail::is_placeholder(pack)) spawner.pack = pack;
    if (const auto quantity = object.integer("Spawned_Indigenous_Units_Quantity", report_, false)) spawner.quantity = *quantity;
    const auto delay = object.retail_float("Spawned_Indigenous_Units_Delay_Seconds", report_);
    if (!delay) report_.note(unit.id, "Spawned_Indigenous_Units_Delay_Seconds", {}, "absent on a spawner: the debug build's default 5 applies (WGT-103)");
    spawner.delay_seconds = delay.value_or(spawner.delay_seconds);
    const auto radius = object.retail_float("Spawn_Indigenous_Units_Radius", report_);
    if (!radius) report_.note(unit.id, "Spawn_Indigenous_Units_Radius", {}, "absent on a spawner: the debug build's default 200 applies (WGT-103)");
    spawner.radius = radius.value_or(spawner.radius);
    if (const auto chance = object.retail_float("Spawn_Indigenous_Units_Chance", report_)) spawner.chance = *chance;
    const auto leash = object.retail_float("Max_Distance_From_Spawner", report_);
    if (!leash) report_.note(unit.id, "Max_Distance_From_Spawner", {}, "absent on a spawner: the debug build's default 500 applies (WGT-103)");
    spawner.leash = leash.value_or(spawner.leash);
    spawner.packs = flag(object, "Spawn_Indigenous_Units_In_Packs", false).value_or(false);
    unit.indigenous_spawner = std::move(spawner);
}

// #10887: the original's console places a type without Company_Units as one object. A mobile body does that here
// through the same placement-only company a scripted release uses.
void Loader::load_land_placement_body(Object& object) {
    const auto& id = object.effective->object_id;
    if (std::none_of(input_.placement_bodies.begin(), input_.placement_bodies.end(),
            [&](const auto& wanted) { return iequals(wanted, id); })) return;
    const auto locomotor = locomotor_behavior(object);
    if (detail::land_structure_class(object.effective->type_name) || land_pad_object(object) || land_behavior(object, "LAND_OBSTACLE")
        || land_behavior(object, "CAPTURE_POINT") || land_behavior(object, "REINFORCEMENT_POINT") || locomotor.empty()
        || iequals(locomotor, "LAND_TEAM_CONTAINER_LOCOMOTOR") || iequals(locomotor, "SPACE_LOCOMOTOR")
        || trim(object.text("MovementClass")).empty() || land_release_roots_.contains(lower(id))) return;
    load_land_company(object, true);
}

// LC-51: only the animated, fog-managed path has evidence for leaving limbo. HIDE_WHEN_FOGGED
// supplies the LC-89 input. Registration and actual visibility remain separate runtime decisions.
void Loader::load_landing_target(Object& lander, LandLandingData& landing) {
    UnitType target;
    target.id = landing.type;
    load_selection(lander, target);
    auto& contact = landing.contact;
    contact.selectable = target.selectable;
    contact.selection_denied = target.selection_denied;
    contact.mouse_sensitive = target.mouse_sensitive;
    contact.bar_admitted = target.bar_admitted;
    contact.mouse_collide_sphere_radius = lander.fixed("Mouse_Collide_Override_Sphere_Radius", report_, false);
    contact.living_projectile_collision = flag(lander, "Collidable_By_Projectile_Living", false).value_or(false);
    contact.hide_when_fogged = land_behavior(lander, "HIDE_WHEN_FOGGED");
    contact.type_immune_to_damage = flag(lander, "Immune_To_Damage", false).value_or(false);
    if (!landing.valid_target || !contact.living_projectile_collision || !contact.hide_when_fogged
        || !landing.landing_clip_frames || landing.half_x <= Fixed{} || landing.half_y <= Fixed{}) return;
    const auto& type = lander.effective->type_name;
    if (lower(type).ends_with("company") || iequals(type, "UpgradeObject") || land_behavior(lander, "TEAM")) return;
    target.xml_type = type;
    load_land_body(lander, target, true);
    if (!target.hull || target.armor_type.empty() || !target.category_bits || !target.collision) return;
    if (target.shielded && target.shield_points && *target.shield_points > Fixed{} && !target.shield_refresh_rate) return;
    // A partly decoded mask can lose an exclusion. Check this role's own names independently
    // of diagnostics from an ordinary body of the same type, which may load in either order.
    for (const auto& name : target.category_mask) if (!enum_value(tables_.categories, name)) return;
    for (const auto& name : target.property_flags) if (!enum_value(tables_.properties, name)) return;
    tables_.land_landing_targets.push_back(std::move(target));
}

// LC-01..LC-06: the ordered member list, the squad size, the team type and its speed source. Any
// member or reference that does not resolve leaves an unresolved row and the company out of the table.
void Loader::load_land_company(Object& object, const bool starting_unit) {
    LandCompany company;
    company.id = object.effective->object_id;
    company.xml_type = object.effective->type_name;
    bool complete = true;
    std::string first_member_team;
    std::vector<std::string> ids;
    // A direct script release needs placement only. Its body supplies its own
    // combat and ability profiles. Only the body keeps the XML type key.
    if (!starting_unit) {
        company.transport = trim(object.text("Company_Transport_Unit"));
        if (const auto* node = object.single("Population_Value")) {
            if (const auto value = data::retail::integer_value(node->raw_text); value && value->value >= 0)
                company.population_value = static_cast<std::uint32_t>(value->value);
        }
        load_land_company_production(object, company.production);
        object.record_sources(company.economy_sources, {"Tactical_Build_Cost_Multiplayer", "Tactical_Build_Time_Seconds"});
        for (const auto* node : object.list("Company_Units", report_)) {
            if (data::retail::is_placeholder(node->raw_text)) continue; // AU-80/81: an empty or TBD value is no value
            for (auto& id : tokens(node->raw_text)) ids.push_back(std::move(id));
        }
    }
    // LSL-05: an empty or placeholder list leaves the member list at its empty default, exactly as when the tag
    // is absent, so the company takes the LC-01 direct-object path.
    if (ids.empty()) {
        // The direct object is itself a capture candidate, even without a separate body row.
        if (!starting_unit && !flag(object, "Influences_Capture_Point", false).value_or(true)) load_land_static(object);
        if (!starting_unit) company.landing = land_landing(object, company.id, nullptr);
        company.direct_object = true; // LC-01: no member list, the one object is attempted
        read_surface_selector(object, tables_, report_);
        company.members.push_back(land_member(object));
        company.member_garrisons.push_back(land_garrison(object));
        company.locomotion.push_back(land_locomotion(object));
        first_member_team = trim(object.text("Create_Team_Type"));
    }
    for (const auto& id : ids) {
        auto member = resolve(*input_.catalog, id, data::Category::game_object, company.id, "Company_Units", report_);
        if (!member) {
            complete = false;
            continue;
        }
        record_layers(*member);
        auto source = land_member(*member);
        // LR5-03: use the first listed body before resolving any unique ground carrier.
        if (company.members.empty()) company.landing = land_landing(object, company.id, source.create_team ? nullptr : &*member);
        std::optional<Object> container;
        if (!source.unique_ground_unit.empty()) {
            // LC-43, LR5-12/13: only the model-less hero case has an unambiguous layout body.
            // Resolve one effective reference. A second link is never a request to chase a chain.
            container = resolve(*input_.catalog, source.unique_ground_unit, data::Category::game_object,
                source.type, "Unique_Ground_Unit", report_);
            if (!container) {
                complete = false;
                continue;
            }
            record_layers(*container);
            auto body = land_member(*container);
            const auto& kind = container->effective->type_name;
            if (source.kind != LandObjectKind::hero || source.stay_in_transport || !trim(member->text("Land_Model_Name")).empty()
                || !body.unique_ground_unit.empty() || body.stay_in_transport || body.locomotor.empty()
                || !land_ground_object(*container)
                || (!iequals(kind, "GroundVehicle") && !iequals(kind, "UniqueUnit"))
                || body.movement_class.empty() || iequals(body.movement_class, "Infantry")
                || iequals(body.locomotor, "TEAM_LOCOMOTOR") || iequals(body.locomotor, "SPACE_LOCOMOTOR")
                || iequals(body.locomotor, "LAND_TEAM_CONTAINER_LOCOMOTOR") || iequals(body.locomotor, "LAND_TEAM_INFANTRY_LOCOMOTOR")
                || land_pad_object(*container) || land_behavior(*container, "LAND_OBSTACLE")
                || land_behavior(*container, "CAPTURE_POINT") || land_behavior(*container, "REINFORCEMENT_POINT")) {
                report_.missing(source.type, "Unique_Ground_Unit", source.unique_ground_unit,
                    "requires a model-less hero and a single mobile land body outside transport");
                complete = false;
                continue;
            }
            source.unique_ground_unit = body.type;
            source.locomotor = std::move(body.locomotor);
            source.movement_class = std::move(body.movement_class);
            source.max_speed = body.max_speed;
            enqueue(body.type, UnitKind::ship);
        }
        auto& physical = container ? *container : *member;
        // LR5-11: the listed member keeps its grouping request and unload cadence.
        if (company.members.empty()) first_member_team = trim(member->text("Create_Team_Type"));
        enqueue(source.type, UnitKind::ship);
        company.members.push_back(std::move(source));
        company.member_garrisons.push_back(land_garrison(physical));
        company.locomotion.push_back(land_locomotion(physical));
        if (container) container->note_duplicates(report_);
        member->note_duplicates(report_);
    }
    // LSL-P2/LSL-07: a signed integer; a fraction truncates. A non-positive size has no verified grouping
    // meaning: it is noted and the company groups as with no authored size (one squad holds every member).
    if (const auto* node = object.single("Max_Squad_Size")) {
        if (const auto size = data::retail::integer_value(node->raw_text)) {
            if (size->value >= 1) company.max_squad_size = static_cast<std::uint32_t>(size->value);
            else report_.note(company.id, "Max_Squad_Size", trim(node->raw_text), "non-positive squad size groups as unsized (LSL-07, unverified)");
            if (!size->exact) report_.note(company.id, "Max_Squad_Size", trim(node->raw_text), "read as the retail integer parse does (LSL-P2)");
        }
    }
    // The company authors the team type in stock data; a first member that authors another is noted.
    company.team_type = trim(object.text("Create_Team_Type"));
    company.team_type_authored = !company.team_type.empty();
    if (!company.team_type.empty() && !first_member_team.empty() && !iequals(first_member_team, company.team_type))
        report_.note(company.id, "Create_Team_Type", first_member_team, "first member names another team type; the company's is used");
    if (!company.team_type.empty() || std::any_of(company.members.begin(), company.members.end(), [](const auto& member) { return member.create_team; })) {
        const auto selected_team = company.team_type.empty() ? std::string("Team") : company.team_type; // LC-81 schema fallback
        if (auto team = resolve(*input_.catalog, selected_team, data::Category::game_object, company.id,
                "Create_Team_Type", report_)) {
            record_layers(*team);
            company.team_type = team->effective->object_id;
            company.team_categories = mask(team->text("CategoryMask"));
            company.team_garrison = land_garrison(*team);
            company.team_locomotor = locomotor_behavior(*team);
            if (iequals(company.team_locomotor, "TEAM_LOCOMOTOR")) {
                // LC-83: a generic team hands its route to its members and never steps itself, so its own class counts for
                // nothing (the stock one has none). The route is there for every member that can use it: the narrowest class.
                static_cast<void>(team->single("OccupationStyle"));
                for (const auto& member : company.locomotion)
                    if (member.occupation_width && (!company.container_occupation_width
                            || member.occupation_width < company.container_occupation_width))
                        company.container_occupation_width = member.occupation_width;
            } else company.container_occupation_width = occupation_width(*team, team->effective->object_id, report_);
            const auto team_speed = team->retail_float("Max_Speed", report_); // LSL-P1
            if (!team_speed)
                report_.note(company.id, "Max_Speed", selected_team, "team type authors no Max_Speed; the engine default is used");
            company.team_max_speed = team_speed.value_or(Fixed::from_raw(Fixed::scale / 4)); // xml-fallback: Max_Speed
            company.team_formation_spacing = team->retail_float("FormationSpacing", report_);
            company.team_prediction_interval = team->retail_float("MovementPredictionInterval", report_);
            // WLPA-82/95: the container's own class and jiggle distance. An absent class is None (no body).
            company.team_max_jiggle = team->retail_float("MaxJiggleDistance", report_);
            if (const auto* node = team->single("UnitCollisionClass")) {
                const auto name = trim(node->raw_text);
                if (const auto parsed = parse_land_collision_class(name)) company.team_collision_class = *parsed;
                else report_.note(selected_team, "UnitCollisionClass", name, "not a collision class name; None stays (LSL-06)");
            }
            if (!starting_unit) {
                UnitType team_scratch;
                team_scratch.id = company.team_type;
                load_unit_abilities(*team, team_scratch); // WLAB-03: the container's own rows
                company.team_bribe_cost = team->fixed("Tactical_Bribe_Cost", report_, false);
                for (const auto* list : team->ability_lists("Abilities")) for (const auto& node : list->children) {
                    if (!iequals(node.name, "Hack_Ability")) continue;
                    const AbilityFields read{node};
                    if (!iequals(read("Activation_Style"), "User_Input")) continue;
                    const auto low = real(company.id, "Activation_Min_Range", read("Activation_Min_Range"));
                    const auto high = real(company.id, "Activation_Max_Range", read("Activation_Max_Range"));
                    const auto member = read("Team_Member_With_Ability");
                    if (!low || !high || *low > *high || member.empty() || !input_.filesystem) continue;
                    auto hacker = resolve(*input_.catalog, member, data::Category::game_object, company.id,
                        "Team_Member_With_Ability", report_);
                    if (!hacker) continue;
                    const auto path = clip_path(model_path(hacker->text("Land_Model_Name")),
                        hacker->text("Land_Model_Anim_Override_Name"), "hacking");
                    const auto clip = assets::load_animation(*input_.filesystem, path);
                    if (!clip || !clip.value().playable_frame_count) continue;
                    const auto fps = detail::clip_frames_per_second(clip.value());
                    if (!fps || fps->raw() <= 0) continue;
                    const auto duration = static_cast<std::int64_t>(clip.value().playable_frame_count)
                        * Fixed::scale * sim::tactical::logical_frames_per_second;
                    const auto ticks = duration / fps->raw() + (duration % fps->raw() != 0);
                    if (ticks > std::numeric_limits<std::uint32_t>::max()) continue;
                    company.hack = LandCompany::Hack{member, static_cast<std::uint32_t>(ticks),
                        *low, *high, tokens(read("Applicable_Unit_Types")), ability_look(company.id, read)};
                    company.hack->look.lightning = read("Lightning_Effect_Name");
                    company.hack->look.source_bone = read("Lightning_Source_Bone_Name");
                    company.hack->look.target_bone = read("Lightning_Target_Bone_Name");
                }
                load_land_nested_abilities(*team, team_scratch);
                company.team_abilities = std::move(team_scratch.abilities);
                company.team_special_abilities = std::move(team_scratch.special_abilities);
            }
            team->note_duplicates(report_);
        } else {
            complete = false;
        }
    }
    // WLAB-01, WLAB-03 (#3238): the company object's and its container's own Unit_Abilities_Data. The loader fills a type
    // row, so each object reads into a scratch row that carries only the identity its diagnostics name.
    if (!starting_unit) {
        UnitType scratch;
        scratch.id = company.id;
        load_unit_abilities(object, scratch);
        company.abilities = std::move(scratch.abilities);
    }
    if (!company.formation_spacing && !company.locomotion.empty())
        company.formation_spacing = company.locomotion.front().formation_spacing;
    company.formation_spacing = company.formation_spacing.value_or(Fixed{});
    if (!complete) return;
    if (starting_unit) land_release_roots_.emplace(lower(company.id), tables_.land_companies.size());
    tables_.land_companies.push_back(std::move(company));
}

// WLEN-57: a scripted body has no authored company. Give its command root a
// company-only key, so lookups by type (including model slots) see just one body.
// Reserve the whole mounted object namespace: the faction and pad loads merge
// later. Allocate in folded name order without reordering companies or releases.
void Loader::name_land_release_roots() {
    std::unordered_set<std::uint32_t> used{0};
    used.reserve(input_.catalog->definitions().size() + tables_.units.size() + land_release_roots_.size() + 1);
    for (const auto& definition : input_.catalog->definitions())
        if (definition.category == data::Category::game_object) used.insert(assets::object_type_crc(definition.id));
    for (const auto& unit : tables_.units) used.insert(assets::object_type_crc(unit.id));
    for (const auto& [name, index] : land_release_roots_) {
        const auto base = "EAWR_LAND_ROOT_" + name;
        auto candidate = base;
        for (std::size_t suffix = 1; !used.insert(assets::object_type_crc(candidate)).second; ++suffix)
            candidate = base + "_" + std::to_string(suffix);
        for (auto& unit : tables_.units)
            if (unit.spawn_attack && unit.spawn_attack->object == assets::object_type_crc(name))
                unit.spawn_attack->object = assets::object_type_crc(candidate);
        for (auto& unit : tables_.units) for (auto& ability : unit.abilities)
            if (ability.land_payload && (ability.type == "DEPLOY_TROOPERS" || ability.type == "SUMMON")
                && ability.land_payload->object == assets::object_type_crc(name))
                ability.land_payload->object = assets::object_type_crc(candidate);
        tables_.land_companies[index].id = std::move(candidate);
    }
}

} // namespace eawr::units::unit_tables_detail

namespace eawr::units {
namespace {
// An ordinary float field can turn unreadable text into zero (AU-82).
// Distinguish an explicit free choice from that recovery before trusting a price.
std::optional<Fixed> deployed_number(std::string text) {
    text = detail::trim(text);
    if (text.ends_with('f') || text.ends_with('F')) text.pop_back();
    const auto parsed = data::retail::float_value(text);
    if (!parsed || !parsed->exact) return std::nullopt;
    return parsed->value;
}
} // namespace

std::optional<LandDeployedConstruction> load_land_deployed_construction(
    const data::Catalog& catalog, const UnitTables& tables, const std::string_view producer) {
    if (tables.domain != sim::tactical::BattleDomain::land) return std::nullopt;
    const auto* mover = tables.find(producer);
    if (!mover || !mover->locomotion || mover->build_pad || mover->under_construction
        || mover->production.buildable.empty()) return std::nullopt;
    if (std::none_of(mover->abilities.begin(), mover->abilities.end(),
            [](const Ability& ability) { return ability.type == "DEPLOY"; })) return std::nullopt;

    // Keep DeployedBehavior out of land_behavior: those roles do not exist on the moving body.
    detail::Report discard;
    auto object = detail::resolve(catalog, mover->id, data::Category::game_object, mover->id, "DeployedBehavior", discard);
    if (!object || !detail::boolean(object->text("Deploys")).value_or(false)) return std::nullopt;
    const auto deployed = detail::tokens(object->text("DeployedBehavior"));
    if (std::none_of(deployed.begin(), deployed.end(),
            [](const auto& name) { return detail::iequals(name, "TACTICAL_BUILD_OBJECTS"); })) return std::nullopt;

    // A mobile seller currently has no parent-death policy or rebuild clock.
    // Keep other authored variants discoverable, but never offer an order
    // whose child loss would silently override those settings.
    const auto delay = object->text("Minimum_Time_Before_Pad_Can_Build_Again");
    const auto destroy = object->text("Destroy_When_Child_Dies");
    const bool supported_loss = (delay.empty() || deployed_number(delay) == Fixed{})
        && (destroy.empty() || detail::boolean(destroy) == false);

    // WBP-06: use the existing production closure. A child can also belong to a fixed pad.
    LandDeployedConstruction result;
    for (const auto& group : mover->production.buildable) {
        for (const auto& name : group.types) {
            const auto* child = tables.find(name);
            if (!child || !child->under_construction || child->constructed_type.empty()) continue;
            const auto* target = tables.find(child->constructed_type);
            if (!target || target->under_construction || !detail::land_structure_class(target->xml_type)) continue;
            LandDeployedConstruction::Offer offer;
            offer.faction = group.faction;
            offer.unfinished_type = child->id;
            offer.constructed_type = target->id;
            auto frame = detail::resolve(catalog, child->id, data::Category::game_object, mover->id,
                "Tactical_Buildable_Objects_Multiplayer", discard);
            if (frame) {
                const auto price = deployed_number(frame->text("Tactical_Build_Cost_Multiplayer"));
                const auto seconds = deployed_number(frame->text("Tactical_Build_Time_Seconds"));
                offer.valid_terms = supported_loss && price && price == child->production.build_cost_multiplayer
                    && seconds && child->production.build_time_seconds
                    && seconds->trunc_to_integer() == child->production.build_time_seconds->trunc_to_integer();
            }
            // WBP-30/31: only the explicit result may sell. Keep this query local
            // to deployed products, without registering a general sale action.
            auto final = detail::resolve(catalog, target->id, data::Category::game_object, child->id,
                "Tactical_Buildable_Constructed", discard);
            if (!final) offer.valid_terms = false;
            else if (unit_tables_detail::land_behavior(*final, "TACTICAL_SELL")) {
                const auto percentage = final->text("Tactical_Sell_Percentage");
                offer.sell_percentage = deployed_number(percentage);
                offer.tactical_sale = percentage.empty() || (offer.sell_percentage && *offer.sell_percentage >= Fixed{});
            }
            result.offers.push_back(std::move(offer));
        }
    }
    if (result.offers.empty()) return std::nullopt;
    result.attachment_bone = object->text("Tactical_Build_Attachment_Bone_Name");
    result.deployment_anim_rate = object->fixed("Deployment_Anim_Rate", discard, false);
    result.capture_radius = deployed_number(object->text("Capture_Point_Radius"));
    result.child_persists = detail::boolean(object->text("Tactically_Built_Child_Object_Persists"));
    result.visible_to_enemies_when_empty = detail::boolean(object->text("Visible_To_Enemies_When_Empty"));
    return result;
}

namespace {
bool deployment_clips(const LoadInput& input, const UnitType& mover, detail::Object& object, Fixed rate,
    LandDeployment::Clip& deploy, LandDeployment::Clip& undeploy, std::string_view socket = {}, Vec3* held_point = nullptr, bool automatic = false) {
    detail::Report discard;
    // LR13-25: a positive limit admits a different path, walking while deployed.
    // Builders and button-controlled artillery support stationary deployment only.
    if (!automatic && !object.text("Max_Dist_Walk_While_Deployed").empty()) {
        const auto limit = object.fixed("Max_Dist_Walk_While_Deployed", discard, false);
        if (!limit || *limit > Fixed{}) return false;
    }
    for (const auto& role : detail::tokens(object.text("DeployedBehavior")))
        if (detail::iequals(role, "CAPTURE_POINT")) return false;
    const auto* model = input.model(mover.model_path);
    if (!model || !bind_frames(*model)) return false;
    std::uint32_t bone{};
    if (held_point) {
        const auto index = detail::bone_index(*model, socket);
        if (!index || *index > std::numeric_limits<std::uint32_t>::max()) return false;
        bone = static_cast<std::uint32_t>(*index);
    }
    const auto stem = object.text("Land_Model_Anim_Override_Name");
    const auto read = [&](const std::string_view kind, LandDeployment::Clip& clock, Vec3* held) {
        const auto path = unit_tables_detail::clip_path(mover.model_path, stem, kind);
        const auto clip = assets::load_animation(*input.filesystem, path);
        if (!clip || clip.value().stored_frame_count < 2 || !clip.value().playable_frame_count
            || !assets::clip_fits_skeleton(*model, clip.value())) return false;
        const auto fps = detail::clip_frames_per_second(clip.value());
        Fixed effective;
        if (!fps || !sim::math::try_multiply(*fps, rate, effective) || effective <= Fixed{}) return false;
        // FS-55 and LR13-17/19. The duplicate terminal sample is never shown. The almost-finished
        // test leads the held frame by the multiplier in clip frames, including at non-logical FPS.
        // Round up once, without rounding frames per tick first. uint32 frame counts fit Q24 x 30.
        const auto last = static_cast<std::int64_t>(clip.value().playable_frame_count - 1) * Fixed::scale;
        const auto elapsed = [&](const std::int64_t distance) {
            const auto numerator = std::max<std::int64_t>(0, distance) * sim::tactical::logical_frames_per_second;
            return static_cast<std::uint64_t>(numerator / effective.raw() + (numerator % effective.raw() != 0));
        };
        clock = {clip.value().stored_frame_count, *fps, elapsed(last - rate.raw()), elapsed(last)};
        if (held) {
            const auto points = detail::clip_pose_points(*model, clip.value(), {bone});
            if (!points || points->empty()) return false;
            *held = points->back().front();
        }
        return true;
    };
    return read("deploy", deploy, held_point) && read("undeploy", undeploy, nullptr);
}
} // namespace

std::optional<LandDeployment> load_land_deployment(
    const LoadInput& input, const UnitTables& tables, const std::string_view producer) {
    if (input.domain != sim::tactical::BattleDomain::land || !input.catalog || !input.filesystem || !input.model)
        return std::nullopt;
    auto site = load_land_deployed_construction(*input.catalog, tables, producer);
    if (!site || site->attachment_bone.empty() || !site->deployment_anim_rate || *site->deployment_anim_rate <= Fixed{})
        return std::nullopt;
    const auto* mover = tables.find(producer);
    if (!mover || mover->model_path.empty() || mover->capture_point) return std::nullopt;
    detail::Report discard;
    auto object = detail::resolve(*input.catalog, mover->id, data::Category::game_object, mover->id,
        "Land_Model_Anim_Override_Name", discard);
    if (!object || unit_tables_detail::land_behavior(*object, "CAPTURE_POINT")) return std::nullopt;
    LandDeployment result;
    if (!deployment_clips(input, *mover, *object, *site->deployment_anim_rate, result.deploy, result.undeploy,
            site->attachment_bone, &result.held_attachment)) return std::nullopt;
    result.construction = std::move(*site);
    result.auto_deploys = detail::boolean(object->text("Auto_Deploys")).value_or(true);
    return result;
}

std::optional<sim::tactical::LandFireDeployment> load_land_fire_deployment(const LoadInput& input, const UnitType& mover) {
    using Profile = sim::tactical::LandFireDeployment;
    if (input.domain != sim::tactical::BattleDomain::land || !input.catalog) return std::nullopt;
    const bool manual = std::any_of(mover.abilities.begin(), mover.abilities.end(),
        [](const Ability& ability) { return ability.type == "DEPLOY"; });
    detail::Report discard;
    auto object = detail::resolve(*input.catalog, mover.id, data::Category::game_object, mover.id, "Deploys", discard);
    if (!object && !manual) return std::nullopt;
    if (!object) return Profile{}; // unresolved is not evidence of unrestricted fire
    const bool deploys = detail::boolean(object->text("Deploys")).value_or(false);
    const auto walk_distance = !manual && mover.locomotion && deploys
        && detail::boolean(object->text("Auto_Deploys")).value_or(false)
        ? object->fixed("Max_Dist_Walk_While_Deployed", discard, false) : std::nullopt;
    const bool automatic = walk_distance && *walk_distance > Fixed{};
    if (!manual && !automatic) return std::nullopt;
    bool construction = false;
    for (const auto& role : detail::tokens(object->text("DeployedBehavior")))
        if (detail::iequals(role, "TACTICAL_BUILD_OBJECTS")) construction = true;

    // Unspecified permissions impose no restriction. An unreadable explicit value
    // cannot grant permission. Keep the same slot indices as the mount reader.
    bool configured = false;
    const auto allowed = [&](detail::Object& row, const char* tag) {
        if (!row.single(tag)) return true;
        configured = true;
        return detail::boolean(row.text(tag)).value_or(false);
    };
    Profile result;
    result.automatic = automatic;
    result.auto_deploys = detail::boolean(object->text("Auto_Deploys")).value_or(true);
    result.shield_only_deployed = detail::boolean(object->text("Shielded_Only_When_Deployed")).value_or(false);
    result.shield_mesh = object->text("Shield_Sub_Mesh");
    if (automatic) {
        result.walk_distance = *walk_distance;
        result.walk_speed = object->fixed("Deployed_Walk_Speed", discard, false).value_or(Fixed{});
        result.walk_rate = object->fixed("Deployed_Walk_Anim_Speed", discard, false).value_or(Fixed{});
    }
    result.body = {allowed(*object, "Fire_Weapon_When_Undeployed"), allowed(*object, "Fire_Weapon_When_Deployed")};
    for (const auto& id : detail::tokens(object->text("HardPoints"))) {
        auto mount = detail::resolve(*input.catalog, id, data::Category::hardpoint, mover.id, "HardPoints", discard);
        result.mounts.push_back({mount && allowed(*mount, "Fire_When_Undeployed"), mount && allowed(*mount, "Fire_When_Deployed")});
    }
    // Permission tags remain binding even without a stationary locomotor.
    // Construction owns its own phase clock and may have no bound seller.
    if (!deploys || !mover.locomotion || construction) {
        if (!configured) return std::nullopt;
        return result;
    }
    const auto rate = object->fixed("Deployment_Anim_Rate", discard, false);
    Profile::Clocks clocks;
    if (rate && *rate > Fixed{} && input.filesystem && input.model && !mover.model_path.empty()
        && !mover.capture_point && !unit_tables_detail::land_behavior(*object, "CAPTURE_POINT")
        && deployment_clips(input, mover, *object, *rate, clocks.deploy, clocks.undeploy, {}, nullptr, automatic)
        && Fixed::from_integer(static_cast<std::int64_t>(clocks.deploy.held_ticks))
        && Fixed::from_integer(static_cast<std::int64_t>(clocks.undeploy.held_ticks))) {
        clocks.rate = *rate;
        result.clocks = clocks;
    }
    return result;
}

std::vector<Unresolved> register_land_duels(UnitTables& tables) {
    std::vector<Unresolved> refused;
    tables.land_duels.clear();
    const auto& sides = tables.land_duel_sides;
    for (std::size_t i = 1; i < sides.size(); ++i) {
        const auto& first = sides[i - 1];
        const auto& second = sides[i];
        if (first.record != second.record || !tables.find(first.duel.heroes[0]) || !tables.find(second.duel.heroes[1])) continue;
        if (!first.valid || !second.valid || first.duel.rule.exchanges != second.duel.rule.exchanges) {
            refused.push_back({"Hero_Clash", "Melee_Duel", first.duel.heroes[0], "invalid duel parameters or unmatched clips"});
            continue;
        }
        auto duel = first.duel;
        duel.heroes[1] = second.duel.heroes[1];
        tables.land_duels.push_back(std::move(duel));
    }
    return refused;
}

UnitTables load_land_static_tables(const data::Catalog& catalog, const std::span<const std::string> types,
    ModelLookup model, FileDigest digest) {
    LoadInput input; input.domain = sim::tactical::BattleDomain::land; input.catalog = &catalog;
    input.model = std::move(model); input.digest = std::move(digest);
    UnitTables tables; tables.domain = input.domain;
    unit_tables_detail::Report report;
    unit_tables_detail::Loader(input, tables, report).read_land_statics(types);
    tables.unresolved = std::move(report.unresolved); tables.notes = std::move(report.notes);
    for (auto& [path, file] : report.inputs) tables.inputs.push_back(std::move(file));
    return tables;
}

UnitTables load_land_strike_projectiles(const vfs::Vfs& filesystem, const data::Catalog& catalog, const UnitTables& base,
    const std::span<const std::string> ids) {
    LoadInput input; input.domain = sim::tactical::BattleDomain::land; input.catalog = &catalog;
    UnitTables tables; tables.domain = input.domain; tables.categories = base.categories;
    unit_tables_detail::Report report;
    unit_tables_detail::Loader(input, tables, report).read_projectiles(ids);
    // LC-66: the armor rows of a strike damage type no battle type fires, against the battle's own armor types.
    const auto indexed = damage_type_index(base);
    std::set<std::string> damage;
    for (const auto& projectile : tables.projectiles)
        if (indexed.damage(projectile.damage_type) == sim::tactical::no_type_index) damage.insert(detail::lower(projectile.damage_type));
    if (!damage.empty()) {
        const std::set<std::string> armor(indexed.armor_types.begin(), indexed.armor_types.end());
        UnitTables constants; constants.domain = input.domain; constants.categories = base.categories;
        detail::load_constants(filesystem, damage, armor, constants, report);
        tables.constants.damage_to_armor = std::move(constants.constants.damage_to_armor);
    }
    tables.unresolved = std::move(report.unresolved); tables.notes = std::move(report.notes);
    return tables;
}
} // namespace eawr::units
