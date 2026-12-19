#include "eawr/skirmish/land_start.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/skirmish/land_content.hpp"
#include "eawr/skirmish/land_fog.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/data/ui/text_database.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "eawr/sim/math/trig.hpp"
#include "eawr/units/content_selection.hpp"
#include "eawr/core/load_note.hpp"
#include "eawr/core/load_profile.hpp"
#include "skirmish_internal.hpp"
#include "setup_workers.hpp"
#include "eawr/skirmish/setup_facts.hpp"

#include <algorithm>
#include <charconv>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <thread>
#include <set>

namespace eawr::skirmish {
namespace {
core::Diagnostic invalid(std::string text) { return detail::error(diagnostic_codes::fixture, std::move(text)); }
// LC-70: both behaviors and relevance come from the effective authored type.
bool land_base_component_relevant(const units::LandStaticObject& row) {
    return (row.victory_relevant || row.land_victory_relevant)
        && std::any_of(row.behaviors.begin(), row.behaviors.end(), [](const auto& behavior) {
            return detail::iequals(behavior, "DUMMY_LAND_BASE_LEVEL_COMPONENT");
        });
}
// LC-70/71: the selected condition and the resolved objective types are only
// known after the land start replaces the shared builder's station list.
sim::IdentityDomain land_victory_identity(const sim::tactical::VictoryRules& rules) {
    std::string bytes = std::to_string(static_cast<unsigned>(rules.condition)) + ":" + std::to_string(rules.countdown_frames);
    const auto list = [&](const auto& values) {
        bytes += '|';
        for (const auto value : values) bytes += std::to_string(value) + ',';
    };
    list(rules.starbase_types);
    list(rules.relevant_types);
    list(rules.contenders);
    list(rules.humans);
    list(rules.controlled_players);
    list(rules.installed_players);
    return sim::identity_domain("land-victory", bytes);
}
std::string prefix(std::uint32_t team) {
    return "Team_" + std::string(team < 10 ? "0" : "") + std::to_string(team) + "_";
}
std::optional<std::uint32_t> spawn_team(std::string_view name) {
    constexpr std::string_view suffix = "_Spawn_Point_Marker";
    if (!name.starts_with("Team_") || !name.ends_with(suffix) || name.size() <= 5 + suffix.size()) return {};
    const auto digits = name.substr(5, name.size() - 5 - suffix.size());
    std::uint32_t team{};
    const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), team);
    if (parsed.ec != std::errc{} || parsed.ptr != digits.data() + digits.size()) return {};
    return team;
}

// LC-44..52: the GameConstants rows land reinforcement reads. A missing row keeps the value the stock file authors and says so
// in the start notes; a malformed row is an error.
core::Result<void> read_reinforcement_constants(const data::XmlNode& root, sim::tactical::LandReinforcementRules& rules,
    std::vector<std::string>& notes) {
    namespace math = sim::math;
    const auto read = [&](const std::string_view tag) -> const data::XmlNode* {
        const data::XmlNode* found = nullptr;
        for (const auto& child : root.children) if (detail::iequals(child.name, tag)) found = &child;
        if (found != nullptr) data::tag_trace::used(*found);
        return found;
    };
    const auto note_absent = [&](const std::string_view tag) {
        notes.push_back("GameConstants " + std::string(tag) + " is absent; the stock value is used");
    };
    const auto parse = [&](const data::XmlNode* node, const std::string_view tag, const math::Fixed fallback) -> core::Result<math::Fixed> {
        if (node == nullptr) return core::Result<math::Fixed>::success(fallback);
        const auto text = detail::trim(node->raw_text);
        if (detail::iequals(text, "true") || detail::iequals(text, "yes")) return core::Result<math::Fixed>::success(math::Fixed::from_raw(math::Fixed::scale));
        if (detail::iequals(text, "false") || detail::iequals(text, "no")) return core::Result<math::Fixed>::success(math::Fixed{});
        const auto parsed = detail::number(text);
        if (!parsed) return core::Result<math::Fixed>::failure(invalid("GameConstants " + std::string(tag) + " is not a number"));
        return core::Result<math::Fixed>::success(*parsed);
    };
    const auto whole = [&](const math::Fixed number) { return number.trunc_to_integer(); };
    const auto stock = [](const std::int64_t amount) { return math::Fixed::from_raw(amount * math::Fixed::scale); };
    // xml-fallback: Use_Reinforcement_Points
    const auto* points_node = read("Use_Reinforcement_Points");
    if (points_node == nullptr) note_absent("Use_Reinforcement_Points");
    auto use_points = parse(points_node, "Use_Reinforcement_Points", stock(1));
    const auto* maximum_node = read("Max_Ground_Forces_On_Planet");
    if (maximum_node == nullptr) note_absent("Max_Ground_Forces_On_Planet");
    // xml-fallback: Max_Ground_Forces_On_Planet
    auto maximum = parse(maximum_node, "Max_Ground_Forces_On_Planet", stock(10));
    // xml-fallback: Allow_Reinforcement_Percentage_Normalized
    const auto* allow_node = read("Allow_Reinforcement_Percentage_Normalized");
    if (allow_node == nullptr) note_absent("Allow_Reinforcement_Percentage_Normalized");
    auto allow = parse(allow_node, "Allow_Reinforcement_Percentage_Normalized", stock(0));
    const auto* delay_node = read("Skirmish_Reinforcement_Delay_Frames");
    if (delay_node == nullptr) note_absent("Skirmish_Reinforcement_Delay_Frames");
    // xml-fallback: Skirmish_Reinforcement_Delay_Frames
    auto delay = parse(delay_node, "Skirmish_Reinforcement_Delay_Frames", stock(90));
    const auto* countdown_node = read("Land_Capture_Allowed_Countdown_Seconds");
    if (countdown_node == nullptr) note_absent("Land_Capture_Allowed_Countdown_Seconds");
    // xml-fallback: Land_Capture_Allowed_Countdown_Seconds
    auto countdown = parse(countdown_node, "Land_Capture_Allowed_Countdown_Seconds", stock(30));
    for (const auto* checked : {&use_points, &maximum, &allow, &delay, &countdown}) if (!*checked) return core::Result<void>::failure(checked->error());
    if (whole(maximum.value()) < 0 || whole(delay.value()) < 0 || countdown.value().raw() < 0 || allow.value().raw() < 0)
        return core::Result<void>::failure(invalid("a land reinforcement constant is negative"));
    rules.use_points = use_points.value().raw() != 0;
    rules.max_ground_forces = static_cast<std::uint32_t>(whole(maximum.value()));
    rules.allow_fraction = allow.value();
    rules.delay_frames = static_cast<std::uint32_t>(whole(delay.value()));
    // LC-52: seconds x logical FPS + 0.5, truncated.
    rules.capture_countdown_frames = static_cast<std::uint32_t>((countdown.value().raw() * sim::tactical::logical_frames_per_second
        + math::Fixed::scale / 2) / math::Fixed::scale);
    return core::Result<void>::success();
}

// WLPA-64: intersect a vertical segment against model collision triangles, both faces.
// The triangle range is the only collision storage dependency at this boundary.
core::Result<bool> vertical_hit(std::span<const std::array<sim::math::Vec3, 3>> triangles,
    sim::math::Fixed x, sim::math::Fixed y) {
    namespace math = sim::math;
    using math::Fixed;
    for (const auto& triangle : triangles) {
        Fixed ax, ay, bx, by, px, py, a, b, determinant, u, v, z, dz;
        if (!math::try_subtract(triangle[1].x, triangle[0].x, ax)
            || !math::try_subtract(triangle[1].y, triangle[0].y, ay)
            || !math::try_subtract(triangle[2].x, triangle[0].x, bx)
            || !math::try_subtract(triangle[2].y, triangle[0].y, by)
            || !math::try_subtract(x, triangle[0].x, px) || !math::try_subtract(y, triangle[0].y, py)
            || !math::try_multiply(ax, by, a) || !math::try_multiply(ay, bx, b)
            || !math::try_subtract(a, b, determinant))
            return core::Result<bool>::failure(invalid("static collision determinant overflow"));
        if (determinant == Fixed{}) continue;
        if (!math::try_multiply(px, by, a) || !math::try_multiply(py, bx, b)
            || !math::try_subtract(a, b, u) || !math::try_divide(u, determinant, u)
            || !math::try_multiply(ax, py, a) || !math::try_multiply(ay, px, b)
            || !math::try_subtract(a, b, v) || !math::try_divide(v, determinant, v)
            || !math::try_add(u, v, a))
            return core::Result<bool>::failure(invalid("static collision barycentric overflow"));
        if (u < Fixed{} || v < Fixed{} || a > Fixed::from_raw(Fixed::scale)) continue;
        if (!math::try_subtract(triangle[1].z, triangle[0].z, dz) || !math::try_multiply(dz, u, a)
            || !math::try_subtract(triangle[2].z, triangle[0].z, dz) || !math::try_multiply(dz, v, b)
            || !math::try_add(triangle[0].z, a, z) || !math::try_add(z, b, z))
            return core::Result<bool>::failure(invalid("static collision height overflow"));
        if (z >= Fixed::from_raw(-1000 * Fixed::scale) && z <= Fixed::from_raw(1000 * Fixed::scale))
            return core::Result<bool>::success(true);
    }
    return core::Result<bool>::success(false);
}

