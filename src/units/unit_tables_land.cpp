#include "unit_tables_decode.hpp"
#include "eawr/core/load_profile.hpp"

#include "eawr/assets/assets.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <unordered_set>

namespace eawr::units::unit_tables_detail {

namespace {

// The engine's object classes (schema names, not data names) that make a land object a structure.
bool structure_class(const std::string_view xml_type) {
    for (const auto name : {"GroundStructure", "GroundBase", "GroundBuildable", "SpecialStructure",
                            "SecondaryStructure", "TechBuilding"}) {
        if (iequals(xml_type, name)) return true;
    }
    return false;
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
    if (structure_class(xml_type)) return LandObjectKind::structure;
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

// A behaviour in the object's land or shared behaviour list.
bool land_behavior(Object& object, const std::string_view behavior) {
    for (const auto tag : {"LandBehavior", "Behavior"}) {
        for (const auto& name : tokens(object.text(tag))) {
            if (iequals(name, behavior)) return true;
        }
    }
    return false;
}

} // namespace

bool land_ground_object(Object& object) {
    const auto hero = boolean(object.text("Is_Named_Hero")).value_or(false) || boolean(object.text("Is_Generic_Hero")).value_or(false);
    if (land_kind(object.effective.type_name, hero, trim(object.text("MovementClass"))) != LandObjectKind::other) return true;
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
    core::load_profile::Scope unit_body_scope(core::load_profile::Phase::unit_body);
    // Shared combat profile classification; the land session supplies its own locomotion.
    unit.kind = UnitKind::ship;
    // WLEN-57: a scripted secondary structure need not have a build menu. Its capture
    // profile comes from the static row. A starting entry names a company or a body.
    if (std::any_of(obstacle_ids_.begin(), obstacle_ids_.end(), [&](const auto& id) { return iequals(id, unit.id); }))
        unit.lua_script = trim(object.text("Lua_Script"));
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
                const auto& type = spawn->effective.type_name;
                const bool company = lower(type).ends_with("company");
                if (!company && (iequals(type, "UpgradeObject") || structure_class(type) || !land_ground_object(*spawn)
                        || land_pad_object(*spawn) || land_behavior(*spawn, "LAND_OBSTACLE")
                        || land_behavior(*spawn, "CAPTURE_POINT") || land_behavior(*spawn, "REINFORCEMENT_POINT")
                        || locomotor_behavior(*spawn).empty())) continue;
                // LC-01: the queue decodes a real company or the physical body.
                // A body may already be queued as a member and still need its own binding.
                enqueue(spawn->effective.object_id, UnitKind::ship);
                if (!company && !land_release_roots_.contains(lower(spawn->effective.object_id)))
                    load_land_company(*spawn, true);
            }
            unit.spawner = std::move(spawner);
        }
    }
    // WSU-10/13/21: the land body also publishes the authored selection and pick flags.
    load_selection(object, unit);
    unit.locomotion = !locomotor_behavior(object).empty();
    unit.movement.max_speed = object.retail_float("Max_Speed", report_);
    unit.mouse_collide_sphere_radius = object.fixed("Mouse_Collide_Override_Sphere_Radius", report_, false);
    unit.valid_target = flag(object, "Is_Valid_Target", false).value_or(true);
    unit.influences_capture = flag(object, "Influences_Capture_Point", false).value_or(true);
    unit.named_hero = flag(object, "Is_Named_Hero", false).value_or(false);
    unit.generic_hero = flag(object, "Is_Generic_Hero", false).value_or(false);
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
    unit.shielded = land_behavior(object, "SHIELDED");
    // WLAB-08: a Force-disabling carrier names its radius. The behaviour without a positive range scans nothing and has no row.
    if (land_behavior(object, "DISABLE_FORCE_ABILITIES")) {
        const auto range = object.fixed("Disable_Force_Abilities_Range", report_, false);
        if (range && range->raw() > 0) unit.force_disable_range = range;
        else report_.note(unit.id, "Disable_Force_Abilities_Range", trim(object.text("Disable_Force_Abilities_Range")),
            "DISABLE_FORCE_ABILITIES without a positive range disables nothing; the type has no Force-disabling row");
    }
    // WLAB-16: the locomotor names of a type that uses several (JET_PACK switches to the secondary one).
    unit.uses_multiple_locomotors = flag(object, "Uses_Multiple_Locomotors", false).value_or(false);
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
    unit.shield_points = object.fixed("Shield_Points", report_, false);
    const bool shielded = unit.shielded && unit.shield_points && unit.shield_points->raw() > 0;
    unit.shield_refresh_rate = object.fixed("Shield_Refresh_Rate", report_, shielded);
    unit.armor_type = object.text("Armor_Type");
    unit.shield_armor_type = object.text("Shield_Armor_Type");
    // WPR-54: the debug-build type constructor defaults this name before XML parsing.
    if (unit.shield_armor_type.empty()) unit.shield_armor_type = "Shield_Default";
    unit.damage_type = object.text("Damage_Type");
    // Targeting: the priority set and the range, chase and stickiness rows of the object.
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
    mask_flags(object, unit);
    unit.ranged_target_z_adjust = object.fixed("Ranged_Target_Z_Adjust", report_, false);
    // LC-86: the reveal behaviour (land or shared list) and the object's authored reveal inputs. The debug build's
    // type constructor defaults the range to 0 (the reveal then floors it at 10) and the dense multiplier to 0.5.
    const auto fog = read_land_reveal(object);
    unit.reveal = fog.reveal;
    unit.fow_reveal_range = fog.range;
    unit.dense_fow_multiplier = fog.dense_multiplier;
    unit.multisample_fow = fog.multisample;
    unit.fog_box_offset.x = fog.box_x_offset;
    unit.fog_box_offset.y = fog.box_y_offset;
    // Projectile contact: the authored footprint rows, then the model's collision bounds and meshes.
    unit.footprint = read_footprint(object, model);
    if (model != nullptr) {
        unit.collision = collision_bounds(*model->model, model->frames);
        append_collision_meshes(*model->model, model->frames, sim::math::identity_matrix(), no_index, unit.collision_meshes);
    }
    read_object_weapon(object, unit, model, true);
    // Death presentation rows (Q4: selection and persistence rules stay unverified until a capture).
    for (const auto* node : object.list("Death_Clone", report_)) unit.death_clones.push_back(trim(node->raw_text));
    unit.death_fade_time = object.fixed("Death_Fade_Time", report_, false);
    unit.death_persistence_duration = object.fixed("Death_Persistence_Duration", report_, false);
}

