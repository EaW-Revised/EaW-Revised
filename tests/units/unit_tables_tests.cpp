// P2-02 (#65) unit-table contracts. The synthetic catalog, priority sets,
// constants and bone hierarchies are invented here. With EAWR_EAW_GAME_ROOT
// set, the pinned FoC fleet is also loaded read-only from the installation and
// its counts, references and content identity are pinned; nothing from the
// installation is written.

#include "../support/env.hpp"
#include "../support/check.hpp"
#include "unit_tables_support.hpp"
#include "unit_tables_synthetic_fixtures.hpp"
#include "eawr/assets/map.hpp"
#include "eawr/campaign/space_entry.hpp"
#include "eawr/units/unit_tables.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/presentation/ui/selection.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/platform/battle_scoring.hpp"
#include "eawr/platform/live_ai.hpp"
#include "eawr/platform/live_session.hpp"
#include "eawr/sim/math/geometry.hpp"
#include "eawr/sim/replay.hpp"
#include "eawr/sim/tactical/damage.hpp"
#include "eawr/sim/tactical/durability.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/sim/world.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/skirmish/start.hpp"
#include "eawr/skirmish/ai.hpp"
#include "eawr/skirmish/roster_gate.hpp"
#include "../../src/units/unit_internal.hpp"
#include "../../src/units/unit_turret_frame.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#endif

namespace unit_tables_test_support {


eawr::testing::Checker local_checker;
int& failures = local_checker.failures;

void expect(const bool condition, const std::string_view message) {
    if (!condition) local_checker.check_before_print(condition, message, std::cerr, "FAIL: ");
}

std::int64_t raw(const std::int64_t whole) { return whole * Fixed::scale; }

Vec3 point(const std::int64_t x, const std::int64_t y, const std::int64_t z) {
    return {Fixed::from_raw(x), Fixed::from_raw(y), Fixed::from_raw(z)};
}


void indexed_collision_geometry() {
    namespace units = eawr::units;
    namespace tactical = eawr::sim::tactical;
    namespace math = eawr::sim::math;
    namespace ui = eawr::presentation::ui;
    using Triangle = units::IndexedCollisionTriangles::Triangle;
    static_assert(std::is_same_v<decltype(std::declval<units::IndexedCollisionTriangles&>().vertices()[0]), const Vec3&>);
    static_assert(std::is_same_v<decltype(std::declval<units::IndexedCollisionTriangles&>().indices()[0]),
        const units::IndexedCollisionTriangles::Indices&>);
    auto source = model("data/art/models/indexed.alo", {bone("Root", -1, {0, 0, 0})});
    eawr::assets::Mesh mesh;
    mesh.name = "shield"; mesh.collidable = true; mesh.bone = 0;
    eawr::assets::Submesh submesh;
    for (const auto position : std::array<std::array<float, 3>, 5>{{{0, 0, 0}, {2, 0, 0}, {0, 3, 0}, {2, 3, 0}, {0, 0, 0}}}) {
        eawr::assets::Vertex vertex{};
        vertex.position = {position[0], position[1], position[2]};
        submesh.vertices.push_back(vertex);
    }
    submesh.indices = {0, 1, 2, 2, 1, 3, 0, 1, 2, 4, 1, 2, 0, 1, 999};
    mesh.submeshes.push_back(submesh);
    source.meshes.push_back(mesh);
    auto base = math::identity_matrix();
    base.rows[0][3] = Fixed::from_raw(raw(7) + 1);
    base.rows[1][3] = Fixed::from_raw(raw(-5) + 3);
    base.rows[2][3] = Fixed::from_raw(raw(2) - 1);
    std::vector<units::CollisionMesh> meshes;
    units::detail::append_collision_meshes(source, {math::identity_matrix()}, base, units::no_index, meshes);
    units::detail::append_collision_meshes(source, {math::identity_matrix()}, base, 1, meshes);
    expect(meshes.size() == 2, "indexed collision preserves model and attached mesh order");
    if (meshes.size() != 2) return;
    const std::array<Vec3, 4> points{{point(raw(7)+1, raw(-5)+3, raw(2)-1),
        point(raw(9)+1, raw(-5)+3, raw(2)-1), point(raw(7)+1, raw(-2)+3, raw(2)-1),
        point(raw(9)+1, raw(-2)+3, raw(2)-1)}};
    // Independent expanded oracle: the original four authored triangles, including duplicates.
    const std::vector<Triangle> original{{points[0], points[1], points[2]}, {points[2], points[1], points[3]},
        {points[0], points[1], points[2]}, {points[0], points[1], points[2]}};
    const auto& indexed = meshes[0].triangles;
    expect(indexed.vertices().size() == 4 && indexed.size() == original.size(),
        "indexed collision deduplicates exact coordinates without removing repeated triangles");
    constexpr auto indexed_metadata_bytes = sizeof(std::vector<Vec3>)
        + sizeof(std::vector<units::IndexedCollisionTriangles::Indices>) + sizeof(std::optional<std::pair<Fixed, Fixed>>);
    expect(indexed.capacity_bytes() == 4 * sizeof(Vec3) + 4 * sizeof(units::IndexedCollisionTriangles::Indices) + indexed_metadata_bytes,
        "indexed collision retains exactly four vertices, four index triples and buffer metadata");
    const units::IndexedCollisionTriangles empty;
    expect(empty.empty() && empty.begin() == empty.end() && empty.capacity_bytes() == 0 && !empty.coordinate_bounds(),
        "empty indexed collision allocates no backing storage");
    expect(std::equal(indexed.begin(), indexed.end(), original.begin(), original.end()),
        "indexed collision reconstructs every original fixed corner in order");
    auto copy = meshes;
    expect(copy[0].triangles.shares_storage_with(indexed), "table copies share immutable indexed payload");
    copy[0].triangles = {};
    expect(indexed.size() == 4 && copy[0].triangles.empty(), "whole-buffer replacement detaches only the copied owner");
    const auto reindexed = units::IndexedCollisionTriangles({points[2], points[1], points[0], points[3]},
        {{2, 1, 0}, {0, 1, 3}, {2, 1, 0}, {2, 1, 0}});
    expect(reindexed == indexed, "geometry equality compares triangle values across different vertex numbering");

    TempTree tree;
    write_fixture(tree.root, units_xml("3600", "Unit_Select_Test"));
    auto loaded = load(tree.root, models(-40.0F));
    expect(loaded.tables.has_value(), "indexed collision consumer fixture loads");
    if (!loaded.tables) return;
    auto& tables = *loaded.tables;
    auto& unit = *std::find_if(tables.units.begin(), tables.units.end(), [](const auto& row) { return row.id == "Test_Frigate"; });
    unit.collision = units::CollisionBounds{point(raw(-123)+17, raw(-122)+19, raw(-121)+23),
        point(raw(124)+29, raw(125)+31, raw(126)+37)};
    unit.collision_meshes.clear();
    const auto append_u32 = [](auto& bytes, const std::uint32_t value) {
        for (unsigned shift = 0; shift < 32; shift += 8) bytes.push_back(static_cast<std::uint8_t>(value >> shift));
    };
    const auto append_i64 = [](auto& bytes, const std::int64_t value) {
        const auto bits = static_cast<std::uint64_t>(value);
        for (unsigned shift = 0; shift < 64; shift += 8) bytes.push_back(static_cast<std::uint8_t>(bits >> shift));
    };
    std::vector<std::uint8_t> collision_prefix{1};
    for (const auto p : {unit.collision->min, unit.collision->max})
        for (const auto c : {p.x, p.y, p.z}) append_i64(collision_prefix, c.raw());
    std::vector<std::uint8_t> original_bytes;
    append_u32(original_bytes, 2);
    for (const auto hardpoint : {units::no_index, std::uint32_t{1}}) {
        append_u32(original_bytes, 6);
        for (const char ch : std::string_view{"shield"}) original_bytes.push_back(static_cast<std::uint8_t>(ch));
        original_bytes.push_back(1); // v8: both independently expanded meshes are pose-visible
        append_u32(original_bytes, hardpoint);
        append_u32(original_bytes, static_cast<std::uint32_t>(original.size()));
        for (const auto& triangle : original) for (const auto& p : triangle)
            for (const auto c : {p.x, p.y, p.z}) append_i64(original_bytes, c.raw());
    }
    auto expected_encoding = [&](const units::UnitTables& input) {
        auto empty = input;
        auto& target = *std::find_if(empty.units.begin(), empty.units.end(), [](const auto& row) { return row.id == "Test_Frigate"; });
        target.collision_meshes.clear();
        auto encoded = units::canonical_encoding(empty);
        const auto at = std::search(encoded.begin(), encoded.end(), collision_prefix.begin(), collision_prefix.end());
        expect(at != encoded.end(), "independent raw encoding finds its unique collision prefix");
        if (at == encoded.end()) return encoded;
        const auto offset = static_cast<std::size_t>(at - encoded.begin()) + collision_prefix.size();
        encoded.erase(encoded.begin() + static_cast<std::ptrdiff_t>(offset), encoded.begin() + static_cast<std::ptrdiff_t>(offset + 4));
        encoded.insert(encoded.begin() + static_cast<std::ptrdiff_t>(offset), original_bytes.begin(), original_bytes.end());
        return encoded;
    };
    unit.collision_meshes = meshes;
    auto encoded = expected_encoding(tables);
    expect(units::canonical_encoding(tables) == encoded && units::content_identity(tables) == eawr::core::sha256(encoded),
        "indexed collision preserves original expanded canonical bytes and SHA256");
    auto subset = tables;
    std::erase_if(subset.units, [](const auto& row) { return row.id != "Test_Frigate"; });
    subset.units[0].targeting_priority_set_index = 0; // witness a remapped closure after load
    expect(units::canonical_encoding(subset) == expected_encoding(subset),
        "future copied subsets and remapped references still encode the original raw geometry");

    const auto legacy_error = [&](const units::UnitType& input) -> std::optional<std::string> {
        if (!input.collision) return std::nullopt;
        for (const auto hardpoint : {units::no_index, std::uint32_t{1}}) {
            (void)hardpoint;
            for (const auto& triangle : original) for (const auto& p : triangle) for (const auto c : {p.x, p.y, p.z}) {
                const auto scaled = math::multiply(c, input.scale_factor.value_or(Fixed::from_raw(Fixed::scale)));
                const auto limit = tactical::max_combat_distance * Fixed::scale;
                if (!scaled || scaled.value().raw() < -limit || scaled.value().raw() > limit)
                    return "reachable type " + input.id + " mesh shield coordinate "
                        + (scaled ? "raw " + std::to_string(scaled.value().raw()) : "unrepresentable after scale, source raw " + std::to_string(c.raw()))
                        + " exceeds cap " + std::to_string(tactical::max_combat_distance) + " units (DG-36)";
            }
        }
        return std::nullopt;
    };
    for (const auto scale : {std::int64_t{0}, Fixed::scale, -Fixed::scale, Fixed::scale/3,
            raw(tactical::max_combat_distance), std::numeric_limits<std::int64_t>::max(), std::numeric_limits<std::int64_t>::min()}) {
        unit.scale_factor = Fixed::from_raw(scale);
        expect(units::collision_capability_error(unit) == legacy_error(unit),
            "prepared collision summary preserves valid, over-cap and overflow answers for zero/negative/fractional scale");
        // Picking consumes unscaled model-space values, even when scale is zero or non-invertible.
        const auto pick = [](const auto& triangles) {
            std::vector<std::array<ui::Vec3f, 3>> result;
            for (const auto& triangle : triangles) {
                std::array<ui::Vec3f, 3> corners{};
                for (std::size_t corner = 0; corner < 3; ++corner) {
                    const auto& p = triangle[corner];
                    corners[corner] = {static_cast<float>(static_cast<double>(p.x.raw()) / Fixed::scale),
                        static_cast<float>(static_cast<double>(p.y.raw()) / Fixed::scale),
                        static_cast<float>(static_cast<double>(p.z.raw()) / Fixed::scale)};
                }
                result.push_back(corners);
            }
            return ui::make_pick_mesh(std::move(result));
        };
        const auto a = pick(indexed), b = pick(original);
        expect(a.triangles == b.triangles && a.low == b.low && a.high == b.high,
            "viewer pick triangles and bounds equal the original raw reader");
    }
    unit.scale_factor = Fixed::from_raw(Fixed::scale/3);
    unit.hardpoints[0].collision_mesh = "shield";
    const auto combat = units::combat_table(tables);
    expect(static_cast<bool>(combat), "indexed collision combat fixture builds");
    if (combat) {
        const auto* profile = combat.value().find(eawr::assets::object_type_crc(unit.id));
        std::vector<tactical::CollisionTriangle> placed;
        for (const auto& triangle : original) {
            std::array<Vec3, 3> corners{};
            for (std::size_t corner = 0; corner < 3; ++corner) {
                const auto& p = triangle[corner];
                const auto x = math::multiply(p.x, *unit.scale_factor).value();
                const auto y = math::multiply(p.y, *unit.scale_factor).value();
                const auto z = math::multiply(p.z, *unit.scale_factor).value();
                corners[corner] = {Fixed::from_raw(-y.raw()), x, z};
            }
            placed.push_back({corners[0], corners[1], corners[2]});
        }
        expect(profile && profile->meshes.size() == 2, "combat retains both raw-source meshes");
        if (profile && profile->meshes.size() == 2) {
            expect(profile->meshes[0] == tactical::collision_mesh(placed, 0, tactical::no_hardpoint, true)
                && profile->meshes[1] == tactical::collision_mesh(placed, 0, 1, true),
                "combat transformed triangles, BVH and hardpoint/shield routing equal original expanded input");
        }
    }
    unit.collision.reset();
    expect(!units::collision_capability_error(unit), "collision-disabled geometry has no capability refusal");
}

void collision_extents() {
    auto wide = model("data/art/models/wide.alo", {bone("Root", -1, {0, 0, 0})});
    eawr::assets::Mesh hull;
    hull.collidable = true;
    hull.bone = 0;
    hull.bounds_min = {-100.0F, -10.0F, -5.0F};
    hull.bounds_max = {100.0F, 10.0F, 5.0F};
    wide.meshes.push_back(hull);
    const auto frames = eawr::units::bind_frames(wide);
    expect(static_cast<bool>(frames), "the wide model's frames bind");
    if (!frames) return;
    const auto one = eawr::units::detail::collision_half_extents(wide, frames.value());
    expect(one && one->first.raw() == raw(100) && one->second.raw() == raw(10), "an X-wide mesh: half extents 100 and 10");
    // A second, Y-long mesh off to the side widens only the axes it reaches past.
    eawr::assets::Mesh mast;
    mast.collidable = true;
    mast.bone = 0;
    mast.bounds_min = {-20.0F, -30.0F, -5.0F};
    mast.bounds_max = {-10.0F, 50.0F, 5.0F};
    wide.meshes.push_back(mast);
    const auto two = eawr::units::detail::collision_half_extents(wide, frames.value());
    expect(two && two->first.raw() == raw(100) && two->second.raw() == raw(40), "two meshes: the union box's half extents");
    auto strict = eawr::units::prepare_galactic_collision_bounds(wide);
    expect(strict && strict.value().min.z.raw() == raw(-5) && strict.value().max.z.raw() == raw(5),
        "GC collision bounds reuse all collision mesh corners");
    wide.bones[0].relative_transform[11] = 7.0F;
    strict = eawr::units::prepare_galactic_collision_bounds(wide);
    expect(strict && strict.value().min.z.raw() == raw(2) && strict.value().max.z.raw() == raw(12),
        "GC collision bounds retain reference bone translation");
    wide.meshes[0].collidable = wide.meshes[1].collidable = false;
    wide.meshes[0].bounds_min.z = -1000.0F;
    strict = eawr::units::prepare_galactic_collision_bounds(wide);
    expect(strict && strict.value().min == point(raw(-1), raw(-1), raw(-1)) && strict.value().max == point(raw(1), raw(1), raw(1)),
        "no collision-enabled meshes use the sourced unit box regardless of render bounds");
    wide.meshes[0].collidable = true; wide.meshes[0].bone = 999;
    expect(!eawr::units::prepare_galactic_collision_bounds(wide), "missing collision mesh bone refuses");
    wide.meshes[0].bone = 0; wide.meshes[0].bounds_min.z = std::numeric_limits<float>::quiet_NaN();
    expect(!eawr::units::prepare_galactic_collision_bounds(wide), "malformed collision bounds cannot become the no-mesh fallback");
    wide.meshes[0].bounds_min.z = 6.0F;
    expect(!eawr::units::prepare_galactic_collision_bounds(wide), "reversed collision bounds refuse");
}


void engine_disable_durations() {
    for (const auto duration : {"", "0", "-1", "-0.25", "2.1", "20", "3601"}) {
        TempTree tree;
        auto xml = units_xml("3600", "Engine_Disable_Test");
        const auto start = xml.find("<Projectile Name=\"Proj_Test_Small\">")
            + std::string_view{"<Projectile Name=\"Proj_Test_Small\">"}.size();
        xml.insert(start, "<Projectile_Disables_Engines_When_Power_Drained>Yes</Projectile_Disables_Engines_When_Power_Drained>"
            + (std::string_view(duration).empty() ? std::string{} : "<Projectile_Disable_Engines_Duration>"
                + std::string(duration) + "</Projectile_Disable_Engines_Duration>"));
        write_fixture(tree.root, xml);
        const auto loaded = load(tree.root, models(-40.0F));
        expect(loaded.tables.has_value(), "EN-08: duration fixture loads");
        if (!loaded.tables) continue;
        expect(!has_row(loaded.tables->unresolved, "Proj_Test_Small", "Projectile_Disable_Engines_Duration"),
            "EN-08: an absent duration is a supported default");
        const auto combat = eawr::units::combat_table(*loaded.tables);
        expect(static_cast<bool>(combat), "EN-08: absent, negative, stock and long durations bind");
        if (!combat) continue;
        const auto expected = std::string_view(duration).starts_with('-')
            ? eawr::sim::tactical::indefinite_engine_disable_frames
            : std::string_view(duration) == "2.1" ? 62U : std::string_view(duration) == "20" ? 600U : std::string_view(duration) == "3601" ? 108030U : 0U;
        bool found = false;
        for (const auto& profile : combat.value().profiles) {
            for (const auto& weapon : profile.weapons) {
                if (!weapon.shot || !weapon.shot->disable_engines_frames) continue;
                found = true;
                expect(*weapon.shot->disable_engines_frames == expected, "EN-08: duration maps to the sourced frame rule");
            }
        }
        expect(found, "EN-08: enabled projectile reaches a weapon profile");
        expect(static_cast<bool>(eawr::sim::tactical::validate_combat(combat.value())),
            "EN-08: bound duration passes simulation validation");
    }
}

bool space_unit_definition(const eawr::data::Catalog& catalog, const eawr::data::Definition& definition) {
    // Inspect parsed ancestry before resolving: unrelated projectile variants do
    // not belong to the combat-unit guard. Selected units still resolve normally,
    // so their missing bases and cycles remain errors.
    // A projectile may author a space model without being a combat unit.
    if (eawr::units::detail::iequals(definition.type_name, "Projectile")) return false;
    std::vector<const eawr::data::Definition*> seen;
    for (const auto* current = &definition; current != nullptr;) {
        if (std::find(seen.begin(), seen.end(), current) != seen.end()) break;
        seen.push_back(current);
        for (const auto kind : {"SpaceUnit", "Squadron", "StarBase"})
            if (eawr::units::detail::iequals(current->type_name, kind)) return true;
        const eawr::data::XmlNode* parent = nullptr;
        for (const auto& tag : current->root.children) {
            if (eawr::units::detail::iequals(tag.name, "Space_Model_Name")) return true;
            if (!parent && eawr::units::detail::iequals(tag.name, "Variant_Of_Existing_Type")) parent = &tag;
        }
        current = parent ? catalog.find(eawr::units::detail::trim(parent->raw_text),
            eawr::data::Category::game_object) : nullptr;
    }
    return false;
}

// Flush load-time phases before a large installed-content decode can page.
void guard_memory_phase(const std::string_view phase, const std::string_view type = {}) {
    std::uint64_t private_bytes = 0, working_set_bytes = 0;
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = static_cast<DWORD>(sizeof(counters));
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
            static_cast<DWORD>(sizeof(counters)))) {
        private_bytes = counters.PrivateUsage;
        working_set_bytes = counters.WorkingSetSize;
    }