core::Result<sim::tactical::LandOccupation> raster_static(const StartUnit& unit,
    const LandStaticBinding& binding, const sim::tactical::LandTerrain& terrain) {
    using namespace sim::tactical;
    using Result = core::Result<LandOccupation>;
    const auto fail = [&](const char* reason) {
        core::Diagnostic error; error.code = units::diagnostic_codes::motion;
        error.message = unit.type + " " + reason; return Result::failure(std::move(error));
    };
    LandOccupation result; result.object = unit.state.entity_id;
    result.primary_passability = binding.primary_passability;
    result.secondary_passability = binding.secondary_passability;
    if (binding.width <= Fixed{} || binding.height <= Fixed{} || (binding.fine_tune && !binding.model_present))
        return Result::success(std::move(result));
    if (binding.fine_tune && unit.dropped_orientation_degrees)
        return fail("gated: refined static roll/pitch transform is unresolved");
    if (terrain.water() && terrain.water()->mode && (!binding.water_bit || !binding.z_extent))
        return fail("gated: unverified-static-water-bit/z-extent");
    const auto turn = sim::math::divide(unit.yaw_degrees, Fixed::from_raw(360 * Fixed::scale));
    if (!turn) return fail("static yaw is outside range");
    const auto rotation = sim::math::sin_cos_turn(turn.value());
    std::vector<std::array<sim::math::Vec3, 3>> triangles;
    if (binding.fine_tune) {
        const auto transform = sim::math::to_matrix(unit.state.rotation, unit.state.position);
        if (!transform) return fail("static collision transform overflow");
        for (const auto& mesh : binding.collision_meshes) for (const auto& triangle : mesh.triangles) {
            std::array<sim::math::Vec3, 3> world;
            for (std::size_t corner = 0; corner < world.size(); ++corner) {
                sim::math::Vec3 scaled;
                if (!sim::math::try_multiply(triangle[corner].x, binding.scale_factor, scaled.x)
                    || !sim::math::try_multiply(triangle[corner].y, binding.scale_factor, scaled.y)
                    || !sim::math::try_multiply(triangle[corner].z, binding.scale_factor, scaled.z))
                    return fail("static collision scale overflow");
                const auto placed = sim::math::transform_point(transform.value(), scaled);
                if (!placed) return fail("static collision transform overflow");
                world[corner] = placed.value();
            }
            triangles.push_back(world);
        }
    }
    constexpr auto pitch = 10 * Fixed::scale; // WLPA-07/10 local raster step.
    constexpr auto endpoint = 1; // WLPA-65: strictly below the far endpoint.
    const auto columns = static_cast<std::uint64_t>((binding.width.raw() - endpoint) / pitch + 1);
    const auto rows = static_cast<std::uint64_t>((binding.height.raw() - endpoint) / pitch + 1);
    // Remake allocation/work guard: no one obstacle may raster more samples than
    // four complete terrain planes. This is not an authored-data value clamp.
    const auto budget = static_cast<std::uint64_t>(terrain.width()) * terrain.height() * 4;
    if (columns > budget || rows > budget / columns) return fail("static raster exceeds terrain work budget");
    for (std::uint64_t row = 0; row < rows; ++row) for (std::uint64_t column = 0; column < columns; ++column) {
        Fixed x, y, a, b, world_x, world_y;
        if (!sim::math::try_add(binding.x_offset, Fixed::from_raw(static_cast<std::int64_t>(column) * pitch), x)
            || !sim::math::try_add(binding.y_offset, Fixed::from_raw(static_cast<std::int64_t>(row) * pitch), y)
            || !sim::math::try_multiply(x, rotation.cosine, a) || !sim::math::try_multiply(y, rotation.sine, b)
            || !sim::math::try_subtract(a, b, world_x) || !sim::math::try_add(world_x, unit.state.position.x, world_x)
            || !sim::math::try_multiply(x, rotation.sine, a) || !sim::math::try_multiply(y, rotation.cosine, b)
            || !sim::math::try_add(a, b, world_y) || !sim::math::try_add(world_y, unit.state.position.y, world_y))
            return fail("static raster coordinate overflow");
        if (binding.fine_tune) {
            const auto hit = vertical_hit(triangles, world_x, world_y);
            if (!hit) return fail("static collision query overflow");
            if (!hit.value()) continue;
        }
        const auto cx = land_cell_of(world_x, terrain.spacing(), terrain.width());
        const auto cy = land_cell_of(world_y, terrain.spacing(), terrain.height());
        if (!cx || !cy) continue;
        const auto cell = *cy * terrain.width() + *cx;
        if (terrain.water() && terrain.water()->mode && (terrain.passability()[cell] & binding.water_bit)) {
            Fixed water, top;
            const auto ground = terrain.height_at(world_x, world_y);
            if (!ground || !sim::math::try_add(terrain.water()->height, Fixed::from_raw(5 * Fixed::scale), water)
                || !sim::math::try_add(*ground, *binding.z_extent, top)) return fail("static water height overflow");
            if (water > top) continue; // WLPA-09; equality contributes.
        }
        result.primary_cells.push_back(cell);
        if (binding.secondary_passability) result.secondary_cells.push_back(cell);
    }
    const auto unique = [](auto& cells) { std::sort(cells.begin(), cells.end()); cells.erase(std::unique(cells.begin(), cells.end()), cells.end()); };
    unique(result.primary_cells); unique(result.secondary_cells);
    return Result::success(std::move(result));
}
}

std::vector<sim::tactical::SensorProfile> land_static_sensor_table(const std::vector<units::LandStaticObject>& rows,
    const std::span<const sim::tactical::TypeId> session_types) {
    std::map<sim::tactical::TypeId, sim::tactical::SensorProfile> profiles;
    for (const auto& row : rows) {
        if (!row.fog.reveal && !row.fog.multisample && !row.hide_when_fogged) continue;
        const auto id = type_id(row.id);
        if (std::find(session_types.begin(), session_types.end(), id) == session_types.end()) continue;
        sim::tactical::SensorProfile profile;
        profile.type_id = id;
        profile.hide_when_fogged = row.hide_when_fogged;
        profile.reveals = row.fog.reveal;
        profile.reveal_range = row.fog.reveal ? row.fog.range.value_or(sim::math::Fixed{}) : sim::math::Fixed{};
        profile.dense_multiplier = row.fog.dense_multiplier;
        profile.multisample = row.fog.multisample;
        profile.box_offset = {row.fog.box_x_offset, row.fog.box_y_offset};
        // The same box rules as a unit row (below): the fog box from the hard extents and the model box; the flash circle
        // from the model box when one was read (an obstacle with a model), else the stock 10 (no model path) of V-19.
        const auto scale = row.scale_factor.value_or(sim::math::Fixed::from_raw(sim::math::Fixed::scale));
        // LC-89: as a unit row: a positive authored hard extent, else the model's collision half extent, times the scale; a
        // box exists with a model or with both hard extents authored.
        const auto positive = [](const std::optional<sim::math::Fixed>& value) { return value && value->raw() > 0; };
        if (row.collision_half_x || (positive(row.fog.custom_hard_x) && positive(row.fog.custom_hard_y))) {
            const auto extent = [&](const std::optional<sim::math::Fixed>& custom, const std::optional<sim::math::Fixed>& model) {
                return sim::math::multiply(positive(custom) ? *custom : model.value_or(sim::math::Fixed{}), scale).value();
            };
            profile.half_extents = {extent(row.fog.custom_hard_x, row.collision_half_x),
                extent(row.fog.custom_hard_y, row.collision_half_y)};
        }
        if (row.collision_bounds) {
            const auto midpoint = [](const sim::math::Fixed low, const sim::math::Fixed high) {
                return sim::math::Fixed::from_raw(low.raw() / 2 + high.raw() / 2);
            };
            const auto half = [](const sim::math::Fixed low, const sim::math::Fixed high) {
                return sim::math::Fixed::from_raw(high.raw() / 2 - low.raw() / 2);
            };
            profile.flash_offset = {midpoint(row.collision_bounds->min.x, row.collision_bounds->max.x),
                midpoint(row.collision_bounds->min.y, row.collision_bounds->max.y), sim::math::Fixed{}};
            profile.flash_radius = std::max(half(row.collision_bounds->min.x, row.collision_bounds->max.x),
                half(row.collision_bounds->min.y, row.collision_bounds->max.y));
        } else {
            profile.flash_radius = sim::math::Fixed::from_raw((row.model_path.empty() ? 10 : 1) * sim::math::Fixed::scale);
        }
        profiles.emplace(id, profile);
    }
    std::vector<sim::tactical::SensorProfile> sensors;
    for (const auto& [id, profile] : profiles) { static_cast<void>(id); sensors.push_back(profile); }
    return sensors;
}

void merge_land_pad_types(units::UnitTables& tables, const units::UnitTables& pads) {
    // A type row indexes the projectile and targeting-priority tables of the load that produced it, so a row copied into other
    // tables must be re-indexed: a projectile or set the target tables already hold (by id) is reused, any other is appended.
    std::map<std::uint32_t, std::uint32_t> unit_remap, projectile_remap, priority_remap;
    std::vector<std::uint32_t> added_units, copied_spawners;
    const auto translate = [](std::uint32_t& index, const std::map<std::uint32_t, std::uint32_t>& mapping) {
        if (index == units::no_index) return;
        const auto found = mapping.find(index);
        index = found == mapping.end() ? units::no_index : found->second;
    };
    const auto place = [&](const auto& source, auto& target, std::map<std::uint32_t, std::uint32_t>& mapping, const std::uint32_t index) {
        if (index == units::no_index || index >= source.size() || mapping.contains(index)) return;
        auto position = std::find_if(target.begin(), target.end(), [&](const auto& row) { return core::iequals(row.id, source[index].id); });
        if (position == target.end()) { target.push_back(source[index]); position = target.end() - 1; }
        mapping.emplace(index, static_cast<std::uint32_t>(position - target.begin()));
    };
    // Assign every target index before translating rows: references can point forward, backward, or to a reused type.
    for (std::uint32_t i = 0; i < pads.units.size(); ++i) {
        const auto position = std::find_if(tables.units.begin(), tables.units.end(),
            [&](const units::UnitType& seen) { return core::iequals(seen.id, pads.units[i].id); });
        const auto target = static_cast<std::uint32_t>(position - tables.units.begin());
        unit_remap.emplace(i, target);
        if (position == tables.units.end()) {
            tables.units.push_back(pads.units[i]);
            added_units.push_back(target);
        } else if (!pads.units[i].lua_script.empty()) {
            // A placed type may already have been decoded with the faction tables.
            position->lua_script = pads.units[i].lua_script;
            position->capture_point = pads.units[i].capture_point;
            position->spawner = pads.units[i].spawner;
        } else continue;
        if (pads.units[i].spawner) copied_spawners.push_back(target);
    }
    for (const auto unit_index : added_units) {
        auto& row = tables.units[unit_index];
        const auto projectile = [&](std::uint32_t& slot) { place(pads.projectiles, tables.projectiles, projectile_remap, slot); translate(slot, projectile_remap); };
        if (row.weapon) { projectile(row.weapon->projectile_index); projectile(row.weapon->charged_projectile_index); }
        for (auto& hardpoint : row.hardpoints)
            if (hardpoint.weapon) { projectile(hardpoint.weapon->projectile_index); projectile(hardpoint.weapon->charged_projectile_index); }
        if (row.cluster_bomb) projectile(row.cluster_bomb->projectile_index);
        for (auto* abilities : {&row.abilities, &row.team_abilities})
            for (auto& ability : *abilities) { projectile(ability.projectile_index); projectile(ability.spawned_projectile_index); }
        for (auto& death_index : row.death_projectile_indices) projectile(death_index);
        projectile(row.retreat_self_destruct_index);
        projectile(row.alternate_projectile_index);
        place(pads.priority_sets, tables.priority_sets, priority_remap, row.targeting_priority_set_index);
        translate(row.targeting_priority_set_index, priority_remap);
        for (auto& member : row.members) translate(member.craft_index, unit_remap);
        for (auto& survivor : row.destruction_survivors) translate(survivor.type_index, unit_remap); // DS-10
    }
    // A reused scripted body also received pad-local indices. Its other profiles
    // already refer to the faction tables and must not be translated a second time.
    for (const auto index : copied_spawners) {
        auto& spawner = *tables.units[index].spawner;
        for (auto* entries : {&spawner.starting, &spawner.reserves})
            for (auto& entry : *entries) translate(entry.squadron_index, unit_remap);
        for (std::size_t tier = 0; tier < spawner.campaign_starting.size(); ++tier)
            for (auto* entries : {&spawner.campaign_starting[tier], &spawner.campaign_reserves[tier]})
                for (auto& entry : *entries) translate(entry.squadron_index, unit_remap);
    }
    // #6993: the companies a structure's menu offers are decoded with the pad types. A company the tables already hold stays as it is;
    // the others follow in the pads' order, with the unresolved rows that name them or their members and team type (a refused
    // authored value must refuse the company here as it does for a selected one).
    for (const auto& company : pads.land_companies) {
        if (std::any_of(tables.land_companies.begin(), tables.land_companies.end(),
                [&](const units::LandCompany& row) { return core::iequals(row.id, company.id); })) continue;
        tables.land_companies.push_back(company);
        const auto owned = [&](const std::string& owner) {
            return core::iequals(owner, company.id) || (!company.team_type.empty() && core::iequals(owner, company.team_type))
                || std::any_of(company.members.begin(), company.members.end(),
                    [&](const units::LandCompanyMember& member) { return core::iequals(owner, member.type); });
        };
        for (const auto& row : pads.unresolved)
            if (owned(row.owner) && std::find(tables.unresolved.begin(), tables.unresolved.end(), row) == tables.unresolved.end())
                tables.unresolved.push_back(row);
    }
}

void merge_land_pad_rules(sim::tactical::EconomyRules& land, sim::tactical::EconomyRules&& builder) {
    land.pads = std::move(builder.pads);
    land.menus = std::move(builder.menus);
    land.pad_sales = std::move(builder.pad_sales);
    land.income = std::move(builder.income);
    land.max_queue = builder.max_queue;
    land.pay_as_you_go = builder.pay_as_you_go;
    land.upgrades = std::move(builder.upgrades);
    // Keep normalization's disabled offers out of the land profile index too.
    std::erase_if(land.upgrades, [&](const auto& row) { return builder.disabled_types.contains(row.type); });
}