LandGarrisonData Loader::land_garrison(Object& object) {
    LandGarrisonData row;
    row.entrant = land_behavior(object, "GARRISON_UNIT");
    row.hovering = land_behavior(object, "GARRISON_HOVER");
    row.host = row.hovering || land_behavior(object, "GARRISON_VEHICLE")
        || land_behavior(object, "GARRISON_STRUCTURE");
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
    const auto* model = model_name.empty() ? nullptr : frames(model_path(model_name), object.effective.object_id);
    for (const auto& bone : names)
        row.bones.push_back(point(bone, model, object.effective.object_id, "Garrison_Bone_Names"));
    return row;
}

LandCompanyMember Loader::land_member(Object& object) {
    LandCompanyMember member;
    member.type = object.effective.object_id;
    member.named_hero = flag(object, "Is_Named_Hero", false).value_or(false);
    member.generic_hero = flag(object, "Is_Generic_Hero", false).value_or(false);
    member.movement_class = trim(object.text("MovementClass"));
    member.kind = land_kind(object.effective.type_name, member.named_hero || member.generic_hero, member.movement_class);
    member.locomotor = locomotor_behavior(object);
    member.create_team = flag(object, "Create_Team", false).value_or(false);
    member.unique_ground_unit = trim(object.text("Unique_Ground_Unit"));
    member.max_speed = object.retail_float("Max_Speed", report_); // LSL-P1; absent = LSL-02 type default
    member.stay_in_transport = flag(object, "Stay_In_Transport_During_Ground_Battle", false).value_or(false);
    return member;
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
        // U1 (debug build): the "new construction allowed here" test reads the TYPE's capture radius whether or not the
        // object is a capture point, and the type constructor defaults the radius to 200 and the transition time to 2.
        auto radius = object.fixed("Capture_Point_Radius", report_, false);
        if (!radius) report_.note(unit.id, "Capture_Point_Radius", {}, "absent on a build pad: the type constructor default 200 applies (U1)");
        // xml-fallback: Capture_Point_Radius
        unit.capture_radius = radius.value_or(Fixed::from_raw(200 * Fixed::scale));
        auto transition = object.fixed("Capture_Point_Transition_Time_Seconds", report_, false);
        if (!transition) report_.note(unit.id, "Capture_Point_Transition_Time_Seconds", {}, "absent on a build pad: the type constructor default 2 applies (unused by a pad that does not capture)");
        // xml-fallback: Capture_Point_Transition_Time_Seconds
        unit.capture_seconds = transition.value_or(Fixed::from_raw(2 * Fixed::scale));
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
        [&](const auto& row) { return iequals(row.id, object.effective.object_id); })) return;
    LandStaticObject row;
    row.garrison = land_garrison(object);
    row.id = object.effective.object_id; row.xml_type = object.effective.type_name;
    row.lua_script = trim(object.text("Lua_Script")); // SOS-01 (#9238)
    row.hide_when_fogged = land_behavior(object, "HIDE_WHEN_FOGGED");
    row.dummy_tooltip = land_behavior(object, "DUMMY_TOOLTIP");
    row.immune_to_damage = flag(object, "Immune_To_Damage", false).value_or(false);
    row.valid_target = flag(object, "Is_Valid_Target", false).value_or(true);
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
            if (const auto* model = frames(row.model_path, geometry->effective.object_id)) {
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
                && frames(model_path(original_model), object.effective.object_id) != nullptr;
        }
        geometry->note_duplicates(report_);
    }
    object.note_duplicates(report_);
    tables_.land_static_objects.push_back(std::move(row));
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
std::string movestart_clip_path(const std::string& model, const std::string_view anim_override) {
    return clip_path(model, anim_override, "movestart");
}
} // namespace