#endif
    std::cout << "Guard phase " << phase << " type=" << type << " private_bytes=" << private_bytes
              << " working_set_bytes=" << working_set_bytes << std::endl;
}

// Only the installed-mod regression reports authored resolution defects instead
// of failing catalog admission. The catalog's strict resolve contract is unchanged.
std::vector<std::string> guard_resolved_space_types(const eawr::data::Catalog& catalog,
    std::vector<std::string>& authored_defects) {
    std::vector<std::string> types;
    for (const auto& definition : catalog.definitions()) {
        if (!definition.namespace_winner || definition.category != eawr::data::Category::game_object) continue;
        if (!space_unit_definition(catalog, definition)) continue;
        const auto object = catalog.resolve(definition.id, definition.category);
        if (!object) {
            authored_defects.push_back(definition.type_name + " '" + definition.id + "': "
                + eawr::core::format_diagnostic(object.error()));
            continue;
        }
        types.push_back(definition.id);
    }
    return types;
}

bool guard_turret_refusal(const std::string_view message) {
    for (const auto marker : {"invalid manual turret", "invalid object turret", "HPT-09:", "unusable bone axes"})
        if (message.find(marker) != std::string_view::npos) return true;
    return false;
}

std::vector<std::string> guard_combat_profiles(eawr::units::UnitTables tables,
    std::vector<std::string>& authored_defects, std::vector<std::string>& turret_refusals,
    std::vector<eawr::core::Diagnostic>& notes) {
    // Keep the loaded projectile/priority lookup collections; bind and validate
    // each unit independently so another unit's footprint cannot abort its check.
    auto units = std::move(tables.units);
    std::vector<std::string> admitted;
    for (const auto& unit : units) {
        tables.units.assign(1, unit);
        const auto combat = eawr::units::combat_table(tables, eawr::units::ContentErrors::strict, &notes);
        if (!combat) {
            const auto defect = unit.id + ": " + eawr::core::format_diagnostic(combat.error());
            (guard_turret_refusal(combat.error().message) ? turret_refusals : authored_defects).push_back(defect);
            continue;
        }
        const auto* profile = combat.value().find(eawr::assets::object_type_crc(unit.id));
        if (profile == nullptr) continue;
        admitted.push_back(unit.id);
        // #10068 (DG-41): an owner without a box of its own that hangs collision meshes on its hardpoints (a mod's
        // skeleton-only satellite grid) still collides: its profile carries the derived box and the attached meshes.
        if (!unit.collision_meshes.empty() && !unit.model_collision_box) {
            expect(profile->collision.has_value() && !profile->meshes.empty(),
                "DG-41: " + unit.id + " has collision meshes, so its combat profile collides");
        }
    }
    return admitted;
}