namespace {
// LR4-05 / WPR-51: a decoded type need not be present in the session. A refused
// company, an unarmed turret or a body without shields cannot justify a charge.
void bind_land_research(LandStart& result) {
    using namespace sim::tactical;
    auto& rules = result.content.economy;
    if (rules.upgrades.empty()) return;
    std::set<TypeId> bodies, moving_members, moving_teams;
    for (const auto& unit : result.start.setup.units) bodies.insert(unit.type_id);
    // Include future deployments, but never a decoded company refused by the
    // adapter. A command wrapper has no hull or weapon of its own (LC-01/05).
    for (const auto& binding : result.content.land.companies) {
        const auto& company = binding.company;
        const bool formation = company.team_type_authored && !company.direct_object
            && detail::iequals(company.team_locomotor, "LAND_TEAM_CONTAINER_LOCOMOTOR")
            && binding.effective_team_max_speed && binding.effective_team_max_speed->raw() > 0
            && (!binding.effective_team_type_max_speed || binding.effective_team_type_max_speed->raw() > 0);
        for (std::size_t i = 0; i < binding.members.size(); ++i) {
            const auto& member = binding.members[i];
            bodies.insert(member.type);
            if (member.locomotion.maximum_speed.raw() <= 0) continue;
            const auto* health = result.content.durability.find(member.type);
            if (!health || health->max_hull.raw() <= 0) continue;
            moving_members.insert(member.type);
            if (formation && i < company.members.size() && company.members[i].create_team)
                moving_teams.insert(binding.type);
        }
    }
    for (const auto& child : rules.pads.construction) bodies.insert(child.constructed);
    for (auto& profile : rules.upgrades) for (auto& bonus : profile.bonuses) {
        const bool speed = bonus.percentages[5].raw() != 0;
        auto other = bonus.percentages;
        other[5] = {};
        std::erase_if(bonus.applicable, [&](const TypeId id) {
            if (speed && other == CombatBonuses{} && moving_teams.contains(id)) return false;
            if (speed && !moving_members.contains(id)) return true;
            if (!bodies.contains(id)) return true;
            const auto* health = result.content.durability.find(id);
            if (!health || health->max_hull.raw() <= 0) return true;
            if (bonus.percentages[2].raw() && (!health->powered || health->max_energy.raw() <= 0)) return true;
            if (bonus.percentages[3].raw() && health->max_shields.raw() <= 0) return true;
            if (bonus.percentages[1].raw()) {
                const auto* shooter = result.content.combat.find(id);
                if (!shooter || std::none_of(shooter->weapons.begin(), shooter->weapons.end(), [](const auto& weapon) {
                        return weapon.shot && weapon.shot->damage.raw() > 0 && weapon.range.raw() > 0;
                    })) return true;
            }
            return false;
        });
    }
    for (auto& menu : rules.menus) for (auto& option : menu.options) {
        if (option.kind != BuildKind::upgrade || !option.available) continue;
        const auto* profile = rules.upgrade(option.type);
        if (!profile || std::any_of(profile->bonuses.begin(), profile->bonuses.end(), [&](const auto& bonus) {
                // The holder's own type is excluded by the shared bonus service.
                return std::none_of(bonus.applicable.begin(), bonus.applicable.end(),
                    [&](const TypeId id) { return id != menu.station; });
            })) {
            option.available = false;
            option.disabled_reason = "This battle has no eligible target for this research.";
        } else if (profile->removes_previous && !profile->increments_tech && profile->income_modifiers.empty()) {
            const auto* previous = rules.upgrade(profile->removes_previous);
            if (previous && previous->bonuses == profile->bonuses
                && std::find(option.requirements.prerequisites.begin(), option.requirements.prerequisites.end(),
                    previous->type) != option.requirements.prerequisites.end()) {
                option.available = false;
                option.disabled_reason = "This level adds no benefit to the eligible targets in this battle.";
            }
        }
    }
}

// The one reader. `identity` null: the start's own read, exactly as before (the data identity is read inside the start
// inputs, after the map, and every index is built for this map alone). Non-null: the setup list's many-map read.
core::Result<LandStartInputs> read_land_start_inputs_impl(const Fixture& fixture, const vfs::Vfs& filesystem,
    const data::Catalog& catalog, const units::UnitTables& tables, const DataIdentity* identity,
    CampaignStartInputsCache& cache);
} // namespace

core::Result<LandStartInputs> read_land_start_inputs(const Fixture& fixture, const vfs::Vfs& filesystem,
    const data::Catalog& catalog, const units::UnitTables& tables) {
    CampaignStartInputsCache cache;
    return read_land_start_inputs_impl(fixture, filesystem, catalog, tables, nullptr, cache);
}

core::Result<LandStartInputs> read_land_start_inputs(const Fixture& fixture, const vfs::Vfs& filesystem,
    const data::Catalog& catalog, const units::UnitTables& tables, const DataIdentity& identity,
    CampaignStartInputsCache& cache) {
    return read_land_start_inputs_impl(fixture, filesystem, catalog, tables, &identity, cache);
}

namespace {
// LC-45: a completed structure need not have a production menu. Read just these fields
// from its decoded variant chain without making it a placed object or retaining the catalog.
void read_pad_preventions(LandStartInputs& inputs, const data::Catalog& catalog) {
    const units::ContentTypeSelection selection(inputs.pad_tables);
    std::set<sim::tactical::TypeId> seen;
    for (const auto& site : inputs.pad_tables.units) {
        if (!site.under_construction || site.constructed_type.empty() || !selection.keeps(site)) continue;
        const auto* final = selection.find(site.constructed_type);
        if (!final || final->under_construction || !seen.insert(type_id(final->id)).second) continue;
        std::vector<const data::Definition*> layers;
        for (const auto& id : final->variant_chain) layers.push_back(catalog.find(id, data::Category::game_object));
        const auto* node = data::retail::single(layers, "Reinforcement_Prevention_Radius");
        if (!node) continue;
        // Same strict Q24 decimal and optional float suffix as the static loader's Object::fixed.
        auto text = core::trim(node->raw_text);
        if (text.size() > 1 && (text.back() == 'f' || text.back() == 'F')) text.pop_back();
        const auto radius = Fixed::from_decimal(text);
        if (!radius || radius.value().raw() <= 0) continue;
        const auto powered = [&](std::string_view tag) {
            const auto* behavior = data::retail::single(layers, tag);
            if (!behavior) return false;
            for (const auto& name : detail::tokens(behavior->raw_text))
                if (detail::iequals(name, "ENERGY_POOL")) return true;
            return false;
        };
        if (!powered("Behavior") && !powered("LandBehavior"))
            inputs.pad_prevention_radii.emplace(type_id(final->id), radius.value());
    }
}

core::Result<LandStartInputs> read_land_start_inputs_impl(const Fixture& fixture, const vfs::Vfs& filesystem,
    const data::Catalog& catalog, const units::UnitTables& tables, const DataIdentity* identity,
    CampaignStartInputsCache& cache) {
    using Result = core::Result<LandStartInputs>;
    LandStartInputs result;
    // The object-type index resolves every game object of the catalog: build it once per caller, not once per map.
    const auto own_types = cache.object_types ? assets::ObjectTypeCatalog{} : assets::object_type_catalog(catalog);
    auto map = assets::load_map(filesystem, fixture.map, cache.object_types ? *cache.object_types : own_types);
    if (!map) return Result::failure(map.error());
    if (map.value().kind != assets::MapKind::land) return Result::failure(invalid("land start requires a land map"));
    result.map = std::move(map).value();
    auto common = identity ? read_start_inputs(fixture, filesystem, catalog, tables, *identity, cache)
                           : read_start_inputs(fixture, filesystem, catalog, tables);
    if (!common) return Result::failure(common.error());
    result.common = std::move(common).value();
    {
        auto constants = data::load_document(filesystem, "data/xml/gameconstants.xml");
        if (!constants) return Result::failure(constants.error());
        data::tag_trace::document(constants.value().root);
        std::vector<std::string> ignored;
        if (auto read = read_reinforcement_constants(constants.value().root, result.reinforcement_constants, ignored); !read)
            return Result::failure(read.error());
    }
    std::set<std::string> seen;
    std::vector<std::string> static_types;
    const auto add = [&](const std::string& name) {
        if (!name.empty() && seen.insert(core::to_lower(name)).second) static_types.push_back(name);
    };
    for (const auto& placement : result.common.placements) {
        if (!placement.marker || placement.reinforcement_point) add(placement.type);
        for (const auto& candidate : placement.marker_for) add(candidate.type);
    }
    // Reuse the ALO decoder; the sidecar owns fixed geometry after this cache is released.
    std::map<std::string, assets::Model> models;
    const auto model = [&](std::string_view path) -> const assets::Model* {
        const auto key = std::string(path);
        if (const auto found = models.find(key); found != models.end()) return &found->second;
        auto loaded = assets::load_model(filesystem, path);
        if (!loaded) return nullptr;
        return &models.emplace(key, std::move(loaded).value()).first->second;
    };
    result.static_tables = units::load_land_static_tables(catalog, static_types, model);
    // LE-LOADER: the build pads among them (TACTICAL_BUILD_OBJECTS in the behaviour lists) are decoded as land types, so the pad,
    // its menu, the construction children and the constructed structures reach the economy and the bindings.
    {
        units::LoadInput pads;
        pads.domain = sim::tactical::BattleDomain::land; pads.catalog = &catalog; pads.filesystem = &filesystem; pads.model = model;
        // SOS-01: scripted map objects also need the land body's health and behaviour rows.
        for (const auto& row : result.static_tables.land_static_objects) {
            if (!row.lua_script.empty()) pads.obstacles.push_back(row.id);
            if (!row.lua_script.empty() || std::any_of(row.behaviors.begin(), row.behaviors.end(),
                    [](const std::string& behavior) { return detail::iequals(behavior, "TACTICAL_BUILD_OBJECTS"); }))
                pads.types.push_back(row.id);
        }
        if (!pads.types.empty()) {
            auto decoded = units::load_unit_tables(pads);
            if (!decoded) return Result::failure(decoded.error());
            result.pad_tables = std::move(decoded).value();
            read_pad_preventions(result, catalog);
            // Completed children can be present at startup only when the match's pre-built option is on (the effective match,
            // as at the start build below; Fixture::pre_built_base is the space path's flag) and only for the factions of the
            // lobby, so their static victory and reveal inputs are loaded only then (the same gate as the child itself).
            if (fixture.match.value_or(result.common.match_defaults).pre_built_base)
              for (const auto& pad : result.pad_tables.units) if (pad.build_pad && pad.respects_prebuilt_base)
                for (const auto& group : pad.production.buildable) if (group.types.size() == 1
                    && std::any_of(fixture.slots.begin(), fixture.slots.end(),
                        [&](const auto& slot) { return detail::iequals(group.faction, slot.faction); })) {
                    const auto* choice = result.pad_tables.find(group.types.front());
                    if (choice) add(choice->under_construction ? choice->constructed_type : choice->id);
                }
            result.static_tables = units::load_land_static_tables(catalog, static_types, model);
        }
    }
    for (const auto& slot : fixture.slots) {
        if (std::any_of(result.factions.begin(), result.factions.end(), [&](const auto& f) {
            return detail::iequals(f.faction, slot.faction); })) continue;
        auto faction = catalog.resolve(slot.faction, data::Category::faction);
        if (!faction) return Result::failure(faction.error());
        LandFactionStart row;
        row.faction = slot.faction;
        row.forces_authored = false;
        if (const auto* value = faction.value().value("Land_Skirmish_AI_Default_Forces")) {
            data::tag_trace::used(value->value);
            row.forces = detail::tokens(value->value.raw_text);
            row.forces_authored = true;
        }
        const auto* cap = faction.value().value("Land_Skirmish_Unit_Cap_By_Player_Count");
        if (!cap) return Result::failure(invalid("missing land company cap curve for " + slot.faction));
        data::tag_trace::used(cap->value);
        auto curve = sim::galactic::parse_income_curve(cap->value.raw_text, true);
        if (!curve) return Result::failure(curve.error());
        if (curve.value().size() < 2) return Result::failure(invalid("land company cap needs a curve"));
        row.company_cap_duplicate_x = std::adjacent_find(curve.value().begin(), curve.value().end(),
            [](const auto& a, const auto& b) { return a.x == b.x; }) != curve.value().end();
        row.company_cap = std::move(curve).value();
        result.factions.push_back(std::move(row));
    }
    return Result::success(std::move(result));
}
} // namespace