LandLocomotionData Loader::land_locomotion(Object& object) {
    LandLocomotionData member;
    // LSL-P1: the retail float parse; the authored value is kept as parsed, its meaning applies in the adapter.
    member.acceleration = object.retail_float("OverrideAcceleration", report_);
    member.deceleration = object.retail_float("OverrideDeceleration", report_);
    member.rate_of_turn = object.retail_float("Max_Rate_Of_Turn", report_);
    member.stopped_rate_of_turn = object.retail_float("Stopped_Rate_Of_Turn", report_);
    member.scale_factor = object.retail_float("Scale_Factor", report_);
    member.soft_radius = object.retail_float("Custom_Soft_Footprint_Radius", report_);
    member.hard_x = object.retail_float("Custom_Hard_XExtent", report_);
    member.hard_y = object.retail_float("Custom_Hard_YExtent", report_);
    member.formation_spacing = object.retail_float("FormationSpacing", report_);
    member.min_speed_fraction_for_turn = object.retail_float("Min_Speed_Fraction_For_Turn", report_);
    member.close_enough_angle = object.retail_float("Close_Enough_Angle_For_Move_Start", report_);
    // WLPA-73: an engine-fixed name set; absent = None. LSL-06: an unknown name fails only that key, so the
    // class keeps its None default and the loader leaves a note.
    if (const auto* node = object.single("UnitCollisionClass")) {
        const auto name = trim(node->raw_text);
        if (const auto parsed = parse_land_collision_class(name)) member.collision_class = *parsed;
        else report_.note(object.effective.object_id, "UnitCollisionClass", name, "not a collision class name; None stays (LSL-06)");
    }
    // LMF-02: FormationGrouping; absent = Standard. A name outside the two the stock data uses keeps Standard and leaves a note.
    if (const auto* node = object.single("FormationGrouping")) {
        const auto name = trim(node->raw_text);
        if (iequals(name, "Solo")) member.formation_grouping = LandFormationGrouping::solo;
        else if (!iequals(name, "Standard")) report_.note(object.effective.object_id, "FormationGrouping", name, "not a grouping name this build reads; Standard stays (LMF-02)");
    }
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
    }
    if (!model_name.empty()) {
        if (const auto* model = frames(model_path(model_name), object.effective.object_id)) {
            if (const auto extents = collision_half_extents(*model->model, model->frames)) {
                member.collision_x = extents->first;
                member.collision_y = extents->second;
            }
        }
    }
    return member;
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
LandLandingData Loader::land_landing(Object& company_object, const std::string& company_id) {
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
    landing.type = lander.effective.object_id;
    landing.hover_offset = lander.retail_float("Hover_Offset", report_).value_or(Fixed{});
    landing.use_bounds_z = flag(lander, "Use_Transported_Object_Bounds_For_Landing_Z", false).value_or(true);
    landing.valid_target = flag(lander, "Is_Valid_Target", false).value_or(true);
    const auto model_name = trim(lander.text("Land_Model_Name"));
    if (!model_name.empty()) {
        landing.model = model_path(model_name);
        if (const auto* model = frames(landing.model, lander.effective.object_id)) {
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
                    report_.note(lander.effective.object_id, "Land_Model_Name", landing.model,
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
    lander.note_duplicates(report_);
    if (variant) transport->note_duplicates(report_);
    return landing;
}

// LC-01..LC-06: the ordered member list, the squad size, the team type and its speed source. Any
// member or reference that does not resolve leaves an unresolved row and the company out of the table.
void Loader::load_land_company(Object& object, const bool starting_unit) {
    LandCompany company;
    company.id = object.effective.object_id;
    company.xml_type = object.effective.type_name;
    bool complete = true;
    std::string first_member_team;
    std::vector<std::string> ids;
    // A direct script release needs placement only. Its body supplies its own
    // combat and ability profiles. Only the body keeps the XML type key.
    if (!starting_unit) {
        company.transport = trim(object.text("Company_Transport_Unit"));
        company.landing = land_landing(object, company.id);
        if (const auto* node = object.single("Population_Value")) {
            if (const auto value = data::retail::integer_value(node->raw_text); value && value->value >= 0)
                company.population_value = static_cast<std::uint32_t>(value->value);
        }
        load_land_company_production(object, company.production);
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
        company.direct_object = true; // LC-01: no member list, the one object is attempted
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
        if (company.members.empty()) first_member_team = trim(member->text("Create_Team_Type"));
        enqueue(member->effective.object_id, UnitKind::ship); // the member's combat and durability body
        company.members.push_back(land_member(*member));
        company.member_garrisons.push_back(land_garrison(*member));
        company.locomotion.push_back(land_locomotion(*member));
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
            company.team_type = team->effective.object_id;
            company.team_garrison = land_garrison(*team);
            company.team_locomotor = locomotor_behavior(*team);
            const auto team_speed = team->retail_float("Max_Speed", report_); // LSL-P1
            if (!team_speed)
                report_.note(company.id, "Max_Speed", selected_team, "team type authors no Max_Speed; the engine default is used");
            company.team_max_speed = team_speed.value_or(Fixed::from_raw(Fixed::scale / 4)); // xml-fallback: Max_Speed
            company.team_formation_spacing = team->retail_float("FormationSpacing", report_);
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
                company.team_abilities = std::move(team_scratch.abilities);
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
        tables_.land_companies[index].id = std::move(candidate);
    }
}

} // namespace eawr::units::unit_tables_detail

namespace eawr::units {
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
} // namespace eawr::units