void independent_guard_profiles() {
    TempTree tree;
    write_fixture(tree.root, units_xml("3600", "Guard_Profile_Test"));
    auto loaded = load(tree.root, models(-40.0F));
    expect(loaded.tables.has_value(), "independent guard profile fixture loads");
    if (!loaded.tables) return;
    const auto* good = loaded.tables->find("Test_Frigate");
    expect(good != nullptr, "independent guard profile fixture has its valid unit");
    if (!good) return;
    auto bad = *good;
    bad.id = "Guard_Invalid_Footprint";
    bad.scale_factor = Fixed::from_raw(Fixed::scale);
    bad.footprint.collision_x = bad.footprint.collision_y = Fixed::from_raw(Fixed::scale);
    bad.footprint.custom_soft_radius = Fixed::from_raw(raw(eawr::sim::tactical::max_combat_distance + 1));
    loaded.tables->units = {bad, *good};
    eawr::core::LoadNoteBuffer load_notes;
    const auto combat = eawr::units::combat_table(*loaded.tables, eawr::units::ContentErrors::strict,
        nullptr, &load_notes);
    expect(static_cast<bool>(combat), "synthetic strict combat accepts the normalized footprint");
    if (combat) {
        const auto& footprints = combat.value().footprints;
        const auto footprint = std::find_if(footprints.begin(), footprints.end(), [&](const auto& value) {
            return value.type_id == eawr::assets::object_type_crc(bad.id);
        });
        expect(footprint != footprints.end()
            && footprint->radius == Fixed::from_raw(raw(eawr::sim::tactical::max_motion_coordinate)),
            "synthetic strict combat clamps the footprint radius to the supported maximum");
    }
    eawr::core::LoadNoteCollector collector;
    collector.merge(load_notes);
    const auto captured = collector.snapshot();
    expect(captured.size() == 1 && captured.front().code == "EAWR-LOAD-0157"
        && captured.front().object == bad.id && captured.front().tag == "Custom_Soft_Footprint_Radius"
        && captured.front().effective_value == std::to_string(eawr::sim::tactical::max_motion_coordinate),
        "synthetic strict combat emits exactly one footprint clamp note with the effective radius");
    std::vector<std::string> defects, refusals;
    std::vector<eawr::core::Diagnostic> notes;
    const auto admitted = guard_combat_profiles(*loaded.tables, defects, refusals, notes);
    expect(defects.empty() && refusals.empty() && admitted.size() == 2
        && std::find(admitted.begin(), admitted.end(), bad.id) != admitted.end()
        && std::find(admitted.begin(), admitted.end(), "Test_Frigate") != admitted.end(),
        "installed guard admits both the normalized footprint and the independent valid profile");
    expect(guard_turret_refusal("combat table: invalid manual turret of weapon 16")
        && guard_turret_refusal("HPT-09: authored turret frame shear exceeds 1/256")
        && !guard_turret_refusal("Turret_Unit: combat table: invalid target footprint"),
        "installed guard distinguishes turret-frame refusals from unrelated authored defects");
}

void space_unit_guard_selection() {
    TempTree tree;
    auto xml = units_xml("3600", "Guard_Select_Test");
    xml.insert(xml.rfind("</Objects>"),
        "<Projectile Name=\"Guard_Unrelated_Projectile\">"
        "<Variant_Of_Existing_Type>Guard_Missing_Base</Variant_Of_Existing_Type>"
        "<Space_Model_Name>guard_projectile.alo</Space_Model_Name></Projectile>"
        "<SpaceUnit Name=\"Guard_Broken_Unit\">"
        "<Variant_Of_Existing_Type>Guard_Missing_Base</Variant_Of_Existing_Type></SpaceUnit>"
        "<SpaceUnit Name=\"Guard_Second_Broken_Unit\">"
        "<Variant_Of_Existing_Type>Guard_Other_Missing_Base</Variant_Of_Existing_Type></SpaceUnit>"
        "<Planet Name=\"Guard_Dangling_Planet\">"
        "<Variant_Of_Existing_Type>Guard_Missing_Planet_Base</Variant_Of_Existing_Type></Planet>"
        "<Planet Name=\"Guard_Planet_Base\"><Terrain>Temperate</Terrain></Planet>"
        "<Planet Name=\"Guard_Intact_Planet\">"
        "<Variant_Of_Existing_Type>Guard_Planet_Base</Variant_Of_Existing_Type></Planet>"
        "<SpaceProp Name=\"Guard_Model_Base\"><Space_Model_Name>guard.alo</Space_Model_Name></SpaceProp>"
        "<SpaceProp Name=\"Guard_Inherited_Model\">"
        "<Variant_Of_Existing_Type>Guard_Model_Base</Variant_Of_Existing_Type></SpaceProp>");
    write_fixture(tree.root, xml);
    const std::array mounts{eawr::vfs::MountSpec{"base", tree.root, "data", {}}};
    auto filesystem = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(filesystem), "Remake guard selection fixture mounts");
    if (!filesystem) return;
    auto loaded = eawr::data::load_catalog(filesystem.value(), eawr::data::Profile::foc);
    expect(static_cast<bool>(loaded), "Remake guard selection uses non-strict catalog admission");
    if (!loaded) return;
    const auto& catalog = loaded.value().catalog;
    for (const auto& [name, selected] : std::array{
            std::pair{"Guard_Unrelated_Projectile", false}, std::pair{"Guard_Broken_Unit", true},
            std::pair{"Guard_Inherited_Model", true}}) {
        const auto* definition = catalog.find(name, eawr::data::Category::game_object);
        expect(definition && space_unit_definition(catalog, *definition) == selected,
            "Remake guard selects space definitions, including inherited models, before resolution");
    }
    const auto broken = catalog.resolve("Guard_Broken_Unit", eawr::data::Category::game_object);
    expect(!broken && broken.error().code == "EAWR-XML-0008",
        "Remake guard retains missing-base failure for a selected unit");
    std::vector<std::string> authored_defects;
    const auto retained = guard_resolved_space_types(catalog, authored_defects);
    expect(authored_defects.size() == 2
        && std::any_of(authored_defects.begin(), authored_defects.end(), [](const auto& defect) {
            return defect.find("Guard_Broken_Unit") != std::string::npos && defect.find("EAWR-XML-0008") != std::string::npos;
        })
        && std::any_of(authored_defects.begin(), authored_defects.end(), [](const auto& defect) {
            return defect.find("Guard_Second_Broken_Unit") != std::string::npos && defect.find("EAWR-XML-0008") != std::string::npos;
        }), "installed guard collects every authored missing-base defect without changing strict resolution");
    expect(std::find(retained.begin(), retained.end(), "Test_Frigate") != retained.end()
        && std::find(retained.begin(), retained.end(), "Guard_Inherited_Model") != retained.end()
        && std::find(retained.begin(), retained.end(), "Guard_Broken_Unit") == retained.end(),
        "installed guard retains resolved space units after collecting authored defects");
    const auto unrelated = catalog.resolve("Guard_Unrelated_Projectile", eawr::data::Category::game_object);
    expect(!unrelated && unrelated.error().code == "EAWR-XML-0008",
        "Remake guard selection does not repair an unrelated authored defect");

    // CGS-22: the shared stock-name resolution skips exactly the absent-base and undefined-name cases, once per name, however many sites ask
    // (space-entry type table, planet locations, the unit-table name set), and a skipped name stays in one shared set.
    {
        eawr::campaign::StockNameSkips skips;
        const auto first = eawr::campaign::resolve_stock_name(catalog, "Guard_Broken_Unit",
            eawr::data::Category::game_object, "galactic type", skips);
        const auto again = eawr::campaign::resolve_stock_name(catalog, "Guard_Broken_Unit",
            eawr::data::Category::game_object, "stock type name", skips);
        expect(first && !first.value() && again && !again.value() && skips.notes.size() == 1
            && skips.contains("GUARD_BROKEN_UNIT") && skips.notes.front().code == "EAWR-XML-0008"
            && skips.notes.front().action == eawr::core::LoadAction::skipped_object
            && skips.notes.front().object == "Guard_Broken_Unit" && skips.notes.front().line.has_value() && *skips.notes.front().line != 0,
            "CGS-22: a type site and a name-set site skip the same absent-base type with ONE load note carrying its source line");
        const auto fine = eawr::campaign::resolve_stock_name(catalog, "Guard_Inherited_Model",
            eawr::data::Category::game_object, "galactic type", skips);
        expect(fine && fine.value() && !skips.contains("Guard_Inherited_Model") && skips.notes.size() == 1,
            "CGS-22 negative control: a resolvable type is returned, not skipped");
        const auto absent = eawr::campaign::resolve_stock_name(catalog, "Guard_Not_Defined_Anywhere",
            eawr::data::Category::game_object, "planet", skips);
        expect(absent && !absent.value() && skips.contains("Guard_Not_Defined_Anywhere") && skips.notes.size() == 2
            && skips.notes.back().code == "EAWR-XML-0007" && skips.notes.back().action == eawr::core::LoadAction::skipped_object
            && skips.notes.back().object == "Guard_Not_Defined_Anywhere",
            "CGS-22: a name defined in no loaded object file is skipped with one load note (undefined-name code)");
        const auto absent_again = eawr::campaign::resolve_stock_name(catalog, "Guard_Not_Defined_Anywhere",
            eawr::data::Category::game_object, "stock type name", skips);
        expect(absent_again && !absent_again.value() && skips.notes.size() == 2,
            "CGS-22: an undefined name asked by a second site is still one load note");
        // F1: the AI selection content (prepare_ai_selection_content) and the auto-resolve/AI planet sites decide a planet
        // with the same predicate on the same resolve; a dangling planet base is skipped, any other failure is not.
        const auto planet_skipped = [&](const char* name) {
            const auto resolved = catalog.resolve(name, eawr::data::Category::game_object);
            return !resolved && eawr::campaign::stock_name_skippable(resolved.error());
        };
        expect(planet_skipped("Guard_Dangling_Planet"),
            "CGS-22: a planet whose variant base is absent is skipped by the AI selection content path");
        expect(!planet_skipped("Guard_Intact_Planet") && catalog.resolve("Guard_Intact_Planet", eawr::data::Category::game_object),
            "CGS-22 negative control: a planet with a resolvable base is kept");
        expect(planet_skipped("Guard_Not_Defined_Anywhere") && !catalog.resolve("Guard_Not_Defined_Anywhere", eawr::data::Category::game_object),
            "CGS-22: a planet name defined in no loaded object file is skipped like a dangling base");
    }
}