std::vector<std::string> land_vehicle_start_forces(std::string_view faction) {
    // Stock vehicle companies per playable faction. Their members move independently (LC-81).
    if (detail::iequals(faction, "Rebel")) return {"Rebel_Light_Tank_Brigade", "Rebel_Heavy_Tank_Brigade"};
    if (detail::iequals(faction, "Empire")) return {"Imperial_Armor_Group", "Imperial_Anti_Infantry_Brigade"};
    if (detail::iequals(faction, "Underworld")) return {"MZ8_Pulse_Cannon_Tank_Company", "MAL_Rocket_Vehicle_Company"};
    return {};
}

bool is_land_vehicle_company(const units::LandCompany& company) noexcept {
    if (company.members.empty() || company.locomotion.size() != company.members.size()) return false;
    // LC-81 only supplies the generic team when a created member requests a team.
    // Every possible first survivor must move independently in the no-team case.
    if (company.team_locomotor.empty()) {
        if (company.direct_object || company.team_type_authored || !company.team_type.empty()) return false;
        if (!std::all_of(company.members.begin(), company.members.end(), [](const auto& member) {
            return !member.create_team && member.kind == units::LandObjectKind::vehicle
                && detail::iequals(member.locomotor, "WALK_LOCOMOTOR");
        })) return false;
    } else if (!detail::iequals(company.team_locomotor, "TEAM_LOCOMOTOR")) return false;
    return std::all_of(company.locomotion.begin(), company.locomotion.end(), [](const units::LandLocomotionData& row) {
        return row.collision_class == units::LandCollisionGroup::vehicle
            || row.collision_class == units::LandCollisionGroup::large_vehicle
            || row.collision_class == units::LandCollisionGroup::giant_vehicle;
    });
}

void set_land_vehicles_only(LandStartInputs& inputs, bool enabled) {
    inputs.human_vehicles_only = enabled;
    for (auto& faction : inputs.factions)
        faction.vehicle_forces = enabled ? land_vehicle_start_forces(faction.faction) : std::vector<std::string>{};
}

core::Result<std::vector<SetupMap>> land_setup_maps(const vfs::Vfs& filesystem,
    const data::Catalog& catalog, SetupMapQuery query) {
    return land_setup_maps(filesystem, catalog, std::move(query), std::thread::hardware_concurrency());
}

core::Result<std::vector<SetupMap>> land_setup_maps(const vfs::Vfs& filesystem,
    const data::Catalog& catalog, SetupMapQuery query, const unsigned requested_workers) {
    return land_setup_maps(filesystem, catalog, std::move(query), requested_workers, nullptr);
}

namespace {
// The fields of a land entry that the map's header gives.
SetupMap named_land_entry(const std::string& path, const assets::Map& header,
    const core::Result<data::ui::TextDatabase>& texts) {
    SetupMap entry;
    entry.path = path; entry.name = header.display_name_key.value_or(path);
    if (header.display_name_key && !header.display_name_key->empty()) {
        const auto* text = texts ? texts.value().find(*header.display_name_key) : nullptr;
        if (text) entry.name = data::ui::to_utf8(text->value);
    }
    entry.display_name = entry.name; entry.metadata = header.lobby; entry.context_name = header.context_name;
    entry.domain = sim::tactical::BattleDomain::land;
    return entry;
}

// The finished entry of one decoded land map: its teams from the authored spawn markers, or why it cannot be played.
SetupMap build_land_entry(const vfs::Vfs& filesystem, const data::Catalog& catalog, const std::string& path,
    const assets::Map& map, const core::Result<DataIdentity>& identity, const core::Result<data::ui::TextDatabase>& texts,
    CampaignStartInputsCache& cache) {
    const units::UnitTables empty;
    Fixture fixture; fixture.map = path;
    auto inputs = identity ? read_land_start_inputs(fixture, filesystem, catalog, empty, identity.value(), cache)
                           : core::Result<LandStartInputs>::failure(identity.error());
    auto entry = named_land_entry(path, map, texts);
    if (!inputs) entry.unavailable = inputs.error().message;
    else {
        std::map<std::uint32_t, std::uint32_t> spawns;
        for (const auto& p : inputs.value().common.placements)
            if (p.marker && p.position && p.orientation_degrees)
                if (const auto team = spawn_team(p.type)) ++spawns[*team];
        for (const auto& [team, count] : spawns) {
            SetupTeam side{team, {}, count};
            for (const auto& faction : inputs.value().common.factions)
                if (faction.playable) side.factions.push_back(faction.name);
            entry.teams.push_back(std::move(side));
        }
        if (entry.teams.size() < 2) entry.unavailable = "Land map needs two authored spawn teams.";
    }
    return entry;
}

// The one list. `headers_only` (#10946) lists a map without a stored entry from its header instead of decoding it.
core::Result<std::vector<SetupMap>> list_land_maps(const vfs::Vfs& filesystem, const data::Catalog& catalog,
    SetupMapQuery query, const unsigned requested_workers, SetupMapFactsStore* const facts, const bool headers_only) {
    using Result = core::Result<std::vector<SetupMap>>;
    query.kind = assets::MapKind::land;
    auto records = filesystem.enumerate("data/art/maps/", ".ted");
    if (!records) return Result::failure(records.error());
    auto custom = filesystem.enumerate("data/custommaps/", ".ted");
    if (!custom) return Result::failure(custom.error());
    records.value().insert(records.value().end(), custom.value().begin(), custom.value().end());
    // One object-type index (it resolves every game object of the catalog), one data identity and one language text
    // database for the whole list: every map below reads against the same mounted view. They are built by the first map
    // that is not served from the facts store, so a list served entirely from the store builds none of them.
    std::once_flag shared_once, texts_once;
    std::optional<assets::ObjectTypeCatalog> shared_types;
    std::optional<core::Result<DataIdentity>> shared_identity;
    std::optional<decltype(data::ui::load_language_text_database(filesystem, "ENGLISH"))> shared_texts;
    const auto ensure_shared = [&] {
        std::call_once(shared_once, [&] {
            shared_types.emplace(assets::object_type_catalog(catalog));
            shared_identity.emplace(read_data_identity(filesystem));
            std::call_once(texts_once, [&] { shared_texts.emplace(data::ui::load_language_text_database(filesystem, "ENGLISH")); });
        });
    };
    constexpr std::uint64_t header_prefix_bytes = 64U * 1024U;
    // Each worker thread owns one start-facts cache (the map-independent facts are read once per thread, not per map).
    std::mutex caches_mutex;
    std::map<std::thread::id, CampaignStartInputsCache> caches;
    const auto cache_of_this_thread = [&]() -> CampaignStartInputsCache& {
        const std::lock_guard lock(caches_mutex);
        auto [slot, inserted] = caches.try_emplace(std::this_thread::get_id());
        if (inserted) slot->second.object_types = &*shared_types;
        return slot->second;
    };
    // The decode runs on workers: each record owns its output slot and the entries are merged in record order, so the
    // list is the one a serial pass gives.
    std::vector<std::optional<SetupMap>> candidates(records.value().size());
    const std::string facts_context = facts ? setup_facts_context(filesystem, catalog, setup_facts_land_kind) : std::string{};
    const auto errors = detail::run_setup_map_workers(candidates.size(), requested_workers, [&](const std::size_t index) {
        const auto& record = records.value()[index];
        // load_map's allocation guard comes before any open: a TED over the limit is skipped without reading it.
        if (record.size > 512U * 1024U * 1024U) return;
        const auto stamp = facts ? setup_facts_stamp(filesystem, record) : std::nullopt;
        const auto remember_header = [&](const assets::Map& header) {
            if (stamp) facts->put(setup_facts_header_kind, {}, record.canonical_path, *stamp, encode_setup_header_facts(header));
        };
        // The map's authored header: from the store, or read (the prefix first, as the space list does) and stored.
        std::optional<assets::Map> stored_header;
        if (stamp) {
            if (const auto body = facts->lookup(setup_facts_header_kind, {}, record.canonical_path, *stamp))
                stored_header = decode_setup_header_facts(*body);
        }
        std::optional<core::Result<std::vector<std::byte>>> bytes;
        std::optional<assets::Map> read_header;
        if (stored_header) {
            if (!setup_map_eligible(*stored_header, query)) return;
        } else {
            // The setup list's rule (#5197): a map the picker rejects costs one small read of its header prefix, not a
            // whole decode. A header that does not fit the prefix, or any prefix failure, takes the whole-map path.
            if (!query.read_whole_headers && record.size > header_prefix_bytes) {
                if (auto prefix = filesystem.open_prefix(record.canonical_path, header_prefix_bytes)) {
                    core::load_profile::count(core::load_profile::Counter::map_list_read_bytes, prefix.value().size());
                    auto prefix_source = assets::source_from(record);
                    prefix_source.stored_size = 0;
                    auto header = assets::load_map_header(prefix.value(), std::move(prefix_source));
                    if (header && !setup_map_eligible(header.value(), query)) {
                        remember_header(header.value());
                        return;
                    }
                    // The header list needs nothing past the header, eligible or not.
                    if (header && headers_only) {
                        remember_header(header.value());
                        read_header = std::move(header).value();
                    }
                }
            }
            if (!read_header) {
                bytes = filesystem.open(record.canonical_path);
                if (!*bytes) return;
                core::load_profile::count(core::load_profile::Counter::map_list_read_bytes, bytes->value().size());
                auto header = assets::load_map_header(bytes->value(), assets::source_from(record));
                if (!header) return;
                remember_header(header.value());
                if (!setup_map_eligible(header.value(), query)) return;
                read_header = std::move(header).value();
            }
        }
        // A finished entry from the store: nothing of the map is opened or decoded.
        if (stamp && !facts_context.empty()) {
            if (const auto body = facts->lookup(setup_facts_land_kind, facts_context, record.canonical_path, *stamp)) {
                if (auto stored = decode_setup_entry(*body); stored && stored->path == record.canonical_path
                    && stored->domain == sim::tactical::BattleDomain::land) {
                    candidates[index] = std::move(*stored);
                    return;
                }
            }
        }
        if (headers_only) {
            bytes.reset();
            std::call_once(texts_once, [&] { shared_texts.emplace(data::ui::load_language_text_database(filesystem, "ENGLISH")); });
            auto entry = named_land_entry(record.canonical_path, stored_header ? *stored_header : *read_header, *shared_texts);
            entry.pending = true;
            candidates[index] = std::move(entry);
            return;
        }
        ensure_shared();
        const auto& types = *shared_types;
        const auto& identity = *shared_identity;
        const auto& texts = *shared_texts;
        if (!bytes) {
            bytes = filesystem.open(record.canonical_path);
            if (!*bytes) return;
        }
        auto map = assets::load_map(bytes->value(), assets::source_from(record), types);
        if (!map || !setup_map_eligible(map.value(), query)) return;
        auto entry = build_land_entry(filesystem, catalog, record.canonical_path, map.value(), identity, texts,
            cache_of_this_thread());
        if (stamp && !facts_context.empty())
            facts->put(setup_facts_land_kind, facts_context, record.canonical_path, *stamp, encode_setup_entry(entry));
        candidates[index] = std::move(entry);
    });
    if (facts) facts->flush();
    // A worker that threw: the first failing record in record order is the error (as a serial pass would have thrown).
    for (std::size_t index = 0; index < errors.size(); ++index) {
        if (!errors[index]) continue;
        try { std::rethrow_exception(errors[index]); }
        catch (const std::exception& error) {
            return Result::failure(invalid("Could not prepare land map " + records.value()[index].canonical_path + ": " + error.what()));
        } catch (...) {
            return Result::failure(invalid("Could not prepare land map " + records.value()[index].canonical_path + ": unknown worker exception"));
        }
    }
    std::vector<SetupMap> result;
    for (auto& candidate : candidates) if (candidate) result.push_back(std::move(*candidate));
    std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) { return a.path < b.path; });
    return Result::success(std::move(result));
}
} // namespace

