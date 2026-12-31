#include "eawr/skirmish/ai.hpp"
#include "eawr/core/text.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/skirmish/land_start.hpp"
#include "eawr/skirmish/placement.hpp"
#include "eawr/skirmish/roster_gate.hpp"
#include "eawr/sim/math/trig.hpp"

#include "eawr/script/numeric/q24_boundary.hpp"
#include "../script/foc/ai_equations.hpp"

#include <algorithm>
#include <bit>
#include <iterator>
#include <limits>
#include <map>
#include <set>

namespace eawr::skirmish {
namespace {

using numeric_value = script::numeric::LuaNumber;

// PE-38: a hardpoint's HardPointType value (script::foc::hard_point_type_value); -1 for a type the tables do not know.
std::int8_t hard_point_type_value(const units::HardpointType type) noexcept {
    switch (type) {
    case units::HardpointType::engine: return 0;
    case units::HardpointType::shield_generator: return 1;
    case units::HardpointType::gravity_well: return 2;
    case units::HardpointType::fighter_bay: return 3;
    case units::HardpointType::tractor_beam: return 4;
    case units::HardpointType::weapon_laser: return 5;
    case units::HardpointType::weapon_missile: return 6;
    case units::HardpointType::weapon_torpedo: return 7;
    case units::HardpointType::weapon_ion_cannon: return 8;
    case units::HardpointType::weapon_mass_driver: return 9;
    case units::HardpointType::weapon_special: return 10;
    case units::HardpointType::enable_special_ability: return 11;
    case units::HardpointType::dummy_art: return 12;
    case units::HardpointType::unknown: break;
    }
    return -1;
}

std::string upper(std::string_view text) {
    std::string out(text);
    for (char& character : out) {
        if (character >= 'a' && character <= 'z') character = static_cast<char>(character - ('a' - 'A'));
    }
    return out;
}

numeric_value lua(sim::math::Fixed value) { return script::numeric::from_fixed(value); }

// A binary32 bit pattern widened exactly to binary64 (normal numbers and zero).
numeric_value lua_float(std::uint32_t bits) {
    const std::uint64_t sign = static_cast<std::uint64_t>(bits >> 31) << 63;
    const std::uint32_t exponent = (bits >> 23) & 0xffU;
    const std::uint64_t mantissa = bits & 0x7fffffU;
    if (exponent == 0) return numeric_value::from_repr(sign);
    return numeric_value::from_repr(sign | (static_cast<std::uint64_t>(exponent - 127 + 1023) << 52) | (mantissa << 29));
}

// The rotation by `yaw` degrees about +Z (the TED yaw unchanged, as the map objects keep it).
std::optional<sim::math::Quat> hint_yaw_rotation(const sim::math::Fixed yaw_degrees) {
    const auto half_turn_degrees = sim::math::Fixed::from_integer(720);
    if (!half_turn_degrees) return std::nullopt;
    const auto turns = sim::math::divide(yaw_degrees, half_turn_degrees.value());
    if (!turns) return std::nullopt;
    const auto half = sim::math::wrap_turn(turns.value());
    const auto facing = sim::math::normalize(sim::math::Quat{sim::math::Fixed{}, sim::math::Fixed{}, sim::math::sin_turn(half), sim::math::cos_turn(half)});
    if (!facing) return std::nullopt;
    return facing.value();
}

// WLAI-15/18: a player token reads any type of the battle by identity (HasUnit, Type.IsType), the map's placed objects
// (reinforcement points, markers, secondary structures) included. Those have no unit-table row, so each gets a plain row
// after the unit rows: no combat power, locomotor or category, so neither the grid nor the freestore admits it. GS-11a: a
// type the battle's reinforcement rules enable reinforcement around is a reinforcement point.
void add_land_static_types(script::foc::AiSetup& setup, const std::vector<const units::UnitTables*>& sources,
    const sim::tactical::LandReinforcementRules& reinforcement) {
    std::set<sim::tactical::TypeId> listed;
    for (const auto& type : setup.content.types) listed.insert(type.type_id);
    for (const auto* tables : sources)
        for (const auto& row : tables->land_static_objects) {
            const auto id = type_id(row.id);
            if (!listed.insert(id).second) continue;
            script::foc::AiType type;
            type.type_id = id;
            type.name = upper(row.id);
            type.capture_point = row.capture_point;
            type.affiliations.emplace();
            for (std::size_t from = 0; from < row.affiliation.size();) {
                const auto begin = row.affiliation.find_first_not_of(", \t\r\n", from);
                if (begin == std::string::npos) break;
                const auto end = std::min(row.affiliation.find_first_of(", \t\r\n", begin), row.affiliation.size());
                type.affiliations->push_back(upper(std::string_view(row.affiliation).substr(begin, end - begin)));
                from = end;
            }
            setup.content.types.push_back(std::move(type));
        }
    for (auto& type : setup.content.types) type.reinforcement_point = reinforcement.point(type.type_id) != nullptr;
}

} // namespace

script::foc::AiSetup ai_setup(const SkirmishStart& start, const StartInputs& inputs, const units::UnitTables& tables) {
    script::foc::AiSetup setup;
    setup.domain = start.setup.domain; // #3207 G1-b: a land start mounts the land mode (space is the default)
    setup.seed = start.setup.seed;
    setup.content.catalog_types = inputs.catalog_types;
    setup.content.catalog_tech_levels = inputs.catalog_tech_levels;
    setup.sfx_event_names = inputs.sfx_event_names;
    setup.allow_special_weapons = start.match.allow_superweapons;
    // Spawn_Special_Weapon stands its object at the map's special-weapon source: the first source object in map data order
    // (the order with several sources is unverified), where the map puts it (LZ-05), raised by the object's own
    // Layer_Z_Adjust; none without a source.
    for (const auto& placement : inputs.placements) {
        if (!placement.special_weapon_source || !placement.position) continue;
        setup.special_weapon_source = *placement.position;
        break;
    }
    // BHR-01: the map's hint objects in record order. A placement is hint-bearing when its type carries the HINT behaviour
    // or the map stores a non-empty hint string on it (stock scripts look up story zones and placed units by hint though
    // their types lack the behaviour: docs/behaviour/battle-hint-radar-lua.md). One that became a simulation object at the
    // start (a map object or placed force of the same record) is that object; the others are hidden view-only rows of the
    // script world, referenced inside script::foc::hint_object_namespace by their position in this list. A placement
    // without a resolved type, or a row-only one without a position, has no object to stand for. A force placement (no marker,
    // one that could have become a unit) with no unit of its record at the start was left out of the battle (another branch's
    // force, a faction with no player) and is no object either: the original deletes it at the start (BHR-09).
    for (const auto& placement : inputs.placements) {
        if (!(placement.hint_behavior || !placement.hint.empty()) || placement.type.empty()) continue;
        // WGT-121: a consumed source cannot leave a marker hint in the script world.
        if (start.setup.skirmish && start.setup.skirmish->campaign_origin && !placement.map_load_spawns.empty()) continue;
        if (!placement.marker && is_map_object_placement(placement)
            && std::none_of(start.units.begin(), start.units.end(), [&](const battle::StartUnit& unit) { return unit.record == placement.record; }))
            continue;
        script::foc::AiHintObject object;
        object.type = type_id(placement.type);
        object.hint = placement.hint;
        // MAT-23: the demo attract's markers run their object scripts (they spawn and drive a mod's menu battle). A
        // placement that became a unit runs its script through the unit's type.
        if (start.setup.attract_pool) object.lua_script = placement.lua_script;
        const auto placed = std::find_if(start.units.begin(), start.units.end(), [&](const battle::StartUnit& unit) {
            return (unit.role == battle::UnitRole::map_object || unit.role == battle::UnitRole::placed)
                && unit.record == placement.record && unit.type == placement.type;
        });
        if (placed != start.units.end()) {
            object.entity = placed->state.entity_id;
        } else {
            if (!placement.position) continue;
            object.entity = script::foc::hint_object_namespace | (static_cast<sim::EntityId>(setup.hint_objects.size()) + 1U);
            object.position = *placement.position; // LZ-05: where the map puts it
            if (placement.orientation_degrees)
                if (const auto rotation = hint_yaw_rotation(placement.orientation_degrees->z)) object.rotation = *rotation;
        }
        setup.hint_objects.push_back(std::move(object));
    }
    // BHR-07: the map's markers and space props (a backdrop planet) that carry no hint are objects of the battle too, though
    // never simulated; stock scripts find them by type (M09 aims its camera at Find_First_Object("FOREST_BACKDROP_LARGE")).
    // A placement that may become a simulation object (is_map_object_placement) and did not (a force the battle left out)
    // stays out.
    for (const auto& placement : inputs.placements) {
        if (placement.hint_behavior || !placement.hint.empty() || placement.type.empty() || !placement.position) continue;
        // WGT-121: a consumed source, a missed draw included, leaves no marker in the script world here either.
        if (start.setup.skirmish && start.setup.skirmish->campaign_origin && !placement.map_load_spawns.empty()) continue;
        if (is_map_object_placement(placement)) continue;
        if (std::any_of(start.units.begin(), start.units.end(), [&](const battle::StartUnit& unit) { return unit.record == placement.record; }))
            continue;
        script::foc::AiHintObject object;
        object.type = type_id(placement.type);
        object.entity = script::foc::map_object_namespace | (static_cast<sim::EntityId>(setup.map_objects.size()) + 1U);
        if (start.setup.attract_pool) object.lua_script = placement.lua_script; // MAT-23
        object.position = *placement.position; // LZ-05: where the map stores it, its height included
        if (placement.orientation_degrees)
            if (const auto rotation = hint_yaw_rotation(placement.orientation_degrees->z)) object.rotation = *rotation;
        setup.map_objects.push_back(std::move(object));
    }
    setup.hint_objects_hosted = true;
    // Find_Nearest_Space_Field: the field kinds of every type footprint the simulation's hazard code reads (obstacles and units).
    const auto field_kinds = [](const units::SpaceFootprint& footprint) {
        std::uint8_t kinds = 0;
        if (footprint.hazard.asteroid_field) kinds |= script::foc::ai_space_field_asteroid;
        if (footprint.hazard.ion_storm) kinds |= script::foc::ai_space_field_ion_storm;
        if (footprint.hazard.nebula) kinds |= script::foc::ai_space_field_nebula;
        return kinds;
    };
    // Retail's search walks the static-object layer only, so only types of that layer (Space_Layer StaticObject) qualify.
    const auto static_layer = [](const std::string& layer) { return upper(layer) == "STATICOBJECT"; };
    for (const auto& obstacle : tables.obstacles)
        if (static_layer(obstacle.space_layer))
            if (const auto kinds = field_kinds(obstacle.footprint)) setup.space_field_kinds[type_id(obstacle.id)] = kinds;
    for (const auto& unit : tables.units)
        if (static_layer(unit.movement.space_layer))
            if (const auto kinds = field_kinds(unit.footprint)) setup.space_field_kinds[type_id(unit.id)] = kinds;
    for (const auto& unit : tables.units)
        for (const auto& ability : unit.abilities) {
            if (ability.spawned_object.empty() || ability.spawned_projectile_index >= tables.projectiles.size()) continue;
            const auto& projectile = tables.projectiles[ability.spawned_projectile_index];
            const auto& effect = projectile.heal.on_detonation ? projectile.heal.status_effect : projectile.invulnerability.status_effect;
            if (!effect.empty()) setup.status_particle_types[type_id(projectile.id)] = type_id(effect);
        }
    setup.perception.campaign_game = false; // SAE-01
    for (const auto& category : tables.categories) setup.content.categories.emplace(upper(category.name), category.value);
    for (const auto& property : tables.properties) setup.content.properties.emplace(upper(property.name), property.value);
    for (std::uint32_t index = 0; index < tables.priority_sets.size(); ++index)
        setup.content.priority_sets.emplace(upper(tables.priority_sets[index].id), index); // WTA-21
    for (const auto& projectile : tables.projectiles) {
        // WTA-34: the categories the engine's defensive ability queries test.
        std::uint32_t bits = 0;
        if (upper(projectile.category) == "MISSILE") bits = script::foc::ai_projectile_missile;
        else if (upper(projectile.category) == "ROCKET") bits = script::foc::ai_projectile_rocket;
        else if (upper(projectile.category) == "MPTL_ROCKET") bits = script::foc::ai_projectile_mptl_rocket;
        if (bits != 0) setup.content.projectile_categories.emplace(type_id(projectile.id), bits);
    }
    // FH-25: as the damage rules read the table (DG-12): a negative entry is 1, and the later of two equal rows counts.
    for (const auto& row : tables.constants.damage_to_armor)
        setup.content.armor_multipliers.insert_or_assign({upper(row.damage_type), upper(row.armor_type)},
            row.multiplier.raw() < 0 ? sim::math::Fixed::from_raw(sim::math::Fixed::scale) : row.multiplier);
    // PL-20: content.types is the type table in load order; a category team enumerates it in that
    // order, so equal weights pick the type the original lists first. Equal positions keep roster order.
    std::vector<const units::UnitType*> table;
    table.reserve(tables.units.size());
    for (const auto& unit : tables.units) table.push_back(&unit);
    std::stable_sort(table.begin(), table.end(), [](const auto* a, const auto* b) { return a->table_order < b->table_order; });
    for (const auto* row : table) {
        const auto& unit = *row;
        if (roster_disabled_types().contains(type_id(unit.id))) continue;
        script::foc::AiType type;
        type.type_id = type_id(unit.id);
        type.name = upper(unit.id);
        type.affiliations.emplace(); // WST-127: the authored list, comma or space separated
        for (std::size_t from = 0; from < unit.affiliation.size();) {
            const auto begin = unit.affiliation.find_first_not_of(", \t\r\n", from);
            if (begin == std::string::npos) break;
            const auto end = std::min(unit.affiliation.find_first_of(", \t\r\n", begin), unit.affiliation.size());
            type.affiliations->push_back(upper(std::string_view(unit.affiliation).substr(begin, end - begin)));
            from = end;
        }
        type.decoration = unit.decoration;
        type.lookup_only = tables.is_script_named(unit.id);
        type.lua_script = unit.lua_script;
        const auto scale = unit.scale_factor.value_or(sim::math::Fixed::from_integer(1).value());
        const auto bound = [&](sim::math::Vec3 point) {
            return sim::math::Vec3{sim::math::multiply(point.x, scale).value(),
                sim::math::multiply(point.y, scale).value(), sim::math::multiply(point.z, scale).value()};
        };
        // The unit frame turns model points by +90 degrees about Z (x, y, z) -> (-y, x, z) after scaling.
        for (const auto& [bone, point] : unit.bone_rests) {
            const auto placed = bound(point);
            type.bones.emplace_back(bone, sim::math::Vec3{sim::math::Fixed::from_raw(-placed.y.raw()), placed.x, placed.z});
        }
        if (unit.collision) type.proximity_bounds = std::array{bound(unit.collision->min), bound(unit.collision->max)};
        type.proximity_candidate = unit.living_projectile_collision;
        type.category_bits = unit.category_bits;
        type.property_bits = unit.property_bits;
        for (const auto& ability : unit.abilities) {
            if (roster_ability_reason(unit.id, ability.type).empty()) type.abilities.push_back(upper(ability.type));
        }
        type.projectile_types = unit.weapon ? 1U : 0U;
        // FH-25: the projectile types SWAP_WEAPONS switches between. Only a land type keeps its second one (WLAB-19).
        type.armor_type = upper(unit.armor_type);
        type.shield_armor_type = upper(unit.shield_armor_type);
        if (unit.weapon && unit.projectile_type_count > 1) {
            for (const auto index : {unit.weapon->projectile_index, unit.alternate_projectile_index}) {
                if (index >= tables.projectiles.size()) continue;
                const auto& projectile = tables.projectiles[index];
                type.switch_projectiles.push_back({projectile.damage.value_or(sim::math::Fixed{}), projectile.blast.damage,
                    projectile.damage_type.empty() ? std::string("DAMAGE_DEFAULT") : upper(projectile.damage_type),
                    projectile.does_shield_damage, projectile.does_hitpoint_damage});
            }
            if (type.switch_projectiles.size() < 2) type.switch_projectiles.clear(); // an unresolved name leaves nothing to compare
        }
        // WTA-34: the projectile types Get_All_Projectile_Types lists, hardpoints in order and then the object weapon.
        const auto projectile_id = [&](const units::Weapon& weapon) -> sim::tactical::TypeId {
            return weapon.projectile_index < tables.projectiles.size()
                ? type_id(tables.projectiles[weapon.projectile_index].id) : sim::tactical::TypeId{};
        };
        for (const auto& hardpoint : unit.hardpoints) {
            type.hardpoint_projectiles.push_back(hardpoint.weapon ? projectile_id(*hardpoint.weapon) : sim::tactical::TypeId{});
            type.hardpoint_ids.push_back(upper(hardpoint.id));
            type.hardpoint_meshes.push_back(upper(hardpoint.collision_mesh));
            type.hardpoint_destroyable.push_back(hardpoint.destroyable);
            type.hardpoint_health_types.push_back(hardpoint.targetable && hardpoint.destroyable
                ? hard_point_type_value(hardpoint.type) : std::int8_t{-1});
        }
        if (unit.weapon) type.object_projectile = projectile_id(*unit.weapon);
        type.point_defence_script = upper(unit.lua_script) == "OBJECTSCRIPT_POINTDEFENSE";
        type.corrupt_systems_script = upper(unit.lua_script) == "OBJECTSCRIPT_IG2000";
        // FH-13: the freestore holds ships that move and squadrons. Types a squadron lists, and in space types a company
        // lists (WGA-363), and stations do not enter it on their own, nor do ships without a locomotor (WAB-71 droids).
        // A ship that only flies with the fighter locomotor (a mod frigate, a lone hero) is an ordinary unit. A land
        // company's members stay: this host has no company object that could stand for them.
        const bool flies = unit.movement.max_speed.has_value() && unit.locomotion;
        const bool company = unit.ground_company_member && setup.domain != sim::tactical::BattleDomain::land;
        const bool lone = (unit.kind == units::UnitKind::ship || unit.kind == units::UnitKind::craft)
            && !unit.squadron_member && !company;
        type.locomotor = (lone && flies) || unit.kind == units::UnitKind::squadron;
        // A listed member has a locomotor too, though it stays out of the freestore.
        type.moves = type.locomotor || ((unit.kind == units::UnitKind::ship || unit.kind == units::UnitKind::craft) && flies);
        type.cancels_hyperspace = unit.cancels_hyperspace;
        type.star_base = unit.star_base;
        type.ground_structure = unit.ground_structure;
        type.dummy = unit.ai_dummy;
        type.selectable = unit.selectable;
        type.space_special_weapon = unit.planetary_weapon.has_value();
        type.targeting = unit.targeting;
        type.unit_ai = unit.unit_ai;
        type.community_property = unit.ai_community_property;
        if (!unit.constructed_type.empty()) type.constructed_type = type_id(unit.constructed_type);
        type.capture_point = unit.capture_point;
        type.spawns_squadrons = unit.spawner.has_value();
        type.build_pad = unit.build_pad;
        type.tactical_cost = unit.production.build_cost_multiplayer.value_or(sim::math::Fixed{});
        type.build_cost = unit.build_cost_credits;
        // #449 goal system and perception inputs.
        type.space_evaluator = unit.has_space_evaluator;
        type.initial_state_visible_under_fow = unit.initial_state_visible_under_fow;
        type.last_state_visible_under_fow = unit.last_state_visible_under_fow;
        // WNO-45: land keeps raw object fog; its LandBehavior lists are not read for this.
        type.never_fogged = setup.domain == sim::tactical::BattleDomain::space && unit.never_fogged;
        type.tech_level = unit.tech_level;
        type.base_level = unit.base_level;
        type.previous_base_levels = unit.previous_base_levels;
        type.upgrade_object = unit.production.upgrade_object;
        type.tactical_campaign_cost = unit.production.build_cost_campaign;
        if (unit.ai_combat_power) type.combat_power = lua(*unit.ai_combat_power);
        if (unit.targeting_max_attack_distance) type.max_attack_distance = lua(*unit.targeting_max_attack_distance);
        if (unit.targeting_min_attack_distance) type.min_attack_distance = lua(*unit.targeting_min_attack_distance);
        type.named_hero = unit.named_hero; // PE-39
        type.generic_hero = unit.generic_hero;
        type.special_weapon_in_space = unit.special_weapon_in_space;
        type.lobbing_superweapon = unit.lobbing_superweapon;
        // WTA-36: the hero the type builds; a company member keeps its own authored hero flag.
        // HA-03: the same unit type answers whether a plan treats the type as a hero candidate. The type has a script of its
        // own only with Execute_Script_On_Type (SOS-34); the name alone gives one to each live object.
        const auto candidate = [&](const units::UnitType& body, const bool hero) {
            type.hero_object_script = !body.lua_script.empty() && hero;
            type.special_weapon_object_script = !body.lua_script.empty() && body.special_weapon_in_space;
            type.hero_candidate = type.hero_object_script && body.script_on_type;
            type.special_weapon_candidate = type.special_weapon_object_script && body.script_on_type;
        };
        if (!unit.company_members.empty()) {
            const auto& member = unit.company_members.front();
            const auto* body = tables.find(member.type);
            type.hero = member.named_hero || (body != nullptr && body->special_weapon_in_space);
            if (body != nullptr) candidate(*body, member.named_hero || member.generic_hero);
        } else {
            const auto* body = unit.members.empty() || unit.members.front().craft_index >= tables.units.size()
                ? &unit : &tables.units[unit.members.front().craft_index];
            type.hero = body->named_hero || body->special_weapon_in_space;
            candidate(*body, body->named_hero || body->generic_hero);
        }
        if (unit.movement.max_speed) type.max_speed = lua(*unit.movement.max_speed);
        if (unit.footprint.custom_soft_radius) type.soft_radius = lua(*unit.footprint.custom_soft_radius);
        if (unit.fow_reveal_range) type.reveal_range = lua(*unit.fow_reveal_range);
        if (const auto box = placement_box(unit)) {
            // WTA-28: the planar half extents of the type's bounds (the PL-02 placement box).
            type.bounds_half_x = lua(sim::math::Fixed::from_raw((box->max_x.raw() - box->min_x.raw()) / 2));
            type.bounds_half_y = lua(sim::math::Fixed::from_raw((box->max_y.raw() - box->min_y.raw()) / 2));
        }
        type.squadron = unit.kind == units::UnitKind::squadron;
        type.craft = unit.squadron_member; // PL-11: category teams leave out squadron members only
        type.squadron_units = static_cast<std::uint32_t>(unit.members.size());
        if (type.squadron && !unit.team_type.empty() && !core::iequals(unit.team_type, "Team")) type.represented_type = type_id(unit.team_type);
        if (!unit.members.empty()) type.squadron_unit = type_id(unit.members.front().craft);
        // PL-13: a type with squadron units takes the union of its craft's categories and
        // properties and the sum of their combat power at load, in place of its own tags.
        // PG-08: the tactical metric scales only when the first authored craft creates teams.
        if (!unit.members.empty()) {
            type.category_bits = 0;
            type.property_bits = 0;
            type.combat_power = numeric_value{};
            for (const auto& member : unit.members) {
                if (member.craft_index >= tables.units.size()) continue;
                const auto& craft = tables.units[member.craft_index];
                type.category_bits |= craft.category_bits;
                type.property_bits |= craft.property_bits;
                if (craft.ai_combat_power) type.combat_power = type.combat_power + lua(*craft.ai_combat_power);
            }
            const auto first = unit.members.front().craft_index;
            if (first < tables.units.size() && tables.units[first].creates_team
                && unit.max_squad_size < unit.members.size()) {
                const auto team_power_scale = script::foc::ai::to_single(numeric_value(unit.max_squad_size)
                    / numeric_value(unit.members.size()));
                type.combat_power = script::foc::ai::to_single(type.combat_power * team_power_scale);
            }
        }
        // PG-02: each weapon hardpoint carries its projectile's share of the type's power (A-06).
        const auto projectile_of = [&](const units::Weapon& weapon) -> const units::Projectile* {
            return weapon.projectile_index < tables.projectiles.size() ? &tables.projectiles[weapon.projectile_index] : nullptr;
        };
        numeric_value share_total{};
        for (const auto& hardpoint : unit.hardpoints) {
            if (!hardpoint.weapon) continue;
            if (const auto* projectile = projectile_of(*hardpoint.weapon); projectile != nullptr && projectile->ai_combat_power) {
                share_total = share_total + lua(*projectile->ai_combat_power);
            }
        }
        for (std::uint32_t index = 0; index < unit.hardpoints.size(); ++index) {
            const auto& hardpoint = unit.hardpoints[index];
            if (!hardpoint.weapon) continue;
            const auto* projectile = projectile_of(*hardpoint.weapon);
            if (projectile != nullptr && projectile->damage) type.weapon_damage[index] = lua(*projectile->damage);
            if (!hardpoint.targetable) continue;
            script::foc::AiWeapon weapon;
            weapon.hardpoint = index;
            weapon.targetable = hardpoint.targetable;
            weapon.destroyable = hardpoint.destroyable;
            if (hardpoint.weapon->range) weapon.range = lua(*hardpoint.weapon->range);
            if (hardpoint.destroyable && hardpoint.attachment.position) {
                const auto placed = bound(*hardpoint.attachment.position);
                weapon.offset = sim::math::Vec3{sim::math::Fixed::from_raw(-placed.y.raw()), placed.x, placed.z};
            }
            if (projectile != nullptr && projectile->ai_combat_power && numeric_value{} < share_total) {
                weapon.combat_power = lua(*projectile->ai_combat_power) / share_total * type.combat_power;
            }
            type.weapons.push_back(weapon);
        }
        if (unit.weapon) {
            if (const auto* projectile = projectile_of(*unit.weapon); projectile != nullptr && projectile->damage) {
                type.weapon_damage[0xffffffffU] = lua(*projectile->damage);
            }
        }
        setup.content.types.push_back(std::move(type));
    }
    std::set<sim::tactical::TypeId> listed;
    setup.content.types.erase(std::remove_if(setup.content.types.begin(), setup.content.types.end(),
                                  [&](const auto& type) { return !listed.insert(type.type_id).second; }),
        setup.content.types.end());
    // GA-20, AG-12: where names share a type id, the level is that of the unit the battle selected, not of the catalog's first.
    if (setup.content.catalog_tech_levels && inputs.shared_id_tech_levels && !inputs.shared_id_tech_levels->empty()) {
        auto levels = *setup.content.catalog_tech_levels;
        for (const auto& type : setup.content.types) {
            const auto selected = inputs.shared_id_tech_levels->find(type.name);
            if (selected == inputs.shared_id_tech_levels->end()) continue;
            auto at = std::lower_bound(levels.begin(), levels.end(), type.type_id,
                [](const auto& entry, const sim::tactical::TypeId wanted) { return entry.first < wanted; });
            if (at != levels.end() && at->first == type.type_id) at = levels.erase(at);
            if (selected->second) levels.emplace(at, type.type_id, *selected->second);
        }
        setup.content.catalog_tech_levels = std::make_shared<const std::vector<std::pair<sim::tactical::TypeId, std::int32_t>>>(std::move(levels));
    }
    for (const auto& player : start.players) {
        script::foc::AiPlayer entry;
        entry.player = player.player.player_id;
        entry.faction = upper(player.faction);
        // MAT-09: a demo map's player runs the AI player type the map's start names, by editor index.
        const bool named = !player.ai_player_type.empty();
        entry.ai = (player.lobby && !player.human) || named;
        entry.human = player.lobby && player.human;
        entry.profile = entry.ai; // SOS-48: it stays when a human takes the side over
        entry.difficulty = entry.ai && player.lobby ? player.difficulty : sim::tactical::AiLevel::normal;
        for (const auto& faction : inputs.factions) {
            if (upper(faction.name) != entry.faction) continue;
            entry.neutral = faction.neutral;
            break;
        }
        entry.player_type = ai_player_type(inputs, player);
        setup.players.push_back(std::move(entry));
    }
    for (const auto& faction : inputs.factions) setup.faction_names.insert(upper(faction.name));
    setup.local_player = inputs.local_player;
    if (!setup.local_player) {
        const auto local = std::find_if(start.players.begin(), start.players.end(),
            [](const auto& player) { return player.lobby && player.human; });
        if (local != start.players.end()) setup.local_player = local->player.player_id;
    }
    // PG-01: the declared extents, centred on the origin (Coruscant: 13000 x 13000 from -6500).
    if (inputs.map_extents) {
        const numeric_value width = lua_float(inputs.map_extents->first);
        const numeric_value height = lua_float(inputs.map_extents->second);
        const numeric_value half(2);
        setup.bounds = script::foc::AiBounds{-(width / half), height / half, width / half, -(height / half)};
    }
    // GS-10a: the region targets cover the map's camera box; without one, the map box less 400 on each side in x and y,
    // the cube of 5000 standing in for a record without a map box (the same box as MV-51's move bounds).
    const auto corners = [](const std::array<std::uint32_t, 4>& bits) {
        return script::foc::AiBounds{lua_float(bits[0]), lua_float(bits[3]), lua_float(bits[2]), lua_float(bits[1])};
    };
    if (setup.bounds) {
        const auto camera = camera_box_bits(inputs.map_bounds);
        if (camera && !camera->inset) {
            setup.cell_bounds = corners(camera->corners);
        } else {
            const numeric_value edge(5000);
            const auto map = camera ? corners(camera->corners) : script::foc::AiBounds{-edge, edge, edge, -edge};
            const numeric_value margin(400);
            using script::foc::ai::to_single;
            setup.cell_bounds = script::foc::AiBounds{to_single(map.left + margin), to_single(map.top - margin),
                to_single(map.right - margin), to_single(map.bottom + margin)};
        }
    }
    return setup;
}

void prepare_departure_ai(script::foc::AiSetup& setup, const SkirmishStart& start, const StartInputs& inputs) {
    const auto human = [](const StartPlayer& player) { return player.lobby && player.human; };
    if (std::count_if(start.players.begin(), start.players.end(), human) < 3) return;
    for (const auto& player : start.players) {
        if (!human(player)) continue;
        const auto entry = std::find_if(setup.players.begin(), setup.players.end(),
            [&](const auto& row) { return row.player == player.player.player_id; });
        const auto faction = std::find_if(inputs.factions.begin(), inputs.factions.end(),
            [&](const auto& row) { return upper(row.name) == upper(player.faction); });
        if (entry == setup.players.end() || entry->ai || faction == inputs.factions.end() || faction->basic_ai.empty()) continue;
        entry->ai = true; entry->human = false; entry->player_type = faction->basic_ai;
        setup.departure_players.push_back(entry->player);
    }
    std::sort(setup.departure_players.begin(), setup.departure_players.end());
}

namespace {

// WLAI-41: a land company (a hero company too) is loaded as a company row, not as a unit row, so ai_setup leaves it out of the
// type registry. Production plan teams name companies and factories sell them, so each gets a row here, in the type table
// order of PL-20. As in the debug build, a company takes the union of its members' categories and property flags and, in a
// battle, the sum of their AI combat power, scaled by min(1, Max_Squad_Size / member count) when its first member creates a
// team (the same rule as a squadron's, PG-08). Its tech level is the catalog's; its hero identity is its first member's
// (WTA-36, HA-03).
void add_land_company_types(script::foc::AiSetup& setup, const std::vector<const units::UnitTables*>& sources) {
    const auto find = [&](const std::string& id) -> const units::UnitType* {
        for (const auto* tables : sources)
            if (const auto* row = tables->find(id)) return row;
        return nullptr;
    };
    std::map<sim::tactical::TypeId, std::uint64_t> order;
    for (const auto* tables : sources)
        for (const auto& unit : tables->units) {
            const auto [at, added] = order.emplace(type_id(unit.id), unit.table_order);
            if (!added) at->second = std::min(at->second, unit.table_order);
        }
    std::set<sim::tactical::TypeId> listed;
    for (const auto& type : setup.content.types) listed.insert(type.type_id);
    std::vector<std::pair<std::uint64_t, script::foc::AiType>> rows;
    for (const auto* tables : sources)
        for (const auto& company : tables->land_companies) {
            const auto id = type_id(company.id);
            if (roster_disabled_types().contains(id) || !listed.insert(id).second) continue;
            script::foc::AiType type;
            type.type_id = id;
            type.name = upper(company.id);
            if (const auto& levels = setup.content.catalog_tech_levels) {
                const auto at = std::lower_bound(levels->begin(), levels->end(), id,
                    [](const auto& entry, const sim::tactical::TypeId wanted) { return entry.first < wanted; });
                if (at != levels->end() && at->first == id && at->second > 0) type.tech_level = static_cast<std::uint32_t>(at->second);
            }
            type.tactical_cost = company.production.build_cost_multiplayer.value_or(sim::math::Fixed{});
            numeric_value power{};
            for (const auto& member : company.members) {
                const auto* body = find(member.type);
                if (body == nullptr) continue;
                type.category_bits |= body->category_bits;
                type.property_bits |= body->property_bits;
                if (body->ai_combat_power) power = power + lua(*body->ai_combat_power);
            }
            if (!company.members.empty() && company.members.front().create_team && company.max_squad_size
                && *company.max_squad_size < company.members.size()) {
                power = script::foc::ai::to_single(power * script::foc::ai::to_single(numeric_value(*company.max_squad_size)
                    / numeric_value(static_cast<std::uint32_t>(company.members.size()))));
            }
            type.combat_power = power;
            if (!company.members.empty()) {
                const auto& member = company.members.front();
                const auto* body = find(member.type);
                type.hero = member.named_hero || (body != nullptr && body->special_weapon_in_space);
                if (body != nullptr) {
                    type.hero_object_script = !body->lua_script.empty() && (member.named_hero || member.generic_hero);
                    type.special_weapon_object_script = !body->lua_script.empty() && body->special_weapon_in_space;
                    type.hero_candidate = type.hero_object_script && body->script_on_type;
                    type.special_weapon_candidate = type.special_weapon_object_script && body->script_on_type;
                }
            }
            rows.emplace_back(company.table_order, std::move(type));
        }
    if (rows.empty()) return;
    for (auto& type : setup.content.types) {
        const auto at = order.find(type.type_id);
        rows.emplace_back(at != order.end() ? at->second : std::numeric_limits<std::uint64_t>::max(), std::move(type));
    }
    // The registry rows first, so a company never passes a row of equal position.
    std::rotate(rows.begin(), rows.end() - static_cast<std::ptrdiff_t>(setup.content.types.size()), rows.end());
    std::stable_sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    setup.content.types.clear();
    for (auto& row : rows) setup.content.types.push_back(std::move(row.second));
}

} // namespace

script::foc::AiSetup land_ai_setup(const LandStart& land, const LandStartInputs& inputs, const units::UnitTables& tables) {
    // The map's build pads and the structures they construct are decoded apart from the faction forces' tables. The AI type
    // registry (what GameObject.Build and the type queries resolve against) must hold them, exactly as the land start's own
    // bindings do (merge_land_pad_types). ai_setup orders its types by the authored table order and drops duplicate ids, so the
    // append order of the pad rows and the worker count never reach the registry.
    units::UnitTables merged;
    const bool with_pads = !inputs.pad_tables.units.empty();
    if (with_pads) {
        merged = tables;
        merge_land_pad_types(merged, inputs.pad_tables);
    }
    auto setup = ai_setup(land.start, inputs.common, with_pads ? merged : tables);
    setup.domain = sim::tactical::BattleDomain::land;
    // PE-20a: the capture-control-points game type is the land skirmish whose win condition is control point domination.
    setup.perception.land_control_game = land.start.victory_condition == sim::tactical::VictoryCondition::control_point_domination;
    // PE-22a: the authored Additional_Population_Capacity the battle's reinforcement rules carry (LC-48).
    for (const auto& row : land.content.land.reinforcement.capacities) setup.content.population_capacities.emplace(row.type, row.value);
    // Companies before the map objects: a company that is its own object can also have a static row, and the first row of a type
    // stays (WLAI-41).
    add_land_company_types(setup, {with_pads ? &merged : &tables, &inputs.pad_tables});
    add_land_static_types(setup, {&(with_pads ? merged : tables), &inputs.static_tables}, land.content.land.reinforcement);
    // The playable land rectangle (WLEN-39), once a land start supplies the map box, is the box of the point clamp, the ambush
    // walk and the CELL regions; the threat grid lies over the land fog rectangle instead (PG-01). Left, top, right, bottom.
    if (land.content.land_terrain) {
        if (const auto bounds = land.content.land_terrain->playable_bounds()) {
            setup.bounds = script::foc::AiBounds{lua(bounds->min_x), lua(bounds->max_y), lua(bounds->max_x), lua(bounds->min_y)};
        }
    }
    setup.cell_bounds.reset();
    // WLAI-04: every object whose type has Has_Land_Evaluator is a goal target, whichever table the land start bound it from.
    for (const auto* list : {&tables, &inputs.pad_tables, &inputs.static_tables}) {
        for (const auto& unit : list->units)
            if (unit.has_land_evaluator) setup.land_evaluator_types.push_back(type_id(unit.id));
        for (const auto& row : list->land_static_objects)
            if (row.has_land_evaluator) setup.land_evaluator_types.push_back(type_id(row.id));
    }
    std::sort(setup.land_evaluator_types.begin(), setup.land_evaluator_types.end());
    setup.land_evaluator_types.erase(std::unique(setup.land_evaluator_types.begin(), setup.land_evaluator_types.end()),
        setup.land_evaluator_types.end());
    // WLAI-05: the map's hint zones over its land cells; a zone without a decoded centre stands at the origin.
    if (land.content.land_terrain) {
        const auto& terrain = *land.content.land_terrain;
        std::vector<script::foc::AiZone> zones;
        zones.reserve(inputs.map.ai_zones.size());
        for (const auto& authored : inputs.map.ai_zones) {
            script::foc::AiZone zone;
            zone.name = authored.name;
            if (const auto bits = assets::ai_zone_centre_bits(authored)) {
                zone.x = lua_float((*bits)[0]);
                zone.y = lua_float((*bits)[1]);
            }
            zone.cells = authored.cells;
            zones.push_back(std::move(zone));
        }
        setup.land_zones = script::foc::make_land_zones(std::move(zones), terrain.spacing(), terrain.width(), terrain.height());
    }
    return setup;
}

std::string ai_player_type(const StartInputs& inputs, const StartPlayer& player) {
    const bool named = !player.ai_player_type.empty();
    if (!((player.lobby && !player.human) || named)) return {};
    // WSS-35, AI-11: every lobby AI uses its faction's authored Basic_AI; a demo map's named type applies
    // only when the player's faction is known, as before the difficulty plumbing.
    const std::string faction_name = upper(player.faction);
    for (const auto& faction : inputs.factions)
        if (upper(faction.name) == faction_name) return named ? player.ai_player_type : faction.basic_ai;
    return {};
}

std::shared_ptr<const script::foc::AiDifficultyTable> load_difficulty_table(const vfs::Vfs& files) {
    std::map<std::string, std::string, std::less<>> xml;
    std::vector<std::string> paths;
    constexpr std::string_view prefix = "data/xml/ai/players/";
    auto entries = files.enumerate(prefix, ".xml");
    if (!entries) return nullptr;
    for (const auto& entry : entries.value())
        if (entry.canonical_path.find('/', prefix.size()) == std::string::npos) paths.push_back(entry.canonical_path);
    paths.emplace_back("data/xml/difficultyadjustments.xml");
    for (const std::string& path : paths) {
        auto bytes = files.open(path);
        if (!bytes) {
            if (path == "data/xml/difficultyadjustments.xml") return nullptr;
            continue;
        }
        std::string text(bytes.value().size(), '\0');
        std::transform(bytes.value().begin(), bytes.value().end(), text.begin(),
            [](std::byte value) { return static_cast<char>(value); });
        xml.emplace(path, std::move(text));
    }
    auto table = script::foc::AiDifficultyTable::load(xml);
    if (!table) return nullptr;
    return std::make_shared<const script::foc::AiDifficultyTable>(std::move(table).value());
}

script::foc::AiDifficultyAdjustment player_difficulty(const StartInputs& inputs, const StartPlayer& player) {
    if (!inputs.difficulty || !player.lobby) return {};
    const std::string type = ai_player_type(inputs, player);
    if (type.empty()) return {};
    return inputs.difficulty->resolve(type, player.difficulty);
}

core::Result<std::optional<sim::tactical::DifficultyScale>> player_difficulty_scale(
    const StartInputs& inputs, const StartPlayer& player) {
    using Result = core::Result<std::optional<sim::tactical::DifficultyScale>>;
    // The level's own entry decides: a Normal entry that is neutral (stock) binds no scale below, and a mod's Normal entry that
    // is not neutral applies like any other level's (#8171).
    if (!player.lobby || player.human) return Result::success(std::nullopt);
    const script::foc::AiDifficultyAdjustment adjustment = player_difficulty(inputs, player);
    auto health = script::numeric::to_fixed(adjustment.health);
    auto shield = script::numeric::to_fixed(adjustment.shield);
    auto damage = script::numeric::to_fixed(adjustment.damage);
    if (!health) return Result::failure(health.error());
    if (!shield) return Result::failure(shield.error());
    if (!damage) return Result::failure(damage.error());
    const sim::tactical::DifficultyScale neutral{};
    sim::tactical::DifficultyScale scale{player.player.player_id, health.value(), shield.value(), damage.value()};
    if (scale.health == neutral.health && scale.shield == neutral.shield && scale.damage == neutral.damage)
        return Result::success(std::nullopt);
    return Result::success(scale);
}

core::Result<void> bind_difficulty(SessionContent& content, const SkirmishStart& start, const StartInputs& inputs) {
    std::vector<sim::tactical::DifficultyScale> scales;
    for (const StartPlayer& player : start.players) {
        auto scale = player_difficulty_scale(inputs, player);
        if (!scale) return core::Result<void>::failure(scale.error());
        if (scale.value()) scales.push_back(*scale.value());
    }
    std::sort(scales.begin(), scales.end(),
        [](const auto& left, const auto& right) { return left.player < right.player; });
    content.durability.difficulty = std::move(scales);
    return core::Result<void>::success();
}

core::Result<void> enable_goal_system(const vfs::Vfs& files, script::foc::AiSetup& setup) {
    // AI-16: these are engine-defined directories, not content filenames.
    std::vector<std::string> paths;
    for (const auto directory : {"players", "templates", "goalfunctions", "goals", "perceptualequations"}) {
        const std::string prefix = std::string("data/xml/ai/") + directory + "/";
        auto entries = files.enumerate(prefix, ".xml");
        if (!entries) return core::Result<void>::failure(entries.error());
        for (const auto& entry : entries.value()) {
            if (entry.canonical_path.find('/', prefix.size()) == std::string::npos) paths.push_back(entry.canonical_path);
        }
    }
    for (const auto& path : script::foc::required_xml(setup.domain))
        if (!path.starts_with("data/xml/ai/")) paths.push_back(path);
    std::map<std::string, std::string, std::less<>> xml;
    for (const std::string& path : paths) {
        auto bytes = files.open(path);
        if (!bytes) return core::Result<void>::failure(bytes.error());
        std::string text(bytes.value().size(), '\0');
        std::transform(bytes.value().begin(), bytes.value().end(), text.begin(),
            [](std::byte value) { return static_cast<char>(value); });
        xml.emplace(path, std::move(text));
    }
    setup.xml = std::move(xml);
    return core::Result<void>::success();
}

namespace {
// Owner rule 2026-12-08: a freestore the authored controller names that no mounted file holds is a script that cannot
// load, which retail reports and goes on without. It is the one required root a mod's own data can leave absent, so it is
// optional here exactly as an absent object root is; prepare_session then reports it and the player has no freestore.
std::set<std::string> optional_freestore_roots(const script::foc::AiSetup& setup) {
    std::set<std::string> roots;
    for (const auto& player : setup.players)
        if (player.ai) roots.insert(script::foc::freestore_module(setup, player));
    return roots;
}
} // namespace

core::Result<script::ScriptModules> ai_modules(
    const vfs::Vfs& files, const script::foc::AiSetup& setup, const bool plans,
    std::vector<core::Diagnostic>* const load_notes) {
    using ModulesResult = core::Result<script::ScriptModules>;
    script::ScriptModules modules;
    auto paths = script::foc::required_modules(setup);
    const auto object_roots = script::foc::object_script_modules(setup);
    const auto strict_roots = script::foc::required_modules(setup, false);
    const auto optional_freestores = optional_freestore_roots(setup);
    if (plans) {
        const auto list = script::foc::plan_library_modules();
        paths.insert(paths.end(), list.begin(), list.end());
    }
    // L-03a / ML-34: freeze the mounted logical script corpus before creating
    // instances. Unused chunks are not executed or compiled. Existing host
    // quotas also bound this admission policy; require never opens native files.
    std::set<std::string> admitted;
    for (const auto& path : paths) admitted.insert(upper(path));
    for (const auto extension : {".lua", ".lc"}) {
        auto entries = files.enumerate("data/scripts/", extension);
        if (!entries) return ModulesResult::failure(entries.error());
        for (const auto& entry : entries.value())
            if (admitted.insert(upper(entry.canonical_path)).second) paths.push_back(entry.canonical_path);
    }
    const script::authoritative::Quotas quotas;
    std::uint64_t total_bytes{};
    for (const std::string& path : paths) {
        if (modules.contains(path)) continue;
        auto entry = files.stat(path);
        if (!entry && entry.error().code == vfs::diagnostic_codes::not_found
            && ((object_roots.contains(path) && std::find(strict_roots.begin(), strict_roots.end(), path) == strict_roots.end())
                || optional_freestores.contains(path))) continue;
        if (!entry) return ModulesResult::failure(entry.error());
        if (modules.size() >= quotas.identities || entry.value().size > quotas.memory_bytes - total_bytes) {
            core::Diagnostic diagnostic;
            diagnostic.code = std::string(script::authoritative::codes::module_rejected);
            diagnostic.message = "mounted script inventory exceeds the host admission quota at " + path;
            return ModulesResult::failure(std::move(diagnostic));
        }
        auto script = script::read_script(files, path);
        if (!script) return ModulesResult::failure(script.error());
        total_bytes += static_cast<std::uint64_t>(script.value().size());
        modules.emplace(path, std::move(script).value());
    }
    if (load_notes) {
        auto notes = script::foc::object_script_load_notes(setup, modules);
        load_notes->insert(load_notes->end(), std::make_move_iterator(notes.begin()), std::make_move_iterator(notes.end()));
    }
    return ModulesResult::success(std::move(modules));
}

core::Result<script::ScriptModules> select_ai_modules(
    const script::ScriptModules& cached, const script::foc::AiSetup& setup, const bool plans,
    std::vector<core::Diagnostic>* const load_notes) {
    using Result = core::Result<script::ScriptModules>;
    auto paths = script::foc::required_modules(setup);
    const auto object_roots = script::foc::object_script_modules(setup);
    const auto strict_roots = script::foc::required_modules(setup, false);
    const auto optional_freestores = optional_freestore_roots(setup);
    if (plans) {
        const auto list = script::foc::plan_library_modules();
        paths.insert(paths.end(), list.begin(), list.end());
    }
    for (const auto& path : paths) {
        const auto canonical = script::authoritative::ModuleManifest::normalise(path);
        const auto found = std::find_if(cached.begin(), cached.end(), [&](const auto& entry) {
            return script::authoritative::ModuleManifest::normalise(entry.first) == canonical;
        });
        if (found == cached.end()) {
            if (canonical && ((object_roots.contains(path)
                    && std::find(strict_roots.begin(), strict_roots.end(), path) == strict_roots.end())
                || optional_freestores.contains(path))) continue;
            core::Diagnostic diagnostic;
            diagnostic.code = std::string(script::authoritative::codes::module_rejected);
            diagnostic.message = "required module is not in the prepared cache: " + path;
            return Result::failure(std::move(diagnostic));
        }
    }
    // A producer can append a previously optional root using another spelling
    // of its logical path. Preserve one copy of identical winning bytes; never
    // choose between conflicting aliases by case-sensitive map order.
    script::ScriptModules selected;
    std::map<std::string, std::string> spellings;
    for (const auto& [path, bytes] : cached) {
        const auto canonical = script::authoritative::ModuleManifest::normalise(path);
        if (!canonical) {
            core::Diagnostic diagnostic;
            diagnostic.code = std::string(script::authoritative::codes::module_rejected);
            diagnostic.message = "invalid cached module path: " + path;
            return Result::failure(std::move(diagnostic));
        }
        const auto [found, added] = spellings.emplace(*canonical, path);
        if (!added) {
            if (selected.at(found->second) != bytes) {
                core::Diagnostic diagnostic;
                diagnostic.code = std::string(script::authoritative::codes::module_rejected);
                diagnostic.message = "conflicting cached module bytes: " + *canonical;
                return Result::failure(std::move(diagnostic));
            }
            continue;
        }
        selected.emplace(path, bytes);
    }
    // Keep dependencies, including dynamically constructed require names.
    if (load_notes) {
        auto notes = script::foc::object_script_load_notes(setup, selected);
        load_notes->insert(load_notes->end(), std::make_move_iterator(notes.begin()), std::make_move_iterator(notes.end()));
    }
    return Result::success(std::move(selected));
}

} // namespace eawr::skirmish