// #4985: a teammate's mod shipyard through the real Remake chain. Two humans share a team; the shipyard of
// the first (a SpaceBuildable, not a StarBase) must be selectable by the ally (WSU-16 community flag) and the
// ally's purchase must pass the session's production query. The Remake base maps all declare capacity 1, so the
// fixture uses a loose Remake map found by name; on its new-marker layout two allies share one faction (team 0)
// and an enemy holds team 1 (validate_setup_slots).
// `mod` is the Remake chain as the owner plays it (EAWR_REMAKE_MOD_CHAIN, leaf first) or, on a host that cannot hand the
// chain over, the single base item (`chained` false): the Holdouts layer's maps are then out of reach and the skip says so.
int remake_ally_shipyard(const std::filesystem::path& game, const std::filesystem::path& mod, const bool chained,
                         const std::string& map_stem, const std::string& team_faction, const std::string& enemy_faction,
                         const std::string& producer) {
    const auto fail = [](const eawr::core::Diagnostic& diagnostic) {
        std::cerr << eawr::core::format_diagnostic(diagnostic) << '\n';
        return 1;
    };
    auto roots = eawr::vfs::mod_chain_roots(mod);
    for (const auto& [name, root] : roots) {
        if (!std::filesystem::is_directory(root)) {
            if (root.empty()) std::cout << "SKIP: empty entry in EAWR_REMAKE_MOD_CHAIN (" << name << ")\n";
            else std::cout << "SKIP: Remake chain layer is not installed: " << name << " (" << root.string() << ")\n";
            return 77;
        }
    }
    std::string mounted_layers;
    for (const auto& [name, root] : roots) {
        const auto item = root.filename() == "Data" ? root.parent_path().filename() : root.filename();
        mounted_layers += (mounted_layers.empty() ? "" : ", ") + item.string();
    }
    roots.emplace_back("expansion", game / "corruption" / "Data");
    roots.emplace_back("base", game / "GameData" / "Data");
    auto chain = eawr::vfs::resolve_manifest_chain(roots);
    if (!chain) return fail(chain.error());
    std::vector<eawr::vfs::MountSpec> specs;
    for (auto& layer : chain.value()) specs.push_back(std::move(layer.mount));
    auto filesystem = eawr::vfs::Vfs::mount(specs);
    if (!filesystem) return fail(filesystem.error());
    auto catalog = eawr::data::load_catalog_strict(filesystem.value(), eawr::data::Profile::remake);
    if (!catalog) return fail(catalog.error());
    auto map_records = filesystem.value().enumerate("data/art/maps/", ".ted");
    if (!map_records) return fail(map_records.error());
    const auto map_record = std::find_if(map_records.value().begin(), map_records.value().end(), [&](const auto& record) {
        std::string path = record.canonical_path;
        std::transform(path.begin(), path.end(), path.begin(), [](const unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return path == "data/art/maps/" + map_stem + ".ted";
    });
    if (map_record == map_records.value().end()) {
        std::cout << "SKIP: the mounted Remake layers (" << mounted_layers << (chained ? ", the chain" : ", the base item only")
                  << ") have no map " << map_stem;
        // This test's map ships in the Holdouts layer: name it only when that layer is the one missing.
        if (map_stem == "_mp_space_sco_geonosis" && mounted_layers.find("2794270450") == std::string::npos)
            std::cout << "; it ships in the Holdouts layer (workshop item 2794270450), which is not mounted"
                      << (chained ? "" : ": run on a host that hands over the whole chain (EAWR_REMAKE_MOD_CHAIN is unset here)");
        std::cout << '\n';
        return 77;
    }
    eawr::skirmish::FixtureOptions options;
    options.map = map_record->canonical_path;
    options.slots = std::vector<eawr::skirmish::LobbySlot>{
        {1, team_faction, 0, true, {}, {}}, {2, team_faction, 0, true, {}, {}}, {3, enemy_faction, 1, true, {}, {}}};
    auto fixture = eawr::skirmish::fixture_from_options(options, filesystem.value(), catalog.value().catalog);
    if (!fixture) return fail(fixture.error());
    eawr::scene::VfsAssetCache cache(filesystem.value());
    eawr::units::LoadInput input;
    input.catalog = &catalog.value().catalog;
    input.filesystem = &filesystem.value();
    input.model = cache.access().model;
    input.space_map = fixture.value().map;
    auto tables = eawr::units::load_unit_tables(input);
    if (!tables) return fail(tables.error());
    auto inputs = eawr::skirmish::read_start_inputs(fixture.value(), filesystem.value(),
        catalog.value().catalog, tables.value());
    if (!inputs) return fail(inputs.error());
    const auto* shipyard = tables.value().find(producer);
    expect(shipyard != nullptr, "the Remake producer type loads");
    if (shipyard == nullptr) return 1;
    expect(shipyard->kind != eawr::units::UnitKind::station && !shipyard->capture_point,
        "#4985: the Remake shipyard is neither a StarBase station nor a capture point");
    expect(shipyard->station_community_property,
        "#4985: the Remake shipyard inherits Is_Community_Property, so its ally may select it");
    auto start = eawr::skirmish::build_start(fixture.value(), inputs.value());
    if (!start) return fail(start.error());
    auto content = eawr::skirmish::session_content(tables.value(), eawr::skirmish::human_slots(fixture.value()));
    if (!content) return fail(content.error());
    auto economy = eawr::skirmish::economy_rules(start.value(), inputs.value(), tables.value());
    if (!economy) return fail(economy.error());
    const auto producer_type = eawr::skirmish::type_id(producer);
    eawr::sim::tactical::FactionId builder_id{};
    for (const auto& player : start.value().players) if (player.player.player_id == 1) builder_id = player.player.faction_id;
    // Every other mod shipyard that authors a build menu (not a StarBase, a capture point, nor an under-construction
    // placeholder such as UC_*_Shipyard, which has no menu) carries the same flag.
    std::size_t shipyards = 0;
    for (const auto& unit : tables.value().units) {
        if (unit.id.size() < 9 || unit.id.compare(unit.id.size() - 9, 9, "_Shipyard") != 0) continue;
        if (unit.kind == eawr::units::UnitKind::station || unit.capture_point) continue;
        const auto unit_type = eawr::skirmish::type_id(unit.id);
        const bool has_menu = std::any_of(start.value().players.begin(), start.value().players.end(), [&](const auto& player) {
            return economy.value().menu(unit_type, player.player.faction_id) != nullptr;
        });
        if (!has_menu) continue;
        ++shipyards;
        expect(unit.station_community_property, "#4985: shipyard " + unit.id + " is selectable by an ally");
    }
    expect(shipyards >= 1, "the Remake chain authors at least one shipyard with a build menu");
    const auto* menu = economy.value().menu(producer_type, builder_id);
    expect(menu != nullptr, "the Remake shipyard authors a menu for its owner's faction");
    if (menu == nullptr) return 1;
    const auto offered = std::find_if(menu->options.begin(), menu->options.end(), [](const auto& option) {
        return option.available && option.kind == eawr::sim::tactical::BuildKind::unit;
    });
    expect(offered != menu->options.end(), "the owner-faction menu offers an available unit");
    if (offered == menu->options.end()) return 1;
    auto setup = start.value().setup;
    eawr::sim::EntityId entity = 1;
    for (const auto& unit : setup.units) entity = std::max(entity, unit.entity_id + 1);
    setup.units.push_back({entity, producer_type, 1, setup.units.empty() ? eawr::sim::math::Vec3{} : setup.units.front().position,
        eawr::sim::math::identity_quat(), {}});
    const auto& bound = content.value();
    auto session = eawr::sim::tactical::TacticalSession::create(setup, bound.sensors, bound.durability, bound.motion,
        std::nullopt, bound.combat, eawr::skirmish::victory_rules(start.value(), tables.value()), bound.abilities,
        economy.value(), bound.map_box);
    if (!session) return fail(session.error());
    expect(session.value().build_option(1, entity, offered->type) != nullptr,
        "the owner buys from its Remake shipyard");
    expect(session.value().build_option(2, entity, offered->type) != nullptr,
        "#4985: the allied buyer passes the production query at its teammate's Remake shipyard");
    std::cout << "Remake ally shipyard: " << producer << " owner/buyer " << team_faction << " enemy " << enemy_faction
              << " shipyards " << shipyards << " unit " << offered->type << " failures " << failures << '\n';
    return failures == 0 ? 0 : 1;
}

} // namespace

using namespace unit_tables_test_support;

int main(const int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--mod-loadability") {
        ability_limits();
        return failures == 0 ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--class-labels") {
        class_labels();
        return failures == 0 ? 0 : 1;
    }
    const bool bounded_guard = argc >= 2 && std::string_view(argv[1]) == "--remake-combat-guard-bounded";
    if (bounded_guard || (argc == 2 && std::string_view(argv[1]) == "--remake-combat-guard")) {
        const auto game = eawr::testing::environment("EAWR_EAW_GAME_ROOT");
        // The submod chain when the host has it (EAWR_REMAKE_MOD_CHAIN), else the base Remake item alone (legacy #6382).
        const auto mount = eawr::testing::remake_mount();
        if (!game || game->empty() || !mount || mount->mod_root.empty()) {
            std::cout << "SKIP: Remake chain not configured; set EAWR_EAW_GAME_ROOT and EAWR_REMAKE_MOD_ROOT\n";
            return 77;
        }
        auto roots = eawr::vfs::mod_chain_roots(std::filesystem::path(mount->mod_root));
        for (const auto& [name, root] : roots) {
            if (!std::filesystem::is_directory(root)) {
                std::cout << "SKIP: Remake chain layer is not installed: " << name << '\n';
                return 77;
            }
        }
        roots.emplace_back("expansion", std::filesystem::path(*game) / "corruption" / "Data");
        roots.emplace_back("base", std::filesystem::path(*game) / "GameData" / "Data");
        const auto fail = [](const eawr::core::Diagnostic& diagnostic) {
            std::cerr << eawr::core::format_diagnostic(diagnostic) << '\n';
            return 1;
        };
        guard_memory_phase("mount-begin");
        auto chain = eawr::vfs::resolve_manifest_chain(roots);
        if (!chain) return fail(chain.error());
        std::vector<eawr::vfs::MountSpec> specs;
        for (auto& layer : chain.value()) specs.push_back(std::move(layer.mount));
        auto filesystem = eawr::vfs::Vfs::mount(specs);
        if (!filesystem) return fail(filesystem.error());
        guard_memory_phase("catalog-begin");
        // Parsed-content admission reports unrelated authored defects separately.
        auto catalog = eawr::data::load_catalog(filesystem.value(), eawr::data::Profile::remake);
        if (!catalog) return fail(catalog.error());
        guard_memory_phase("catalog-end");
        std::vector<std::string> authored_defects;
        auto types = guard_resolved_space_types(catalog.value().catalog, authored_defects);
        expect(!types.empty(), "Remake combat guard discovers unit types from parsed content");
        if (bounded_guard && argc > 2) {
            std::vector<std::string> selected;
            for (int index = 2; index < argc; ++index) {
                const std::string name = argv[index];
                expect(std::find(types.begin(), types.end(), name) != types.end(),
                    "bounded Remake guard filter names a resolved space type");
                if (std::find(selected.begin(), selected.end(), name) == selected.end()) selected.push_back(name);
            }
            if (failures != 0) return 1;
            types = std::move(selected);
        }
        guard_memory_phase("selection-end");
        std::int64_t max_shear_raw{};
        std::vector<eawr::core::Diagnostic> notes;
        std::vector<std::string> turret_refusals, admitted, loaded;
        std::size_t loaded_count = 0;
        const auto load_and_bind = [&](const eawr::vfs::Vfs& content, const std::vector<std::string>& selected) {
            eawr::scene::VfsAssetCache cache(content);
            eawr::units::LoadInput input;
            input.catalog = &catalog.value().catalog;
            input.filesystem = &content;
            input.model = cache.access().model;
            input.types = selected;
            guard_memory_phase("tables-begin", bounded_guard ? selected.front() : "all");
            auto tables = eawr::units::load_unit_tables(input);
            if (!tables) { fail(tables.error()); return false; }
            guard_memory_phase("tables-end", bounded_guard ? selected.front() : "all");
            // Dependencies were loaded with the real loader; validate each selected owner once.
            if (bounded_guard) std::erase_if(tables.value().units,
                [&](const auto& unit) { return unit.id != selected.front(); });
            loaded_count += tables.value().units.size();
            for (const auto& unit : tables.value().units) loaded.push_back(unit.id);
            for (const auto& unit : tables.value().units) for (const auto& hardpoint : unit.hardpoints) {
                if (!hardpoint.manual_is_turret) continue;
                for (const auto* bone : {&hardpoint.attachment, &hardpoint.manual_turret, &hardpoint.manual_barrel}) {
                    if (!bone->axes) continue;
                    auto axes = *bone->axes;
                    bool usable = true;
                    for (auto& axis : axes) {
                        auto normalized = eawr::sim::math::normalize(axis);
                        if (!normalized) { usable = false; break; }
                        axis = normalized.value();
                    }
                    if (!usable) continue;
                    auto shear = eawr::units::detail::turret_frame_shear(axes);
                    if (!shear) { fail(shear.error()); return false; }
                    max_shear_raw = std::max(max_shear_raw, shear.value().raw());
                }
            }
            const auto accepted = guard_combat_profiles(std::move(tables).value(), authored_defects, turret_refusals, notes);
            admitted.insert(admitted.end(), accepted.begin(), accepted.end());
            guard_memory_phase("bind-end", bounded_guard ? selected.front() : "all");
            return true;
        };
        if (bounded_guard) {
            for (const auto& type : types) {
                guard_memory_phase("unit-begin", type);
                {
                    // The decoded-model store belongs to the VFS, not the cache wrapper.
                    // Release the entire closure before opening the next selected unit.
                    auto closure = eawr::vfs::Vfs::mount(specs);
                    if (!closure) return fail(closure.error());
                    if (!load_and_bind(closure.value(), {type})) return 1;
                }
                guard_memory_phase("unit-released", type);
            }
        } else if (!load_and_bind(filesystem.value(), types)) return 1;
        std::cout << "Configured chain max authored turret shear: Q24 " << max_shear_raw
                  << " / " << Fixed::scale << " = "
                  << static_cast<double>(max_shear_raw) / static_cast<double>(Fixed::scale) << '\n';
        std::cout << "Authored data defects (" << authored_defects.size() << "):\n";
        for (const auto& defect : authored_defects) std::cout << defect << '\n';
        for (const auto& note : notes) std::cout << eawr::core::format_diagnostic(note) << '\n';
        std::cout << "Turret-frame refusals (" << turret_refusals.size() << "):\n";
        for (const auto& refusal : turret_refusals) std::cerr << refusal << '\n';
        expect(turret_refusals.empty(), "Remake combat guard has zero turret-frame refusals");
        for (const auto name : {"Victory_Destroyer_Rep", "Tector_Star_Destroyer_Republic",
                 "AAA_Ship_Prop_Imp_Secutor", "Secutor_Inferno",
                 "Eclipse_Star_Dreadnought_P1", "Eclipse_Star_Dreadnought_P4", "E_Satellite_Defence_Grid"}) {
            const auto listed = [&](const auto& names) { return std::find(names.begin(), names.end(), name) != names.end(); };
            const auto& definitions = catalog.value().catalog.definitions();
            const bool defined = std::any_of(definitions.begin(), definitions.end(), [&](const auto& definition) {
                return definition.category == eawr::data::Category::game_object && definition.id == name;
            });
            // The Tector is a submod type: the base Remake item does not define it.
            if (!defined && !mount->chain && std::string_view(name) == "Tector_Star_Destroyer_Republic") {
                std::cout << "Regression unit " << name << ": not checked (a Remake submod type, and no submod chain here)\n";
                continue;
            }
            const bool found = listed(admitted);
            expect(found, "Remake combat guard admits the named regression unit");
            std::cout << "Regression unit " << name << ": "
                      << (found ? "admitted"
                          : !defined ? "REFUSED (not defined in the mounted data)"
                          : !listed(types) ? "REFUSED (defined, not selected as a space unit; see the authored data defects)"
                          : !listed(loaded) ? "REFUSED (selected, not loaded)"
                                            : "REFUSED (loaded, no combat profile; see the defects and refusals above)")
                      << '\n';
        }
        std::cout << "Remake combat guard: " << types.size() << " selected types, "
                  << loaded_count << " loaded, " << admitted.size()
                  << " combat profiles, " << failures << " failures\n";
        return failures == 0 ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--remake-ally-shipyard") {
        const auto game = eawr::testing::environment("EAWR_EAW_GAME_ROOT");
        const auto mount = eawr::testing::remake_mount();
        if (!game || game->empty() || !mount) {
            std::cout << "SKIP: Remake chain not configured; set EAWR_EAW_GAME_ROOT and EAWR_REMAKE_MOD_CHAIN (or EAWR_REMAKE_MOD_ROOT)\n";
            return 77;
        }
        return remake_ally_shipyard(*game, std::filesystem::path(mount->mod_root), mount->chain, "_mp_space_sco_geonosis", "Rebel",
            "Empire", "Rebel_Capital_Shipyard");
    }
    // A selected installed-mod battle, using the same faction dependency closure as the viewer.
    // Arguments supply all installed paths, the playable map and both faction names.
    if (argc == 7 && std::string_view(argv[1]) == "--battle-mod") {
        const auto fail = [](const eawr::core::Diagnostic& diagnostic) {
            std::cerr << eawr::core::format_diagnostic(diagnostic) << '\n';
            return 1;
        };
        auto roots = eawr::vfs::mod_chain_roots(std::filesystem::path(argv[3]));
        roots.emplace_back("expansion", std::filesystem::path(argv[2]) / "corruption" / "Data");
        roots.emplace_back("base", std::filesystem::path(argv[2]) / "GameData" / "Data");
        auto chain = eawr::vfs::resolve_manifest_chain(roots);
        if (!chain) return fail(chain.error());
        std::vector<eawr::vfs::MountSpec> specs;
        for (auto& layer : chain.value()) specs.push_back(std::move(layer.mount));
        auto filesystem = eawr::vfs::Vfs::mount(specs);
        if (!filesystem) return fail(filesystem.error());
        auto catalog = eawr::data::load_catalog_strict(filesystem.value(), eawr::data::Profile::remake);
        if (!catalog) return fail(catalog.error());
        eawr::skirmish::FixtureOptions options;
        options.map = argv[4];
        options.slots = std::vector<eawr::skirmish::LobbySlot>{
            {1, argv[5], 0, false, {}, {}}, {2, argv[6], 1, false, {}, {}}};
        auto fixture = eawr::skirmish::fixture_from_options(options, filesystem.value(), catalog.value().catalog);
        if (!fixture) return fail(fixture.error());
        eawr::scene::VfsAssetCache cache(filesystem.value());
        eawr::units::LoadInput input;
        input.catalog = &catalog.value().catalog;
        input.filesystem = &filesystem.value();
        input.model = cache.access().model;
        input.space_map = fixture.value().map;
        auto tables = eawr::units::load_unit_tables(input);
        if (!tables) return fail(tables.error());
        auto inputs = eawr::skirmish::read_start_inputs(fixture.value(), filesystem.value(),
            catalog.value().catalog, tables.value());
        if (!inputs) return fail(inputs.error());
        std::set<std::string> missing;
        const auto need = [&](const std::string& type) {
            if (!eawr::skirmish::roster_disabled_types().contains(eawr::skirmish::type_id(type))
                && !tables.value().find(type)) missing.insert(type);
        };
        for (const auto& slot : fixture.value().slots) {
            for (const auto& type : slot.fleet) need(type);
            for (const auto& forces : inputs.value().faction_forces) {
                if (!eawr::units::detail::iequals(forces.faction, slot.faction)) continue;
                for (const auto& type : forces.space_skirmish_default_forces) need(type);
            }
            const auto marker = "team_" + std::string(slot.team < 10 ? "0" : "")
                + std::to_string(slot.team) + "_space_station";
            for (const auto& placement : inputs.value().placements) {
                if (!placement.marker || !eawr::units::detail::iequals(placement.type, marker)) continue;
                for (const auto& candidate : placement.marker_for) {
                    for (const auto& affiliation : eawr::units::detail::tokens(candidate.affiliation))
                        if (eawr::units::detail::iequals(affiliation, slot.faction)) need(candidate.type);
                }
            }
        }
        if (!missing.empty()) {
            for (const auto type : eawr::units::pinned_m2_types()) input.types.emplace_back(type);
            input.types.insert(input.types.end(), missing.begin(), missing.end());
            for (const auto type : eawr::units::pinned_m2_obstacles()) input.obstacles.emplace_back(type);
            tables = eawr::units::load_unit_tables(input);
            if (!tables) return fail(tables.error());
            inputs = eawr::skirmish::read_start_inputs(fixture.value(), filesystem.value(),
                catalog.value().catalog, tables.value());
            if (!inputs) return fail(inputs.error());
        }
        print_rows("notes", tables.value().notes);
        print_rows("unresolved", tables.value().unresolved);
        auto start = eawr::skirmish::build_start(fixture.value(), inputs.value());
        if (!start) return fail(start.error());
        auto content = eawr::skirmish::session_content(tables.value(), eawr::skirmish::human_slots(fixture.value()));
        if (!content) return fail(content.error());
        auto fog = eawr::skirmish::fog_rules(inputs.value());
        if (!fog) return fail(fog.error());
        auto economy = eawr::skirmish::economy_rules(start.value(), inputs.value(), tables.value());
        if (!economy) return fail(economy.error());
        std::map<eawr::sim::tactical::PlayerId, std::string> factions;
        for (const auto& player : start.value().players) factions.emplace(player.player.player_id, player.faction);
        auto scoring = eawr::platform::BattleScoring::create(filesystem.value(), catalog.value().catalog,
            tables.value(), std::move(factions), fixture.value().map);
        if (!scoring) return fail(scoring.error());
        std::shared_ptr<const eawr::platform::BattleScoring> shared_scoring(std::move(scoring).value());
        auto journal = std::make_shared<eawr::script::foc::AiJournal>();
        auto ai = eawr::platform::live_ai(start.value(), inputs.value(), tables.value(), filesystem.value(), shared_scoring, journal);
        if (!ai) return fail(ai.error());
        if (ai.value().players.size() != 2) { std::cerr << "Expected two initialized AI players\n"; return 1; }
        const auto traits = eawr::skirmish::ai_setup(start.value(), inputs.value(), tables.value());
        std::map<eawr::sim::tactical::TypeId, const eawr::script::foc::AiType*> type_traits;
        for (const auto& type : traits.content.types) type_traits.emplace(type.type_id, &type);
        for (const auto& unit : start.value().setup.units) {
            if (std::find(ai.value().players.begin(), ai.value().players.end(), unit.owner) == ai.value().players.end()) continue;
            const auto type = type_traits.find(unit.type_id);
            if (type == type_traits.end()) continue;
            std::cout << "AI initial unit: player=" << unit.owner << ", unit=" << unit.entity_id
                      << ", type=" << type->second->name << ", locomotor=" << type->second->locomotor
                      << ", squadron=" << type->second->squadron << ", craft=" << type->second->craft
                      << ", ship_motion=" << (content.value().motion.find(unit.type_id) != nullptr)
                      << ", formation_motion=" << (content.value().motion.squadrons.find_squadron(unit.type_id) != nullptr) << '\n';
        }
        eawr::platform::LiveSession::Options live_options;
        live_options.workers = 2;
        live_options.pacing = eawr::platform::LiveSession::Pacing::driven;
        live_options.scripts = ai.value().scripts;
        const auto& bound = content.value();
        auto session = eawr::platform::LiveSession::start(
            eawr::skirmish::recording_setup(fixture.value(), start.value()), bound.sensors, bound.durability,
            bound.motion, bound.combat, live_options, eawr::skirmish::victory_rules(start.value(), tables.value()),
            fog.value(), bound.abilities, economy.value(), eawr::skirmish::map_box(inputs.value()));
        if (!session) return fail(session.error());
        auto& live = *session.value();
        live.advance_to(1);
        if (!live.wait_for(1, std::chrono::seconds(60))) {
            live.stop();
            if (const auto failure = live.failure()) return fail(*failure);
            std::cerr << "First simulation frame timed out\n";
            return 1;
        }
        std::cout << "battle first simulation frame reached with AI\n";
        live.advance_to(1800);
        const bool finished = live.wait_for(1800, std::chrono::seconds(600));
        live.stop();
        if (const auto failure = live.failure()) return fail(*failure);
        if (!finished) { std::cerr << "Battle did not complete 1800 ticks\n"; return 1; }
        const auto report = live.script_report();
        for (const auto& diagnostic : report.diagnostics) std::cerr << "AI diagnostic: " << diagnostic << '\n';
        const auto hashes = live.tick_hashes();
        std::map<eawr::sim::tactical::PlayerId, std::uint64_t> production, attacks, moves, guards;
        for (const auto& command : live.record().commands) {
            const auto player = command.key.player_id;
            if (std::holds_alternative<eawr::sim::tactical::BuyPayload>(command.payload)
                || std::holds_alternative<eawr::sim::tactical::PadBuildPayload>(command.payload)) ++production[player];
            if (std::holds_alternative<eawr::sim::tactical::AttackPayload>(command.payload)
                || std::holds_alternative<eawr::sim::tactical::AttackMovePayload>(command.payload)) ++attacks[player];
            if (std::holds_alternative<eawr::sim::tactical::MovePayload>(command.payload)) ++moves[player];
            if (std::holds_alternative<eawr::sim::tactical::GuardPayload>(command.payload)) ++guards[player];
            if (const auto* purchase = std::get_if<eawr::sim::tactical::BuyPayload>(&command.payload)) {
                const auto type = type_traits.find(purchase->type);
                std::cout << "AI production request: player=" << player << ", type="
                          << (type == type_traits.end() ? std::to_string(purchase->type) : type->second->name) << '\n';
            }
        }
        std::ofstream plan_trace("ai-plan-journal.tsv");
        plan_trace << "tick\tplayer\tplan\tgoal\ttarget\tevent\tdetail\n";
        std::map<std::pair<eawr::sim::tactical::PlayerId, std::string>, std::uint64_t> plan_events;
        for (const auto& row : journal->plans) {
            auto detail = row.detail;
            for (auto& character : detail) if (character == '\n' || character == '\r' || character == '\t') character = ' ';
            plan_trace << row.tick << '\t' << row.player << '\t' << row.plan << '\t' << row.goal << '\t'
                       << row.target << '\t' << row.event << '\t' << detail << '\n';
            ++plan_events[{row.player, row.event}];
        }
        plan_trace.close();
        if (!plan_trace) { std::cerr << "Cannot write AI plan diagnostic journal\n"; return 1; }
        for (const auto& [key, count] : plan_events)
            std::cout << "AI plan events: player=" << key.first << ", event=" << key.second << ", count=" << count << '\n';
        std::uint64_t free_runs{}, goals_scored{}, plans_attached{};
        for (const auto& row : journal->costs) {
            free_runs += row.freestore_runs; goals_scored += row.goals_evaluated; plans_attached += row.plans_attached;
        }
        std::cout << "AI services: freestore=" << free_runs << ", goals=" << goals_scored
                  << ", plans=" << plans_attached << ", dropped plan diagnostics=" << journal->plans_dropped << '\n';
        bool active = true;
        for (const auto player : ai.value().players) {
            std::cout << "AI activity: player=" << player << ", production=" << production[player]
                      << ", attacks=" << attacks[player] << ", moves=" << moves[player] << ", guards=" << guards[player] << '\n';
            active = active && production[player] != 0 && attacks[player] != 0;
        }
        std::cout << "battle acceptance: ticks=" << live.completed_tick()
                  << ", types=" << tables.value().units.size() << ", notes=" << tables.value().notes.size()
                  << ", AI players=" << ai.value().players.size() << ", script ticks=" << report.ticks
                  << ", AI diagnostics=" << report.diagnostics.size()
                  << ", rejected orders=" << live.rejected_orders().size()
                  << ", hash=" << (hashes.empty() ? std::string{} : hashes.back()) << '\n';
        if (!active) { std::cerr << "Each AI must issue production and attack orders\n"; return 1; }
        return 0;
    }
    if (argc == 2 && (std::string_view(argv[1]) == "--name-index-stock" || std::string_view(argv[1]) == "--name-index-mod"))
        return unit_name_index_installed(std::string_view(argv[1]) == "--name-index-mod");
    if (argc == 2 && (std::string_view(argv[1]) == "--script-named-stock" || std::string_view(argv[1]) == "--script-named-mod"))
        return unit_script_named_installed(std::string_view(argv[1]) == "--script-named-mod");
    if (argc == 2 && (std::string_view(argv[1]) == "--fleet-stock" || std::string_view(argv[1]) == "--fleet-remake"))
        return unit_fleet_reversal(std::string_view(argv[1]) == "--fleet-remake");
    if (argc == 2 && (std::string_view(argv[1]) == "--ability-lists-stock" || std::string_view(argv[1]) == "--ability-lists-remake"))
        return unit_ability_lists_installed(std::string_view(argv[1]) == "--ability-lists-remake");
    if (argc == 2 && (std::string_view(argv[1]) == "--name-index-gc-stock" || std::string_view(argv[1]) == "--name-index-gc-mod"))
        return unit_name_index_gc_start(std::string_view(argv[1]) == "--name-index-gc-mod");
    if (argc == 2 && std::string_view(argv[1]) == "--fire-bones-installed") {
        const auto root = eawr::testing::environment("EAWR_EAW_GAME_ROOT");
        if (!root || root->empty()) return 77;
        foc_fleet(false, true);
        return failures == 0 ? 0 : 1;
    }
    if (argc == 2 && (std::string_view(argv[1]) == "--installed"
        || std::string_view(argv[1]) == "--formation-deceleration-installed")) {
        const auto root = eawr::testing::environment("EAWR_EAW_GAME_ROOT");
        if (!root || root->empty()) return 77;
        foc_fleet(std::string_view(argv[1]) == "--formation-deceleration-installed");
        return failures == 0 ? 0 : 1;
    }
    // Installed compatibility checks use the real manifest chain and model cache.
    // Scan mode overlays the extracted effective XML above the installed assets.
    if (argc == 5 && (std::string_view(argv[1]) == "--engine-disable-mod"
        || std::string_view(argv[1]) == "--mod-loader-scan")) {
        const bool scan = std::string_view(argv[1]) == "--mod-loader-scan";
        auto roots = eawr::vfs::mod_chain_roots(std::filesystem::path(argv[3]));
        roots.emplace_back("expansion", std::filesystem::path(argv[2]) / "corruption" / "Data");
        roots.emplace_back("base", std::filesystem::path(argv[2]) / "GameData" / "Data");
        auto chain = eawr::vfs::resolve_manifest_chain(roots);
        if (!chain) { std::cerr << chain.error().message << '\n'; return 1; }
        std::vector<eawr::vfs::MountSpec> specs;
        if (scan) specs.push_back({"effective", std::filesystem::path(argv[4]) / "data", "data", {}});
        for (auto& layer : chain.value()) specs.push_back(std::move(layer.mount));
        auto filesystem = eawr::vfs::Vfs::mount(specs);
        if (!filesystem) { std::cerr << filesystem.error().message << '\n'; return 1; }
        auto catalog = eawr::data::load_catalog_strict(filesystem.value(), eawr::data::Profile::remake);
        if (!catalog) { std::cerr << catalog.error().message << '\n'; return 1; }
        eawr::scene::VfsAssetCache cache(filesystem.value());
        eawr::units::LoadInput input;
        input.catalog = &catalog.value().catalog;
        input.filesystem = &filesystem.value();
        input.model = cache.access().model;
        std::vector<std::string> types;
        std::size_t resolved = 0;
        if (scan) {
            for (const auto& definition : catalog.value().catalog.definitions()) {
                if (!definition.namespace_winner) continue;
                const auto object = catalog.value().catalog.resolve(definition.id, definition.category);
                if (!object) {
                    std::cout << "ERROR\tcatalog\t" << definition.id << '\t' << object.error().message << '\n';
                    ++failures;
                    continue;
                }
                ++resolved;
                if (definition.category == eawr::data::Category::game_object
                    && (object.value().value("Space_Model_Name") || definition.type_name == "Squadron"
                        || definition.type_name == "StarBase" || definition.type_name == "SpaceUnit"))
                    types.push_back(definition.id);
            }
        } else types.emplace_back(argv[4]);
        std::size_t loaded_count = 0;
        for (const auto& type : types) {
            input.types = {type};
            const auto tables = eawr::units::load_unit_tables(input);
            if (!tables) {
                std::cout << "ERROR\tunits\t" << type << '\t' << tables.error().message << '\n';
                ++failures;
                continue;
            }
            ++loaded_count;
            const auto check = [&](const std::string_view stage, const auto& result) {
                if (!result) {
                    std::cout << "ERROR\t" << stage << '\t' << type << '\t' << result.error().message << '\n';
                    ++failures;
                }
            };
            const auto combat = eawr::units::combat_table(tables.value());
            check("combat", combat);
            if (scan) {
                check("durability", eawr::units::durability_table(tables.value()));
                check("motion", eawr::units::motion_table(tables.value()));
                check("abilities", eawr::units::ability_table(tables.value()));
            } else {
                bool found = false;
                for (const auto& projectile : tables.value().projectiles) {
                    if (!projectile.disables_engines_when_power_drained || projectile.disable_engines_duration) continue;
                    found = true;
                    std::cout << "default-duration projectile\t" << projectile.id << '\n';
                }
                expect(found, "EN-08: installed type reaches an enabled projectile with no authored duration");
                if (combat) expect(static_cast<bool>(eawr::sim::tactical::validate_combat(combat.value())),
                    "EN-08: installed combat profile passes simulation validation");
            }
        }
        std::cout << "installed loader: resolved " << resolved << ", tactical types " << types.size()
                  << ", loaded " << loaded_count << ", failures " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--engine-disable") {
        engine_disable_durations();
        return failures == 0 ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--space-population") {
        space_population();
        check_movie_object();
        return failures == 0 ? 0 : 1;
    }
    // Targeted installed-mod regression: game root, mod chain, craft type. This uses
    // real XML inheritance and model resolution without starting a renderer.
    if (argc == 5 && (std::string_view(argv[1]) == "--bank-angle-mod"
        || std::string_view(argv[1]) == "--squadron-mod")) {
        auto roots = eawr::vfs::mod_chain_roots(std::filesystem::path(argv[3]));
        roots.emplace_back("expansion", std::filesystem::path(argv[2]) / "corruption" / "Data");
        roots.emplace_back("base", std::filesystem::path(argv[2]) / "GameData" / "Data");
        auto chain = eawr::vfs::resolve_manifest_chain(roots);
        if (!chain) { std::cerr << chain.error().message << '\n'; return 1; }
        std::vector<eawr::vfs::MountSpec> specs;
        for (auto& layer : chain.value()) specs.push_back(std::move(layer.mount));
        auto filesystem = eawr::vfs::Vfs::mount(specs);
        if (!filesystem) { std::cerr << filesystem.error().message << '\n'; return 1; }
        auto catalog = eawr::data::load_catalog_strict(filesystem.value(), eawr::data::Profile::remake);
        if (!catalog) { std::cerr << catalog.error().message << '\n'; return 1; }
        eawr::scene::VfsAssetCache cache(filesystem.value());
        eawr::units::LoadInput input;
        input.catalog = &catalog.value().catalog;
        input.filesystem = &filesystem.value();
        input.model = cache.access().model;
        input.types = {argv[4]};
        auto tables = eawr::units::load_unit_tables(input);
        if (!tables) { std::cerr << tables.error().message << '\n'; return 1; }
        auto motion = eawr::units::motion_table(tables.value());
        if (!motion) { std::cerr << motion.error().message << '\n'; return 1; }
        if (std::string_view(argv[1]) == "--squadron-mod") {
            namespace tactical = eawr::sim::tactical;
            const auto type = eawr::assets::object_type_crc(argv[4]);
            const auto* profile = motion.value().squadrons.find_squadron(type);
            expect(profile && !profile->members.empty(), "FL-02: installed squadron has a flight profile");
            if (!profile) return 1;
            expect(!has_row(tables.value().unresolved, argv[4], "Squadron_Offsets"),
                "FM-10: installed missing offsets are valid");
            tactical::TacticalSetup setup;
            setup.players = {{1, 1, 1, tactical::player_flag_commandable}};
            tactical::Squadron squadron{1, {}};
            setup.units.push_back({1, type, 1, {}, eawr::sim::math::identity_quat(), {}});
            std::size_t zero_offsets = 0;
            for (std::size_t index = 0; index < profile->members.size(); ++index) {
                const auto id = static_cast<eawr::sim::EntityId>(index + 2);
                setup.units.push_back({id, profile->members[index], 1, profile->offsets[index],
                    eawr::sim::math::identity_quat(), {}});
                squadron.members.push_back(id);
                if (profile->offsets[index] == Vec3{}) ++zero_offsets;
            }
            setup.squadrons.push_back(squadron);
            auto created = tactical::TacticalSession::create(setup, {}, {}, motion.value());
            if (!created) { std::cerr << created.error().message << '\n'; return 1; }
            auto session = std::move(created).value();
            const eawr::platform::ThreadWorkerAdapter executor(4);
            for (int tick = 0; tick < 40; ++tick) {
                const auto stepped = session.step(executor);
                if (!stepped) { std::cerr << stepped.error().message << '\n'; return 1; }
            }
            const auto groups = session.squadrons();
            expect(groups.size() == 1 && groups.front().members == squadron.members,
                "FL-02: installed team starts and advances with every authored member in order");
            std::cout << "installed squadron start: " << argv[4] << ", members=" << profile->members.size()
                      << ", zero_offsets=" << zero_offsets << ", ticks=40, hash=" << session.state_sha256()
                      << ", failures=" << failures << '\n';
            return failures == 0 ? 0 : 1;
        }
        const auto* craft = motion.value().squadrons.find_craft(eawr::assets::object_type_crc(argv[4]));
        expect(craft && craft->bank_angle == Fixed::from_raw(raw(360)),
            "FM-03: installed mod craft binds with its authored bank of 360");
        eawr::sim::tactical::TacticalSetup setup;
        setup.players = {{1, 1, 1, eawr::sim::tactical::player_flag_commandable}};
        expect(static_cast<bool>(eawr::sim::tactical::TacticalSession::create(setup, {}, {}, motion.value())),
            "FM-03: installed mod motion tables pass session creation");
        std::cout << "installed bank-angle loader: " << argv[4] << ", craft "
                  << motion.value().squadrons.craft.size() << ", failures " << failures << '\n';
        return failures == 0 ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--object-scripts") {
        object_script_inheritance();
        return failures == 0 ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--formation-deceleration") {
        synthetic_tables();
        return failures == 0 ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--land-companies") {
        land_companies();
        return failures == 0 ? 0 : 1;
    }
    if (argc != 1) return 1;
    for (const auto& [authored, expected] : std::vector<std::pair<std::string, int>>{
            {"12", 12}, {"0", 0}, {"-1", -1}, {"12tail", 12}, {"True", 0}, {"TBD", 5}, {"", 5}}) {
        TempTree tree;
        write_fixture(tree.root, units_xml("3600", "Queue_Test"));
        const auto path = tree.root / "XML" / "GameConstants.xml";
        std::ifstream file(path);
        std::string constants((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        file.close();
        if (!authored.empty()) constants.insert(constants.rfind("</GameConstants>"),
            "<Max_Build_Queue>" + authored + "</Max_Build_Queue>");
        write(path, constants);
        const auto loaded = load(tree.root, models(-40.0F));
        expect(loaded.tables.has_value(), "PU-14: authored queue integer loads through the unit-table XML path");
        if (!loaded.tables) continue;
        const auto& scalars = loaded.tables->constants.scalars;
        const auto limit = std::find_if(scalars.begin(), scalars.end(), [](const auto& row) { return row.tag == "Max_Build_Queue"; });
        if (authored.empty() || authored == "TBD") {
            expect(limit == scalars.end(), "PU-14: absent/placeholder queue limit preserves stock content identity");
        } else {
            expect(limit != scalars.end() && limit->value && limit->value->trunc_to_integer() == expected,
                "PU-14 / AU-82: the queue limit uses signed integer parsing, including trailing text");
        }
        expect(!has_row(loaded.tables->unresolved, "GameConstants", "Max_Build_Queue"),
            "PU-14: the optional queue override creates no missing-constant gap");
    }
    {
        for (const bool authored : {false, true}) {
            TempTree tree;
            auto xml = units_xml("3600", "Unit_Select_Test");
            const auto begin = xml.find("<Unit_Abilities_Data");
            const auto end = xml.find("</Unit_Abilities_Data>", begin) + std::string_view{"</Unit_Abilities_Data>"}.size();
            const std::string fields = authored
                ? "<Charge_Up_Seconds>2.1</Charge_Up_Seconds><Damage_Multiplier>5</Damage_Multiplier>" : "";
            xml.replace(begin, end - begin, "<Unit_Abilities_Data SubObjectList=\"Yes\"><Unit_Ability><Type>BLAST</Type>"
                "<Recharge_Seconds>90</Recharge_Seconds><GUI_Activated_Ability_Name>Test_Blast</GUI_Activated_Ability_Name>"
                "</Unit_Ability></Unit_Abilities_Data><Abilities SubObjectList=\"Yes\"><Blast_Ability Name=\"Test_Blast\">"
                "<Activation_Style>User_Input</Activation_Style>" + fields + "</Blast_Ability></Abilities>");
            write_fixture(tree.root, xml);
            const auto loaded = load(tree.root, models(-40.0F));
            expect(loaded.tables.has_value(), "BLAST required-field fixture loads");
            if (!loaded.tables) continue;
            if (authored) {
                const auto* ship = loaded.tables->find("Test_Frigate");
                expect(ship && !ship->special_abilities.empty() && ship->special_abilities.front().charged_blast
                        && ship->special_abilities.front().charged_blast->charge_frames == 62,
                    "TC-05: BLAST charge truncates after binary32 multiplication");
            }
            for (const auto tag : {"Charge_Up_Seconds", "Damage_Multiplier"}) {
                expect(has_row(loaded.tables->unresolved, "Test_Frigate", tag) == !authored,
                    "WHE-35/36: absent required BLAST field is reported; authored field has no gap");
            }
        }
    }
    {
        // FW-25: validated inherited flags apply independently of XML class.
        for (const auto& class_name : {"StarBase", "SpaceBuildable", "SpecialStructure", "SecondaryStructure", "Marker"}) {
            TempTree tree;
            auto xml = units_xml("3600", "Fog_Tag_Test");
            xml.insert(xml.rfind("</Objects>"), std::string("<") + class_name + " Name=\"Fog_Test\">"
                "<Variant_Of_Existing_Type>Test_Frigate</Variant_Of_Existing_Type>"
                "<Last_State_Visible_Under_FOW>Yes</Last_State_Visible_Under_FOW>"
                "<Initial_State_Visible_Under_FOW>True</Initial_State_Visible_Under_FOW>"
                "<Faction_Anim_Subindex>Neutral, 2</Faction_Anim_Subindex>"
                "<Faction_Anim_Subindex>neutral, 3</Faction_Anim_Subindex>"
                "<Land_Damage_Thresholds>1, 0.66, 0.33</Land_Damage_Thresholds><Land_Damage_Alternates>0, 1, 2</Land_Damage_Alternates>"
                "<Land_Damage_SFX>null, Hit_A, Hit_B</Land_Damage_SFX></" + class_name + ">");
            write_fixture(tree.root, xml);
            const std::array mounts{eawr::vfs::MountSpec{"base", tree.root, "data", {}}};
            auto filesystem = eawr::vfs::Vfs::mount(mounts);
            if (!filesystem) { expect(false, "fog flag fixture mounts"); continue; }
            auto catalog = eawr::data::load_catalog(filesystem.value(), eawr::data::Profile::foc);
            if (!catalog) { expect(false, "fog flag catalog loads"); continue; }
            eawr::units::LoadInput input;
            input.catalog = &catalog.value().catalog;
            input.filesystem = &filesystem.value();
            input.model = [&](const std::string_view path) -> const eawr::assets::Model* {
                static const auto assets = models(0);
                const auto found = assets.find(std::string(path));
                return found == assets.end() ? nullptr : &found->second;
            };
            input.types = {"Fog_Test"};
            auto loaded = eawr::units::load_unit_tables(input);
            expect(loaded && loaded.value().find("Fog_Test")
                && loaded.value().find("Fog_Test")->last_state_visible_under_fow
                && loaded.value().find("Fog_Test")->initial_state_visible_under_fow, "inherited fog flags load for every structure class");
            if (loaded) {
                expect(loaded.value().find("Fog_Test")->neutral_fog_animation_index == 2U,
                    "neutral faction animation uses the first matching validated row");
                const auto* staged = loaded.value().find("Fog_Test");
                expect(staged->damage_stages.size() == 3 && staged->damage_stages[2].alternate == 2
                        && staged->damage_stage_sfx == std::vector<std::string>({"null", "Hit_A", "Hit_B"}),
                    "WBS-01: a space object reads its damage stages and their sounds");
                auto changed = loaded.value();
                for (auto& type : changed.units) {
                    type.last_state_visible_under_fow = false;
                    type.initial_state_visible_under_fow = false;
                    type.neutral_fog_animation_index = 1U;
                    type.damage_stages.clear();
                    type.damage_stage_sfx.clear();
                }
                expect(eawr::units::content_identity(changed) == eawr::units::content_identity(loaded.value()),
                    "fog memory flags and damage stages leave the replay content identity unchanged");
            }
        }
    }
    {
        // WNO-45: only HIDE_WHEN_FOGGED or TEAM lets fog hide an object; a squadron container stays a team.
        TempTree tree;
        auto xml = units_xml("3600", "Never_Fogged_Test");
        xml.insert(xml.rfind("</Objects>"),
            "<SpaceUnit Name=\"Fog_Open\"><Variant_Of_Existing_Type>Test_Frigate</Variant_Of_Existing_Type>"
            "<SpaceBehavior>TARGETING, REVEAL, SIMPLE_SPACE_LOCOMOTOR</SpaceBehavior></SpaceUnit>"
            "<SpaceUnit Name=\"Fog_Team\"><Variant_Of_Existing_Type>Test_Frigate</Variant_Of_Existing_Type>"
            "<Behavior>SELECTABLE, TEAM</Behavior>"
            "<SpaceBehavior>TARGETING, REVEAL, SIMPLE_SPACE_LOCOMOTOR</SpaceBehavior></SpaceUnit>");
        write_fixture(tree.root, xml);
        const std::array mounts{eawr::vfs::MountSpec{"base", tree.root, "data", {}}};
        [&] {
            auto filesystem = eawr::vfs::Vfs::mount(mounts);
            if (!filesystem) { expect(false, "WNO-45: fog behaviour fixture mounts"); return; }
            auto catalog = eawr::data::load_catalog(filesystem.value(), eawr::data::Profile::foc);
            if (!catalog) { expect(false, "WNO-45: fog behaviour catalog loads"); return; }
            eawr::units::LoadInput input;
            input.catalog = &catalog.value().catalog;
            input.filesystem = &filesystem.value();
            input.model = [&](const std::string_view path) -> const eawr::assets::Model* {
                static const auto assets = models(0);
                const auto found = assets.find(std::string(path));
                return found == assets.end() ? nullptr : &found->second;
            };
            input.types = {"Fog_Open", "Fog_Team", "Test_Frigate", "Test_Squadron"};
            const auto loaded = eawr::units::load_unit_tables(input);
            const auto never = [&](const char* name) {
                const auto* unit = loaded ? loaded.value().find(name) : nullptr;
                return unit != nullptr && unit->never_fogged;
            };
            expect(loaded && never("Fog_Open"), "WNO-45: a type without HIDE_WHEN_FOGGED or TEAM is never fogged");
            expect(loaded && !never("Fog_Team") && !never("Test_Frigate") && !never("Test_Squadron"),
                "WNO-45: HIDE_WHEN_FOGGED, TEAM and squadron containers stay fog-bound");
            if (loaded) {
                auto changed = loaded.value();
                for (auto& type : changed.units) type.never_fogged = !type.never_fogged;
                expect(eawr::units::content_identity(changed) == eawr::units::content_identity(loaded.value()),
                    "WNO-45: the AI fog flag leaves the replay content identity unchanged");
            }
        }();
    }
    synthetic_tables();
    unit_name_index_contracts();
    decode_crew_contracts();
    community_structure_tables();
    script_named_lookup_types();
    story_script_literal_scan();
    for (const std::string value : {"", "Yes", "true", "1", "no", "0"}) {
        TempTree tree;
        auto xml = units_xml("3600", "Unit_Select_Test");
        const std::string behavior = "TARGETING,REVEAL , HIDE_WHEN_FOGGED, SIMPLE_SPACE_LOCOMOTOR";
        xml.replace(xml.find(behavior), behavior.size(), behavior + ", TURRET");
        const std::string fields = "<Turret_Bone_Name>HP_F-L_BONE</Turret_Bone_Name><Barrel_Bone_Name>HP_F-L_BONE</Barrel_Bone_Name>"
            "<Turret_Rotate_Speed>3.5</Turret_Rotate_Speed><Projectile_Types>Proj_Test_Small</Projectile_Types>"
            + (value.empty() ? std::string{} : "<Turret_XY_Only>" + value + "</Turret_XY_Only>");
        const auto start = xml.find("<SpaceUnit Name=\"Test_Frigate\">") + std::string_view{"<SpaceUnit Name=\"Test_Frigate\">"}.size();
        xml.insert(start, fields);
        write_fixture(tree.root, xml);
        auto loaded = load(tree.root, models(-40.0F));
        if (!loaded.tables) continue;
        auto* unit = const_cast<eawr::units::UnitType*>(loaded.tables->find("Test_Frigate"));
        const bool expected = value == "Yes" || value == "true" || value == "1";
        expect(unit && unit->object_turret && unit->object_turret->xy_only == expected
            && unit->object_turret->rest_delay == eawr::sim::tactical::default_object_turret_rest_delay,
            "UA-05/FC-61: one retail boolean parser and absent-tag rest default feed ordinary turrets");
        if (!unit || !unit->object_turret) continue;
        const auto object_weapon = [](const auto& combat) -> const eawr::sim::tactical::WeaponProfile* {
            if (!combat) return nullptr;
            const auto* profile = combat.value().find(eawr::assets::object_type_crc("Test_Frigate"));
            if (!profile) return nullptr;
            for (const auto& weapon : profile->weapons)
                if (weapon.hardpoint == eawr::sim::tactical::object_weapon) return &weapon;
            return nullptr;
        };
        const auto combat = eawr::units::combat_table(*loaded.tables);
        const auto* weapon = object_weapon(combat);
        expect(weapon && weapon->object_turret && weapon->object_turret->xy_only == expected
            && weapon->object_turret->barrel, "UA-05: usable barrel and validated XY-only reach the sim profile together");
        unit->object_turret->barrel.axes.reset();
        const auto no_axes = eawr::units::combat_table(*loaded.tables);
        weapon = object_weapon(no_axes);
        expect(weapon && weapon->object_turret && !weapon->object_turret->barrel,
            "UA-05: a barrel bone without axes uses the no-barrel profile for both consumers");
        unit->object_turret->turret.axes = std::array<Vec3, 3>{};
        const auto invalid = eawr::units::combat_table(*loaded.tables);
        expect(!invalid && invalid.error().message.find("unusable bone axes") != std::string::npos,
            "UA-05: unusable required turret axes report a contract failure instead of silently disabling fire");
    }
    engine_disable_durations();
    space_unit_guard_selection();
    independent_guard_profiles();
    object_weapon_defaults();
    priority_sets_without_type_references();
    squadron_container_health();
    retail_value_rules();
    living_collision_admission();
    ship_suitability_content();
    height_adjusted_aim();
    fixed_scatter_radius();
    object_weapon_muzzles();
    economy_tag_sources();
    presentation_admission();
    priority_rules();
    content_identity();
    domain_tags();
    land_companies();
    {
        TempTree tree;
        write_fixture(tree.root, units_xml("250", "Select_Test"));
        const auto assets = models(1.0F);
        const auto legacy = load(tree.root, assets);
        write(tree.root / "XML" / "DifficultyAdjustments.xml", R"xml(<Difficulty_Adjustments>
          <Difficulty_Adjustment Name="Easy_Default"><Credit_Multiplier>0.5</Credit_Multiplier></Difficulty_Adjustment>
          <Difficulty_Adjustment Name="Normal_Default"><Credit_Multiplier>1</Credit_Multiplier></Difficulty_Adjustment>
          <Difficulty_Adjustment Name="Hard_Default"><Credit_Multiplier>1.2</Credit_Multiplier></Difficulty_Adjustment>
        </Difficulty_Adjustments>)xml");
        const auto normal = load(tree.root, assets);
        expect(legacy.tables && normal.tables && eawr::units::content_identity(*legacy.tables)
            == eawr::units::content_identity(*normal.tables), "WPR-12 neutral credit rules retain the Normal replay identity");
        for (const auto& [difficulty, value] : {std::pair{"Easy_Default", "0.5"}, std::pair{"Hard_Default", "1.2"}}) {
            const auto alternate = load(tree.root, assets, difficulty);
            expect(alternate.tables && alternate.tables->ai_credit_multiplier == Fixed::from_decimal(value).value(),
                "WPR-12 selected difficulty reads its credit multiplier");
            expect(alternate.tables && normal.tables && eawr::units::content_identity(*alternate.tables)
                != eawr::units::content_identity(*normal.tables), "WPR-12 alternate credit rules bind a different replay identity");
        }
        const auto unknown = load(tree.root, assets, "Unknown_Default");
        expect(unknown.tables && !unknown.tables->ai_credit_multiplier
            && has_row(unknown.tables->unresolved, "Unknown_Default", "Credit_Multiplier"),
            "WPR-12 missing difficulty stays an explicit data gap");
        // #8773 / LSL-P1: the multiplier is a retail float (text after the number is ignored, text alone reads 0) and an
        // empty or TBD occurrence keeps the earlier one (AU-80); a negative one is still no credit rule.
        for (const auto& [authored, value] : {std::pair<std::string_view, std::optional<std::string_view>>{"1.2.0", "1.2"},
                 {"1.2</Credit_Multiplier><Credit_Multiplier>TBD", "1.2"}, {"abc", "0"}, {"-1", std::nullopt}}) {
            write(tree.root / "XML" / "DifficultyAdjustments.xml",
                "<Difficulty_Adjustments><Difficulty_Adjustment Name=\"Hard_Default\"><Credit_Multiplier>" + std::string(authored)
                    + "</Credit_Multiplier></Difficulty_Adjustment></Difficulty_Adjustments>");
            const auto lenient = load(tree.root, assets, "Hard_Default");
            expect(lenient.tables && lenient.tables->ai_credit_multiplier.has_value() == value.has_value()
                && (!value || *lenient.tables->ai_credit_multiplier == Fixed::from_decimal(*value).value())
                && has_row(lenient.tables->unresolved, "Hard_Default", "Credit_Multiplier") != value.has_value(),
                "LSL-P1: Credit_Multiplier reads as the retail float parse does: " + std::string(authored));
            if (value && authored.find("TBD") == std::string_view::npos)
                expect(has_row(lenient.tables->notes, "Hard_Default", "Credit_Multiplier"), "LSL-P1: a coerced multiplier leaves a note");
        }
        // The build time multiplier follows the same rule. It is read only while a capture point is among the units, so the
        // fixture's frigate becomes one; a value that ends at zero is still an open row.
        auto units = units_xml("250", "Select_Test");
        const std::string_view behaviors = "<SpaceBehavior>SPACE_OBSTACLE, ";
        const auto at = units.find(behaviors);
        expect(at != std::string::npos, "fixture has an obstacle behavior list to extend");
        if (at != std::string::npos) units.insert(at + behaviors.size(), "CAPTURE_POINT, ");
        write_fixture(tree.root, units);
        for (const auto& [authored, value] : {std::pair<std::string_view, std::string_view>{"1.5.0", "1.5"},
                 {"1.5</Space_Build_Time_Multiplier><Space_Build_Time_Multiplier>TBD", "1.5"}, {"abc", "0"}}) {
            write(tree.root / "XML" / "DifficultyAdjustments.xml",
                "<Difficulty_Adjustments><Difficulty_Adjustment Name=\"Hard_Default\"><Credit_Multiplier>1</Credit_Multiplier>"
                "<Space_Build_Time_Multiplier>" + std::string(authored)
                    + "</Space_Build_Time_Multiplier></Difficulty_Adjustment></Difficulty_Adjustments>");
            const auto lenient = load(tree.root, assets, "Hard_Default");
            expect(lenient.tables && lenient.tables->pad_ai_build_multiplier == Fixed::from_decimal(value).value()
                && has_row(lenient.tables->unresolved, "Hard_Default", "Space_Build_Time_Multiplier") == (value == "0"),
                "LSL-P1: Space_Build_Time_Multiplier reads as the retail float parse does: " + std::string(authored));
            if (lenient.tables && authored.find("TBD") == std::string_view::npos)
                expect(has_row(lenient.tables->notes, "Hard_Default", "Space_Build_Time_Multiplier"),
                    "LSL-P1: a coerced build time multiplier leaves a note");
        }
    }
    {
        eawr::units::UnitTables before;
        before.units.emplace_back();
        auto after = before;
        expect(after == before, "structural table equality of a copy");
        after.units.front().tech_level = 1;
        expect(after != before, "structural comparison includes AI tech level");
        expect(eawr::units::content_identity(after) == eawr::units::content_identity(before),
               "structural comparison leaves replay identity unchanged");
        after = before;
        after.units.front().spin_away_time = Fixed::from_raw(Fixed::scale);
        expect(after != before, "structural comparison includes spin-away fields");
        after = before;
        after.units.front().abilities.emplace_back();
        before.units.front().abilities.emplace_back();
        after.units.front().abilities.front().projectile_override = "another_projectile";
        expect(after != before, "structural comparison includes ability projectile override");
    }
    {
        eawr::units::UnitTables tables;
        auto& payload = tables.units.emplace_back().abilities.emplace_back().land_payload.emplace();
        const auto instant = eawr::units::content_identity(tables);
        auto& ropes = payload.ropes.emplace(eawr::sim::tactical::LandPayloadProfile::Ropes{});
        const auto initial = eawr::units::content_identity(tables);
        expect(initial != instant, "timed rope release changes deployment identity");
        for (auto& rope : ropes) {
            for (auto* coordinate : {&rope.first.x, &rope.first.y, &rope.held.x, &rope.held.y,
                                     &rope.release.x, &rope.release.y, &rope.release.z}) {
                *coordinate = Fixed::from_raw(1);
                expect(eawr::units::content_identity(tables) != initial, "every rope coordinate binds deployment identity");
                *coordinate = Fixed{};
            }
        }
    }
    {
        eawr::units::UnitTables defaults;
        defaults.units.emplace_back().capture_point = true;
        defaults.obstacles.emplace_back().id = "capture_candidate";
        auto opted_out = defaults;
        opted_out.obstacles.front().influences_capture = false;
        expect(eawr::units::content_identity(defaults) != eawr::units::content_identity(opted_out),
               "an obstacle capture opt-out changes the pad rules identity");
        opted_out = defaults;
        opted_out.obstacles.front().construction_blocker = false;
        expect(eawr::units::content_identity(defaults) != eawr::units::content_identity(opted_out),
               "an obstacle construction opt-out changes the pad rules identity");
        opted_out = defaults;
        opted_out.obstacles.front().living_projectile_collision = true;
        expect(eawr::units::content_identity(defaults) != eawr::units::content_identity(opted_out),
               "WBP-50: obstacle admission to capture/build queries changes the pad rules identity");
    }
    bind_frame_errors();
    hunt_tables();
    {
        namespace t = eawr::sim::tactical;
        for (const auto kind : {t::AbilityKind::tractor_beam, t::AbilityKind::leech_shields, t::AbilityKind::blast,
                t::AbilityKind::energy_weapon}) {
            eawr::units::UnitTables tables;
            auto& unit = tables.units.emplace_back(); unit.id = "Dependency_Fixture"; unit.kind = eawr::units::UnitKind::ship;
            auto& authored = unit.abilities.emplace_back();
            authored.type = kind == t::AbilityKind::tractor_beam ? "TRACTOR_BEAM" : kind == t::AbilityKind::leech_shields
                ? "LEECH_SHIELDS" : kind == t::AbilityKind::blast ? "BLAST" : "ENERGY_WEAPON";
            authored.gui_activated_ability_name = "dependency";
            auto& nested = unit.special_abilities.emplace_back(); nested.name = "dependency";
            nested.kind = kind == t::AbilityKind::blast ? t::SpecialAbilityKind::blast
                : kind == t::AbilityKind::leech_shields ? t::SpecialAbilityKind::leech_shields
                : kind == t::AbilityKind::tractor_beam ? t::SpecialAbilityKind::tractor_beam : t::SpecialAbilityKind::energy_weapon;
            nested.style = t::SpecialActivationStyle::user_input;
            nested.leech_duration_frames = 30; nested.leech_damage_bonus = Fixed::from_raw(Fixed::scale);
            if (kind == t::AbilityKind::blast) nested.charged_blast = t::ChargedBlastProfile{};
            unit.hardpoints.resize(4);
            unit.hardpoints[0].type = eawr::units::HardpointType::weapon_laser;
            unit.hardpoints[1].type = unit.hardpoints[2].type = eawr::units::HardpointType::weapon_special;
            unit.hardpoints[3].type = eawr::units::HardpointType::tractor_beam;
            const auto compiled = eawr::units::ability_table(tables);
            expect(static_cast<bool>(compiled), "WHD-01: synthetic hardpoint dependency content compiles");
            expect(compiled && !compiled.value().profiles.empty() && !compiled.value().profiles.front().abilities.empty(),
                "WHD-01: synthetic dependency ability is exposed");
            if (!compiled || compiled.value().profiles.empty() || compiled.value().profiles.front().abilities.empty()) continue;
            const auto& ability = compiled.value().profiles.front().abilities.front();
            const auto expected = kind == t::AbilityKind::tractor_beam ? std::vector<std::uint32_t>{3}
                : kind == t::AbilityKind::energy_weapon ? std::vector<std::uint32_t>{} : std::vector<std::uint32_t>{1, 2};
            expect(ability.required_hardpoints == expected && ability.requires_hardpoint == (kind != t::AbilityKind::energy_weapon),
                "WHD-01: dependency resolves by type, includes both SPECIALs, excludes unrelated weapons and visual bones");
        }
    }
    mass_driver_type();
    indexed_collision_geometry();
    collision_extents();
    if (failures != 0) {
        std::cerr << failures << " unit table contract(s) failed\n";
        return 1;
    }
    std::cout << "unit table contracts passed\n";
    return 0;
}