core::Result<std::vector<SetupMap>> land_setup_maps(const vfs::Vfs& filesystem,
    const data::Catalog& catalog, SetupMapQuery query, const unsigned requested_workers, SetupMapFactsStore* const facts) {
    return list_land_maps(filesystem, catalog, std::move(query), requested_workers, facts, false);
}

core::Result<std::vector<SetupMap>> land_setup_map_headers(const vfs::Vfs& filesystem,
    const data::Catalog& catalog, SetupMapQuery query, const unsigned requested_workers, SetupMapFactsStore* const facts) {
    return list_land_maps(filesystem, catalog, std::move(query), requested_workers, facts, true);
}

namespace {
// What one-map reads share for a mounted view. No decoded map is kept: only the indexes and the finished entries.
struct LandResolver final : SetupMapResolver {
    std::shared_ptr<const vfs::Vfs> filesystem;
    std::shared_ptr<const data::Catalog> catalog;
    std::shared_ptr<SetupMapFactsStore> facts;
    std::optional<assets::ObjectTypeCatalog> types;
    std::optional<core::Result<DataIdentity>> identity;
    std::optional<core::Result<data::ui::TextDatabase>> texts;
    std::optional<std::string> context;
    CampaignStartInputsCache cache;
    std::map<std::string, SetupMap> done;

    SetupMap read(const SetupMap& listed) {
        const auto refused = [&](const std::string& why) {
            auto entry = listed;
            entry.pending = false;
            entry.unavailable = why;
            return entry;
        };
        auto record = filesystem->stat(listed.path);
        if (!record) return refused(record.error().message);
        if (record.value().size > 512U * 1024U * 1024U) return refused("TED exceeds 512 MiB safety limit");
        const auto stamp = facts ? setup_facts_stamp(*filesystem, record.value()) : std::nullopt;
        if (facts && !context) context = setup_facts_context(*filesystem, *catalog, setup_facts_land_kind);
        const bool stored_kind = stamp && context && !context->empty();
        if (stored_kind) {
            if (const auto body = facts->lookup(setup_facts_land_kind, *context, listed.path, *stamp))
                if (auto stored = decode_setup_entry(*body); stored && stored->path == listed.path
                    && stored->domain == sim::tactical::BattleDomain::land) return std::move(*stored);
        }
        if (!types) {
            types.emplace(assets::object_type_catalog(*catalog));
            identity.emplace(read_data_identity(*filesystem));
            texts.emplace(data::ui::load_language_text_database(*filesystem, "ENGLISH"));
            cache.object_types = &*types;
        }
        auto bytes = filesystem->open(listed.path);
        if (!bytes) return refused(bytes.error().message);
        auto map = assets::load_map(bytes.value(), assets::source_from(record.value()), *types);
        if (!map) return refused(map.error().message);
        auto entry = build_land_entry(*filesystem, *catalog, listed.path, map.value(), *identity, *texts, cache);
        if (stored_kind) {
            facts->put(setup_facts_land_kind, *context, listed.path, *stamp, encode_setup_entry(entry));
            facts->flush();
        }
        return entry;
    }

    void resolve(SetupMap& map) override {
        if (!map.pending) return;
        auto found = done.find(map.path);
        if (found == done.end()) {
            SetupMap entry;
            try {
                entry = read(map);
            } catch (const std::exception& error) {
                entry = map;
                entry.pending = false;
                entry.unavailable = error.what();
            }
            found = done.emplace(map.path, std::move(entry)).first;
        }
        map = found->second;
    }
};
} // namespace

std::shared_ptr<SetupMapResolver> land_setup_resolver(std::shared_ptr<const vfs::Vfs> filesystem,
    std::shared_ptr<const data::Catalog> catalog, std::shared_ptr<SetupMapFactsStore> facts) {
    auto state = std::make_shared<LandResolver>();
    state->filesystem = std::move(filesystem);
    state->catalog = std::move(catalog);
    state->facts = std::move(facts);
    return state;
}

core::Result<std::vector<SetupMap>> setup_domain_maps(const vfs::Vfs& filesystem, const data::Catalog& catalog,
    const SetupMapQuery& query, const bool land, std::string* const land_failure, SetupMapFactsStore* const facts) {
    auto maps = setup_maps(filesystem, catalog, query, std::thread::hardware_concurrency(), facts);
    if (!land || !maps || query.kind != assets::MapKind::space) return maps;
    auto lands = land_setup_map_headers(filesystem, catalog, query, std::thread::hardware_concurrency(), facts);
    if (!lands) {
        if (land_failure) *land_failure = "EAWR land setup maps: " + core::format_diagnostic(lands.error());
        return maps;
    }
    auto result = std::move(maps).value();
    result.insert(result.end(), std::make_move_iterator(lands.value().begin()), std::make_move_iterator(lands.value().end()));
    return core::Result<std::vector<SetupMap>>::success(std::move(result));
}

