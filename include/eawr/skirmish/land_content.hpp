#pragma once

#include "eawr/skirmish/land_start.hpp"
#include "eawr/sim/tactical/land_abilities.hpp"
#include "eawr/units/content_selection.hpp"
#include "eawr/units/domain_tags.hpp"
#include "eawr/units/type_defaults.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/core/text.hpp"

#include <algorithm>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

namespace eawr::skirmish {

// LC-51: bind only the admitted companies' transports, outside ordinary combat and sensor tables.
void bind_protected_landing_targets(const units::UnitTables& tables, sim::tactical::LandSessionContent& land);

struct LandCollisionRank {
    std::string name;
    std::uint32_t order{};
};

// Unqualified defaults and instance occupation producers are supplied explicitly.
// Authored extents take precedence; an override cannot repair malformed XML.
struct LandStaticGate {
    std::string type;
    std::optional<sim::math::Fixed> scale_factor; // overrides the type default only when Scale_Factor is absent
    std::uint32_t primary_passability{};
};

// LS shoot PR 1: the tags a land body reads for combat, durability and death presentation. A bad value there leaves an
// unresolved row against the object, but it never refuses the object's obstacle geometry.
[[nodiscard]] inline bool land_combat_field(const std::string_view field) {
    for (const auto tag : {"Tactical_Health", "Shield_Points", "Shield_Refresh_Rate", "Armor_Type", "Shield_Armor_Type",
        "Is_Squashable", "Is_Squashable_By_Supercrusher", "Is_Supercrusher", "Squash_Damage_Type",
        "Damage_Type", "Targeting_Priority_Set", "Targeting_Max_Attack_Distance", "Targeting_Min_Attack_Distance",
        "Targeting_Stickiness_Time_Threshold", "Idle_Chase_Range", "Guard_Chase_Range", "Attack_Move_Response_Range",
        "CategoryMask", "Property_Flags", "Attack_Category_Restrictions", "Special_Weapon_Valid_Targets",
        "Ranged_Target_Z_Adjust", "Target_Bones", "Should_Cause_Limited_Turrets_To_Turn", "Projectile_Types", "Projectile_Damage", "Projectile_Fire_Recharge_Seconds",
        "Projectile_Fire_Pulse_Count", "Projectile_Fire_Pulse_Delay_Seconds", "Targeting_Fire_Inaccuracy", "Fires_Forward",
        "Projectile_Appearance_Delay_Frames",
        "Turret_Rotate_Extent_Degrees", "Turret_Elevate_Extent_Degrees", "Turret_Bone_Name", "Barrel_Bone_Name",
        "Turret_Rotate_Speed", "Turret_Rotate_To_Rest_Delay_Sec", "Turret_XY_Only", "Turret_Rest_Angle",
        "Death_Clone", "Death_Fade_Time",
        "Death_Persistence_Duration", "Collidable_By_Projectile_Living", "Collidable_By_Projectile_Dead", "Is_Valid_Target",
        "Is_Named_Hero", "Is_Generic_Hero", "HardPoints", "hardpoint", "Should_Be_Destroyed_When_All_Hardpoints_Destroyed"})
        if (core::iequals(field, tag)) return true;
    return false;
}

// R2/R3: explicit test bindings can override the map bits. LR3-10: collision ordering is independent of masks.
// R13-17..21: animation completion remains a live caller input, not a guessed clip timer.
struct LandContentInputs {
    std::vector<sim::tactical::LandMovementMask> unverified_passability_bits;
    std::vector<LandCollisionRank> collision_class_order;
    sim::tactical::LandContactSettings contacts;
    std::vector<sim::tactical::LandOccupation> occupations;
    std::optional<sim::tactical::LandBounds> bounds;
    std::map<sim::tactical::PlayerId, std::uint32_t> last_known_capacity;
    std::vector<LandStaticGate> unverified_static_objects;
    // Content-error policy of the combat rows (#4589): skip_object leaves a type with a bad row out of the combat table
    // and names it in the binding notes; strict refuses the binding.
    units::ContentErrors content_errors{units::ContentErrors::skip_object};
};

// Menu-started land battles have no bindings file: derive the gates from the loaded authored tables.
// Terrain names use the engine bits (WLPA-01..11). Collision classes still use an unverified
// sorted name order (LR3-10). --eawr-land-bindings stays the override.
// Unverified service constants for menu-started battles (not measured retail values): the contact quota, reset
// interval, prediction seconds and minimum distance, and the last-known capacity every seat starts with.
inline constexpr std::uint32_t unverified_contact_quota = 4096;
inline constexpr std::uint32_t unverified_contact_reset_interval = 1;
inline constexpr std::uint32_t unverified_last_known_capacity = 50;
// LC-51, LR5-10: one unload hold is 2 s x (1 + deploy-time modifiers), a code constant of the debug build; no land modifier exists yet, so 2 s.
inline constexpr std::uint32_t retail_unload_step_frames = 60;
// LSL-02: the debug build's object type defaults for a tag a land member does not author.
using units::type_default_max_speed;
using units::type_default_max_rate_of_turn;
// LR6-18: land expansion after the game constants reset, before XML overrides.
inline constexpr sim::math::Fixed default_flight_expansion = sim::math::Fixed::from_raw(75 * sim::math::Fixed::scale);
inline constexpr sim::math::Fixed type_default_scale_factor = sim::math::Fixed::from_raw(sim::math::Fixed::scale); // 1.0
// LSL-13: a converted land physical value (speed, rate, turn, footprint or static extent) saturates at 2^24 world units
// instead of overflowing; retail stores an infinity there. Far beyond any authored stock value or map.
inline constexpr sim::math::Fixed land_physical_limit = sim::math::Fixed::from_raw(sim::math::Fixed::scale << 24);
[[nodiscard]] inline sim::math::Fixed land_saturated_product(const sim::math::Fixed left, const sim::math::Fixed right) {
    sim::math::Fixed product;
    if (!sim::math::try_multiply(left, right, product))
        product = (left < sim::math::Fixed{}) != (right < sim::math::Fixed{})
            ? sim::math::Fixed::from_raw(-land_physical_limit.raw()) : land_physical_limit;
    return std::clamp(product, sim::math::Fixed::from_raw(-land_physical_limit.raw()), land_physical_limit);
}

// WLAB-54: the land multiplier applies to the override too. On flat Naboo, Yoda moves
// 1.56 units/frame normally and 7.8 during the rush (FoC debug capture, 2026-12-23).
[[nodiscard]] inline sim::math::Fixed land_rush_speed(sim::math::Fixed speed, sim::math::Fixed multiplier) {
    return land_saturated_product(land_saturated_product(speed, multiplier),
        sim::math::Fixed::from_raw(sim::tactical::logical_frames_per_second * sim::math::Fixed::scale));
}

// WLPA-01..11: TED cells encode fixed terrain bits. XML authors movement-class memberships.
[[nodiscard]] inline std::vector<sim::tactical::LandMovementMask> land_map_passability_bits() {
    return {
        {"Clear", 1}, {"Steep", 2}, {"Obstacle", 4}, {"RebelWall", 8}, {"EmpireWall", 16},
        {"Water", 32}, {"Shield", 64}, {"InfantryOnly", 128}, {"Impassable", 256}};
}

[[nodiscard]] inline core::Result<LandContentInputs> authored_land_content_inputs(const units::UnitTables& tables) {
    LandContentInputs result;
    result.unverified_passability_bits = land_map_passability_bits();
    std::set<std::string> collisions;
    for (const auto& company : tables.land_companies) for (const auto& member : company.locomotion)
        collisions.insert(std::string(units::to_string(member.collision_class)));
    std::uint32_t order{};
    for (const auto& name : collisions) result.collision_class_order.push_back({name, order++});
    result.contacts = {unverified_contact_quota, unverified_contact_reset_interval, sim::math::Fixed::from_ratio(1, 3).value(), sim::math::Fixed::from_raw(sim::math::Fixed::scale)};
    for (std::uint32_t player = 1; player <= 8; ++player) result.last_known_capacity[player] = unverified_last_known_capacity;
    return core::Result<LandContentInputs>::success(std::move(result));
}

[[nodiscard]] inline core::Result<LandStaticBinding> build_land_static_binding(
    const units::UnitTables& tables, const units::LandStaticObject& object,
    const LandStaticGate& gate, std::span<const sim::tactical::LandMovementMask> bits) {
    using sim::math::Fixed;
    using Result = core::Result<LandStaticBinding>;
    const auto fail = [&](std::string field, std::string reason) {
        core::Diagnostic error; error.code = units::diagnostic_codes::motion;
        error.message = object.id + " " + field + ": " + reason;
        return Result::failure(std::move(error));
    };
    if (!object.land_obstacle || !core::iequals(gate.type, object.id))
        return fail("LandBehavior", "requires attached LAND_OBSTACLE behavior");
    for (const auto& row : tables.unresolved)
        if ((core::iequals(row.owner, object.id) || (!object.proxy_type.empty() && core::iequals(row.owner, object.proxy_type)))
            && !land_combat_field(row.field))
            return fail(row.field, row.reason);
    // LSL-08: a negative authored obstacle extent is kept as parsed; a non-positive extent rasterizes no cells.
    LandStaticBinding binding; binding.type = type_id(object.id);
    const auto scale = object.scale_factor.value_or(gate.scale_factor.value_or(type_default_scale_factor)); // LSL-02
    // LSL-10: a zero or negative scale sizes the geometry by its magnitude (zero for zero; unverified).
    const auto size = scale < Fixed{} ? Fixed::from_raw(-scale.raw()) : scale;
    Fixed x_half, y_half, z_half;
    if (object.collision_bounds) {
        const auto& box = *object.collision_bounds;
        const auto half = [&](Fixed low, Fixed high, Fixed& value) {
            Fixed extent;
            if (high < low || !sim::math::try_subtract(high, low, extent)) return false;
            value = land_saturated_product(Fixed::from_raw(extent.raw() / 2), size); // LSL-13
            return true;
        };
        if (!half(box.min.x, box.max.x, x_half) || !half(box.min.y, box.max.y, y_half)
            || !half(box.min.z, box.max.z, z_half)) return fail("Land_Model_Name", "collision bounds overflow or are reversed");
    }
    Fixed width, height;
    if (!sim::math::try_add(y_half, y_half, width) || !sim::math::try_add(x_half, x_half, height))
        return fail("Land_Model_Name", "scaled obstacle dimensions overflow");
    const auto resolve = [](const std::optional<Fixed>& value, Fixed fallback) {
        // LSL-13: an authored extent or offset saturates at the land physical limit.
        return value && *value != Fixed{} ? std::clamp(*value, Fixed::from_raw(-land_physical_limit.raw()), land_physical_limit) : fallback;
    };
    binding.width = resolve(object.width, width); binding.height = resolve(object.height, height);
    binding.x_offset = resolve(object.x_offset, Fixed::from_raw(-y_half.raw()));
    binding.y_offset = resolve(object.y_offset, Fixed::from_raw(-x_half.raw()));
    binding.z_extent = z_half;
    binding.fine_tune = object.fine_tune.value_or(true); // WLPA-64
    binding.model_present = object.model_present;
    binding.scale_factor = scale;
    binding.collision_meshes = object.collision_meshes;
    const auto bit = [&](std::string_view name) -> std::optional<std::uint32_t> {
        if (name.empty() || core::iequals(name, "None")) return 0;
        for (const auto& row : bits) if (core::iequals(row.name, name)) return row.bits;
        return {};
    };
    // WLPA-63: defaults/override are per attached behavior; raw enum bits remain an explicit input.
    for (const auto& behavior : object.behaviors) {
        std::string_view passability = "None";
        if (core::iequals(behavior, "LAND_OBSTACLE")) passability = "Obstacle";
        if (core::iequals(behavior, "WALL")) passability = "EmpireWall";
        if (!object.override_passability.empty() && !core::iequals(object.override_passability, "None"))
            passability = object.override_passability;
        auto value = bit(passability);
        if (!value && core::iequals(passability, "Obstacle") && gate.primary_passability) value = gate.primary_passability;
        if (!value) return fail("unverified-passability-bits", "missing " + std::string(passability));
        binding.primary_passability |= *value;
    }
    if (object.behaviors.empty()) {
        const auto obstacle = bit("Obstacle");
        if (!obstacle && !gate.primary_passability)
            return fail("unverified-passability-bits", "missing Obstacle");
        binding.primary_passability = obstacle.value_or(gate.primary_passability);
    }
    const auto secondary = bit(object.secondary_passability);
    if (!secondary) return fail("SecondaryOccupationPassability", "unverified-passability-bits gate is missing " + object.secondary_passability);
    binding.secondary_passability = *secondary;
    binding.water_bit = bit("Water").value_or(0);
    return Result::success(std::move(binding));
}

[[nodiscard]] inline std::optional<sim::math::Fixed> land_speed_multiplier(const units::UnitTables& tables) {
    std::optional<sim::math::Fixed> multiplier;
    const auto tag = units::domain_tag(tables.domain, units::DomainTag::speed_multiplier);
    for (const auto& value : tables.constants.scalars)
        if (core::iequals(value.tag, tag)) multiplier = value.value;
    return multiplier;
}

// LC-13 spacing remains in authored units: L5 applies the cited factor of 20 exactly once.
// All other physical profile values are world units/second (turns/second for turn rate).
// `optional_company_types` (#6993, WLEN-57): menu companies and scripted releases. Each binds like a selected one, but one that cannot be
// bound is left out with a note in static_notes instead of refusing the content (a stock company can be refused, see the land
// start tests), and its menu entry is then disabled by the start build.
[[nodiscard]] inline core::Result<LandStartBindings> build_land_bindings(const units::UnitTables& tables,
    std::span<const std::string> company_types, const LandContentInputs& inputs,
    std::span<const std::string> optional_company_types = {}) {
    using namespace sim::tactical;
    using sim::math::Fixed;
    using Result = core::Result<LandStartBindings>;
    const auto fail = [](const std::string& owner, std::string_view field, const std::string& reason) {
        core::Diagnostic error;
        error.code = units::diagnostic_codes::motion;
        error.message = owner + " " + std::string(field) + ": " + reason;
        return Result::failure(std::move(error));
    };
    const auto equal = [](std::string_view a, std::string_view b) {
        return core::iequals(a, b);
    };
    // LSL-11: a negative formation spacing adds no spacing (unverified); the authored value stays in the company data.
    const auto spacing = [](const std::optional<Fixed>& value) {
        return value ? std::optional<Fixed>{std::clamp(*value, Fixed{}, land_physical_limit)} : value; // LSL-11/13
    };
    if (tables.domain != BattleDomain::land) return fail("land content", "domain", "requires a land unit table (BF-2)");
    for (const auto& row : tables.unresolved)
        if (equal(row.owner, "MovementClassType")) return fail(row.owner, row.field, row.reason);
    const auto speed_tag = units::domain_tag(tables.domain, units::DomainTag::speed_multiplier);
    const auto multiplier = land_speed_multiplier(tables);
    if (!multiplier || *multiplier <= Fixed{}) return fail("GameConstants", speed_tag, "required positive scalar is absent or invalid");
    LandStartBindings result;
    result.land.contacts = inputs.contacts;
    // LMF-02..LMF-05: the formation constants; a table that omits one keeps one destination per squad.
    {
        const auto constant = [&](const std::string_view tag) {
            std::optional<Fixed> found;
            for (const auto& value : tables.constants.scalars) if (equal(value.tag, tag)) found = value.value;
            return found;
        };
        result.land.flight_expansion = constant("XYExpansionDistanceLand").value_or(default_flight_expansion);
        const auto area = constant("Max_Formation_Area"), vehicle = constant("VehicleFormationRecruitmentDistance"),
            infantry = constant("InfantryFormationRecruitmentDistance"), between = constant("BetweenFormationSpacing"),
            extension = constant("Destination_Collision_Query_Extension");
        if (area && vehicle && infantry && between && extension && *area > Fixed{} && *vehicle >= Fixed{}
            && *infantry >= Fixed{} && *between >= Fixed{} && *extension >= Fixed{})
            result.land.formation = {true, *area, *vehicle, *infantry, *between, *extension, false, {}, {}};
        const auto arc = constant("Base_Land_Targeting_Arc_Angle_Coefficient"), solo = constant("Solo_Attack_Range"),
            nearby = constant("Short_Range_Attack_Formation_Coefficient");
        if (arc && solo && nearby) {
            result.land.formation.attack_authored = true;
            result.land.formation.arc_coefficient = *arc;
            result.land.formation.solo_range = *solo;
            result.land.formation.short_range_coefficient = *nearby;
        }
        const auto side_min = constant("FormationMinimumSideError"), side_max = constant("FormationMaximumSideError");
        // The authored side-error range also governs lone walkers returning to a direct leg.
        if (side_min && side_max && *side_min >= Fixed{} && *side_max > *side_min) {
            result.land.formation.speed_authored = true;
            result.land.formation.minimum_side_error = *side_min;
            result.land.formation.maximum_side_error = *side_max;
        }
        if (const auto overlap = constant("MinimumStoppedVsStoppedOverlapCoefficient")) result.land.contacts.stopped_overlap = *overlap;
        // LC-102: the loader validated the decimal; an unauthored constant leaves the optional empty.
        result.land.garrisoned_range_multiplier = constant("Garrisoned_Max_Attack_Distance_Multiplier");
        // WLAB-13: a positive coefficient only; anything else leaves the spacing as authored.
        if (const auto spread = constant("Spread_Out_Spacing_Coefficient"); spread && *spread > Fixed{})
            result.land.spread_out_spacing = spread;
        // LC-112: a factor on the speed limit, so nothing below zero.
        if (const auto fleeing = constant("Fleeing_Infantry_Speed_Bonus"); fleeing && *fleeing >= Fixed{})
            result.land.fleeing_speed = *fleeing;
        result.land.crusher_prediction_distance = std::max(constant("MinLandPredictionDistance").value_or(Fixed{}), Fixed{});
        result.land.push_prediction.minimum_distance = result.land.crusher_prediction_distance;
        if (const auto interval = constant("LandPredictionTimeInterval"); interval && *interval > Fixed{})
            result.land.push_prediction.seconds = *interval;
    }
    result.land.occupations = inputs.occupations;
    // G-01: retain host and entrant rows independently of obstacle and company admission.
    const auto add_garrison = [&](const TypeId id, const units::LandGarrisonData& data) {
        if (!data.host && !data.entrant) return;
        const auto existing = std::find_if(result.land.garrisons.begin(), result.land.garrisons.end(),
            [id](const auto& row) { return row.type == id; });
        if (existing == result.land.garrisons.end()) result.land.garrisons.push_back({id, data});
    };
    // A separate load can contribute unresolved unit rows outside the mounted
    // catalog. Keep a direct root out of those slots even after the tables merge.
    std::set<TypeId> unit_ids;
    if (std::any_of(tables.land_companies.begin(), tables.land_companies.end(), [](const auto& row) { return row.direct_object; }))
        for (const auto& unit : tables.units) unit_ids.insert(type_id(unit.id));
    for (const auto& object : tables.land_static_objects) add_garrison(type_id(object.id), object.garrison);
    for (const auto& company : tables.land_companies) {
        const auto root = type_id(company.id);
        if (!company.direct_object || !unit_ids.contains(root)) {
            add_garrison(root, company.team_garrison);
            if (!company.team_garrison.entrant && !company.team_garrison.host && !company.member_garrisons.empty())
                add_garrison(root, company.member_garrisons.front());
        }
        for (std::size_t i = 0; i < company.members.size() && i < company.member_garrisons.size(); ++i)
            add_garrison(type_id(company.members[i].body_type()), company.member_garrisons[i]);
    }
    std::sort(result.land.garrisons.begin(), result.land.garrisons.end(),
        [](const auto& a, const auto& b) { return a.type < b.type; });
    result.bounds = inputs.bounds;
    result.last_known_capacity = inputs.last_known_capacity;
    if (result.land.contacts.prediction_seconds < Fixed{} || result.land.contacts.minimum_prediction_distance < Fixed{}
        || result.land.contacts.stopped_overlap < Fixed{} || result.land.contacts.stopped_overlap > Fixed::from_raw(Fixed::scale))
        return fail("land content", "contacts", "negative prediction settings or a stopped-pair overlap outside 0..1");
    std::uint32_t assigned_bits{};
    std::uint32_t water_bit{};
    std::vector<std::string> bit_names;
    for (const auto& bit : inputs.unverified_passability_bits) {
        if (bit.name.empty() || !bit.bits || (bit.bits & (bit.bits - 1)) || (assigned_bits & bit.bits)
            || std::any_of(bit_names.begin(), bit_names.end(), [&](const auto& name) { return equal(name, bit.name); }))
            return fail("land content", "unverified-passability-bits", "expected unique names and disjoint single bits");
        assigned_bits |= bit.bits;
        bit_names.push_back(bit.name);
        if (equal(bit.name, "Clear")) result.land.clear_bit = bit.bits;
        if (equal(bit.name, "Water")) water_bit = bit.bits;
    }
    if (!result.land.clear_bit) return fail("land content", "unverified-passability-bits", "Clear bit must be supplied explicitly (R2/R3)");
    for (const auto& unresolved : tables.unresolved) {
        if (!land_combat_field(unresolved.field)) continue;
        if (std::any_of(tables.land_static_objects.begin(), tables.land_static_objects.end(),
            [&](const auto& object) { return equal(object.id, unresolved.owner); }))
            result.static_notes.push_back(unresolved.owner + ": " + unresolved.field + ": " + unresolved.reason);
    }
    std::set<std::string> static_gates;
    for (const auto& gate : inputs.unverified_static_objects) {
        if (gate.type.empty() || !static_gates.insert(core::to_lower(gate.type)).second)
            return fail("land content", "unverified-static-objects", "empty or duplicate type gate");
        const auto object = std::find_if(tables.land_static_objects.begin(), tables.land_static_objects.end(),
            [&](const auto& row) { return equal(row.id, gate.type); });
        if (object == tables.land_static_objects.end()) return fail(gate.type, "unverified-static-objects", "type is not loaded");
        auto binding = build_land_static_binding(tables, *object, gate, inputs.unverified_passability_bits);
        if (!binding) return Result::failure(binding.error());
        result.land.static_objects.push_back(binding.value().type);
        result.static_objects.push_back(std::move(binding).value());
    }
    for (const auto& object : tables.land_static_objects) {
        if (!object.land_obstacle) continue;
        if (static_gates.contains(core::to_lower(object.id))) continue;
        LandStaticGate gate; gate.type = object.id;
        auto binding = build_land_static_binding(tables, object, gate, inputs.unverified_passability_bits);
        if (!binding) { result.static_notes.push_back(binding.error().code + ": " + binding.error().message); continue; }
        result.land.static_objects.push_back(binding.value().type);
        result.static_objects.push_back(std::move(binding).value());
    }
    // LE-LOADER: a build pad that is not an obstacle (every stock faction pad: a 10 x 10 hard extent, collision class "Build Pad",
    // no LAND_OBSTACLE) is still a session object, so its owner can build on it and it reveals its cell. Its occupation is
    // an empty cell set: pad occupancy from the authored hard extent is LE-OCCUPY (named, not closed here).
    for (const auto& object : tables.land_static_objects) {
        if (object.land_obstacle || static_gates.contains(core::to_lower(object.id))) continue;
        if (std::none_of(object.behaviors.begin(), object.behaviors.end(),
                [](const std::string& behavior) { return core::iequals(behavior, "TACTICAL_BUILD_OBJECTS"); })) continue;
        LandStaticBinding binding;
        binding.type = type_id(object.id);
        binding.fine_tune = false;
        result.land.static_objects.push_back(binding.type);
        // LE-OCCUPY (WLPA-66): the authored hard footprint is dynamic collision. A pad that authors no positive hard extent in
        // both axes, or no collision class, has no body (named in the static notes), as a member with neither has none.
        const auto& hard_x = object.fog.custom_hard_x; const auto& hard_y = object.fog.custom_hard_y;
        if (hard_x && hard_y && *hard_x > Fixed{} && *hard_y > Fixed{}
            && object.collision_class && *object.collision_class != units::LandCollisionGroup::none)
            result.land.pad_bodies.push_back({binding.type, *hard_x, *hard_y, *object.collision_class});
        else result.static_notes.push_back(object.id + ": pad has no authored hard extents or collision class: no collision body (LE-OCCUPY)");
        result.static_objects.push_back(std::move(binding));
    }
    // LC-31: from the static rows, and from the unit rows of what a pad offers (a building raised during the battle).
    auto& obstacles = result.land.obstacle_types;
    for (const auto& object : tables.land_static_objects) if (object.land_obstacle) obstacles.push_back(type_id(object.id));
    for (const auto& unit : tables.units) if (unit.land_obstacle) obstacles.push_back(type_id(unit.id));
    std::sort(obstacles.begin(), obstacles.end());
    obstacles.erase(std::unique(obstacles.begin(), obstacles.end()), obstacles.end());
    // LR6-16. Prepare the model top and hard extents once per tracked type.
    const auto roof = [&](const auto& object) {
        const auto& box = object.flight_bounds;
        if (!box) return;
        const auto x = land_saturated_product(box->half_x, box->scale);
        const auto y = land_saturated_product(box->half_y, box->scale);
        if (x > Fixed{} && y > Fixed{})
            result.land.flight_obstacles.try_emplace(type_id(object.id),
                LandSessionContent::FlightObstacle{x, y, land_saturated_product(box->top, box->scale)});
    };
    for (const auto& object : tables.land_static_objects) roof(object);
    for (const auto& unit : tables.units) roof(unit);
    std::sort(result.land.pad_bodies.begin(), result.land.pad_bodies.end(),
        [](const auto& a, const auto& b) { return a.type < b.type; });
    std::vector<std::string> collision_names;
    for (const auto& row : inputs.collision_class_order) {
        if (row.name.empty() || std::any_of(collision_names.begin(), collision_names.end(), [&](const auto& name) { return equal(name, row.name); }))
            return fail("land content", "collision-class-order", "empty or duplicate name");
        collision_names.push_back(row.name);
    }
    for (const auto& authored : tables.land_movement_classes) {
        if (authored.name.empty() || authored.passabilities.empty()
            || std::any_of(result.movement_masks.begin(), result.movement_masks.end(), [&](const auto& row) { return equal(row.name, authored.name); }))
            return fail("MovementClassType", authored.name, "empty or duplicate class");
        std::uint32_t mask{};
        for (const auto& name : authored.passabilities) {
            if (equal(name, "None")) continue;
            const auto bit = std::find_if(inputs.unverified_passability_bits.begin(), inputs.unverified_passability_bits.end(),
                [&](const auto& value) { return equal(name, value.name); });
            if (bit == inputs.unverified_passability_bits.end())
                return fail("MovementClassType", authored.name, "unverified-passability-bits gate is missing " + name);
            mask |= bit->bits;
        }
        result.movement_masks.push_back({authored.name, mask});
    }
    std::set<TypeId> company_ids;
    std::optional<units::ContentTypeSelection> member_types;
    std::vector<std::string> bound_types(company_types.begin(), company_types.end());
    const auto bind_company = [&](const std::string& name) -> std::optional<Result> {
        const auto company = std::find_if(tables.land_companies.begin(), tables.land_companies.end(),
            [&](const auto& value) { return equal(value.id, name); });
        if (company == tables.land_companies.end()) return fail(name, "Company_Units", "company is absent or unresolved");
        const auto root = type_id(company->id);
        if (!root || !company_ids.insert(root).second)
            return fail(name, "type", "zero, duplicate or colliding company identity");
        if (company->direct_object && unit_ids.contains(root))
            return fail(name, "type", "direct company identity collides with a unit");
        if (company->members.empty() || company->locomotion.size() != company->members.size())
            return fail(name, "locomotion", "requires one authored profile per company member");
        if (!units::plan_land_company(*company)) return fail(name, "Max_Squad_Size", "invalid company expansion plan");
        LandCompanyBinding binding;
        binding.type = root; binding.company = *company;
        binding.formation_spacing = spacing(company->formation_spacing).value_or(Fixed{});
        const auto frame_rate = Fixed::from_raw(logical_frames_per_second * Fixed::scale);
        // LSL-13: the conversion saturates at the land physical limit instead of refusing the company.
        const auto convert = [&](Fixed value, Fixed factor, Fixed& output) {
            output = land_saturated_product(land_saturated_product(value, *multiplier), factor);
            return true;
        };
        // LSL-02/03: an absent speed is the type default; zero is an immobile member, a negative one too (unverified).
        const auto member_speed = [](const units::LandCompanyMember& member) {
            return std::max(member.max_speed.value_or(type_default_max_speed), Fixed{});
        };
        // LC-02: creation may skip earlier members. Any survivor can become the first created.
        if (!equal(company->team_locomotor, "TEAM_LOCOMOTOR")
            && std::any_of(company->members.begin(), company->members.end(), [](const auto& member) { return member.create_team; })) {
            Fixed effective;
            const auto team_speed = std::max(company->team_max_speed.value_or(type_default_max_speed), Fixed{});
            auto base = team_speed;
            for (const auto& member : company->members) base = std::min(base, member_speed(member));
            if (!convert(base, frame_rate, effective))
                return fail(name, "Create_Team_Type/Max_Speed", "team speed overflows");
            binding.effective_team_max_speed = effective;
            if (!convert(team_speed, frame_rate, effective))
                return fail(name, "Create_Team_Type/Max_Speed", "team type speed overflows");
            binding.effective_team_type_max_speed = effective;
        }
        for (std::size_t i = 0; i < company->members.size(); ++i) {
            const auto& member = company->members[i];
            const auto& authored = company->locomotion[i];
            // LR6-18/21. Like Max_Speed, Min_Speed uses the domain scalar. The
            // movement pass consumes a distance per frame, not per second.
            // LR6-15. Omission keeps the type default of 0.8 degrees per frame. Zero locks pitch.
            if (equal(member.locomotor, "FLYING_LOCOMOTOR"))
                binding.company.locomotion[i].flight_lift = land_saturated_product(
                    authored.flight_lift.value_or(Fixed::from_ratio(4, 5).value()), *multiplier);
            if (authored.loiter_speed)
                binding.company.locomotion[i].loiter_speed = land_saturated_product(*authored.loiter_speed, *multiplier);
            if (member.type.empty() || !type_id(member.type)) return fail(name, "Company_Units", "empty or zero member identity");
            // Invalid authored optional values must not fall through to an absence default.
            for (const auto& row : tables.unresolved) {
                if (!equal(row.owner, member.type) && !equal(row.owner, member.body_type())
                    && !equal(row.owner, company->team_type) && !equal(row.owner, name)) continue;
                if (!member.unique_ground_unit.empty() && equal(row.field, "Stay_In_Transport_During_Ground_Battle"))
                    return fail(row.owner, row.field, row.reason);
                for (const auto tag : {"Max_Speed", "Max_Rate_Of_Turn", "OverrideAcceleration", "OverrideDeceleration",
                    "Scale_Factor", "Custom_Soft_Footprint_Radius", "Custom_Hard_XExtent", "Custom_Hard_YExtent",
                    "OccupationStyle",
                    "FormationSpacing", "Walk_Transition", "Has_Pre_Turn_Anim", "Stopped_Rate_Of_Turn", "UnitCollisionClass",
                    "Hover_Height", "Hover_Offset", "Overall_Length", "Overall_Width"})
                    if (equal(row.field, tag)) return fail(row.owner, row.field, row.reason);
            }
            if (member.stay_in_transport) return fail(member.type, "Stay_In_Transport_During_Ground_Battle", "transport-only member needs transport creation/unload");
            if (!member.unique_ground_unit.empty()) {
                if (!member_types) member_types.emplace(tables);
                const auto* body = member_types->find(member.body_type());
                const auto* hero = member_types->find(member.type);
                if (company->direct_object || member.kind != units::LandObjectKind::hero
                    || !hero || !equal(hero->id, member.type) || !hero->model.empty()
                    || !body || !equal(body->id, member.body_type()) || !body->locomotion || body->model_path.empty()
                    || !type_id(member.body_type()) || type_id(member.body_type()) == root || type_id(member.type) == root)
                    return fail(member.type, "Unique_Ground_Unit", "requires distinct resolved hero and mobile land model");
            }
            if (member.locomotor.empty()) return fail(member.type, "LandBehavior", "no authored locomotor");
            const auto movement = std::find_if(result.movement_masks.begin(), result.movement_masks.end(),
                [&](const auto& row) { return equal(row.name, member.movement_class); });
            if (movement == result.movement_masks.end()) return fail(member.type, "MovementClass", "class has no authored mask");
            if (authored.clearance || authored.overall_length || authored.overall_width) {
                auto& pose = binding.company.locomotion[i];
                const auto factor = authored.scale_factor.value_or(type_default_scale_factor);
                if (authored.overall_length) pose.overall_length = land_saturated_product(*authored.overall_length, factor);
                if (authored.overall_width) pose.overall_width = land_saturated_product(*authored.overall_width, factor);
                if (authored.clearance) pose.clearance = std::clamp(*authored.clearance, Fixed{}, land_physical_limit);
                pose.clearance_from_water = equal(member.locomotor, "WALK_LOCOMOTOR") && (movement->bits & water_bit) != 0;
            }
            const auto collision = std::find_if(inputs.collision_class_order.begin(), inputs.collision_class_order.end(),
                [&](const auto& row) { return equal(row.name, units::to_string(authored.collision_class)); });
            if (collision == inputs.collision_class_order.end()) return fail(member.type, "UnitCollisionClass", "class has no explicit ordering binding");
            // LSL-02: absent values are the type defaults; LSL-03: zero speed or turn rate is kept (an immobile or
            // non-turning member), a negative one reads as zero (unverified). The authored data stays as parsed.
            const auto speed = member_speed(member);
            const auto turn = std::max(authored.rate_of_turn.value_or(type_default_max_rate_of_turn), Fixed{});
            const auto scale = authored.scale_factor.value_or(type_default_scale_factor);
            if ((authored.collision_x && *authored.collision_x < Fixed{}) || (authored.collision_y && *authored.collision_y < Fixed{}))
                return fail(member.type, "Land_Model_Name", "negative model collision extent");
            // LSL-04: a non-positive custom radius or extent is the unauthored default (zero): the model bounds apply.
            const auto positive = [](const std::optional<Fixed>& value) { return value && *value > Fixed{} ? value : std::optional<Fixed>{}; };
            auto radius = positive(authored.soft_radius);
            if (!radius) {
                if (!authored.collision_x || !authored.collision_y)
                    return fail(member.type, "Land_Model_Name", "soft footprint requires collision bounds or a positive authored radius");
                radius = std::max(*authored.collision_x, *authored.collision_y);
            }
            LandMemberBinding output;
            output.type = type_id(member.body_type()); output.collision_class = collision->order;
            if (authored.prediction_interval && *authored.prediction_interval > Fixed{})
                result.land.prediction_intervals[output.type] = *authored.prediction_interval;
            auto& p = output.locomotion;
            Fixed acceleration_factor, degrees_per_second;
            // LSL-09: a negative override rate takes the absent-override rule (maximum speed; unverified).
            const auto rate = [&](const std::optional<Fixed>& value) { return value && *value >= Fixed{} ? *value : speed; };
            // LSL-10: a zero or negative scale gives a footprint of the scaled magnitude (zero for zero; unverified).
            const auto scaled = [&](Fixed value, Fixed& product) {
                product = land_saturated_product(value, scale); // LSL-13
                if (product < Fixed{}) product = Fixed::from_raw(-product.raw());
                return true;
            };
            if (!sim::math::try_multiply(frame_rate, frame_rate, acceleration_factor)
                || !convert(speed, frame_rate, p.maximum_speed)
                || !convert(rate(authored.acceleration), acceleration_factor, p.acceleration)
                || !convert(rate(authored.deceleration), acceleration_factor, p.deceleration)
                || !convert(turn, frame_rate, degrees_per_second)
                || !sim::math::try_divide(degrees_per_second, Fixed::from_raw(360 * Fixed::scale), p.turn_rate)
                || !scaled(*radius, p.radius))
                return fail(member.type, "locomotion", "physical conversion overflows");
            output.formation_spacing = spacing(authored.formation_spacing).value_or(Fixed{});
            const auto hard = [&](const std::optional<Fixed>& custom, const std::optional<Fixed>& model) {
                return positive(custom) ? custom : model;
            };
            const auto hard_x = hard(authored.hard_x, authored.collision_x), hard_y = hard(authored.hard_y, authored.collision_y);
            if (!hard_x || !hard_y)
                return fail(member.type, "Custom_Hard_XExtent/Custom_Hard_YExtent", "hard footprint requires authored extents or model collision bounds");
            if (!scaled(*hard_x, output.hard_x) || !scaled(*hard_y, output.hard_y))
                return fail(member.type, "Custom_Hard_XExtent/Custom_Hard_YExtent", "scaled hard footprint overflows");
            if (authored.collision_x && authored.collision_y) {
                output.model_half = {*authored.collision_x, *authored.collision_y};
                scaled(*authored.collision_x, output.world_half.x); scaled(*authored.collision_y, output.world_half.y);
                const auto size = scale < Fixed{} ? Fixed::from_raw(-scale.raw()) : scale; // LSL-10: the magnitude, as above
                output.model_centre = {authored.collision_centre_x, authored.collision_centre_y};
                output.world_centre = {land_saturated_product(authored.collision_centre_x, size),
                    land_saturated_product(authored.collision_centre_y, size)};
            }
            // WLPA-102: leave primary-only steering for incomplete profiles. No inferred mod coefficients.
            if (authored.secondary_angle && *authored.secondary_angle > Fixed{}
                && authored.secondary_min && *authored.secondary_min >= Fixed{}
                && authored.secondary_max && *authored.secondary_max >= *authored.secondary_min
                && authored.secondary_in_place && *authored.secondary_in_place >= Fixed{}) {
                if (!sim::math::try_divide(*authored.secondary_angle, Fixed::from_raw(360 * Fixed::scale), p.secondary_angle))
                    return fail(member.type, "SecondaryTurnAngle", "angle conversion overflows");
                p.secondary_min = *authored.secondary_min;
                p.secondary_max = *authored.secondary_max;
                p.secondary_in_place = *authored.secondary_in_place;
            }
            p.occupation_width = authored.occupation_width;
            p.walk_transition = authored.walk_transition;
            p.collision_class = authored.collision_class;
            // WLPA-90/91: a negative or unauthored fraction is the type default 0 (never stop to turn); one is the most. An
            // unauthored or non-positive move-start angle uses the game constant; the authored angle is degrees.
            p.min_speed_fraction_for_turn = std::clamp(authored.min_speed_fraction_for_turn.value_or(Fixed{}), Fixed{}, Fixed::from_raw(Fixed::scale));
            auto game_angle = Fixed::from_raw(45 * Fixed::scale); // HC-01: debug-build initializer
            for (const auto& value : tables.constants.scalars)
                if (equal(value.tag, "CloseEnoughAngleForMoveStart") && value.value) game_angle = *value.value;
            const auto close_enough = authored.close_enough_angle && *authored.close_enough_angle > Fixed{}
                ? *authored.close_enough_angle : game_angle;
            if (!sim::math::try_divide(close_enough, Fixed::from_raw(360 * Fixed::scale), p.close_enough_angle))
                return fail(member.type, "Close_Enough_Angle_For_Move_Start", "angle conversion overflows");
            // LR13-17: a Walk_Transition member stays in starting until its MOVESTART clip is almost finished: the clip
            // has its stored frame count minus 2 frames to play, at its own frame rate times Max_Speed /
            // Movement_Animation_Speed (a ratio of 1 when the animation speed is zero or absent). The wait is whole logical
            // frames, rounded up and one frame short (the almost-finished test reads the rate multiplier in clip frames early, which is one frame of playback). A model
            // without the clip has nothing to wait for.
            if (authored.walk_transition && authored.start_clip_read) {
                p.start_clock = true;
                if (authored.start_clip_frames > 2) {
                    Fixed playback = Fixed::from_integer(1).value(), clip_rate, clip_seconds;
                    const auto animation_speed = authored.movement_animation_speed.value_or(Fixed{});
                    // LR13-17/24: the start clip also supplies the physical ramp.
                    // Use the effective speed per frame and the scaled animation
                    // reference. Acceleration uses every stored frame, unlike the
                    // almost-finished clock below.
                    if (equal(member.locomotor, "WALK_LOCOMOTOR") && animation_speed > Fixed{} && scale > Fixed{} && speed > Fixed{}) {
                        const auto reference = land_saturated_product(animation_speed, scale);
                        const auto top = land_saturated_product(speed, *multiplier);
                        Fixed ratio, increment;
                        if (reference > Fixed{} && sim::math::try_divide(top, reference, ratio)
                            && sim::math::try_divide(land_saturated_product(top, ratio),
                                Fixed::from_integer(authored.start_clip_frames).value(), increment) && increment > Fixed{})
                            p.acceleration = land_saturated_product(increment, acceleration_factor);
                    }
                    if (animation_speed > Fixed{} && speed > Fixed{} && !sim::math::try_divide(speed, animation_speed, playback))
                        return fail(member.type, "Movement_Animation_Speed", "animation playback ratio overflows");
                    if (!sim::math::try_multiply(authored.start_clip_fps, playback, clip_rate) || clip_rate <= Fixed{}
                        || !sim::math::try_divide(Fixed::from_integer(static_cast<std::int64_t>(authored.start_clip_frames) - 2).value(), clip_rate, clip_seconds))
                        return fail(member.type, "Movement_Animation_Speed", "start clip duration overflows");
                    const auto frames = std::min<std::int64_t>(
                        (clip_seconds.raw() * static_cast<std::int64_t>(logical_frames_per_second) + Fixed::scale - 1) / Fixed::scale, std::int64_t{1} << 20);
                    p.start_clip_ticks = static_cast<std::uint32_t>(std::max<std::int64_t>(frames - 1, 0));
                }
            }
            // LR13-18: a complete movement cycle and at least one end clip enable phase-aware braking.
            if (p.walk_transition && equal(member.locomotor, "WALK_LOCOMOTOR") && authored.stride_frames[1]
                && speed > Fixed{} && scale > Fixed{} && authored.movement_animation_speed.value_or(Fixed{}) > Fixed{}) {
                const auto reference = land_saturated_product(*authored.movement_animation_speed, scale);
                const auto top = land_saturated_product(speed, *multiplier);
                Fixed ratio;
                if (!sim::math::try_divide(top, reference, ratio))
                    return fail(member.type, "Movement_Animation_Speed", "stride ratio overflows");
                auto& walker = output.walker;
                if (authored.stopped_rate_of_turn.value_or(Fixed{}) > Fixed{}) {
                    Fixed stopped_degrees;
                    if (!convert(*authored.stopped_rate_of_turn, frame_rate, stopped_degrees)
                        || !sim::math::try_divide(stopped_degrees, Fixed::from_raw(360 * Fixed::scale), walker.pivot_rate))
                        return fail(member.type, "Stopped_Rate_Of_Turn", "pivot rate overflows");
                    // LR13-17. The opening takes one step when requested. Later visits
                    // see the previous sample and test one playback multiplier early.
                    // Convert the remaining clip frames to logical ticks only once.
                    if (p.start_clock && authored.start_clip_frames > 2) {
                        Fixed ticks;
                        const auto fps = land_saturated_product(authored.start_clip_fps, ratio);
                        const auto end = Fixed::from_integer(authored.start_clip_frames - 2).value();
                        const auto wait = Fixed::from_raw(std::max<std::int64_t>(0, end.raw() - ratio.raw()));
                        if (!sim::math::try_divide(land_saturated_product(wait, frame_rate), fps, ticks)
                            || ticks.raw() > (std::numeric_limits<std::uint32_t>::max() - 1LL) * Fixed::scale)
                            return fail(member.type, "Movement_Animation_Speed", "walker start duration overflows");
                        p.start_clip_ticks = static_cast<std::uint32_t>(1 + (ticks.raw() + Fixed::scale - 1) / Fixed::scale);
                    }
                }
                // LR13-15/16: all three phases use the rotation multiplier. The
                // stopped turn rate is already in degrees per logical frame.
                if (authored.has_pre_turn_animation && authored.stopped_rate_of_turn.value_or(Fixed{}) > Fixed{}
                    && std::any_of(authored.pivot_frames.begin(), authored.pivot_frames.end(), [](auto n) { return n != 0; })) {
                    Fixed playback = Fixed::from_integer(1).value();
                    if (authored.rotation_animation_speed.value_or(Fixed{}) > Fixed{}
                        && !sim::math::try_divide(*authored.stopped_rate_of_turn, *authored.rotation_animation_speed, playback))
                        return fail(member.type, "Rotation_Animation_Speed", "turn playback overflows");
                    const auto degrees = land_saturated_product(*authored.stopped_rate_of_turn, frame_rate);
                    if (!sim::math::try_divide(degrees, Fixed::from_raw(360 * Fixed::scale), walker.pivot_rate))
                        return fail(member.type, "Stopped_Rate_Of_Turn", "turn step overflows");
                    for (std::size_t i = 0; i < walker.pivot_ticks.size(); ++i) {
                        if (!authored.pivot_frames[i]) continue;
                        const auto fps = land_saturated_product(authored.pivot_fps[i], playback);
                        Fixed ticks;
                        if (!sim::math::try_divide(land_saturated_product(Fixed::from_integer(authored.pivot_frames[i]).value(),
                                frame_rate), fps, ticks) || ticks.raw() <= 0 || ticks.raw() / Fixed::scale >= UINT32_MAX)
                            return fail(member.type, "Rotation_Animation_Speed", "turn duration overflows");
                        walker.pivot_ticks[i] = static_cast<std::uint32_t>(1 + (ticks.raw() - 1) / Fixed::scale);
                    }
                }
                for (std::size_t stride = 0; stride < walker.frames.size() && authored.stride_frames[stride]; ++stride) {
                    walker.frames[stride] = authored.stride_frames[stride];
                    if (!sim::math::try_divide(land_saturated_product(authored.stride_fps[stride], ratio), frame_rate,
                            walker.steps[stride]) || walker.steps[stride] <= Fixed{})
                        return fail(member.type, "Movement_Animation_Speed", "invalid stride clock");
                }
                // The first stop variant supplies the path planner's braking horizon before a phase is chosen.
                Fixed decrement;
                if (walker.frames[1] && sim::math::try_divide(land_saturated_product(top, ratio),
                        Fixed::from_integer(walker.frames[1]).value(), decrement) && decrement > Fixed{})
                    p.deceleration = land_saturated_product(decrement, acceleration_factor);
            }
            // Preserve the exact terrain name used for lookup by the session.
            const auto movement_bits = movement->bits;
            if (std::none_of(result.movement_masks.begin(), result.movement_masks.end(),
                [&](const auto& row) { return row.name == member.movement_class; }))
                result.movement_masks.push_back({member.movement_class, movement_bits});
            binding.members.push_back(std::move(output));
        }
        // WLPA-06: a type without a size class is bound but no ground cell admits it. The start names it, so a mod author sees why.
        const auto immobile = [&](const std::string& type) {
            auto note = type + ": OccupationStyle: no size class, so this type cannot move on land; author 1x1";
            if (std::find(result.static_notes.begin(), result.static_notes.end(), note) == result.static_notes.end())
                result.static_notes.push_back(std::move(note));
        };
        // A generic team never steps itself (LC-83): its members are named, not the shared container type.
        if (company->container_occupation_width == units::land_occupation_none && !equal(company->team_locomotor, "TEAM_LOCOMOTOR"))
            immobile(company->team_type);
        for (std::size_t i = 0; i < company->members.size(); ++i)
            if (company->locomotion[i].occupation_width == units::land_occupation_none) immobile(company->members[i].type);
        result.land.companies.push_back(std::move(binding));
        return std::nullopt;
    };
    for (const auto& duel : tables.land_duels) {
        auto& bound = result.land.duels.emplace_back(duel.rule);
        bound.types = {type_id(duel.heroes[0]), type_id(duel.heroes[1])};
    }
    for (const auto& name : company_types)
        if (auto failed = bind_company(name)) return std::move(*failed);
    std::vector<std::string> optional_types(optional_company_types.begin(), optional_company_types.end());
    for (const auto& unit : tables.units) for (const auto& ability : unit.abilities) {
        if (!ability.land_payload || (ability.type != "DEPLOY_TROOPERS" && ability.type != "SUMMON")) continue;
        for (const auto& child : tables.land_companies)
            if (type_id(child.id) == ability.land_payload->object) optional_types.push_back(child.id);
    }
    for (const auto& unit : tables.units) if (unit.spawn_attack) {
        result.land.spawn_attacks.emplace(type_id(unit.id), *unit.spawn_attack);
        for (const auto& child : tables.land_companies)
            if (type_id(child.id) == unit.spawn_attack->object) optional_types.push_back(child.id);
    }
    for (const auto& name : optional_types) {
        if (std::any_of(bound_types.begin(), bound_types.end(), [&](const auto& bound) { return equal(bound, name); })) continue;
        if (auto failed = bind_company(name)) {
            result.static_notes.push_back(name + " not offered: " + failed->error().message);
            continue;
        }
        bound_types.push_back(name);
    }
    if (!tables.land_landing_targets.empty()) bind_protected_landing_targets(tables, result.land);
    // LS shoot PR 1: the combat and durability rows of the loaded land bodies. A table without a damageable or armed
    // body binds none, so the movement-only content keeps empty tables. The rows cover the selected companies' members
    // and every loaded type that no company lists (statics); another company's members stay out.
    std::set<std::string> chosen, listed;
    for (const auto& company : tables.land_companies) {
        const bool selected = std::any_of(bound_types.begin(), bound_types.end(),
            [&](const auto& name) { return equal(company.id, name); });
        for (const auto& member : company.members) {
            listed.insert(core::to_lower(member.type));
            if (!member.unique_ground_unit.empty()) listed.insert(core::to_lower(member.unique_ground_unit));
            if (selected) chosen.insert(core::to_lower(member.body_type()));
        }
    }
    // WLAB-01 (#3238): the ability rows of the same selection: the chosen companies (their own and their container's rows) and
    // their members, and every loaded type that no company lists. Another company's members and the companies that were not
    // chosen stay out, so a session binds only the profiles it can spawn. An empty table binds nothing.
    {
        auto narrowed = tables;
        std::erase_if(narrowed.units, [&](const auto& unit) {
            const auto key = core::to_lower(unit.id);
            return listed.contains(key) && !chosen.contains(key);
        });
        std::erase_if(narrowed.land_companies, [&](const auto& company) {
            return std::none_of(bound_types.begin(), bound_types.end(), [&](const auto& name) { return equal(company.id, name); });
        });
        std::vector<core::Diagnostic> ability_notes;
        auto abilities = units::land_ability_table(narrowed, inputs.content_errors, &ability_notes);
        if (!abilities) return Result::failure(abilities.error());
        result.abilities = std::move(abilities).value();
        // WLAB-34: both ends must resolve in this selection. A dangling clone
        // reference must never manufacture a commandable vehicle.
        for (const auto& unit : narrowed.units) {
            const auto body = type_id(unit.id);
            const auto bind_control = [&](const auto& rule, auto& rows) {
                if (!rule) return;
                LandSessionContent::CrowdControl row{{}, rule->categories, rule->minimum, rule->maximum,
                    rule->chance, rule->length_fraction, rule->end_speed_fraction, rule->travel_seconds, rule->duration,
                    rule->drop, rule->pull, rule->cancel_on_move};
                for (const auto& target : rule->targets) row.targets.push_back(type_id(target));
                std::sort(row.targets.begin(), row.targets.end());
                rows.emplace(body, std::move(row));
            };
            bind_control(unit.confusion, result.land.confusion);
            bind_control(unit.cable, result.land.cables);
            if (unit.land_bribe) result.land.bribes.emplace(body, *unit.land_bribe);
            if (unit.conversion_blast) result.land.conversion_blasts.emplace(body,
                LandSessionContent::ConversionBlast{unit.conversion_blast->radius, unit.conversion_blast->categories});
            if (unit.tactical_bribe_cost) result.land.bribe_prices.emplace(body, *unit.tactical_bribe_cost);
            if (!unit.conversion_replacement.empty())
                result.land.conversion_replacements.emplace(body, type_id(unit.conversion_replacement));
            if (unit.converted_die_seconds) result.land.converted_die_seconds.emplace(body, *unit.converted_die_seconds);
            if (!unit.vehicle_thief_inside_clone.empty()) {
                const auto clone = type_id(unit.vehicle_thief_inside_clone);
                const auto* profile = result.abilities.find(clone);
                if (body != clone && profile && ability_slot(*profile, AbilityKind::eject_vehicle_thief))
                    result.land.captured_vehicles.emplace(body, clone);
            }
            if (!unit.vehicle_thief) continue;
            const auto& rule = *unit.vehicle_thief;
            LandSessionContent::VehicleThief thief{rule.minimum, rule.maximum, rule.chance, {}};
            for (const auto& target : rule.targets) thief.targets.push_back(type_id(target));
            std::sort(thief.targets.begin(), thief.targets.end());
            result.land.vehicle_thieves.emplace(body, std::move(thief));
        }
        for (const auto& company : narrowed.land_companies) {
            const auto root = type_id(company.id);
            if (company.team_bribe_cost) result.land.bribe_prices.emplace(root, *company.team_bribe_cost);
            if (!company.hack) continue;
            const auto& rule = *company.hack;
            LandSessionContent::Hack hack{type_id(rule.member), rule.frames, rule.minimum, rule.maximum, {}};
            for (const auto& target : rule.targets) hack.targets.push_back(type_id(target));
            std::sort(hack.targets.begin(), hack.targets.end());
            result.land.hacks.emplace(root, std::move(hack));
        }
        result.land.ability_effects = sim::tactical::make_land_ability_effects(); // #3239: the effects of the kinds G2 carries
        for (const auto& row : ability_notes) result.static_notes.push_back(row.code + ": " + row.message);
    }
    // WLAB-16 (#3239): the types of the same selection that use a secondary locomotor, ascending.
    {
        std::set<TypeId> seen;
        for (const auto& unit : tables.units) {
            const auto key = core::to_lower(unit.id);
            if (!unit.uses_multiple_locomotors || unit.secondary_locomotor_name.empty()
                || equal(unit.secondary_locomotor_name, unit.primary_locomotor_name) || (listed.contains(key) && !chosen.contains(key))) continue;
            seen.insert(type_id(unit.id));
        }
        result.land.multi_locomotor_types.assign(seen.begin(), seen.end());
    }
    // WLAB-16 (#7084): the jet-pack flight rows of the same selection, ascending. Speed and lift are ratios over the type's own
    // Max_Speed (an unauthored one is the type default), so they follow the member's converted ground speed. The take-off wait is a
    // measured stand-in for the take-off clip (DEV-24), the midpoint of the measured range by exact type id: boba_fett 2.1 s (1.9 to
    // 2.3), dark_trooper_phaseii 3.25 s (3.0 to 3.5); any other type, Dark Trooper III included, 2.5 s (not measured).
    {
        std::map<TypeId, LandSessionContent::Jump> rows;
        for (const auto& unit : tables.units) {
            const auto key = core::to_lower(unit.id);
            if (!unit.land_jump || (listed.contains(key) && !chosen.contains(key))) continue;
            const auto speed = std::max(unit.movement.max_speed.value_or(type_default_max_speed), Fixed{});
            LandSessionContent::Jump row;
            row.type = type_id(unit.id);
            if (speed <= Fixed{} || !sim::math::try_divide(unit.land_jump->alternate_max_speed, speed, row.cruise_ratio)
                || !sim::math::try_divide(std::max(unit.land_jump->max_lift, Fixed{}), speed, row.lift_ratio)) continue;
            row.hover = std::max(unit.land_jump->hover_offset, Fixed{});
            const std::uint32_t hundredths = key == "boba_fett" ? 210U : key == "dark_trooper_phaseii" ? 325U : 250U;
            row.takeoff_frames = (hundredths * logical_frames_per_second + 50U) / 100U;
            rows.emplace(row.type, row);
        }
        for (const auto& entry : rows) result.land.jumps.push_back(entry.second);
    }
    // WLAB-19, WLAB-71 (#3239): the types of the same selection with more than one projectile type, ascending, and for each the
    // permanent swap index when that handler is available (enabled, automatic, an index below the type count; the loader
    // already refused anything above 1).
    {
        std::map<TypeId, sim::tactical::LandSessionContent::WeaponSwap> rows;
        for (const auto& unit : tables.units) {
            const auto key = core::to_lower(unit.id);
            if (unit.projectile_type_count <= 1 || (listed.contains(key) && !chosen.contains(key))) continue;
            std::optional<std::uint8_t> permanent;
            if (const auto& swap = unit.permanent_weapon_swap;
                swap && swap->initially_enabled && swap->automatic && swap->weapon_index < unit.projectile_type_count)
                permanent = static_cast<std::uint8_t>(swap->weapon_index);
            auto& row = rows.try_emplace(type_id(unit.id)).first->second;
            row.type = type_id(unit.id);
            row.permanent = permanent;
            if (permanent && unit.permanent_weapon_swap->market_purchase_required)
                row.market_ability = unit.permanent_weapon_swap->name;
        }
        for (auto& item : rows) result.land.weapon_swaps.push_back(std::move(item.second));
    }
    const auto land_damage_types = units::damage_type_index(tables);
    for (const auto& unit : tables.units) {
        if (unit.land_attacks.empty() && !unit.telekinesis_target && !unit.stunnable && !unit.earthquake_target
            && !unit.destroy_stunned_over_water && !unit.burning && !unit.wander && !unit.death_blast
            && !unit.lightning_body_frames) continue;
        const auto key = core::to_lower(unit.id);
        if (listed.contains(key) && !chosen.contains(key)) continue;
        const auto type = type_id(unit.id);
        if (unit.telekinesis_target) result.land.telekinesis_targets.push_back(type);
        if (unit.stunnable) result.land.stunnable_types.push_back(type);
        if (unit.burning) result.land.burning.emplace(type, *unit.burning);
        if (unit.wander) result.land.wanderers.emplace(type, *unit.wander);
        if (unit.death_blast) result.land.death_blasts.emplace(type, *unit.death_blast);
        if (unit.lightning_body_frames) result.land.lightning_bodies.emplace(type, *unit.lightning_body_frames);
        if (unit.destroy_stunned_over_water) result.land.destroy_stunned_over_water.push_back(type);
        if (unit.earthquake_target) result.land.earthquake_targets.push_back(type);
        if (!unit.land_attacks.empty()) {
            auto& attacks = result.land.attacks.emplace(type, unit.land_attacks).first->second;
            for (auto& attack : attacks) {
                if (attack.kind == AbilityKind::berserker) attack.speed = land_rush_speed(attack.speed, *multiplier);
                if (attack.kind == AbilityKind::saber_throw || attack.kind == AbilityKind::infection)
                    attack.damage_type = land_damage_types.damage(attack.projectile_damage);
            }
        }
    }
    // LR11-25 requires a resolved model, including on collateral victims.
    auto& models = result.land.flame_models;
    for (const auto& unit : tables.units) {
        if (unit.model_path.empty()) continue;
        const auto key = core::to_lower(unit.id);
        if (!listed.contains(key) || chosen.contains(key)) models.push_back(type_id(unit.id));
    }
    for (const auto& object : result.static_objects) if (object.model_present) models.push_back(object.type);
    std::sort(models.begin(), models.end());
    models.erase(std::unique(models.begin(), models.end()), models.end());
    std::sort(result.land.telekinesis_targets.begin(), result.land.telekinesis_targets.end());
    std::sort(result.land.destroy_stunned_over_water.begin(), result.land.destroy_stunned_over_water.end());
    std::sort(result.land.stunnable_types.begin(), result.land.stunnable_types.end());
    std::sort(result.land.earthquake_targets.begin(), result.land.earthquake_targets.end());
    // WLAB-08 (#3238): the Force-disabling carriers of the same selection, ascending type, and the window. The constant is in
    // seconds and a value under 0.1 s counts as 0; the stock window of three logical frames is what that leaves. A longer
    // authored time adds its whole logical frames to those three (a reading: the walk gives the stock window only).
    {
        std::set<TypeId> seen;
        for (const auto& unit : tables.units) {
            const auto key = core::to_lower(unit.id);
            if (!unit.force_disable_range || (listed.contains(key) && !chosen.contains(key))) continue;
            const auto type = type_id(unit.id);
            if (seen.insert(type).second) result.land.force_disablers.push_back({type, *unit.force_disable_range});
        }
        std::sort(result.land.force_disablers.begin(), result.land.force_disablers.end(),
            [](const auto& a, const auto& b) { return a.type < b.type; });
        std::optional<Fixed> disable_time;
        for (const auto& value : tables.constants.scalars) if (equal(value.tag, "Force_Ability_Disable_Time")) disable_time = value.value;
        if (disable_time && *disable_time >= Fixed::from_ratio(1, 10).value()) {
            const auto seconds = std::min<std::int64_t>(disable_time->raw(), std::int64_t{3600} * Fixed::scale);
            const auto whole = seconds * static_cast<std::int64_t>(sim::tactical::logical_frames_per_second) / Fixed::scale;
            result.land.force_disable_frames = static_cast<std::uint32_t>(3 + whole);
        }
    }
    // LBS-01/02: the base shields of the same selection and their recovery wait.
    {
        std::set<TypeId> seen;
        for (const auto& unit : tables.units) {
            const auto key = core::to_lower(unit.id);
            if (!unit.base_shield || unit.base_shield->always_off || (listed.contains(key) && !chosen.contains(key))) continue;
            const auto type = type_id(unit.id);
            const bool dome = !unit.base_shield->dome.triangles.empty();
            if (seen.insert(type).second)
                result.land.base_shields.push_back({type, unit.base_shield->radius, dome, unit.base_shield->requires_power});
        }
        std::sort(result.land.base_shields.begin(), result.land.base_shields.end(),
            [](const auto& a, const auto& b) { return a.type < b.type; });
        for (const auto& value : tables.constants.scalars) {
            if (!equal(value.tag, "Base_Shield_Delay_Time") || !value.value) continue;
            const auto seconds = std::clamp<std::int64_t>(value.value->raw(), 0, std::int64_t{3600} * Fixed::scale);
            result.land.base_shield_delay_frames
                = Fixed::from_raw(seconds * static_cast<std::int64_t>(sim::tactical::logical_frames_per_second));
        }
        // LBS-07/08: the types the domes act on, and their two factors (kept within the arithmetic domain only).
        for (const auto& unit : tables.units) {
            const auto key = core::to_lower(unit.id);
            if (!unit.affected_by_shield || (listed.contains(key) && !chosen.contains(key))) continue;
            result.land.shield_affected.push_back(type_id(unit.id));
        }
        std::sort(result.land.shield_affected.begin(), result.land.shield_affected.end());
        result.land.shield_affected.erase(std::unique(result.land.shield_affected.begin(), result.land.shield_affected.end()),
            result.land.shield_affected.end());
        for (const auto& value : tables.constants.scalars) {
            if (!value.value) continue;
            auto* factor = equal(value.tag, "Base_Shield_Speed_Modifier") ? &result.land.base_shield_speed
                : equal(value.tag, "Base_Shield_Vulnerability_Modifier") ? &result.land.base_shield_vulnerability : nullptr;
            if (factor) *factor = Fixed::from_raw(std::clamp<std::int64_t>(value.value->raw(), 0, std::int64_t{1000} * Fixed::scale));
        }
    }
    if (std::any_of(tables.units.begin(), tables.units.end(), [](const auto& unit) {
            return unit.hull || unit.weapon || std::any_of(unit.hardpoints.begin(), unit.hardpoints.end(),
                [](const auto& mount) { return mount.weapon.has_value(); });
        })) {
        auto narrowed = tables;
        std::erase_if(narrowed.units, [&](const auto& unit) {
            const auto key = core::to_lower(unit.id);
            return listed.contains(key) && !chosen.contains(key);
        });
        auto durability = units::durability_table(narrowed);
        if (!durability) return Result::failure(durability.error());
        std::vector<core::Diagnostic> skipped;
        auto combat = units::combat_table(narrowed, inputs.content_errors, &skipped);
        if (!combat) return Result::failure(combat.error());
        result.durability = std::move(durability).value();
        result.combat = std::move(combat).value();
        // LC-21: follow the durability selection, including its first positive hull on an ID collision.
        // A neutral binding contributes neither a lookup row nor any identity bytes.
        for (const auto& unit : narrowed.units) {
            if (!unit.hull || *unit.hull <= Fixed{}) continue;
            const auto type = type_id(unit.id);
            if (result.durability.find(type)) result.land.cover_damage_factors.emplace(type, unit.land_cover_damage_factor);
        }
        std::erase_if(result.land.cover_damage_factors, [](const auto& row) { return row.second.raw() == Fixed::scale; });
        for (const auto& row : skipped) result.static_notes.push_back(row.code + ": " + row.message);
    }
    // WLEN-57: an object script enables the authored starting list for its current owner.
    for (const auto& unit : tables.units) {
        if (unit.lua_script.empty() || !unit.spawner) continue;
        if (std::none_of(tables.land_static_objects.begin(), tables.land_static_objects.end(),
                [&](const auto& row) { return !row.lua_script.empty() && equal(row.id, unit.id); })) continue;
        for (const auto& entry : unit.spawner->starting) {
            if (entry.count <= 0) continue;
            // A direct entry names its sole physical member. Only the release
            // instruction uses the command root, just as for an authored company.
            const auto authored = type_id(entry.squadron);
            const auto company = std::find_if(result.land.companies.begin(), result.land.companies.end(),
                [&](const auto& binding) {
                    if (binding.company.direct_object)
                        return binding.members.size() == 1 && binding.members.front().type == authored
                            && equal(binding.company.members.front().type, entry.squadron);
                    return binding.type == authored && equal(binding.company.id, entry.squadron);
                });
            if (company == result.land.companies.end()) {
                result.static_notes.push_back(unit.id + ": unbound starting company " + entry.squadron);
                continue;
            }
            result.land.starting_garrisons.push_back({type_id(unit.id), company->type, static_cast<std::uint32_t>(entry.count)});
        }
    }
    // WGT-103..107: a placed spawner's entries name bodies (bound through their placement-only company) or companies.
    for (const auto& unit : tables.units) {
        if (!unit.indigenous_spawner) continue;
        if (std::none_of(tables.land_static_objects.begin(), tables.land_static_objects.end(),
                [&](const auto& row) { return equal(row.id, unit.id); })) continue;
        const auto& data = *unit.indigenous_spawner;
        const auto bound = [&](const std::string& name) -> TypeId {
            const auto authored = type_id(name);
            const auto company = std::find_if(result.land.companies.begin(), result.land.companies.end(),
                [&](const auto& binding) {
                    if (binding.company.direct_object)
                        return binding.members.size() == 1 && binding.members.front().type == authored
                            && equal(binding.company.members.front().type, name);
                    return binding.type == authored && equal(binding.company.id, name);
                });
            if (company != result.land.companies.end()) return company->type;
            result.static_notes.push_back(unit.id + ": unbound indigenous spawn type " + name);
            return TypeId{};
        };
        sim::tactical::LandSessionContent::IndigenousSpawner row;
        row.type = type_id(unit.id);
        for (const auto& name : data.units) row.units.push_back(bound(name));
        row.quantity = data.quantity;
        // The debug build truncates the logical frame rate times the seconds.
        const auto raw = std::max<std::int64_t>(data.delay_seconds.raw(), 0);
        constexpr std::int64_t fps = sim::tactical::logical_frames_per_second;
        const auto frames = raw / Fixed::scale * fps + raw % Fixed::scale * fps / Fixed::scale;
        row.delay_frames = static_cast<std::uint32_t>(std::min<std::int64_t>(frames, std::numeric_limits<std::uint32_t>::max()));
        row.radius = data.radius; row.chance = data.chance; row.leash = data.leash; row.packs = data.packs;
        result.land.indigenous_spawners.push_back(std::move(row));
    }
    std::sort(result.land.indigenous_spawners.begin(), result.land.indigenous_spawners.end(),
        [](const auto& a, const auto& b) { return a.type < b.type; });
    result.land.indigenous_spawners.erase(std::unique(result.land.indigenous_spawners.begin(),
        result.land.indigenous_spawners.end(), [](const auto& a, const auto& b) { return a.type == b.type; }),
        result.land.indigenous_spawners.end());
    // Bind the complete land-only authored inputs plus external gates. Space never calls this adapter.
    auto bytes = units::canonical_encoding(tables);
    const auto number = [&](std::uint64_t value) { for (unsigned shift = 0; shift < 64; shift += 8) bytes.push_back(static_cast<std::uint8_t>(value >> shift)); };
    const auto fixed = [&](Fixed value) { number(static_cast<std::uint64_t>(value.raw())); };
    const auto text = [&](const std::string& value) { number(value.size()); bytes.insert(bytes.end(), value.begin(), value.end()); };
    // v12: a human's new land units start on autofire (AB-45), so an older land replay is refused, not replayed differently.
    // v13: land units test the ground with the occupation grid their type authors.
    text("land-content-adapter-v14"); // LR6-16 flight obstacle bounds
    if (!result.land.vehicle_thieves.empty() || !result.land.captured_vehicles.empty()) {
        text("vehicle-theft-v1");
        number(result.land.vehicle_thieves.size());
        for (const auto& [type, rule] : result.land.vehicle_thieves) {
            number(type); fixed(rule.minimum); fixed(rule.maximum); fixed(rule.chance);
            number(rule.targets.size());
            for (const auto target : rule.targets) number(target);
        }
        number(result.land.captured_vehicles.size());
        for (const auto& [type, clone] : result.land.captured_vehicles) { number(type); number(clone); }
    }
    if (!result.land.bribes.empty() || !result.land.hacks.empty() || !result.land.conversion_blasts.empty()) {
        text("land-conversion-v1");
        number(result.land.conversion_blasts.size());
        for (const auto& [type, blast] : result.land.conversion_blasts) { number(type); fixed(blast.radius); number(blast.categories); }
        number(result.land.hacks.size());
        for (const auto& [type, hack] : result.land.hacks) {
            number(type); number(hack.member); number(hack.frames); fixed(hack.minimum); fixed(hack.maximum);
            number(hack.targets.size());
            for (const auto target : hack.targets) number(target);
        }
        number(result.land.bribes.size());
        for (const auto& [type, range] : result.land.bribes) { number(type); fixed(range.first); fixed(range.second); }
        number(result.land.bribe_prices.size());
        for (const auto& [type, price] : result.land.bribe_prices) { number(type); fixed(price); }
        number(result.land.conversion_replacements.size());
        for (const auto& [type, replacement] : result.land.conversion_replacements) { number(type); number(replacement); }
    }
    if (!result.land.conversion_blasts.empty()) {
        text("land-conversion-decay-v1");
        number(result.land.converted_die_seconds.size());
        for (const auto& [type, seconds] : result.land.converted_die_seconds) { number(type); fixed(seconds); }
    }
    if (!result.land.confusion.empty() || !result.land.cables.empty()) {
        text("land-crowd-control-v1");
        for (const auto* rows : {&result.land.confusion, &result.land.cables}) {
            number(rows->size());
            for (const auto& [type, rule] : *rows) {
                number(type); number(rule.categories); fixed(rule.minimum); fixed(rule.maximum);
                fixed(rule.chance); fixed(rule.length_fraction); fixed(rule.end_speed_fraction);
                fixed(rule.travel_seconds); number(rule.duration); number(rule.drop); number(rule.pull); number(rule.cancel_on_move);
                number(rule.targets.size());
                for (const auto target : rule.targets) number(target);
            }
        }
    }
    number(result.land.force_disablers.size());
    for (const auto& row : result.land.force_disablers) { number(row.type); fixed(row.range); }
    number(result.land.force_disable_frames);
    if (!result.land.base_shields.empty()) {
        text("land-base-shields-v2");
        number(result.land.base_shields.size());
        for (const auto& row : result.land.base_shields) {
            number(row.type); fixed(row.radius); number(row.dome); number(row.requires_power);
        }
        fixed(result.land.base_shield_delay_frames);
    }
    if (!result.land.shield_affected.empty()) {
        text("land-shield-affected-v1");
        number(result.land.shield_affected.size());
        for (const auto type : result.land.shield_affected) number(type);
        fixed(result.land.base_shield_speed);
        fixed(result.land.base_shield_vulnerability);
    }
    if (!result.land.burning.empty()) {
        text("land-burning-v1");
        number(result.land.burning.size());
        for (const auto& [type, rule] : result.land.burning) {
            number(type); fixed(rule.damage_per_second); fixed(rule.speed); number(rule.targeting); number(rule.can_stop); number(rule.walks);
        }
    }
    if (!result.land.wanderers.empty() || !result.land.death_blasts.empty()) {
        text("land-wander-v1");
        number(result.land.wanderers.size());
        for (const auto& [type, rule] : result.land.wanderers) { number(type); number(rule.can_stop); }
        number(result.land.death_blasts.size());
        for (const auto& [type, blast] : result.land.death_blasts) {
            number(type); number(blast.count); number(blast.fleeing.size());
            for (const auto index : blast.fleeing) number(index);
        }
    }
    if (!result.land.lightning_bodies.empty()) {
        text("land-lightning-bodies-v1");
        number(result.land.lightning_bodies.size());
        for (const auto& [type, frames] : result.land.lightning_bodies) { number(type); number(frames); }
    }
    if (!result.land.attacks.empty() || !result.land.telekinesis_targets.empty()) {
        text("land-attacks-v4");
        number(result.land.flame_models.size());
        for (const auto type : result.land.flame_models) number(type);
        number(result.land.earthquake_targets.size());
        for (const auto type : result.land.earthquake_targets) number(type);
        number(result.land.destroy_stunned_over_water.size());
        for (const auto type : result.land.destroy_stunned_over_water) number(type);
        number(result.land.stunnable_types.size());
        for (const auto type : result.land.stunnable_types) number(type);
        number(result.land.telekinesis_targets.size());
        for (const auto type : result.land.telekinesis_targets) number(type);
        number(result.land.attacks.size());
        for (const auto& [type, attacks] : result.land.attacks) {
            number(type); number(attacks.size());
            for (const auto& attack : attacks) {
                number(static_cast<std::uint8_t>(attack.kind)); text(attack.name);
                number(attack.filter.applicable_categories); number(attack.filter.excluded_categories);
                number(attack.filter.applicable_types.size());
                for (const auto id : attack.filter.applicable_types) number(id);
                number(attack.filter.excluded_types.size());
                for (const auto id : attack.filter.excluded_types) number(id);
                fixed(attack.range.activation_min.value_or(Fixed{})); fixed(attack.range.activation_max.value_or(Fixed{}));
                fixed(attack.amount); fixed(attack.percentage); fixed(attack.radius); fixed(attack.chance);
                number(attack.interval); number(attack.travel); number(attack.terminate_on_move);
                number(attack.duration); number(attack.max_victims); number(attack.heal); number(attack.charge_frames);
                number(static_cast<std::uint8_t>(attack.style)); number(attack.attach_frame); number(attack.damage_frame);
                if (attack.kind == AbilityKind::infection) number(attack.toss_release_frame);
                if (attack.kind == AbilityKind::force_lightning && attack.cast_frames) number(attack.cast_frames);
                fixed(attack.heal_amount); fixed(attack.arc_width); fixed(attack.arc_min); fixed(attack.arc_max);
                number(attack.reverse_sweep); fixed(attack.arc_step); fixed(attack.speed); fixed(attack.catch_distance); fixed(attack.periodic_damage);
                text(attack.projectile_damage); number(attack.damage_type); number(attack.shield_damage); number(attack.hitpoint_damage);
            }
        }
    }
    if (!result.land.indigenous_spawners.empty()) {
        text("land-indigenous-spawners-v1");
        number(result.land.indigenous_spawners.size());
        for (const auto& row : result.land.indigenous_spawners) {
            number(row.type); number(row.units.size());
            for (const auto type : row.units) number(type);
            number(static_cast<std::uint64_t>(row.quantity)); number(row.delay_frames);
            fixed(row.radius); fixed(row.chance); fixed(row.leash); number(row.packs);
        }
    }
    number(result.static_objects.size());
    for (const auto& row : result.static_objects) {
        number(row.type); fixed(row.width); fixed(row.height); fixed(row.x_offset); fixed(row.y_offset);
        number(row.z_extent.has_value()); if (row.z_extent) fixed(*row.z_extent);
        number(row.primary_passability); number(row.secondary_passability); number(row.water_bit);
        number(row.fine_tune); number(row.model_present); fixed(row.scale_factor);
    }
    number(result.land.pad_bodies.size());
    for (const auto& row : result.land.pad_bodies) { number(row.type); fixed(row.half_x); fixed(row.half_y); number(static_cast<std::uint8_t>(row.group)); }
    number(result.land.clear_bit);
    number(result.movement_masks.size());
    for (const auto& row : result.movement_masks) { text(row.name); number(row.bits); }
    number(result.land.companies.size());
    for (const auto& row : result.land.companies) {
        number(row.company.container_occupation_width);
        if (row.company.team_prediction_interval) { text("team-prediction"); fixed(*row.company.team_prediction_interval); }
        number(row.type); fixed(row.formation_spacing); number(row.effective_team_max_speed.has_value());
        if (row.effective_team_max_speed) fixed(*row.effective_team_max_speed);
        number(row.effective_team_type_max_speed.has_value());
        if (row.effective_team_type_max_speed) fixed(*row.effective_team_type_max_speed);
        number(row.members.size());
        for (const auto& member : row.members) {
            number(member.type); number(member.collision_class); number(member.formation_spacing.has_value());
            if (member.formation_spacing) fixed(*member.formation_spacing);
            fixed(member.hard_x); fixed(member.hard_y);
            const auto& p = member.locomotion;
            if (member.walker.frames[1]) {
                fixed(member.walker.pivot_rate);
                for (const auto ticks : member.walker.pivot_ticks) number(ticks);
                for (const auto frames : member.walker.frames) number(frames);
                for (const auto step : member.walker.steps) fixed(step);
            }
            fixed(p.secondary_angle); fixed(p.secondary_min); fixed(p.secondary_max); fixed(p.secondary_in_place);
            fixed(p.maximum_speed); fixed(p.acceleration); fixed(p.deceleration); fixed(p.turn_rate); fixed(p.radius); number(p.occupation_width); fixed(p.min_speed_fraction_for_turn); fixed(p.close_enough_angle); number(p.start_clock); number(p.start_clip_ticks); number(p.walk_transition); number(static_cast<std::uint8_t>(p.collision_class));
        }
    }
    number(result.land.formation.authored);
    fixed(result.land.formation.max_area); fixed(result.land.formation.vehicle_recruit); fixed(result.land.formation.infantry_recruit);
    fixed(result.land.formation.between_spacing); fixed(result.land.formation.query_extension);
    number(result.land.formation.speed_authored); fixed(result.land.formation.minimum_side_error);
    fixed(result.land.formation.maximum_side_error);
    if (result.land.formation.attack_authored) {
        fixed(result.land.formation.arc_coefficient); fixed(result.land.formation.solo_range);
        fixed(result.land.formation.short_range_coefficient);
    }
    number(result.land.contacts.complexity_quota); number(result.land.contacts.reset_interval);
    fixed(result.land.contacts.prediction_seconds); fixed(result.land.contacts.minimum_prediction_distance);
    if (result.land.push_prediction.seconds > Fixed{} || !result.land.prediction_intervals.empty()) {
        text("land-push-prediction-v1");
        fixed(result.land.push_prediction.seconds); fixed(result.land.push_prediction.minimum_distance);
        number(result.land.prediction_intervals.size());
        for (const auto& [type, interval] : result.land.prediction_intervals) { number(type); fixed(interval); }
    }
    fixed(result.land.contacts.stopped_overlap);
    number(inputs.occupations.size());
    for (const auto& row : inputs.occupations) {
        number(row.object); number(row.primary_passability); number(row.secondary_passability);
        number(row.primary_cells.size()); for (const auto cell : row.primary_cells) number(cell);
        number(row.secondary_cells.size()); for (const auto cell : row.secondary_cells) number(cell);
    }
    number(inputs.bounds.has_value());
    if (inputs.bounds) { fixed(inputs.bounds->min_x); fixed(inputs.bounds->min_y); fixed(inputs.bounds->max_x); fixed(inputs.bounds->max_y); }
    if (!result.land.obstacle_types.empty()) {
        text("land-obstacles-v1");
        number(result.land.obstacle_types.size());
        for (const auto type : result.land.obstacle_types) number(type);
    }
    if (!result.land.flight_obstacles.empty()) {
        text("land-flight-obstacles-v1");
        number(result.land.flight_obstacles.size());
        for (const auto& [type, box] : result.land.flight_obstacles) {
            number(type); fixed(box.half_x); fixed(box.half_y); fixed(box.top);
        }
    }
    if (!result.land.cover_damage_factors.empty()) {
        text("land-material-cover-v1");
        number(result.land.cover_damage_factors.size());
        for (const auto& [type, factor] : result.land.cover_damage_factors) { number(type); fixed(factor); }
    }
    result.identity = core::sha256(bytes);
    return Result::success(std::move(result));
}

} // namespace eawr::skirmish