core::Result<LandStart> build_land_start(const Fixture& fixture, const LandStartInputs& inputs,
    const LandStartBindings& bindings) {
    using Result = core::Result<LandStart>;
    using namespace sim::tactical;
    if (inputs.map.kind != assets::MapKind::land || !inputs.common.tables
        || inputs.common.tables->domain != BattleDomain::land || fixture.placed)
        return Result::failure(invalid("land start needs a land map, tables and lobby"));
    if (fixture.slots.size() < 2 || fixture.slots.size() > sim::max_match_seats)
        return Result::failure(invalid("land start needs two to nine occupied slots"));
    if (auto valid = validate_setup_slots(fixture.slots, inputs.map.lobby, false); !valid)
        return Result::failure(valid.error());
    // Land keeps the lobby teams even on legacy maps. Victory and Quit need an opposing lobby player.
    if (std::all_of(fixture.slots.begin(), fixture.slots.end(),
            [&](const auto& slot) { return slot.team == fixture.slots.front().team; }))
        return Result::failure(invalid("Choose at least two different teams."));
    if (std::all_of(bindings.identity.begin(), bindings.identity.end(), [](auto byte) { return byte == 0; }))
        return Result::failure(invalid("land content bindings require an identity"));
    // Reuse WLEN-53 ownership exactly. Empty selected forces suppress every space-only force path.
    auto land_fixture = fixture;
    // MP_Default_Pre_Built_Base is a copied match option; land uses its authored value,
    // not Fixture's legacy space preset. An explicit match can override it.
    land_fixture.match = fixture.match.value_or(inputs.common.match_defaults);
    if (land_fixture.match->max_tech < 1)
        return Result::failure(detail::error(diagnostic_codes::input, "land maximum tech must be at least one"));
    auto remapped = build_selected_start(land_fixture, inputs.common, {});
    if (!remapped) return Result::failure(remapped.error());
    LandStart result;
    result.start = std::move(remapped).value();
    auto& start = result.start;
    start.setup.domain = BattleDomain::land;
    start.setup.units.clear();
    start.victory_condition = fixture.victory_condition.value_or(inputs.common.land_victory_condition);
    result.content.domain = BattleDomain::land;
    result.content.land = bindings.land;
    result.content.land.reinforcement = inputs.reinforcement_constants; // LC-44..52; the per-type rows are bound below
    result.content.durability = bindings.durability;
    result.content.combat = bindings.combat;
    result.content.abilities = bindings.abilities; // WLAB-01 (#3238)
    auto terrain = bind_land_terrain(result.content, start.setup, inputs.map, bindings.movement_masks, bindings.bounds);
    if (!terrain) return Result::failure(terrain.error());
    // LC-85/86: the land fog grid over the whole terrain rectangle, and the sensor rows of the land types. The land
    // session reads both; without a sensor row a type never reveals.
    {
        const auto& field = *result.content.land_terrain;
        auto fog = land_fog_rules(field.width(), field.height(), field.spacing(), inputs.common.land_fog_cell_size,
            inputs.common.land_fog_regrow_seconds);
        if (!fog) return Result::failure(fog.error());
        result.content.fog = std::move(fog).value();
        result.content.sensors = sensor_table(*inputs.common.tables);
        // #6993: a company a structure's menu sells lands later with members the start's own tables may not hold; their sensor
        // rows come from the pad load that decoded them, or they would never reveal.
        units::UnitTables offered;
        for (const auto& binding : bindings.land.companies) for (const auto& member : binding.company.members) {
            const auto named = [&](const units::UnitType& row) { return detail::iequals(row.id, member.type); };
            if (std::any_of(inputs.common.tables->units.begin(), inputs.common.tables->units.end(), named)
                || std::any_of(offered.units.begin(), offered.units.end(), named)) continue;
            const auto found = std::find_if(inputs.pad_tables.units.begin(), inputs.pad_tables.units.end(), named);
            if (found != inputs.pad_tables.units.end()) offered.units.push_back(*found);
        }
        for (const auto& row : sensor_table(offered))
            if (std::none_of(result.content.sensors.begin(), result.content.sensors.end(),
                    [&](const auto& seen) { return seen.type_id == row.type_id; })) result.content.sensors.push_back(row);
    }
    std::vector<std::uint8_t> identity(start.setup.content_identity.begin(), start.setup.content_identity.end());
    identity.insert(identity.end(), bindings.identity.begin(), bindings.identity.end());
    start.setup.content_identity = core::sha256(identity);
    // The setup protocol's units domain names its complete content fingerprint,
    // including the land terrain and effective physical bindings.
    for (auto& domain : start.identity.domains)
        if (domain.name == "units") domain.digest = start.setup.content_identity;
    // Version 3: active land combat policy and the authored combat/durability rows.
    // Version 4: the land fog grid and the sensor rows are part of the content.
    // Version 5 (#6183): the sensor rows also cover the placed static structures of the session.
    start.identity.domains.push_back(sim::IdentityDomain{"land-content", 5, start.setup.content_identity});
    start.identity = sim::compute_match_identity(std::move(start.identity));
    const auto binding_for = [&](TypeId type) {
        return std::find_if(bindings.land.companies.begin(), bindings.land.companies.end(),
            [&](const auto& row) { return row.type == type; });
    };
    result.notes = bindings.static_notes;
    for (const auto& faction : inputs.factions) if (faction.company_cap_duplicate_x)
        result.notes.push_back("Faction " + faction.faction + " Land_Skirmish_Unit_Cap_By_Player_Count: duplicate x accepted; stable authored-order ties are a project fallback (WGEP-63/U-03).");
    std::vector<sim::EntityId> marker_pads;
    std::set<std::uint32_t> colours;
    // #3207 G1-c (WLAI-56): the lobby AI's land difficulty. Health, shield and damage scales go to the shared
    // durability and damage paths; credit and build-time multipliers are bound on the player's economy account.
    std::vector<DifficultyScale> difficulty_scales;
    core::LoadNoteCollector difficulty_notes;
    for (std::size_t index = 0; index < fixture.slots.size(); ++index) {
        const auto& slot = fixture.slots[index];
        const auto faction = std::find_if(inputs.common.factions.begin(), inputs.common.factions.end(),
            [&](const auto& f) { return detail::iequals(f.name, slot.faction); });
        if (faction == inputs.common.factions.end() || !faction->playable)
            return Result::failure(invalid("land slot faction is not playable"));
        const auto rules = std::find_if(inputs.factions.begin(), inputs.factions.end(),
            [&](const auto& f) { return detail::iequals(f.faction, slot.faction); });
        if (rules == inputs.factions.end()) return Result::failure(invalid("missing land faction start rules"));
        if (!rules->forces_authored) result.notes.push_back("Faction " + rules->faction
            + " omits Land_Skirmish_AI_Default_Forces; no default companies were authored.");
        const auto capacity = bindings.last_known_capacity.find(slot.slot);
        if (capacity == bindings.last_known_capacity.end()) return Result::failure(invalid("missing last-known land capacity"));
        const auto evaluated = sim::galactic::evaluate_income_curve(rules->company_cap,
            Fixed::from_raw(static_cast<std::int64_t>(fixture.slots.size()) * Fixed::scale));
        if (!evaluated) return Result::failure(evaluated.error());
        // LC-46: conversion is integer-valued; its rounding remains unverified
        // (docs/behaviour/land-skirmish-start.md). Keep the truncation seam explicit.
        const auto cap = evaluated.value().raw() / Fixed::scale;
        if (cap < 0 || cap > std::numeric_limits<std::uint32_t>::max()) return Result::failure(invalid("land cap is outside range"));
        auto& player = start.players[index];
        player.production_queue = true; player.population_cap = true;
        player.ai_player_type = slot.human ? "" : faction->basic_ai;
        player.difficulty = slot.difficulty;
        const auto colour = slot.colour_index.value_or(slot.slot - 1);
        if (!colours.insert(colour).second) return Result::failure(invalid("land lobby colours must be distinct"));
        if (colour >= inputs.common.lobby_colours.size()) return Result::failure(invalid("missing land lobby colour"));
        player.colour = inputs.common.lobby_colours[colour];
        EconomyPlayer economy;
        economy.player = slot.slot; economy.ai = !slot.human; economy.start_tech = 1; economy.max_tech = static_cast<std::uint32_t>(start.match.max_tech); // WLEN-54
        economy.population_cap = std::min(capacity->second, static_cast<std::uint32_t>(cap)); // LC-46
        result.content.land.reinforcement.caps.push_back({slot.slot, cap}); // LC-46: the faction curve at the lobby's player count
        economy.credits = start.match.credits;
        {
            core::LoadNoteBuffer buffer;
            auto land_economy = land_ai_economy(inputs.common, player, buffer);
            if (!land_economy) return Result::failure(land_economy.error());
            economy.credit_multiplier = land_economy.value().credit_multiplier;
            economy.ai_build_time_multiplier = land_economy.value().build_time_multiplier;
            difficulty_notes.merge(buffer);
            auto scale = player_difficulty_scale(inputs.common, player);
            if (!scale) return Result::failure(scale.error());
            if (scale.value()) difficulty_scales.push_back(*scale.value());
        }
        result.content.economy.players.push_back(economy);
        std::vector<const MapPlacement*> spawns;
        // SK-11, shared with start.cpp::markers_named: reverse TED creation order.
        // WLEN-55 selects the same Team_NN_ spawn-marker family for land.
        for (auto p = inputs.common.placements.rbegin(); p != inputs.common.placements.rend(); ++p)
            if (p->marker && detail::iequals(p->type, prefix(slot.team) + "Spawn_Point_Marker")) spawns.push_back(&*p);
        const auto within = static_cast<std::size_t>(std::count_if(fixture.slots.begin(), fixture.slots.begin() + static_cast<std::ptrdiff_t>(index),
            [&](const auto& prior) { return prior.team == slot.team; }));
        if (within >= spawns.size()) return Result::failure(invalid("land team has too few spawn markers"));
        const auto& spawn = *spawns[within];
        if (!spawn.position || !spawn.orientation_degrees || spawn.orientation_degrees->x != Fixed{} || spawn.orientation_degrees->y != Fixed{})
            return Result::failure(invalid("land spawn needs a position and yaw-only orientation"));
        // WLEN-55: retain every team marker, including custom structure/build-pad types.
        if (within == 0) for (const auto& marker : inputs.common.placements) {
            if (!marker.marker || !marker.type.starts_with(prefix(slot.team)) || !marker.position || !marker.orientation_degrees) continue;
            const auto use = spawn_team(marker.type) ? MarkerUse::spawn_unused : MarkerUse::base_position;
            start.markers.push_back({marker.record, marker.type, 0, use, *marker.position, marker.orientation_degrees->z});
            if (marker.marker_for.empty()) continue;
            const auto candidate = std::find_if(marker.marker_for.begin(), marker.marker_for.end(), [&](const auto& row) {
                const auto affiliations = detail::tokens(row.affiliation);
                return std::any_of(affiliations.begin(), affiliations.end(), [&](const auto& name) { return detail::iequals(name, slot.faction); });
            });
            if (candidate == marker.marker_for.end()) continue;
            const auto* candidate_type = inputs.pad_tables.find(candidate->type);
            if (!start.match.pre_built_base && (!candidate_type || !candidate_type->build_pad || candidate_type->respects_prebuilt_base)) continue;
            StartUnit base;
            base.state.entity_id = static_cast<sim::EntityId>(start.units.size() + 1);
            base.state.owner = slot.slot; base.state.type_id = type_id(candidate->type); base.state.position = *marker.position;
            const auto half = sim::math::divide(marker.orientation_degrees->z, Fixed::from_raw(720 * Fixed::scale));
            if (!half) return Result::failure(half.error());
            base.state.rotation = {Fixed{}, Fixed{}, sim::math::sin_turn(half.value()), sim::math::cos_turn(half.value())};
            base.type = candidate->type; base.role = UnitRole::station; base.record = marker.record; base.yaw_degrees = marker.orientation_degrees->z;
            start.units.push_back(std::move(base));
            if (candidate_type && candidate_type->build_pad) marker_pads.push_back(start.units.back().state.entity_id);
        }
        for (auto& marker : start.markers) if (marker.record == spawn.record) {
            marker.player = slot.slot; marker.use = MarkerUse::spawn;
        }
        const bool vehicles_only = inputs.human_vehicles_only && slot.human;
        if (vehicles_only && rules->vehicle_forces.empty()) result.notes.push_back("Faction " + rules->faction
            + " has no vehicles-only company set; its default companies are used.");
        const bool use_vehicles = vehicles_only && !rules->vehicle_forces.empty();
        if (use_vehicles && start.match.free_starting_units) for (const auto& name : rules->vehicle_forces) {
            const auto company = std::find_if(inputs.common.tables->land_companies.begin(), inputs.common.tables->land_companies.end(),
                [&](const auto& row) { return detail::iequals(row.id, name); });
            if (company == inputs.common.tables->land_companies.end())
                return Result::failure(invalid("vehicles-only start company has no loaded profile: " + name));
            if (!is_land_vehicle_company(*company))
                return Result::failure(invalid("vehicles-only start requires independent or generic-team vehicles: " + name));
        }
        auto forces = start.match.free_starting_units ? (use_vehicles ? rules->vehicle_forces : rules->forces) : std::vector<std::string>{};
        forces.insert(forces.end(), slot.fleet.begin(), slot.fleet.end());
        for (const auto& name : forces) {
            const auto binding = binding_for(type_id(name));
            if (binding == bindings.land.companies.end() || !detail::iequals(binding->company.id, name))
                return Result::failure(invalid("missing land company binding for " + name));
            const auto profile = std::find_if(inputs.common.tables->land_companies.begin(), inputs.common.tables->land_companies.end(),
                [&](const auto& company) { return detail::iequals(company.id, name); });
            if (profile == inputs.common.tables->land_companies.end() || *profile != binding->company)
                return Result::failure(invalid("land company binding disagrees with loaded company " + name));
            StartUnit unit;
            unit.state.entity_id = static_cast<sim::EntityId>(start.units.size() + 1);
            unit.state.type_id = binding->type; unit.state.owner = slot.slot; unit.state.position = *spawn.position;
            const auto half = sim::math::divide(spawn.orientation_degrees->z, Fixed::from_raw(720 * Fixed::scale));
            if (!half) return Result::failure(half.error());
            unit.state.rotation = {Fixed{}, Fixed{}, sim::math::sin_turn(half.value()), sim::math::cos_turn(half.value())};
            unit.type = name; unit.record = spawn.record; unit.role = UnitRole::free_unit; unit.yaw_degrees = spawn.orientation_degrees->z;
            start.units.push_back(std::move(unit));
        }
    }
    // LE-LOADER: pads, build menus and construction prices come from the shared economy builder run over the decoded pad types.
    // The land EconomyPlayer rows built above WIN: the builder derives its own player rows from the lobby with the SPACE unit
    // cap and the match credits, and land keeps its LC-46 cap, start tech and difficulty multipliers (LC-46 in land-combat.md).
    // Pad rules, menus, sales, income, queue capacity and research come from the builder (LC-93).
    if (!inputs.pad_tables.units.empty()) {
        auto built = economy_rules(start, inputs.common, inputs.pad_tables, false);
        if (!built) return Result::failure(built.error());
        merge_land_pad_rules(result.content.economy, std::move(built).value());
        // #6993: a menu sells a company only when the content binds it (a company the land content refused cannot land, so its
        // entry is listed disabled instead of taking the player's credits).
        for (auto& menu : result.content.economy.menus) for (auto& option : menu.options) {
            if (option.kind != BuildKind::unit) continue;
            const auto binding = binding_for(option.type);
            // Neither a direct reward's physical row nor its placement-only
            // root makes it a purchasable reinforcement.
            if (binding != bindings.land.companies.end()) {
                const auto& company = binding->company;
                if (!company.direct_object || (company.members.size() == 1 && !inputs.pad_tables.find(company.members.front().type)))
                    continue;
            }
            option.available = false;
            if (option.disabled_reason.empty())
                option.disabled_reason = "Not available yet: this company cannot be placed in a land battle in this version.";
        }
    }
    // LR4-25: the selection producer is unresolved. For a single matching menu entry only,
    // use that entry as a provisional starting selection; multi-entry pads remain empty.
    if (start.match.pre_built_base) for (const auto parent_id : marker_pads) {
        const auto parent = std::find_if(start.units.begin(), start.units.end(), [&](const auto& unit) { return unit.state.entity_id == parent_id; });
        if (parent == start.units.end()) continue;
        const auto* type = inputs.pad_tables.find(parent->type);
        if (!type || !type->respects_prebuilt_base) continue;
        const auto slot = std::find_if(fixture.slots.begin(), fixture.slots.end(), [&](const auto& row) { return row.slot == parent->state.owner; });
        if (slot == fixture.slots.end()) continue;
        std::vector<std::string> choices;
        for (const auto& group : type->production.buildable) if (detail::iequals(group.faction, slot->faction))
            choices.insert(choices.end(), group.types.begin(), group.types.end());
        if (choices.size() != 1) continue;
        const auto* selected = inputs.pad_tables.find(choices.front());
        if (!selected) {
            result.notes.push_back(choices.front() + " starting child omitted: its type was not decoded");
            continue;
        }
        const auto* completed = selected->under_construction ? inputs.pad_tables.find(selected->constructed_type) : selected;
        const auto* profile = result.content.economy.pads.point(parent->state.type_id);
        if (!completed || !profile) {
            result.notes.push_back(choices.front() + " starting child omitted: "
                + (completed ? "its pad has no attachment profile" : "its completed type was not decoded"));
            continue;
        }
        const auto transform = sim::math::to_matrix(parent->state.rotation, parent->state.position);
        if (!transform) return Result::failure(transform.error());
        const auto position = sim::math::transform_point(transform.value(), profile->attachment);
        if (!position) return Result::failure(position.error());
        StartUnit child = *parent;
        child.state.entity_id = static_cast<sim::EntityId>(start.units.size() + 1);
        child.state.type_id = type_id(completed->id);
        child.state.position = position.value();
        child.type = completed->id;
        start.units.push_back(std::move(child));
        result.content.land.initial_pad_children.emplace_back(parent_id, start.units.back().state.entity_id);
    }
    for (const auto& note : difficulty_notes.snapshot()) result.notes.push_back(note.code + ": " + note.object + " " + note.tag
        + " " + note.authored_value + " -> " + note.effective_value + " (" + note.message + ")");
    std::sort(difficulty_scales.begin(), difficulty_scales.end(),
        [](const auto& left, const auto& right) { return left.player < right.player; });
    result.content.durability.difficulty = std::move(difficulty_scales);
    std::sort(start.markers.begin(), start.markers.end(), [](const auto& a, const auto& b) { return a.record < b.record; });
    // LC-44..53: every placed type's reinforcement, capacity, prevention and capture rows, from the loaded tables.
    std::vector<const units::LandStaticObject*> rows;
    for (const auto* table : {&inputs.static_tables, inputs.common.tables}) {
        if (table == nullptr) continue;
        for (const auto& row : table->land_static_objects)
            if (std::none_of(rows.begin(), rows.end(), [&](const auto* seen) { return detail::iequals(seen->id, row.id); })) rows.push_back(&row);
    }
    for (auto& unit : start.units) {
        // FL-13, WLEN-57: the shared start only saw the faction tables. A spawner
        // decoded with the pads must also start with its own placement's flag.
        if (unit.role == UnitRole::map_object && std::any_of(bindings.land.starting_garrisons.begin(),
                bindings.land.starting_garrisons.end(), [&](const auto& row) { return row.type == unit.state.type_id; })) {
            const auto placement = std::find_if(inputs.common.placements.begin(), inputs.common.placements.end(),
                [&](const auto& row) { return row.record == unit.record; });
            if (placement != inputs.common.placements.end()) unit.state.garrison_enabled = placement->garrison_spawn;
        }
        if (binding_for(unit.state.type_id) != bindings.land.companies.end()) {
            start.setup.units.push_back(unit.state); continue;
        }
        const auto link = std::find_if(result.content.land.initial_pad_children.begin(),
            result.content.land.initial_pad_children.end(), [&](const auto& entry) { return entry.second == unit.state.entity_id; });
        if (link != result.content.land.initial_pad_children.end()
            && std::none_of(start.setup.units.begin(), start.setup.units.end(),
                [&](const auto& parent) { return parent.entity_id == link->first; })) {
            result.notes.push_back(unit.type + " starting child omitted: its pad was not admitted to the session");
            result.content.land.initial_pad_children.erase(link);
            continue;
        }
        const auto binding = std::find_if(bindings.static_objects.begin(), bindings.static_objects.end(),
            [&](const auto& row) { return row.type == unit.state.type_id; });
        if (link != result.content.land.initial_pad_children.end() && binding == bindings.static_objects.end()) {
            if (std::find(result.content.land.point_objects.begin(), result.content.land.point_objects.end(), unit.state.type_id)
                != result.content.land.point_objects.end()) {
                start.setup.units.push_back(unit.state); continue;
            }
            const auto static_row = std::find_if(rows.begin(), rows.end(), [&](const auto* row) {
                return type_id(row->id) == unit.state.type_id;
            });
            if (static_row == rows.end() || (*static_row)->land_obstacle) {
                result.notes.push_back(unit.type + (static_row == rows.end()
                    ? " starting child omitted: it has no static row"
                    : " starting child omitted: its obstacle binding was not admitted"));
                result.content.land.initial_pad_children.erase(link);
                continue;
            }
            auto& static_types = result.content.land.static_objects;
            if (std::find(static_types.begin(), static_types.end(), unit.state.type_id) == static_types.end())
                static_types.push_back(unit.state.type_id);
            LandOccupation occupation; occupation.object = unit.state.entity_id;
            result.content.land.occupations.push_back(std::move(occupation));
            start.setup.units.push_back(unit.state); continue;
        }
        if (binding == bindings.static_objects.end()) {
            // A point or scripted placement without obstacle geometry joins the roster as a static root.
            const auto point = std::find_if(rows.begin(), rows.end(), [&](const auto* row) {
                return (row->reinforcement_point || !row->lua_script.empty()) && !row->land_obstacle
                    && type_id(row->id) == unit.state.type_id; });
            if (point != rows.end()) {
                result.content.land.point_objects.push_back(unit.state.type_id);
                start.setup.units.push_back(unit.state); continue;
            }
            result.notes.push_back(unit.type + " census-only: no company/static-object binding"); continue;
        }
        auto occupation = raster_static(unit, *binding, *result.content.land_terrain);
        if (!occupation) {
            if (link != result.content.land.initial_pad_children.end()) result.content.land.initial_pad_children.erase(link);
            result.notes.push_back(occupation.error().code + ": " + occupation.error().message); continue;
        }
        result.content.land.occupations.push_back(std::move(occupation).value());
        start.setup.units.push_back(unit.state);
    }
    // LC-104 (G-11, G-14a): the starting forces are the player's free garrison. The binding names the start company types
    // and the setup ids of the companies; the session registers the members those companies create. The refill delay is the
    // faction's Garrison_Reinforcement_Delay_Seconds; a faction without it has no refill and therefore no binding.
    if (start.match.free_starting_units) for (const auto& player : start.players) {
        if (!player.lobby) continue;
        const auto forces = std::find_if(inputs.common.faction_forces.begin(), inputs.common.faction_forces.end(),
            [&](const auto& value) { return detail::iequals(value.faction, player.faction); });
        if (forces == inputs.common.faction_forces.end() || !forces->garrison_delay_frames) continue;
        sim::tactical::FreeGarrisonSetup binding;
        binding.player = player.player.player_id;
        binding.delay_frames = *forces->garrison_delay_frames;
        for (const auto& company : start.units) {
            if (company.state.owner != binding.player || company.role != UnitRole::free_unit) continue;
            const auto placed = std::lower_bound(start.setup.units.begin(), start.setup.units.end(), company.state.entity_id,
                [](const auto& value, const auto id) { return value.entity_id < id; });
            if (placed == start.setup.units.end() || placed->entity_id != company.state.entity_id) continue;
            binding.templates.push_back(company.state.type_id);
            binding.registered.push_back(company.state.entity_id);
        }
        std::sort(binding.registered.begin(), binding.registered.end());
        if (!binding.templates.empty()) start.setup.free_garrisons.push_back(std::move(binding));
    }
    {
        auto& land_rules = result.content.land.reinforcement;
        auto& point_types = result.content.land.point_objects;
        std::sort(point_types.begin(), point_types.end());
        point_types.erase(std::unique(point_types.begin(), point_types.end()), point_types.end());
        // LC-86 (#6183, #6217): a placed or pre-built structure, and a reinforcement point, of the session reveals from its own
        // row. The session types are the static roots and the reinforcement-point roots. A unit row of the same type wins; the
        // table stays strictly ascending by type id.
        std::vector<sim::tactical::TypeId> session_types = result.content.land.static_objects;
        session_types.insert(session_types.end(), point_types.begin(), point_types.end());
        std::vector<units::LandStaticObject> static_rows;
        for (const auto* table : {inputs.common.tables, &inputs.static_tables})
            for (const auto& row : table->land_static_objects)
                if (std::none_of(static_rows.begin(), static_rows.end(), [&](const auto& seen) { return core::iequals(seen.id, row.id); }))
                    static_rows.push_back(row);
        const auto additions = land_static_sensor_table(static_rows, session_types);
        for (const auto& row : additions)
            if (std::none_of(result.content.sensors.begin(), result.content.sensors.end(),
                    [&](const auto& seen) { return seen.type_id == row.type_id; })) result.content.sensors.push_back(row);
        std::sort(result.content.sensors.begin(), result.content.sensors.end(),
            [](const auto& a, const auto& b) { return a.type_id < b.type_id; });
        std::sort(land_rules.caps.begin(), land_rules.caps.end(), [](const auto& a, const auto& b) { return a.player < b.player; });
        land_rules.enabled = true; land_rules.multiplayer = true; land_rules.base_capacity = 0;
        land_rules.unload_frames = retail_unload_step_frames;
        auto& pads = result.content.economy.pads;
        // LC-45: only an admitted pad offer can create the final body. A static row owns the
        // type even if its radius is absent, malformed or explicitly zero.
        if (!inputs.pad_prevention_radii.empty()) {
            std::set<TypeId> covered;
            for (const auto* row : rows) covered.insert(type_id(row->id));
            for (const auto& row : land_rules.preventions) covered.insert(row.type);
            const auto has_body = [&](TypeId type) {
                const auto* health = result.content.durability.find(type);
                return health && health->max_hull.raw() > 0;
            };
            for (const auto& menu : result.content.economy.menus) {
                const auto* pad = pads.point(menu.station);
                if (!pad || !pad->build_pad || std::none_of(fixture.slots.begin(), fixture.slots.end(),
                    [&](const auto& slot) { return faction_id(slot.faction) == menu.faction; })) continue;
                for (const auto& option : menu.options) {
                    if (option.kind != BuildKind::structure || !option.available) continue;
                    const auto* child = pads.child(option.type);
                    if (!child) continue;
                    const auto radius = inputs.pad_prevention_radii.find(child->constructed);
                    if (radius == inputs.pad_prevention_radii.end() || radius->second.raw() <= 0) continue;
                    if (has_body(child->type) && has_body(child->constructed) && covered.insert(child->constructed).second)
                        land_rules.preventions.push_back({child->constructed, radius->second, false});
                }
            }
        }
        bool neutral_declared = false;
        for (const auto& player : start.players) {
            const auto neutral = std::find_if(inputs.common.factions.begin(), inputs.common.factions.end(),
                [&](const StartFaction& entry) { return entry.neutral && detail::iequals(entry.name, player.faction); });
            if (neutral != inputs.common.factions.end()) { pads.neutral = player.player.player_id; neutral_declared = true; }
        }
        // LC-53, WBP-50: retain the economy builder's pad rows first, then land bodies and placed statics.
        for (const auto& unit : inputs.common.tables->units)
            pads.influence.push_back({type_id(unit.id), unit.influences_capture, unit.construction_blocker, unit.living_projectile_collision});
        for (const auto* row : rows) {
            const auto type = type_id(row->id);
            pads.influence.push_back({type, row->influences_capture, true, row->living_projectile_collision});
            if (row->reinforcement_enabling_radius && row->reinforcement_enabling_radius->raw() > 0)
                land_rules.points.push_back({type, *row->reinforcement_enabling_radius});
            if (row->additional_population_capacity != 0) land_rules.capacities.push_back({type, row->additional_population_capacity});
            if (row->reinforcement_prevention_radius && row->reinforcement_prevention_radius->raw() > 0)
                land_rules.preventions.push_back({type, *row->reinforcement_prevention_radius, row->energy_pool});
            // #7192: every CAPTURE_POINT row carries a profile, not only the reinforcement points: a neutral structure of the
            // map (secondary structures such as the sensor and the outfitter) changes owner by the same shared capture service.
            if (!row->capture_point || !row->capture_radius || !row->capture_seconds) continue;
            // A map without a declared neutral player cannot hold a capture endpoint: its points stay owned (no match aborts).
            if (!neutral_declared) { result.notes.push_back(row->id + ": no neutral player is declared, capture is off"); continue; }
            if (std::any_of(pads.capture.begin(), pads.capture.end(), [&](const auto& seen) { return seen.type == type; })) continue;
            sim::tactical::CaptureProfile profile;
            profile.type = type; profile.radius = *row->capture_radius; profile.transition_seconds = *row->capture_seconds;
            for (const auto& faction : inputs.common.factions)
                for (const auto& name : detail::tokens(row->affiliation))
                    if (detail::iequals(name, faction.name)) profile.affiliation.push_back(faction_id(name));
            std::sort(profile.affiliation.begin(), profile.affiliation.end());
            profile.ownership_sticks = row->ownership_sticks;
            pads.capture.push_back(std::move(profile));
        }
        const auto by_type = [](const auto& a, const auto& b) { return a.type < b.type; };
        const auto same_type = [](const auto& a, const auto& b) { return a.type == b.type; };
        for (auto* list : {&land_rules.points}) { std::sort(list->begin(), list->end(), by_type); list->erase(std::unique(list->begin(), list->end(), same_type), list->end()); }
        std::sort(land_rules.capacities.begin(), land_rules.capacities.end(), by_type);
        land_rules.capacities.erase(std::unique(land_rules.capacities.begin(), land_rules.capacities.end(), same_type), land_rules.capacities.end());
        std::sort(land_rules.preventions.begin(), land_rules.preventions.end(), by_type);
        land_rules.preventions.erase(std::unique(land_rules.preventions.begin(), land_rules.preventions.end(), same_type), land_rules.preventions.end());
        std::sort(pads.capture.begin(), pads.capture.end(), by_type);
        pads.capture.erase(std::unique(pads.capture.begin(), pads.capture.end(), same_type), pads.capture.end());
        // #7192: a neutral build pad that is a CAPTURE_POINT (its affiliation is kept only then) is captured like any other point
        // once the map declares the neutral player; the shared pad rules keep the stock faction pads, which are no capture points,
        // inert.
        if (neutral_declared) for (auto& profile : pads.capture) if (!profile.captures && !profile.affiliation.empty()) profile.captures = true;
        // A map prop with no decoded row would otherwise contest a nearby point by default. Stable ordering
        // keeps the first authored row for each type ahead of this fallback, including its construction flags.
        for (const auto& unit : start.setup.units)
            pads.influence.push_back({unit.type_id, false, true, false});
        std::stable_sort(pads.influence.begin(), pads.influence.end(), by_type);
        pads.influence.erase(std::unique(pads.influence.begin(), pads.influence.end(), same_type), pads.influence.end());
    }
    bind_land_research(result);
    // Instance cells/poses are also bound by the map/setup identity; bind the actual
    // occupations, including caller-supplied ones, before creating a live session.
    std::vector<std::uint8_t> static_identity(start.setup.content_identity.begin(), start.setup.content_identity.end());
    const auto word = [&](std::uint64_t value) { for (unsigned s = 0; s < 64; s += 8) static_identity.push_back(static_cast<std::uint8_t>(value >> s)); };
    word(result.content.land.occupations.size());
    for (const auto& row : result.content.land.occupations) {
        word(row.object); word(row.primary_passability); word(row.secondary_passability);
        word(row.primary_cells.size()); for (const auto cell : row.primary_cells) word(cell);
        word(row.secondary_cells.size()); for (const auto cell : row.secondary_cells) word(cell);
    }
    if (!result.content.land.initial_pad_children.empty()) {
        word(result.content.land.initial_pad_children.size());
        for (const auto& [parent, child] : result.content.land.initial_pad_children) { word(parent); word(child); }
    }
    // The merged unit identity covers authored prices, limits, prerequisites and effects.
    // Also bind effective research admission and targets after optional bodies were culled.
    if (!result.content.economy.upgrades.empty()) {
        word(result.content.economy.max_queue);
        word(result.content.economy.upgrades.size());
        for (const auto& profile : result.content.economy.upgrades) {
            word(profile.type); word(profile.bonuses.size());
            for (const auto& bonus : profile.bonuses) {
                word(bonus.applicable.size());
                for (const auto type : bonus.applicable) word(type);
            }
        }
        for (const auto& menu : result.content.economy.menus) for (const auto& option : menu.options)
            if (option.kind == BuildKind::upgrade) { word(menu.station); word(menu.faction); word(option.type); word(option.available); }
        // Keep the existing identity for starts without mine research. Each
        // nonempty entry names its card in the sorted upgrade index.
        for (const auto& profile : result.content.economy.upgrades) {
            if (profile.income_modifiers.empty()) continue;
            word(profile.type); word(profile.income_modifiers.size());
            for (const auto& modifier : profile.income_modifiers) {
                word(modifier.target_source); word(modifier.stacking_category);
                word(static_cast<std::uint64_t>(modifier.percentage.raw())); word(modifier.all_allies);
            }
        }
    }
    start.setup.content_identity = core::sha256(static_identity);
    for (auto& domain : start.identity.domains)
        if (domain.name == "units" || domain.name == "land-content") domain.digest = start.setup.content_identity;
    // Bind applied start rules as well as the caller's effective physical profiles.
    std::string rules_identity;
    for (const auto& player : result.content.economy.players) {
        rules_identity += std::to_string(player.player) + ":" + std::to_string(player.population_cap)
            + ":" + std::to_string(player.start_tech) + ":" + std::to_string(player.max_tech)
            + ":" + std::to_string(player.credits.raw());
        // Neutral multipliers add nothing, so Normal and human starts keep their identity.
        const Fixed one = Fixed::from_raw(Fixed::scale);
        if (player.credit_multiplier != one) rules_identity += ":c" + std::to_string(player.credit_multiplier.raw());
        if (player.ai_build_time_multiplier != one) rules_identity += ":b" + std::to_string(player.ai_build_time_multiplier.raw());
        rules_identity += ";";
    }
    {
        // LC-44..52: the applied reinforcement rules are part of the start identity.
        const auto& land_rules = result.content.land.reinforcement;
        rules_identity += "R" + std::to_string(land_rules.enabled) + std::to_string(land_rules.multiplayer)
            + std::to_string(land_rules.use_points) + ":" + std::to_string(land_rules.max_ground_forces) + ":"
            + std::to_string(land_rules.allow_fraction.raw()) + ":" + std::to_string(land_rules.base_capacity) + ":"
            + std::to_string(land_rules.delay_frames) + ":"
            + std::to_string(land_rules.unload_frames) + ":" + std::to_string(land_rules.capture_countdown_frames);
        for (const auto& row : land_rules.points) rules_identity += "p" + std::to_string(row.type) + ":" + std::to_string(row.enabling_radius.raw());
        for (const auto& row : land_rules.capacities) rules_identity += "c" + std::to_string(row.type) + ":" + std::to_string(row.value);
        for (const auto& row : land_rules.preventions)
            rules_identity += "v" + std::to_string(row.type) + ":" + std::to_string(row.radius.raw()) + ":" + std::to_string(row.needs_power);
        for (const auto& row : land_rules.caps) rules_identity += "k" + std::to_string(row.player) + ":" + std::to_string(row.value);
        for (const auto& row : result.content.economy.pads.capture)
            rules_identity += "t" + std::to_string(row.type) + ":" + std::to_string(row.radius.raw()) + ":"
                + std::to_string(row.transition_seconds.raw()) + ":" + std::to_string(row.ownership_sticks)
                + ":" + std::to_string(row.captures);
        for (const auto& row : result.content.economy.pads.influence)
            rules_identity += "i" + std::to_string(row.type) + ":" + std::to_string(row.influences) + ":" + std::to_string(row.collidable);
        rules_identity += ";";
    }
    for (const auto& scale : result.content.durability.difficulty)
        rules_identity += "d" + std::to_string(scale.player) + ":" + std::to_string(scale.health.raw()) + ":"
            + std::to_string(scale.shield.raw()) + ":" + std::to_string(scale.damage.raw()) + ";";
    // LC-85: the fog grid is content; bind its layout and ramp so a changed constant changes the match identity.
    if (result.content.fog) {
        const auto& grid = *result.content.fog;
        rules_identity += "fog:" + std::to_string(grid.cells_wide) + "x" + std::to_string(grid.cells_tall)
            + ":" + std::to_string(grid.cell_size.raw()) + ":" + std::to_string(grid.map_left.raw())
            + ":" + std::to_string(grid.map_top.raw()) + ":" + std::to_string(grid.service_period)
            + ":" + std::to_string(grid.ramp_down_step) + ";";
    }
    start.identity.domains.push_back(sim::identity_domain("land-start-rules", rules_identity));
    start.match.start_tech = 1; // WLEN-54; the maximum stays authored.
    result.content.victory = victory_rules(start, *inputs.common.tables);
    if (start.victory_condition == VictoryCondition::enemy_hq_destroyed
        || start.victory_condition == VictoryCondition::enemy_base_components_destroyed) {
        auto& types = result.content.victory.starbase_types;
        types.clear();
        for (const auto* table : {inputs.common.tables, &inputs.static_tables})
            for (const auto& row : table->land_static_objects)
                if (start.victory_condition == VictoryCondition::enemy_hq_destroyed
                    ? row.hq_victory_relevant : land_base_component_relevant(row)) types.push_back(type_id(row.id));
        std::sort(types.begin(), types.end());
        types.erase(std::unique(types.begin(), types.end()), types.end());
    }
    start.identity.domains.push_back(land_victory_identity(result.content.victory));
    start.identity = sim::compute_match_identity(std::move(start.identity));
    // P1 retains match/seat metadata in BattleStart. The current SKSU codec only admits
    // space victory selections; do not encode a fictitious space condition for land.
    start.setup.match_identity = start.identity;
    // The session expands L2 company plans and runs L4 placement; reject invalid bindings now.
    auto session = TacticalSession::create(start.setup, result.content);
    if (!session) return Result::failure(session.error());
    return Result::success(std::move(result));
}
std::vector<std::string> land_offered_companies(const LandStartInputs& inputs, const std::span<const std::string> selected) {
    std::vector<std::string> offered;
    for (const auto& company : inputs.pad_tables.land_companies)
        if (std::none_of(selected.begin(), selected.end(), [&](const auto& name) { return core::iequals(name, company.id); }))
            offered.push_back(company.id);
    return offered;
}

void add_offered_collision_classes(LandContentInputs& gates, const LandStartInputs& inputs, const std::span<const std::string> offered) {
    std::set<std::string> missing;
    for (const auto& company : inputs.pad_tables.land_companies) for (const auto& member : company.locomotion) {
        if (std::none_of(offered.begin(), offered.end(), [&](const auto& name) { return core::iequals(name, company.id); })) continue;
        const std::string name(units::to_string(member.collision_class));
        if (std::none_of(gates.collision_class_order.begin(), gates.collision_class_order.end(),
                [&](const auto& row) { return core::iequals(row.name, name); })) missing.insert(name);
    }
    auto next = std::uint32_t{};
    for (const auto& row : gates.collision_class_order) next = std::max(next, row.order + 1);
    for (const auto& name : missing) gates.collision_class_order.push_back({name, next++});
}

core::Result<LandStart> build_land_start(const Fixture& fixture, const LandStartInputs& inputs,
    const LandContentInputs& content) {
    if (!inputs.common.tables)
        return core::Result<LandStart>::failure(invalid("authored land start requires loaded unit tables"));
    std::vector<std::string> companies;
    for (const auto& company : inputs.common.tables->land_companies) companies.push_back(company.id);
    auto tables = *inputs.common.tables;
    for (const auto& object : inputs.static_tables.land_static_objects)
        if (std::none_of(tables.land_static_objects.begin(), tables.land_static_objects.end(),
            [&](const auto& row) { return core::iequals(row.id, object.id); })) tables.land_static_objects.push_back(object);
    tables.unresolved.insert(tables.unresolved.end(), inputs.static_tables.unresolved.begin(), inputs.static_tables.unresolved.end());
    merge_land_pad_types(tables, inputs.pad_tables); // LE-LOADER: durability, combat and sensor rows of pads and their children
    // #6993, WLEN-57: menu companies and scripted releases bind after the selected ones.
    const auto offered = land_offered_companies(inputs, companies);
    auto gates = content;
    add_offered_collision_classes(gates, inputs, offered);
    auto bindings = build_land_bindings(tables, companies, gates, offered);
    if (!bindings) return core::Result<LandStart>::failure(bindings.error());
    return build_land_start(fixture, inputs, bindings.value());
}
} // namespace eawr::skirmish
