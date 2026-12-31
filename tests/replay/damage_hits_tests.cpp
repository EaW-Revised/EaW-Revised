#include "damage_support.hpp"
#include "../../apps/sim_headless/calibration_result.hpp"
#include "eawr/diagnostics/memory_capacity.hpp"
#include "../../src/sim/tactical/combat_internal.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/tactical/replay.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace damage_test_support {

static_assert(std::is_same_v<decltype(std::declval<tactical::CollisionMesh&>().triangles[0]),
    const tactical::CollisionTriangle&>);
static_assert(std::is_same_v<decltype(std::declval<tactical::CollisionMesh&>().nodes[0]),
    const tactical::CollisionNode&>);
static_assert(sizeof(tactical::CollisionMesh) == 48, "DG-36: shared buffers reduce per-mesh metadata from 64 to 48 bytes");

static void calibration_contact() {
    using sim_headless::calibration::Contact;
    auto table = combat();
    table.profiles[0].weapons[0].shot->damage = units(400);
    auto health = durability();
    health.profiles[2].hardpoints.clear();
    std::string baseline, reference;
    for (const auto workers : {0U, 1U, 2U, 4U, 8U}) {
        auto made = tactical::TacticalSession::create(
            setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, corvette_type, 2, at(300, 0), true)}),
            sensors(), health, {}, std::nullopt, table);
        expect(static_cast<bool>(made), "calibration duel creates");
        if (!made) return;
        auto world = std::move(made).value();
        const eawr::platform::ThreadWorkerAdapter executor(workers ? workers : 1U);
        Contact contact;
        if (workers) contact.positions(0, world.units());
        std::string hashes;
        for (unsigned i = 0; i < 60; ++i) {
            const auto step = world.step(executor);
            expect(static_cast<bool>(step), "calibration duel steps");
            if (!step) return;
            const auto& tick = step.value();
            hashes += tick.state_sha256;
            if (workers) {
                contact.positions(tick.completed_tick, world.units());
                contact.events(tick.snapshot->combat_events(), tick.snapshot->events());
            }
            if (!world.unit_state(2)) break;
        }
        if (!workers) {
            baseline = hashes;
            continue;
        }
        expect(!baseline.empty() && hashes == baseline, "observing the duel preserves every tick hash");
        expect(contact.first_damage && contact.first_damage == contact.first_loss,
            "a lethal first shot records both events even after the target leaves");
        expect(contact.closest_tick == 0 && contact.distance_raw() == units(300).raw(),
            "stationary opponents retain the deployment distance and earliest tick");
        if (workers == 1) reference = contact.fields();
        expect(contact.fields() == reference, "contact bytes agree on 1/2/4/8 workers");
    }
}

void test_first_projectile_contact() {
    calibration_contact();
    namespace d = tactical::detail;
    tactical::CombatProfile profile;
    profile.collision = tactical::CollisionBox{at(-5, -5, -5), at(5, 5, 5)};
    std::vector<tactical::SnapshotPlayer> players{{1, 1, false}, {2, 2, false}, {3, 3, false}};
    d::CombatWorld world;
    world.relationships = players;
    for (const auto& [id, owner, x, y] : {
             std::tuple{1U, 2U, 20, 0}, std::tuple{2U, 2U, 70, 0},
             std::tuple{3U, 3U, 10, 0}, std::tuple{4U, 2U, 50, 30}}) {
        d::CombatUnit object;
        object.id = id;
        object.owner = owner;
        object.profile = &profile;
        object.position = at(x, y);
        object.transform = math::to_matrix(math::identity_quat(), object.position).value();
        world.units.push_back(object);
    }
    d::CollectionTrees tree;
    const auto update = [&](const std::uint64_t frame) {
        std::vector<d::CollectionTrees::Member> members;
        for (const auto& object : world.units) {
            const auto x = object.position.x.raw(), y = object.position.y.raw();
            members.push_back({object.id, object.owner, {{Fixed::from_raw(x - units(5).raw()),
                Fixed::from_raw(y - units(5).raw()), units(-5)},
                {Fixed::from_raw(x + units(5).raw()), Fixed::from_raw(y + units(5).raw()), units(5)}}});
        }
        tree.update(members, frame);
    };
    update(0);
    world.projectile_collection = &tree;
    tactical::Projectile projectile;
    projectile.owner = 1;
    projectile.step = at(100, 0);
    projectile.max_travel = units(200);
    d::ProjectileScratch scratch;
    auto contact = d::step_projectile(world, projectile, scratch);
    // Q24 rounds 65/100 before scaling by the 100-unit step: allow 1e-5 units here.
    // The selected entity and candidate/exact-test counters below remain exact.
    expect(contact && contact.value().hit == 2 && close_to(contact.value().contact.x, 65.0, 1e-5),
        "DG-30: player 2 precedes nearer player 3; its later-inserted farther object precedes object 1");
    expect(scratch.exact_count == 1 && scratch.candidate_count == 3,
        "DG-30: off-ray object is culled and exact tests stop at the first eligible contact");
    std::vector<std::uint8_t> before, after;
    tree.append_state(before);
    static_cast<void>(d::step_projectile(world, projectile, scratch));
    tree.append_state(after);
    expect(before == after, "DG-30: projectile queries preserve tree history byte-for-byte");
    world.units.erase(world.units.begin() + 1);
    update(1);
    contact = d::step_projectile(world, projectile, scratch);
    expect(contact && contact.value().hit == 1, "DG-30: a removed craft leaves its collection");
    world.units[0].position = at(20, 30);
    world.units[0].transform = math::to_matrix(math::identity_quat(), world.units[0].position).value();
    update(2);
    contact = d::step_projectile(world, projectile, scratch);
    expect(contact && contact.value().hit == 3, "DG-30: moved boxes leave the ray; next hostile owner is considered");
    profile.living_projectile_collision = false;
    scratch = {};
    contact = d::step_projectile(world, projectile, scratch);
    expect(contact && !contact.value().hit && scratch.exact_count == 0,
        "DG-30: live permission is rechecked on contact independently of tree membership");
}

void test_segment() {
    const tactical::CollisionBox box{at(-10, -5, -5), at(10, 5, 5)};
    const auto identity = math::to_matrix(math::identity_quat(), at(100, 0)).value();
    auto entry = tactical::segment_enters_box(box, identity, at(80, 0), at(105, 0));
    expect(entry && entry.value() && close_to(*entry.value(), 10.0 / 25.0, 1e-6), "a segment enters the box at its face");
    entry = tactical::segment_enters_box(box, identity, at(60, 0), at(85, 0));
    expect(entry && !entry.value(), "a segment that stops short misses");
    entry = tactical::segment_enters_box(box, identity, at(80, 8), at(105, 8));
    expect(entry && !entry.value(), "a segment beside the box misses");
    entry = tactical::segment_enters_box(box, identity, at(100, 0), at(125, 0));
    expect(entry && entry.value() && entry.value()->raw() == 0, "a segment starting inside enters at 0");
    // Turned a quarter: the box's long axis now lies along Y.
    const math::Quat quarter{Fixed{}, Fixed{}, decimal("0.70710678"), decimal("0.70710678")};
    const auto turned = math::to_matrix(math::normalize(quarter).value(), at(100, 0)).value();
    entry = tactical::segment_enters_box(box, turned, at(100, -30), at(100, -5));
    expect(entry && entry.value() && close_to(*entry.value(), 20.0 / 25.0, 1e-4), "the box turns with its unit");
}


// WAD-02 regression: a blast-only primary contact needs the independent XML budget.
void test_zero_direct_blast() {
    for (const auto direct : {0, 7}) {
        auto table = combat();
        auto& shot = *table.profiles[0].weapons[0].shot;
        shot.damage = units(direct);
        shot.blast.damage = units(20);
        shot.blast.radius = units(200);
        shot.blast.max_delay = Fixed{};
        shot.shield_damage = false;
        table.profiles[0].weapons[0].pulse_count = 1;
        auto health = durability();
        health.profiles[2].hardpoints.clear();
        auto made = tactical::TacticalSession::create(
            setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, corvette_type, 2, at(300, 0), true)}),
            sensors(), health, {}, std::nullopt, table);
        expect(static_cast<bool>(made), "WAD-02: fallback session creates");
        if (!made) continue;
        auto value = std::move(made).value();
        const eawr::sim::InlineExecutor executor;
        for (unsigned tick = 0; tick < 60; ++tick) {
            auto stepped = value.step(executor);
            expect(static_cast<bool>(stepped), "WAD-02: fallback step succeeds");
            if (!stepped) break;
            const auto events = stepped.value().snapshot->combat_events();
            if (std::any_of(events.begin(), events.end(), [](const auto& event) {
                    return event.kind == tactical::CombatEventKind::projectile_hit;
                })) {
                const auto state = value.durability_state(2);
                expect(state && state->hull == units(300 - 3 * (direct == 0 ? 20 : direct)),
                    "WAD-02: zero substitutes area budget; positive direct override wins");
                break;
            }
            expect(tick != 59, "WAD-02: contact occurs");
        }
    }
}

// #536, DG-36: a square plate in the local YZ plane at x = `x`, half size `half`.
[[nodiscard]] std::vector<tactical::CollisionTriangle> plate(const std::int64_t x, const std::int64_t half) {
    return {{at(x, -half, -half), at(x, half, -half), at(x, half, half)},
        {at(x, -half, -half), at(x, half, half), at(x, -half, half)}};
}

// Brute force: every triangle of every enabled mesh on its own, for the tree's check.
[[nodiscard]] std::optional<tactical::MeshHit> brute(const std::vector<tactical::CollisionMesh>& meshes,
    const math::Mat3x4& transform, const math::Vec3& from, const math::Vec3& to) {
    std::optional<tactical::MeshHit> best;
    for (std::size_t index = 0; index < meshes.size(); ++index) {
        for (const auto& triangle : meshes[index].triangles) {
            const std::vector<tactical::CollisionMesh> single{
                tactical::collision_mesh({triangle}, tactical::no_hardpoint, tactical::no_hardpoint, false)};
            const auto hit = tactical::segment_hits_meshes(single, [](std::size_t) { return true; }, transform, from, to);
            if (hit && hit.value() && (!best || hit.value()->fraction < best->fraction)) {
                best = tactical::MeshHit{hit.value()->fraction, index};
            }
        }
    }
    return best;
}

// DG-36a: exercise the actual projectile admission gate, not just a mesh's tree.
void test_projectile_mesh_budget() {
    namespace d = tactical::detail;
    tactical::CombatProfile profile;
    profile.collision = tactical::CollisionBox{at(-200, -200, -5), at(200, 200, 5)};
    profile.mesh_bounds = tactical::CollisionBox{at(0, -1, -1), at(0, 125, 1)};
    for (std::int64_t index = 0; index < 32; ++index) {
        auto triangles = plate(0, 1);
        for (auto& triangle : triangles) {
            for (auto* vertex : {&triangle.a, &triangle.b, &triangle.c}) {
                vertex->y = Fixed::from_raw(vertex->y.raw() + index * 4 * one);
            }
        }
        profile.meshes.push_back(tactical::collision_mesh(
            std::move(triangles), tactical::no_hardpoint, tactical::no_hardpoint, false));
    }
    std::vector<tactical::SnapshotPlayer> players{{1, 1, false}, {2, 2, false}};
    d::CombatWorld world;
    world.relationships = players;
    d::CombatUnit target;
    target.id = 2;
    target.owner = 2;
    target.profile = &profile;
    target.position = at(100, 0);
    target.transform = math::to_matrix(math::identity_quat(), target.position).value();
    world.units.push_back(target);
    d::CollectionTrees tree;
    const std::vector<d::CollectionTrees::Member> members{
        {target.id, target.owner, {at(-100, -200, -5), at(300, 200, 5)}}};
    tree.update(members, 0);
    world.projectile_collection = &tree;
    std::vector<std::uint8_t> before, after;
    tree.append_state(before);
    tactical::MeshCollisionWork admitted_work, rejected_work;
    d::ProjectileScratch scratch, uncounted;
    std::size_t hits = 0;
    for (std::int64_t sample = 0; sample < 400; ++sample) {
        // All four lanes enter the collection; only the first two enter combined bounds.
        const auto lane = sample % 4;
        const auto y = lane == 0 ? (sample / 4 % 32) * 4
            : lane == 1 ? (sample / 4 % 31) * 4 + 2 : lane == 2 ? 160 : -40;
        tactical::Projectile projectile;
        projectile.owner = 1;
        projectile.position = at(80, y);
        projectile.step = at(40, 0);
        projectile.speed = units(40);
        projectile.max_travel = units(200);
        auto& work = lane < 2 ? admitted_work : rejected_work;
        const auto counted = d::step_projectile(world, projectile, scratch, &work);
        const auto plain = d::step_projectile(world, projectile, uncounted);
        expect(counted && plain, "DG-36a: production projectile queries succeed");
        if (!counted || !plain) return;
        const auto& result = counted.value();
        expect(lane == 0 ? result.hit == target.id && result.meshed && result.contact.x == units(100)
                        : !result.hit,
            "DG-36a: production contact and both kinds of miss keep their expected results");
        hits += result.hit.has_value();
        std::vector<std::uint8_t> counted_bytes, plain_bytes;
        d::append_projectile(counted_bytes, result.projectile);
        d::append_projectile(plain_bytes, plain.value().projectile);
        expect(counted_bytes == plain_bytes && result.hit == plain.value().hit
                && result.mesh_hardpoint == plain.value().mesh_hardpoint
                && result.meshed == plain.value().meshed && result.contact == plain.value().contact
                && result.from == plain.value().from && result.expired == plain.value().expired,
            "DG-36a: optional diagnostics preserve projectile state and contact results");
    }
    tree.append_state(after);
    expect(before == after && hits == 100 && scratch.candidate_count == 400 && scratch.exact_count == 400,
        "DG-36a: all 400 shots reach production admission without changing collection history");
    expect(admitted_work.meshes == 6400 && admitted_work.boxes <= 6400 && admitted_work.triangles <= 400,
        "DG-36a: admitted production queries stay within the shots times meshes work budget");
    expect(rejected_work.meshes == 0 && rejected_work.boxes == 0 && rejected_work.triangles == 0,
        "DG-36a: combined-bounds misses admit zero production mesh work");
    std::cout << "production mesh work: admitted meshes " << admitted_work.meshes << ", boxes "
              << admitted_work.boxes << ", triangles " << admitted_work.triangles
              << "; combined-bounds misses meshes " << rejected_work.meshes << ", boxes "
              << rejected_work.boxes << ", triangles " << rejected_work.triangles << '\n';
}

// #700, DG-38 (BP-19): while the depletion effect runs the shield mesh lets a shot pass even
// though the shield has recharged above zero (DG-09); it meets the hardpoint mesh behind. Once
// the effect ends the shield mesh catches it again. The gate itself landed with #1311.
void test_depleted_shield_mesh() {
    namespace d = tactical::detail;
    tactical::CombatProfile profile;
    profile.collision = tactical::CollisionBox{at(-10, -10, -10), at(10, 10, 10)};
    profile.meshes = {tactical::collision_mesh(plate(-5, 9), tactical::no_hardpoint, tactical::no_hardpoint, true),
        tactical::collision_mesh(plate(0, 4), 0, tactical::no_hardpoint, false)};
    profile.mesh_bounds = tactical::CollisionBox{at(-5, -9, -9), at(0, 9, 9)};
    tactical::DamageRules rules;
    rules.depleted_disable_seconds = units(5);
    tactical::DurabilityState state;
    state.shields = units(25); // recharged to the 0.25 regen cap of a 100-point shield
    state.depleted_frame = 100;
    std::vector<tactical::SnapshotPlayer> players{{1, 1, false}, {2, 2, false}};
    d::CombatWorld world;
    world.relationships = players;
    world.damage = &rules;
    d::CombatUnit target;
    target.id = 2;
    target.owner = 2;
    target.profile = &profile;
    target.durability = &state;
    target.position = at(100, 0);
    target.transform = math::to_matrix(math::identity_quat(), target.position).value();
    world.units.push_back(target);
    d::CollectionTrees tree;
    tree.update({{target.id, target.owner, {at(90, -10, -10), at(110, 10, 10)}}}, 0);
    world.projectile_collection = &tree;
    tactical::Projectile projectile;
    projectile.owner = 1;
    projectile.position = at(80, 0);
    projectile.step = at(40, 0);
    projectile.speed = units(40);
    projectile.max_travel = units(200);
    d::ProjectileScratch scratch;
    const auto shot = [&](const std::uint64_t frame) {
        world.frame = frame;
        return d::step_projectile(world, projectile, scratch);
    };
    const std::uint64_t disable_end = 100 + 5 * tactical::logical_frames_per_second;
    for (const auto frame : {std::uint64_t{100}, disable_end - 1}) {
        const auto inside = shot(frame);
        expect(inside && inside.value().hit == target.id && inside.value().meshed
                && inside.value().mesh_hardpoint == 0 && inside.value().contact.x == units(100),
            "DG-38: during the depletion effect a shot passes the recharged shield mesh and meets the hardpoint");
    }
    const auto after = shot(disable_end);
    expect(after && after.value().hit == target.id && after.value().meshed
            && after.value().mesh_hardpoint == tactical::no_hardpoint && after.value().contact.x == units(95),
        "DG-38: after the depletion effect the shield mesh catches the shot again");
    state.shields = units(0);
    const auto empty = shot(disable_end);
    expect(empty && empty.value().mesh_hardpoint == 0, "DG-38: an empty shield's mesh still lets the shot pass");
}

void test_adaptive_mesh_grid() {
    const auto all = [](std::size_t) { return true; };
    const auto placed = math::to_matrix(math::identity_quat(), at(0, 0)).value();
    auto table = combat();
    auto& profile = table.profiles[1];
    for (int power = 12; power <= 18; ++power) {
        for (const auto offset : {-1, 0, 1}) {
            const auto extent = (std::int64_t{1} << power) + offset;
            for (const auto sign : {-1, 1}) {
                const auto x = sign * extent;
                auto mesh = tactical::collision_mesh(plate(x, 5), tactical::no_hardpoint, tactical::no_hardpoint, false);
                const auto expected = power - 12 + (offset > 0 ? 1 : 0);
                expect(mesh.grid_exponent == expected, "DG-36: smallest grid at each signed power-of-two boundary");
                profile.meshes = {mesh};
                profile.mesh_bounds = tactical::CollisionBox{at(x, -5, -5), at(x, 5, 5)};
                const auto valid = tactical::validate_combat(table);
                expect(static_cast<bool>(valid) == (extent <= tactical::max_combat_distance),
                    "DG-36: geometry accepted through the inclusive hard cap");
                if (extent > tactical::max_combat_distance) {
                    expect(!valid && valid.error().message.find("collision mesh 0: coordinate raw ") != std::string::npos
                            && valid.error().message.find("type ") != std::string::npos
                            && valid.error().message.find("exceeds cap 262144 units (DG-36)") != std::string::npos,
                        "DG-36: hard-cap refusal identifies type, mesh, observed coordinate and cap");
                    continue;
                }
                const auto hit = tactical::segment_hits_meshes(profile.meshes, all, placed, at(x - 8, 0), at(x + 8, 0));
                expect(hit && hit.value() && hit.value()->fraction.raw() == one / 2,
                    "DG-36: signed adaptive contact at each extent boundary including the cap");
                ++profile.meshes[0].grid_exponent;
                expect(!tactical::validate_combat(table), "DG-36: a stale or nonminimal derived cache is refused");
            }
        }
    }
    // A 38.47k-unit fixture uses exponent 4; grid crossings retain rounded fractions.
    auto large = tactical::collision_mesh(plate(38471, 100), 2, 1, true);
    expect(large.grid_exponent == 4, "DG-36: measured-scale station uses a half-unit quantum");
    const auto crossing = [&](const std::int64_t sign) {
        auto triangles = plate(sign * 4097, 5);
        for (auto& triangle : triangles) for (auto* p : {&triangle.a, &triangle.b, &triangle.c})
            p->x = Fixed::from_raw(p->x.raw() + sign * one / 32);
        const std::vector<tactical::CollisionMesh> meshes{
            tactical::collision_mesh(std::move(triangles), 0, 0, false)};
        const auto hit = tactical::segment_hits_meshes(meshes, all, placed,
            at(sign * 4096, 0), at(sign * 4098, 0));
        expect(hit && hit.value() && hit.value()->fraction.raw() == one * 17 / 32,
            "DG-36: half-quantum crossing rounds away from zero on either side");
    };
    crossing(1); crossing(-1);
    std::vector<tactical::CollisionMesh> mixed{
        tactical::collision_mesh(plate(0, 5), tactical::no_hardpoint, tactical::no_hardpoint, false), large, large};
    auto hit = tactical::segment_hits_meshes(mixed, all, placed, at(38460, 0), at(38482, 0));
    expect(hit && hit.value() && hit.value()->mesh == 1 && hit.value()->fraction.raw() == one / 2,
        "DG-36: a small mesh cannot suppress a large contact; equal fractions keep earlier mesh");
    hit = tactical::segment_hits_meshes(mixed, [](std::size_t i) { return i == 2; }, placed, at(38460, 0), at(38482, 0));
    expect(hit && hit.value() && hit.value()->mesh == 2, "DG-38: adaptive shield/source gates keep mesh indices");
    const auto turned = math::to_matrix(math::normalize(math::Quat{Fixed{}, Fixed{}, decimal("0.70710678"),
        decimal("0.70710678")}).value(), at(10, 20)).value();
    hit = tactical::segment_hits_meshes(mixed, all, turned, at(10, 38480), at(10, 38502));
    expect(hit && hit.value() && hit.value()->mesh == 1 && close_to(hit.value()->fraction, 0.5, 0.03),
        "DG-36: adaptive geometry uses the same local rotation and translation");
}

// LBS-05: a raised dome of a hostile base shield. The generator (2) stands at x = 200 with its dome a plate 50 units in
// front of it; unit 3 stands inside at x = 170. A shot from x = 100 stepping 80 units meets the dome at 150, unit 3 at 165.
void test_base_shield_dome() {
    namespace d = tactical::detail;
    tactical::CombatProfile generator;
    generator.collision = tactical::CollisionBox{at(-5, -5, -5), at(5, 5, 5)};
    generator.dome = tactical::collision_mesh(plate(-50, 30), tactical::no_hardpoint, tactical::no_hardpoint, true);
    generator.dome_bounds = tactical::CollisionBox{at(-50, -30, -30), at(-50, 30, 30)};
    tactical::CombatProfile body;
    body.collision = tactical::CollisionBox{at(-5, -5, -5), at(5, 5, 5)};
    std::vector<tactical::SnapshotPlayer> players{{1, 1, false}, {2, 2, false}};
    d::CombatWorld world;
    world.relationships = players;
    for (const auto& [id, profile, x] : {std::tuple{2U, &generator, 200}, std::tuple{3U, &body, 170}}) {
        d::CombatUnit unit;
        unit.id = id;
        unit.owner = 2;
        unit.profile = profile;
        unit.position = at(x, 0);
        unit.transform = math::to_matrix(math::identity_quat(), unit.position).value();
        world.units.push_back(unit);
    }
    d::CollectionTrees tree;
    // The generator itself stays out of the ray collection: only its dome is under test here.
    tree.update({{3, 2, {at(165, -5, -5), at(175, 5, 5)}}}, 0);
    world.projectile_collection = &tree;
    tactical::Projectile projectile;
    projectile.owner = 1;
    projectile.position = at(100, 0);
    projectile.step = at(80, 0);
    projectile.speed = units(80);
    projectile.max_travel = units(400);
    d::ProjectileScratch scratch;
    const auto shot = [&](const bool shield_damage, const bool upgraded, const bool up) {
        world.domes.clear();
        if (up) world.domes.push_back({0, upgraded});
        projectile.shield_damage = shield_damage;
        return d::step_projectile(world, projectile, scratch);
    };
    const auto stopped = [](const auto& step) {
        return step && step.value().hit == 2U && step.value().dome && step.value().contact.x == units(150);
    };
    const auto passed = [](const auto& step) {
        return step && step.value().hit == 3U && !step.value().dome && step.value().contact.x == units(165);
    };
    expect(stopped(shot(true, false, true)), "LBS-05: a raised dome stops a hostile shield-damaging shot where it crosses");
    expect(passed(shot(false, false, true)), "LBS-05: a plain dome lets a shot without shield damage through");
    expect(stopped(shot(false, true, true)), "LBS-05: an upgraded dome stops every hostile shot");
    expect(passed(shot(true, true, false)), "LBS-05: a lowered dome stops nothing");
    projectile.owner = 2;
    const auto own = shot(true, true, true);
    expect(own && !own.value().hit, "LBS-05: the owner's own shots pass its dome");
}

void test_meshes() {
    test_adaptive_mesh_grid();
    test_projectile_mesh_budget();
    test_depleted_shield_mesh();
    test_base_shield_dome();
    const auto all = [](std::size_t) { return true; };
    const auto placed = math::to_matrix(math::identity_quat(), at(100, 0)).value();
    std::vector<tactical::CollisionMesh> meshes{
        tactical::collision_mesh(plate(0, 5), tactical::no_hardpoint, tactical::no_hardpoint, false)};
    auto hit = tactical::segment_hits_meshes(meshes, all, placed, at(80, 0), at(105, 0));
    expect(hit && hit.value() && hit.value()->fraction.raw() == one * 4 / 5 && hit.value()->mesh == 0,
        "DG-36: a step meets the plate at its fraction");
    hit = tactical::segment_hits_meshes(meshes, all, placed, at(80, 6), at(105, 6));
    expect(hit && !hit.value(), "DG-36: a step beside the plate misses");
    hit = tactical::segment_hits_meshes(meshes, all, placed, at(60, 0), at(85, 0));
    expect(hit && !hit.value(), "DG-36: a step that stops short misses");
    hit = tactical::segment_hits_meshes(meshes, all, placed, at(100, -20, 1), at(100, 20, 1));
    expect(hit && !hit.value(), "DG-36: a step in the plate's plane is parallel and misses");
    hit = tactical::segment_hits_meshes(meshes, all, placed, at(120, 0), at(95, 0));
    expect(hit && hit.value() && hit.value()->fraction.raw() == one * 4 / 5, "DG-36: both faces of a triangle count");
    // A hardpoint plate in front of the hull plate wins; switched off, the hull plate is met.
    meshes.push_back(tactical::collision_mesh(plate(-5, 2), 0, 0, false));
    hit = tactical::segment_hits_meshes(meshes, all, placed, at(80, 0), at(105, 0));
    expect(hit && hit.value() && hit.value()->mesh == 1 && hit.value()->fraction.raw() == one * 3 / 5,
        "DG-36: the first mesh along the step wins");
    hit = tactical::segment_hits_meshes(
        meshes, [](std::size_t index) { return index != 1; }, placed, at(80, 0), at(105, 0));
    expect(hit && hit.value() && hit.value()->mesh == 0, "DG-38: a switched-off mesh lets the step through");
    // The mesh turns with its unit: a quarter turn puts the plate across Y.
    const math::Quat quarter{Fixed{}, Fixed{}, decimal("0.70710678"), decimal("0.70710678")};
    const auto turned = math::to_matrix(math::normalize(quarter).value(), at(100, 0)).value();
    hit = tactical::segment_hits_meshes(
        meshes, [](std::size_t index) { return index == 0; }, turned, at(100, -20), at(100, 5));
    expect(hit && hit.value() && close_to(hit.value()->fraction, 20.0 / 25.0, 1e-4), "DG-36: the mesh turns with its unit");

    // The tree finds what every triangle on its own finds: a 20 x 20 grid of small tilted plates.
    std::vector<tactical::CollisionTriangle> field;
    for (std::int64_t row = 0; row < 20; ++row) {
        for (std::int64_t column = 0; column < 20; ++column) {
            const auto x = row * 7 - 70;
            const auto y = column * 7 - 70;
            field.push_back({at(x, y, -2), at(x + 3, y, 1), at(x, y + 3, 2)});
        }
    }
    const std::vector<tactical::CollisionMesh> tree{
        tactical::collision_mesh(field, tactical::no_hardpoint, tactical::no_hardpoint, false)};
    expect(tree[0].nodes.size() > 1 && tree[0].triangles.size() == field.size(), "DG-36: the field gets a tree");
    expect(tactical::collision_mesh(field, tactical::no_hardpoint, tactical::no_hardpoint, false) == tree[0],
        "DG-36: the tree is built the same every time");
    {
        // A live session and its content retain independent profile metadata but one immutable
        // tree. Replacing/destroying an owner's geometry must not invalidate the other owner.
        tactical::CombatTable owner;
        owner.profiles.resize(1);
        owner.profiles[0].meshes = tree;
        auto retained = owner;
        const auto* triangles = owner.profiles[0].meshes[0].triangles.data();
        const auto* nodes = owner.profiles[0].meshes[0].nodes.data();
        expect(retained.profiles[0].meshes[0].triangles.data() == triangles
            && retained.profiles[0].meshes[0].nodes.data() == nodes,
            "DG-36: profile copies share triangle and BVH allocations");
        retained.profiles[0].meshes[0].hardpoint = 7;
        expect(owner.profiles[0].meshes[0].hardpoint == tactical::no_hardpoint,
            "DG-36: routing metadata remains independent of shared geometry");
        owner.profiles.clear();
        const auto independently_built = tactical::collision_mesh(field, 7, tactical::no_hardpoint, false);
        expect(retained.profiles[0].meshes[0] == independently_built,
            "DG-36: surviving owner sees identical tree order, coordinates and bounds");
        const auto before = tactical::segment_hits_meshes(tree, all, math::identity_matrix(), at(-69, -69, -10), at(-69, -69, 10));
        const auto after = tactical::segment_hits_meshes(retained.profiles[0].meshes, all, math::identity_matrix(),
            at(-69, -69, -10), at(-69, -69, 10));
        expect(before && after && before.value() && after.value()
            && before.value()->fraction == after.value()->fraction && before.value()->mesh == after.value()->mesh,
            "DG-36: retained shared tree preserves exact segment contact");
        retained.profiles[0].meshes[0] = tactical::collision_mesh(plate(0, 5), 0, 0, false);
        expect(tree[0].triangles.data() == triangles && tree[0].nodes.data() == nodes
            && tree[0] == tactical::collision_mesh(field, tactical::no_hardpoint, tactical::no_hardpoint, false),
            "DG-36: replacing one buffer leaves another owner's data unchanged");
        auto moved = std::move(retained.profiles[0].meshes[0]);
        expect(retained.profiles[0].meshes[0].triangles.empty() && retained.profiles[0].meshes[0].nodes.empty()
            && !moved.triangles.empty() && !moved.nodes.empty(),
            "DG-36: moved buffers retain ownership and leave safe empty readers");
        auto content = combat();
        auto& profile = content.profiles[1];
        profile.meshes = tree;
        profile.mesh_bounds = tactical::CollisionBox{tree[0].nodes[0].min, tree[0].nodes[0].max};
        eawr::diagnostics::MemoryCapacity inventory;
        eawr::diagnostics::combat_capacity(inventory, "viewer", content);
        const auto physical = inventory.physical_collision_bytes();
        eawr::diagnostics::MemoryCapacity session_inventory;
        const auto copied_content = content;
        eawr::diagnostics::combat_capacity(session_inventory, "sim", copied_content);
        inventory.append(session_inventory);
        expect(physical == tree[0].triangles.capacity() * sizeof(tactical::CollisionTriangle)
                + tree[0].nodes.capacity() * sizeof(tactical::CollisionNode)
            && inventory.physical_collision_bytes() == physical,
            "DG-36: physical capacity deduplicates shared geometry across appended owner queries");
        std::uint64_t logical_triangles = 0;
        for (std::size_t index = 0; index < inventory.count; ++index)
            if (std::string_view(inventory.rows[index].name) == "triangles") logical_triangles += inventory.rows[index].bytes;
        expect(logical_triangles == 2 * tree[0].triangles.capacity() * sizeof(tactical::CollisionTriangle),
            "DG-36: logical owner rows retain both references separately from physical capacity");
        const auto independent_tree = tactical::collision_mesh(field, 0, 0, false);
        inventory.collision_buffer(independent_tree.triangles);
        inventory.collision_buffer(independent_tree.nodes);
        expect(inventory.physical_collision_bytes() == 2 * physical,
            "DG-36: equal-valued independent allocations count as distinct physical storage");
        std::vector<math::Vec3> raw;
        raw.reserve(64);
        raw.resize(3);
        inventory.collision_buffer(raw);
        inventory.collision_buffer(raw.data(), raw.capacity() * sizeof(math::Vec3));
        expect(inventory.physical_collision_bytes() == 2 * physical + raw.capacity() * sizeof(math::Vec3),
            "DG-36: raw buffer capacity includes unused storage and deduplicates repeated readers");
        auto live = tactical::TacticalSession::create(setup({unit(1, frigate_type, 1, at(0, 0))}),
            sensors(), durability(), {}, std::nullopt, content);
        expect(static_cast<bool>(live), "DG-36: live session admits shared collision content");
        if (live) {
            const auto* live_profile = live.value().combat().find(profile.type_id);
            expect(live_profile && live_profile->meshes[0].triangles.data() == profile.meshes[0].triangles.data()
                && live_profile->meshes[0].nodes.data() == profile.meshes[0].nodes.data(),
                "DG-36: actual SessionStoreRules shares the content's immutable geometry");
        }
    }
    std::uint64_t state = 0x9e3779b97f4a7c15ULL;
    const auto next = [&]() {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return static_cast<std::int64_t>(state % 2001) - 1000;
    };
    std::size_t agreed = 0;
    std::size_t met = 0;
    tactical::MeshCollisionWork work;
    for (int sample = 0; sample < 400; ++sample) {
        const math::Vec3 from{Fixed::from_raw(next() * one / 10 + 100 * one), Fixed::from_raw(next() * one / 10),
            Fixed::from_raw(next() * one / 50 + 10 * one)};
        const math::Vec3 to{Fixed::from_raw(next() * one / 10 + 100 * one), Fixed::from_raw(next() * one / 10),
            Fixed::from_raw(next() * one / 50 - 10 * one)};
        const auto fast = tactical::segment_hits_meshes(tree, all, placed, from, to, &work);
        const auto slow = brute(tree, placed, from, to);
        agreed += fast && fast.value().has_value() == slow.has_value()
            && (!slow || fast.value()->fraction == slow->fraction);
        met += slow.has_value();
    }
    expect(agreed == 400 && met > 20, "DG-36: the tree finds what the brute force finds (" + std::to_string(met) + " met)");
    // DG-36a: fixed work budget, never elapsed time. A linear scan tests 160000 triangles.
    expect(work.meshes == 400 && work.boxes <= 40000 && work.triangles <= 20000,
        "DG-36a: 400 queries stay within the mesh collision work budget");
    std::cout << "mesh collision work: meshes " << work.meshes << ", boxes " << work.boxes
              << ", triangles " << work.triangles << '\n';
    tactical::MeshCollisionWork miss_work;
    const auto miss = tactical::segment_hits_meshes(tree, all, placed, at(0, 200), at(200, 200), &miss_work);
    expect(miss && !miss.value() && miss_work.meshes == 1 && miss_work.boxes == 1 && miss_work.triangles == 0,
        "DG-36a: a root-box miss does no triangle work");
    tactical::MeshCollisionWork disabled_work;
    const auto disabled = tactical::segment_hits_meshes(tree, [](std::size_t) { return false; }, placed,
        at(0, 0), at(200, 0), &disabled_work);
    expect(disabled && !disabled.value() && disabled_work.meshes == 0 && disabled_work.boxes == 0
            && disabled_work.triangles == 0, "DG-36a: disabled meshes do no collision work");

    // Validation: meshes need the box and their bounds; oversized meshes derive a coarser grid.
    auto table = combat();
    table.profiles[1].meshes = {tactical::collision_mesh(plate(0, 5), tactical::no_hardpoint, tactical::no_hardpoint, false)};
    expect(!tactical::validate_combat(table), "DG-36: meshes without their bounds are refused");
    table.profiles[1].mesh_bounds = tactical::CollisionBox{at(0, -5, -5), at(0, 5, 5)};
    expect(static_cast<bool>(tactical::validate_combat(table)), "DG-36: a mesh with its box and bounds is accepted");
    table.profiles[1].meshes = {tactical::collision_mesh(plate(5000, 5), tactical::no_hardpoint, tactical::no_hardpoint, false)};
    expect(static_cast<bool>(tactical::validate_combat(table)), "DG-36: a mesh beyond 4096 units uses an adaptive grid");
}

// #536, DG-11, DG-36, DG-38 in a session: the corvette of DG-F2 faces the shooter with a hardpoint
// plate at its hardpoint (local x 15) in front of a hull plate (local x 10). Hits destroy the
// hardpoint first; its plate then stops colliding and the hull plate takes the rest. The frigate
// gets a shield plate in front (local x 18): the shield takes every hit while it is up, and the
// hardpoint and hull behind it are untouched.
void test_mesh_hits() {
    auto table = combat();
    for (const auto index : {std::size_t{1}, std::size_t{2}}) {
        auto& profile = table.profiles[index];
        profile.meshes = {tactical::collision_mesh(plate(10, 9), tactical::no_hardpoint, tactical::no_hardpoint, false),
            tactical::collision_mesh(plate(15, 4), 0, 0, false)};
        if (index == 1) {
            profile.meshes.push_back(tactical::collision_mesh(plate(18, 9), tactical::no_hardpoint, tactical::no_hardpoint, true));
        }
        profile.mesh_bounds = tactical::CollisionBox{at(10, -9, -9), at(18, 9, 9)};
    }
    const auto make = [&](const tactical::TypeId type) {
        auto created = tactical::TacticalSession::create(
            setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, type, 2, at(300, 0), true)}), sensors(), durability(), {},
            std::nullopt, table);
        expect(static_cast<bool>(created), "mesh session is created");
        return std::move(created).value();
    };
    auto corvette = make(corvette_type);
    auto health = corvette.durability_state(2);
    for (int tick = 0; tick < 200 && health && health->hardpoints[0].raw() > 0; ++tick) {
        static_cast<void>(run(corvette, 1));
        health = corvette.durability_state(2);
    }
    expect(health && health->hardpoints[0].raw() == 0 && health->hull.raw() == 300 * one,
        "DG-11: hits on the hardpoint's mesh destroy it and leave the hull");
    auto tally = run(corvette, 200);
    health = corvette.durability_state(2);
    expect(!health || health->hull.raw() < 300 * one, "DG-38: the destroyed hardpoint's mesh lets the shots reach the hull");
    auto shielded = make(frigate_type);
    tally = run(shielded, 60);
    health = shielded.durability_state(2);
    expect(health && health->shields.raw() < 100 * one && health->hardpoints[0].raw() == 90 * one
            && health->hull.raw() == 600 * one && tally.absorbed == tally.hits && tally.hits > 0,
        "DG-38: the shield mesh takes the hits while the shield is up");
    auto storm_health = durability();
    storm_health.damage->shield_recharge_frames = 1;
    storm_health.damage->ion_storm_disable_seconds = units(5);
    tactical::MotionTable motion;
    motion.rules = {units(15), units(300)};
    motion.avoidance = tactical::AvoidanceRules{units(24), decimal("0.2"), units(100), decimal("0.8"), units(15),
        decimal("0.66"), decimal("1.2"), decimal("0.25"), decimal("1.7"), decimal("0.5"), decimal("0.5"), 3500, 6, 90, 45, units(50)};
    tactical::Footprint storm;
    storm.type_id = 99;
    storm.layer = tactical::SpaceLayer::static_object;
    storm.radius = units(100);
    storm.obstacle = storm.ion_storm = true;
    motion.footprints = {storm};
    auto created = tactical::TacticalSession::create(setup({unit(1, shooter_type, 1, at(0, 0)),
        unit(2, frigate_type, 2, at(300, 0), true), unit(10, 99, 1, at(300, 0))}), sensors(), storm_health, motion, std::nullopt, table);
    expect(created.has_value(), "WHZ-33: storm mesh collision fixture validates");
    if (created) {
        // The existing weapon's initial recharge phase can exceed twenty frames.
        tally = run(created.value(), 60);
        health = created.value().durability_state(2);
        expect(tally.hits > 0 && tally.absorbed == 0 && health && health->shields == units(100)
            && health->hardpoints[0] < units(90),
            "WHZ-33: projectiles pass a disabled shield mesh and reach the hardpoint while the shield pool stays positive");
    }
}

// #607, DG-37: the craft sphere is tested only for a step that meets the craft's world box (its
// collision box turned by the craft, then axis-aligned). A station-shaped craft (box +-10, a small
// plate for its mesh, Collision_Box_Modifier 2) sits 12 units beside the shooter's path to a
// frigate. Unturned, its box stops 2 units short of the path, so the shots pass it although the
// path runs within its sphere (radius 20), and the frigate takes them. Turned 45 degrees about Z,
// its world box reaches 14.1 units from its centre and the path crosses it: the sphere (radius
// 28.3) catches the shots. The shooter may not fire at the station, so every shot aims past it.
[[nodiscard]] std::pair<bool, bool> sphere_run(const bool turned) {
    auto table = combat();
    table.profiles[0].weapons[0].category_restrictions = 4;
    auto& station = table.profiles[3];
    station.category_bits = 4;
    station.collision = tactical::CollisionBox{at(-10, -10, -10), at(10, 10, 10)};
    station.meshes = {tactical::collision_mesh(plate(0, 1), tactical::no_hardpoint, tactical::no_hardpoint, false)};
    station.mesh_bounds = tactical::CollisionBox{at(0, -1, -1), at(0, 1, 1)};
    station.sphere_modifier = units(2);
    auto beside = unit(3, station_type, 2, at(200, 12));
    if (turned) {
        beside.rotation = math::normalize(math::Quat{Fixed{}, Fixed{}, decimal("0.38268343"), decimal("0.92387953")}).value();
    }
    auto created = tactical::TacticalSession::create(
        setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, frigate_type, 2, at(400, 0), true), beside}), sensors(),
        durability(), {}, std::nullopt, table);
    expect(static_cast<bool>(created), "sphere session is created");
    if (!created) return {false, false};
    auto value = std::move(created).value();
    const auto tally = run(value, 90);
    expect(tally.shots > 0 && tally.hits > 0, "the sphere run fires and hits");
    const auto frigate_health = value.durability_state(2);
    const auto station_health = value.durability_state(3);
    return {frigate_health && frigate_health->shields.raw() < 100 * one,
        station_health && station_health->shields.raw() < 100 * one};
}

void test_craft_sphere() {
    const auto [frigate_hit, station_hit] = sphere_run(false);
    expect(frigate_hit && !station_hit, "DG-37: a path within the sphere but outside the world box passes the craft");
    const auto [frigate_hit_turned, station_hit_turned] = sphere_run(true);
    expect(station_hit_turned && !frigate_hit_turned, "DG-37: the turned craft's world box lets its sphere catch the path");
    auto table = combat();
    table.profiles[3].sphere_modifier = units(1);
    expect(!tactical::validate_combat(table), "DG-37: a modifier of 1 is refused");
    table.profiles[3].sphere_modifier = units(257);
    expect(!tactical::validate_combat(table), "DG-37: a modifier above the limit is refused");
    table.profiles[3].sphere_modifier = units(250);
    expect(static_cast<bool>(tactical::validate_combat(table)), "DG-37: the Death Star's 250 is accepted");
}

// #607, DG-24: the object weapon scatters too. Its muzzle sits at the shooter's centre and the
// corvette's hardpoint (its aim point) 285 units away; with an inaccuracy of 30 (doubled: 60) and a
// range of 700, every shot lands within 285 x 60 / 700 = 24.4 units of it on each axis, height
// included.
void test_object_weapon_scatter() {
    auto table = combat();
    auto gun = laser();
    gun.hardpoint = tactical::object_weapon;
    gun.cone_width = Fixed{};
    gun.cone_height = Fixed{};
    gun.fire_a = at(0, 0);
    gun.shot->inaccuracy = {{2, units(30)}};
    table.profiles[0].weapons = {gun};
    auto created = tactical::TacticalSession::create(
        setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, corvette_type, 2, at(300, 0), true)}), sensors(), durability(),
        {}, std::nullopt, table);
    expect(static_cast<bool>(created), "object weapon scatter session is created");
    if (!created) return;
    auto value = std::move(created).value();
    const eawr::sim::InlineExecutor executor;
    const auto radius = 285.0 * 60.0 / 700.0;
    std::size_t shots = 0;
    bool within = true;
    double widest = 0.0;
    double highest = 0.0;
    for (int tick = 0; tick < 60; ++tick) {
        auto stepped = value.step(executor);
        expect(static_cast<bool>(stepped), "object weapon scatter step succeeds");
        if (!stepped) return;
        for (const auto& event : stepped.value().snapshot->combat_events()) {
            if (event.kind != tactical::CombatEventKind::weapon_fired) continue;
            ++shots;
            const auto offset = [&](const Fixed value, const std::int64_t centre) {
                return std::abs(static_cast<double>(value.raw() - centre * one) / static_cast<double>(one));
            };
            const auto dx = offset(event.aim.x, 285);
            const auto dy = offset(event.aim.y, 0);
            const auto dz = offset(event.aim.z, 0);
            within = within && dx <= radius + 1e-3 && dy <= radius + 1e-3 && dz <= radius + 1e-3;
            widest = std::max({widest, dx, dy, dz});
            highest = std::max(highest, dz);
        }
    }
    expect(shots >= 3 && within, "DG-24: the object weapon's shots land within its scatter radius");
    expect(widest > radius / 4 && highest > 0.5, "DG-24: the object weapon's shots scatter on every axis");
}

// W-06a (#607): the object weapon's burst clock. A three-pulse object weapon (no cone, 6 frames
// between pulses, recharge 1 s) fires at a corvette that outlasts the run.
// - With nothing to stop it, every burst fires three shots 6 frames apart, and the next burst
//   follows the last shot after 30 frames plus a synchronized draw of 0 to 10: both bounds occur.
// - With a 40-energy shot, a pool of 100 and 80 energy every recharge interval (150 frames, EN-02),
//   each later burst fires two shots and spends its third pulse unfired, since a begun burst spends
//   a pulse before the energy check; the next burst's first shot waits, unspent, for the pool
//   (EN-05). The shots come in pairs 150 frames apart. The old clock (a pulse spent only by a shot)
//   fires the held third pulse at the refill instead, and no pairs form.
void test_object_burst_clock() {
    auto table = combat();
    auto gun = laser();
    gun.hardpoint = tactical::object_weapon;
    gun.cone_width = Fixed{};
    gun.cone_height = Fixed{};
    gun.pulse_count = 3;
    gun.min_recharge_hundredths = 100;
    gun.max_recharge_hundredths = 100;
    const auto fired = [&](const tactical::CombatTable& weapons, const tactical::DurabilityTable& health, const std::uint64_t ticks) {
        std::vector<std::uint64_t> out;
        auto created = tactical::TacticalSession::create(
            setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, corvette_type, 2, at(300, 0), true)}), sensors(), health, {},
            std::nullopt, weapons);
        expect(static_cast<bool>(created), "burst clock session is created");
        if (!created) return out;
        auto value = std::move(created).value();
        const eawr::sim::InlineExecutor executor;
        for (std::uint64_t tick = 0; tick < ticks; ++tick) {
            auto stepped = value.step(executor);
            expect(static_cast<bool>(stepped), "burst clock step succeeds");
            if (!stepped) break;
            for (const auto& event : stepped.value().snapshot->combat_events()) {
                if (event.kind == tactical::CombatEventKind::weapon_fired && event.shooter == 1) out.push_back(event.tick);
            }
        }
        return out;
    };
    auto health = durability();
    health.profiles[2].max_hull = units(1000000);

    table.profiles[0].weapons = {gun};
    const auto free = fired(table, health, 3000);
    std::vector<std::vector<std::uint64_t>> bursts;
    for (std::size_t index = 0; index < free.size(); ++index) {
        if (index == 0 || free[index] - free[index - 1] != 6) bursts.emplace_back();
        bursts.back().push_back(free[index]);
    }
    bool threes = bursts.size() > 40;
    std::uint64_t shortest = ~std::uint64_t{};
    std::uint64_t longest = 0;
    for (std::size_t index = 0; index + 1 < bursts.size(); ++index) {
        threes = threes && bursts[index].size() == 3;
        const auto gap = bursts[index + 1].front() - bursts[index].back();
        shortest = std::min(shortest, gap);
        longest = std::max(longest, gap);
    }
    expect(threes, "W-06: every burst fires its three pulses 6 frames apart (" + std::to_string(bursts.size()) + " bursts)");
    expect(shortest == 30 && longest == 40, "W-06a: the recharge is 30 frames plus a draw of 0 to 10, both bounds seen ("
            + std::to_string(shortest) + " to " + std::to_string(longest) + ")");

    auto costly = gun;
    costly.shot->energy_per_shot = units(40);
    table.profiles[0].weapons = {costly};
    health.profiles[0].powered = true;
    health.profiles[0].max_energy = units(100);
    health.profiles[0].energy_refresh = units(80);
    const auto powered = fired(table, health, 1200);
    std::vector<std::vector<std::uint64_t>> groups;
    for (std::size_t index = 0; index < powered.size(); ++index) {
        if (index == 0 || powered[index] - powered[index - 1] != 6) groups.emplace_back();
        groups.back().push_back(powered[index]);
    }
    bool pairs = groups.size() > 6;
    for (std::size_t index = 1; index < groups.size(); ++index) {
        pairs = pairs && groups[index].size() == 2;
        if (index >= 2) pairs = pairs && groups[index].front() - groups[index - 1].front() == 150;
    }
    std::string shape;
    for (const auto& group : groups) shape += ' ' + std::to_string(group.front()) + 'x' + std::to_string(group.size());
    expect(pairs, "W-06a, EN-05: a begun burst spends its third pulse unfired and the next first shot waits for energy:" + shape);
}

// #669, DG-39: the corvette's hull plate (local x 18) now stands in front of its hardpoint plate
// (local x 10). Every shot aims at the hardpoint and meets the hull plate first. With the aimed
// route the hardpoint takes every hit and the hull none until the hardpoint is destroyed; the
// shots that follow aim at the hull and wear it down. Without the route (the #536 rule alone)
// the hull plate sends every hit to the hull and the hardpoint is never touched.
void test_aimed_routes() {
    // DG-36b/CO-11: the projectile union must not change the ordinary tree's
    // serialized bounds/history or equal-priority AI selection at its rebuild.
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        tactical::CombatTable table;
        std::vector<tactical::UnitState> staged;
        std::vector<tactical::SensorProfile> revealed;
        std::vector<tactical::detail::CollectionTrees::Member> parent_members;
        for (std::uint64_t id = 1; id <= 20; ++id) {
            tactical::CombatProfile candidate;
            candidate.type_id = 1000 + id;
            candidate.category_bits = 2;
            const auto x = static_cast<std::int64_t>(id) * 20;
            candidate.collision = tactical::CollisionBox{at(x - 101, -1, -1), at(x - 99, 1, 1)};
            if (id == 20) candidate.mesh_bounds = tactical::CollisionBox{at(x - 101, -1, -941), at(x - 99, 1, 1)};
            table.profiles.push_back(candidate);
            staged.push_back(unit(id, candidate.type_id, 2, at(100, 0)));
            revealed.push_back({candidate.type_id, units(2000)});
            parent_members.push_back({id, 2, {at(x - 1, -1, -1), at(x + 1, 1, 1)}});
        }
        tactical::CombatProfile scanner;
        scanner.type_id = 2000;
        scanner.max_attack_distance = units(2000);
        scanner.collision = tactical::CollisionBox{at(-1, -1, -1), at(1, 1, 1)};
        scanner.weapons = {laser()};
        table.profiles.push_back(scanner);
        staged.push_back(unit(100, scanner.type_id, 1, at(0, 0)));
        revealed.push_back({scanner.type_id, units(2000)});
        parent_members.push_back({100, 1, {at(-1, -1, -1), at(1, 1, 1)}});
        auto created = tactical::TacticalSession::create(setup(staged), revealed, {}, {}, std::nullopt, table);
        expect(static_cast<bool>(created), "DG-36b: ordinary-tree invariant session starts");
        if (!created) continue;
        auto world = std::move(created).value();
        tactical::detail::CollectionTrees parents;
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        // The scanner takes its target at its first scan (FC-06); a rebuild follows within the next 31 frames.
        const auto first_scan = world.combat_state(100)->next_scan_frame;
        for (std::uint64_t frame = 0; frame <= first_scan + 31; ++frame) {
            const auto step = world.step(executor);
            expect(static_cast<bool>(step), "DG-36b: ordinary-tree invariant step succeeds");
            if (!step) break;
            parents.update(parent_members, frame);
            std::vector<std::uint8_t> expected{'C', 'U', 'L', 'L'};
            parents.append_state(expected);
            const auto bytes = world.canonical_state_bytes();
            const std::array<std::uint8_t, 4> tag{'C', 'U', 'L', 'L'};
            const auto found = std::search(bytes.begin(), bytes.end(), tag.begin(), tag.end());
            expect(found != bytes.end() && static_cast<std::size_t>(bytes.end() - found) >= expected.size()
                && std::equal(expected.begin(), expected.end(), found),
                "DG-36b: ordinary collection bytes keep parent bounds and persistent history");
            const auto state = world.combat_state(100);
            if (frame >= first_scan)
                expect(state && state->attack_target == 20,
                    "CO-11: attachment bounds never displace the first tied AI target after the rebuild");
        }
    }

    // DG-36b: both shot paths approach attached geometry outside the parent hull box.
    for (const bool homing : {false, true}) {
        const auto attached = [&](const bool miss, const bool destroyed) {
            auto table = combat();
            auto& weapon = table.profiles[0].weapons[0];
            weapon.fire_a = at(0, 0, miss ? -80 : -60);
            weapon.shot->homing = homing;
            weapon.shot->turn_rate = homing ? units(3) : Fixed{};
            auto& profile = table.profiles[2];
            profile.hardpoints = {{0, at(0, 0, miss ? -80 : -60), true}};
            auto triangles = plate(-5, 4);
            for (auto& triangle : triangles) {
                for (auto* corner : {&triangle.a, &triangle.b, &triangle.c}) {
                    corner->z = math::add(corner->z, units(-60)).value();
                }
            }
            profile.meshes = {tactical::collision_mesh(std::move(triangles), 0, 0, false)};
            profile.mesh_bounds = tactical::CollisionBox{at(-5, -4, -64), at(-5, 4, -56)};
            profile.aimed_routes = {0};
            auto health = durability();
            health.profiles[2].destroyed_with_hardpoints = false;
            auto created = tactical::TacticalSession::create(
                setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, corvette_type, 2, at(300, 0))}),
                sensors(), health, {}, std::nullopt, table);
            expect(static_cast<bool>(created), "DG-36b: detached-bound hardpoint session binds");
            auto value = std::move(created).value();
            if (destroyed) {
                expect(static_cast<bool>(value.submit({{0, 2, 0}, {2},
                    tactical::DamagePayload{units(90), 0}})), "DG-36b: generator destruction submits");
            }
            return value;
        };
        std::vector<std::string> reference;
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            auto value = attached(false, false);
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            std::size_t hits = 0;
            for (unsigned frame = 0; frame < 180; ++frame) {
                auto stepped = value.step(executor);
                expect(static_cast<bool>(stepped), "DG-36b: attached-bound combat advances");
                if (!stepped) break;
                hashes.push_back(stepped.value().state_sha256 + stepped.value().snapshot->sha256());
                for (const auto& event : stepped.value().snapshot->combat_events()) {
                    hits += event.kind == tactical::CombatEventKind::projectile_hit;
                }
            }
            const auto health = value.durability_state(2);
            expect(hits > 0 && health && health->hardpoints[0] < units(90),
                "DG-36b: laser and homing missile hit a hardpoint outside the parent collision bounds");
            if (workers == 1) reference = hashes;
            else expect(hashes == reference, "DG-36b: attached-bound hits agree on 1/2/4/8 workers");
        }
        for (const bool destroyed : {false, true}) {
            auto value = attached(!destroyed, destroyed);
            const auto tally = run(value, 180);
            const auto health = value.durability_state(2);
            expect(tally.hits == 0 && health && health->hull == units(300),
                "DG-36b: expanded bounds fabricate neither a mesh hit nor a destroyed-generator hit");
        }
    }
    const auto make = [](const bool routed) {
        auto table = combat();
        auto& profile = table.profiles[2];
        profile.meshes = {tactical::collision_mesh(plate(18, 9), tactical::no_hardpoint, tactical::no_hardpoint, false),
            tactical::collision_mesh(plate(10, 4), 0, 0, false)};
        profile.mesh_bounds = tactical::CollisionBox{at(10, -9, -9), at(18, 9, 9)};
        if (routed) profile.aimed_routes = {0};
        auto created = tactical::TacticalSession::create(
            setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, corvette_type, 2, at(300, 0), true)}), sensors(),
            durability(), {}, std::nullopt, table);
        expect(static_cast<bool>(created), "aimed-route session is created");
        return std::move(created).value();
    };
    auto routed = make(true);
    auto health = routed.durability_state(2);
    bool hull_untouched = true;
    for (int tick = 0; tick < 200 && health && health->hardpoints[0].raw() > 0; ++tick) {
        static_cast<void>(run(routed, 1));
        health = routed.durability_state(2);
        hull_untouched = hull_untouched && health && health->hull.raw() == 300 * one;
    }
    expect(health && health->hardpoints[0].raw() == 0 && hull_untouched,
        "DG-39: shots aimed at the hardpoint damage it through the hull mesh and leave the hull");
    static_cast<void>(run(routed, 300));
    health = routed.durability_state(2);
    expect(!health || health->hull.raw() < 300 * one, "DG-39: once it is destroyed the shots aim at the hull");

    // Without the route the first hits land on the hull; the hardpoint behind the plate is untouched.
    auto unrouted = make(false);
    health = unrouted.durability_state(2);
    for (int tick = 0; tick < 200 && health && health->hull.raw() == 300 * one; ++tick) {
        static_cast<void>(run(unrouted, 1));
        health = unrouted.durability_state(2);
    }
    expect(health && health->hardpoints[0].raw() == 90 * one && health->hull.raw() < 300 * one,
        "DG-11 without a route: the met hull mesh takes the hit (hull "
            + std::to_string(health ? health->hull.raw() / one : -1) + ", hardpoint "
            + std::to_string(health ? health->hardpoints[0].raw() / one : -1) + ")");

    // Validation: a route names a hardpoint within the type's limit.
    auto table = combat();
    table.profiles[2].aimed_routes = {static_cast<std::uint32_t>(tactical::max_hardpoints_per_type)};
    expect(!tactical::validate_combat(table), "DG-39: a route beyond the hardpoint limit is refused");
}

// DC-21, DG-39, the three exceptions of the aimed route (legacy #835): an aimed hardpoint destroyed while the
// shot flies loses the hit, one that cannot be destroyed sends it to the hull, and a shot that meets another
// unit than the one it was fired at keeps DG-11's mesh rule there.
void test_aimed_route_exceptions() {
    using Units = std::vector<tactical::UnitState>;
    const auto make = [](Units list, const tactical::CombatTable& table, const tactical::DurabilityTable& health) {
        auto created = tactical::TacticalSession::create(setup(std::move(list)), sensors(), health, {}, std::nullopt, table);
        expect(static_cast<bool>(created), "DG-39: the route exception session is created");
        return std::move(created).value();
    };
    const Units pair{unit(1, shooter_type, 1, at(0, 0)), unit(2, corvette_type, 2, at(300, 0), true)};
    const auto hull_first = [] {
        auto table = combat();
        auto& profile = table.profiles[2];
        profile.meshes = {tactical::collision_mesh(plate(18, 9), tactical::no_hardpoint, tactical::no_hardpoint, false),
            tactical::collision_mesh(plate(10, 4), 0, 0, false)};
        profile.mesh_bounds = tactical::CollisionBox{at(10, -9, -9), at(18, 9, 9)};
        profile.aimed_routes = {0};
        return table;
    };

    // Destroyed in flight: the shots already under way hit the hull plate and damage nothing.
    auto late = make(pair, hull_first(), durability());
    for (int tick = 0; tick < 200 && late.projectiles().size() < 2; ++tick) static_cast<void>(run(late, 1));
    std::vector<std::uint64_t> flying;
    for (const auto& projectile : late.projectiles()) {
        expect(projectile.target_hardpoint == 0, "DG-39: the shots under way are aimed at the hardpoint");
        flying.push_back(projectile.id);
    }
    expect(flying.size() >= 2, "DG-39: shots are under way when the hardpoint dies");
    expect(static_cast<bool>(late.submit({{late.completed_tick(), 2, 0}, {2}, tactical::DamagePayload{units(90), 0}})),
        "DG-39: the hardpoint's destruction submits");
    std::size_t lost = 0;
    const auto under_way = [&] {
        const auto all = late.projectiles();
        return static_cast<std::size_t>(std::count_if(all.begin(), all.end(), [&](const tactical::Projectile& entry) {
            return std::find(flying.begin(), flying.end(), entry.id) != flying.end();
        }));
    };
    for (int tick = 0; tick < 30 && under_way() != 0; ++tick) {
        lost += run(late, 1).hits;
        const auto health = late.durability_state(2);
        expect(health && health->hardpoints[0] == Fixed{} && health->hull == units(300),
            "DG-39: a shot aimed at a hardpoint destroyed since damages neither it nor the hull");
    }
    expect(lost >= flying.size() && under_way() == 0, "DG-39: those shots did hit the unit");

    // Not destroyable: hardpoint 1 shares its Collision_Mesh with the earlier hardpoint 0, which cannot be destroyed.
    // A shot aimed at 1 is routed to 0 and so to the hull, although the mesh it meets is that of 1.
    auto fixed_table = combat();
    auto& fixed = fixed_table.profiles[2];
    fixed.hardpoints = {{1, at(15, 0), true}};
    fixed.meshes = {tactical::collision_mesh(plate(18, 9), 1, 1, false), tactical::collision_mesh(plate(10, 4), 0, 0, false)};
    fixed.mesh_bounds = tactical::CollisionBox{at(10, -9, -9), at(18, 9, 9)};
    fixed.aimed_routes = {0, 0};
    auto fixed_health = durability();
    auto& points = fixed_health.profiles[2].hardpoints;
    points.push_back(points.front());
    points[0].destroyable = false;
    auto solid = make(pair, fixed_table, fixed_health);
    auto health = solid.durability_state(2);
    for (int tick = 0; tick < 200 && health && health->hull == units(300); ++tick) {
        static_cast<void>(run(solid, 1));
        health = solid.durability_state(2);
    }
    expect(health && health->hull < units(300) && health->hardpoints[1] == units(90),
        "DG-39: a shot routed to a hardpoint that cannot be destroyed damages the hull, not the hardpoint whose mesh it met");

    // Another unit in the way: the mesh met decides there, so its hull plate takes the hit, not its hardpoint 0.
    auto blocked = make({unit(1, shooter_type, 1, at(0, 0)), unit(2, corvette_type, 2, at(500, 0), true),
        unit(3, corvette_type, 2, at(200, 0), true)}, hull_first(), durability());
    expect(static_cast<bool>(blocked.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "DG-39: the attack past a unit submits");
    health = blocked.durability_state(3);
    for (int tick = 0; tick < 200 && health && health->hull == units(300) && health->hardpoints[0] == units(90); ++tick) {
        static_cast<void>(run(blocked, 1));
        health = blocked.durability_state(3);
    }
    const auto target = blocked.durability_state(2);
    expect(health && health->hull < units(300) && health->hardpoints[0] == units(90),
        "DG-39, DG-11: a shot that meets another unit damages what it met there");
    expect(target && target->hull == units(300) && target->hardpoints[0] == units(90), "DG-39: the unit fired at is untouched");
}

// DT-01: a projectile hit carries the hull and shield the victim lost to it, and whether the shooter's type is a valid
// target collidable by living projectiles. Shots routed onto the corvette's one hardpoint take nothing from its hull, so
// they carry nothing; the hull cap (HS-02) lowers the hull without a hit; the shot that destroys the hardpoint destroys
// the corvette (HD-21) and carries the hull that was left. On the shielded frigate a hardpoint hit carries the shield it took.
void test_hit_threat_amount() {
    const auto make = [](const tactical::TypeId victim, const bool tracked) {
        auto table = combat();
        table.profiles[0].living_projectile_collision = tracked;
        auto& profile = table.profiles[victim == corvette_type ? 2 : 1];
        profile.meshes = {tactical::collision_mesh(plate(18, 9), tactical::no_hardpoint, tactical::no_hardpoint, false),
            tactical::collision_mesh(plate(10, 4), 0, 0, false)};
        profile.mesh_bounds = tactical::CollisionBox{at(10, -9, -9), at(18, 9, 9)};
        profile.aimed_routes = {0};
        auto health = durability();
        health.profiles[2].destroyed_with_hardpoints = true;
        auto created = tactical::TacticalSession::create(
            setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, victim, 2, at(300, 0), true)}), sensors(), health, {},
            std::nullopt, table);
        expect(static_cast<bool>(created), "DT-01: threat amount session is created");
        return std::move(created).value();
    };
    for (const bool tracked : {true, false}) {
        auto value = make(corvette_type, tracked);
        std::size_t empty_hits = 0, booked_hits = 0, flags = 0;
        Fixed booked{}, hull_before_kill{};
        bool killed = false;
        for (int tick = 0; tick < 400 && !killed; ++tick) {
            const auto before = value.durability_state(2);
            const auto stepped = value.step(eawr::sim::InlineExecutor{});
            expect(static_cast<bool>(stepped), "DT-01: threat amount session steps");
            if (!stepped) return;
            for (const auto& event : stepped.value().snapshot->combat_events()) {
                if (event.kind != tactical::CombatEventKind::projectile_hit || event.target != 2) continue;
                flags += event.threat_tracked == tracked ? 1 : 0;
                if (event.threat_lost.raw() == 0) { ++empty_hits; continue; }
                ++booked_hits;
                booked = event.threat_lost;
                if (before) hull_before_kill = before->hull;
            }
            const auto after = value.durability_state(2);
            killed = !after || after->hull.raw() <= 0;
        }
        expect(killed && empty_hits >= 2 && booked_hits == 1,
            "DT-01: hardpoint-only hits carry nothing and only the hit that destroys the last hardpoint carries an amount");
        expect(booked.raw() > 0 && booked <= hull_before_kill && booked < units(300),
            "DT-01: the destroying hit carries the hull left after the HS-02 cap, at most what was left");
        expect(flags == empty_hits + booked_hits, "DT-01: every hit carries the shooter type's attacker filter");
    }
    auto shielded = make(frigate_type, true);
    bool checked = false;
    for (int tick = 0; tick < 200 && !checked; ++tick) {
        const auto before = shielded.durability_state(2);
        const auto stepped = shielded.step(eawr::sim::InlineExecutor{});
        if (!stepped || !before) break;
        for (const auto& event : stepped.value().snapshot->combat_events()) {
            if (event.kind != tactical::CombatEventKind::projectile_hit || event.target != 2) continue;
            const auto after = shielded.durability_state(2);
            expect(after && before->shields.raw() > 0 && after->hull == before->hull && event.threat_lost.raw() > 0
                    && event.threat_lost.raw() <= before->shields.raw() - after->shields.raw() + units(10).raw(),
                "DT-01: a hardpoint hit carries the shield it took, not the hull it left alone");
            checked = true;
            break;
        }
    }
    expect(checked, "DT-01: the frigate takes a hardpoint hit with its shield up");
}

// #531 (space-orders OR-20, OR-25) with #669 (DG-39): a player's attack on one hardpoint takes the
// aimed route. The corvette gets a second hardpoint (1, local x 5, behind hardpoint 0 and off its
// axis), each routed to itself; the hull plate (local x 18) stands in front of both. Unordered, the
// shooter aims at the nearest hardpoint, 0. Ordered onto hardpoint 1, every shot meets the hull
// plate and still damages hardpoint 1: hardpoint 0 and the hull are untouched until it is destroyed.
void test_ordered_hardpoint_route() {
    const auto make = [] {
        auto table = combat();
        auto& profile = table.profiles[2];
        profile.hardpoints = {{0, at(15, 0), true}, {1, at(5, 6), true}};
        profile.meshes = {tactical::collision_mesh(plate(18, 9), tactical::no_hardpoint, tactical::no_hardpoint, false),
            tactical::collision_mesh(plate(15, 4), 0, 0, false)};
        profile.mesh_bounds = tactical::CollisionBox{at(5, -9, -9), at(18, 9, 9)};
        profile.aimed_routes = {0, 1};
        auto health = durability();
        health.profiles[2].hardpoints.push_back(health.profiles[2].hardpoints.front());
        auto created = tactical::TacticalSession::create(
            setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, corvette_type, 2, at(300, 0), true)}), sensors(), health,
            {}, std::nullopt, table);
        expect(static_cast<bool>(created), "ordered-hardpoint session is created");
        return std::move(created).value();
    };
    const auto intact = [](const std::optional<tactical::DurabilityState>& health, const std::size_t index) {
        return health && health->hardpoints[index].raw() == 90 * one;
    };

    auto unordered = make();
    static_cast<void>(run(unordered, 120));
    auto health = unordered.durability_state(2);
    expect(health && health->hardpoints[0].raw() < 90 * one && intact(health, 1),
        "OR-24: unordered, the shots go to the nearest hardpoint, 0");

    auto ordered = make();
    expect(static_cast<bool>(ordered.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2, 1}})),
        "OR-20: the attack on hardpoint 1 submits");
    health = ordered.durability_state(2);
    bool others_untouched = true;
    for (int tick = 0; tick < 400 && health && health->hardpoints[1].raw() > 0; ++tick) {
        static_cast<void>(run(ordered, 1));
        health = ordered.durability_state(2);
        others_untouched = others_untouched && intact(health, 0) && health->hull.raw() == 300 * one;
    }
    expect(health && health->hardpoints[1].raw() == 0 && others_untouched,
        "OR-25, DG-39: shots on the ordered hardpoint damage it through the hull mesh, not the hull or hardpoint 0");
}

// Fixture DG-F3, out-of-range miss: the laser's projectile travels only 200 units (its range here),
// the target is 300 away: every projectile expires short of it and nothing is hit.
void test_out_of_range_miss() {
    auto value = session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, frigate_type, 2, at(300, 0), true)}), 200);
    Tally tally;
    std::vector<eawr::sim::EntityId> expired;
    const eawr::sim::InlineExecutor executor;
    std::vector<std::pair<std::shared_ptr<const tactical::TacticalSnapshot>, std::vector<tactical::Projectile>>> published;
    for (unsigned tick = 0; tick < 90; ++tick) {
        const auto before = value.projectiles();
        const std::vector<tactical::Projectile> flying(before.begin(), before.end());
        expect(before.data() == value.snapshot()->projectiles().data(), "#5907: the snapshot shares the session's projectile list");
        published.emplace_back(value.snapshot(), flying);
        const auto stepped = value.step(executor);
        expect(static_cast<bool>(stepped), "WAD-07: expiry delivery step succeeds");
        if (!stepped) return;
        for (const auto& event : stepped.value().snapshot->combat_events()) {
            tally.shots += event.kind == tactical::CombatEventKind::weapon_fired;
            tally.hits += event.kind == tactical::CombatEventKind::projectile_hit;
            if (event.kind != tactical::CombatEventKind::projectile_expired) continue;
            expect(std::find(expired.begin(), expired.end(), event.target) == expired.end(),
                "WAD-07: a projectile emits exactly one terminal event");
            expired.push_back(event.target);
            const auto previous = std::find_if(flying.begin(), flying.end(), [&](const auto& projectile) {
                return projectile.id == event.target;
            });
            expect(previous != flying.end() && event.origin == previous->position
                && event.aim != event.origin && event.shooter == 1 && event.selected_target == 2
                && event.outcome == static_cast<std::uint32_t>(tactical::ProjectileExpiryReason::travel_limit),
                "WAD-07: terminal delivery retains identity, final segment and travel reason");
            expect(std::none_of(value.projectiles().begin(), value.projectiles().end(), [&](const auto& projectile) {
                return projectile.id == event.target;
            }), "WAD-07: terminal delivery survives the projectile's removal");
        }
    }
    const auto health = value.durability_state(2);
    expect(tally.shots > 0 && tally.hits == 0, "projectiles that run out of travel hit nothing");
    expect(health && health->shields.raw() == 100 * one && health->hull.raw() == 600 * one, "the target is unharmed");
    expect(value.projectiles().size() <= tally.shots, "expired projectiles leave the session");
    expect(!expired.empty() && expired.size() + value.projectiles().size() == tally.shots,
        "WAD-07: every removed miss has one presentation event and flying shots have none");
    expect(std::all_of(published.begin(), published.end(), [](const auto& row) {
        return std::ranges::equal(row.first->projectiles(), row.second);
    }), "#5907: later steps never change a published projectile list");
}

// DG-33 at the range boundary, as FoC does it: each frame tests the whole step for a hit before
// the travel is counted, so the step that ends the flight can still hit up to one step past the
// range. The laser fires from the shooter's centre at a hull-less station's centre along X; its
// travel is 210, not a multiple of the speed 25, so the last step spans 200 to 225.
[[nodiscard]] Tally boundary(const std::int64_t station_x) {
    auto table = combat(210);
    table.profiles[0].weapons[0].fire_a = at(0, 0);
    table.profiles[3].collision = tactical::CollisionBox{at(-10, -10, -10), at(10, 10, 10)};
    auto created = tactical::TacticalSession::create(
        setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, station_type, 2, at(station_x, 0), true)}), sensors(),
        durability(), {}, std::nullopt, table);
    expect(static_cast<bool>(created), "boundary session is created");
    if (!created) return {};
    auto value = std::move(created).value();
    auto tally = run(value, 60);
    for (const auto& projectile : value.projectiles()) {
        expect(projectile.travelled < projectile.max_travel, "a projectile past its travel is gone");
    }
    return tally;
}

void test_range_boundary() {
    for (const bool parent_projectile : {false, true}) {
        auto weapons = combat(1000);
        auto& weapon = weapons.profiles[0].weapons[0];
        weapon.fire_a = at(0, 0); weapon.range = units(1000); weapon.cone_height = units(180);
        if (parent_projectile) {
            auto object = weapon;
            object.hardpoint = tactical::object_weapon;
            weapons.profiles[0].weapons.push_back(object);
        }
        weapons.profiles[3].target_bones = {at(-100, 0, 300)};
        weapons.footprints = {{station_type, units(300), units(20), units(10)}};
        auto created = tactical::TacticalSession::create(
            setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, station_type, 2, at(1250, 0))}),
            sensors(), durability(), {}, std::nullopt, weapons);
        expect(static_cast<bool>(created), "R-11: radius aim-point fixture builds");
        if (!created) continue;
        auto value = std::move(created).value();
        expect(static_cast<bool>(value.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "R-11: attack queued");
        bool observed = false;
        const eawr::sim::InlineExecutor executor;
        for (int tick = 0; tick < 30 && !observed; ++tick) {
            const auto step = value.step(executor);
            expect(static_cast<bool>(step), "R-11: radius aim-point step succeeds");
            if (!step) break;
            for (const auto& event : step.value().snapshot->combat_events()) {
                if (event.kind != tactical::CombatEventKind::weapon_fired || event.weapon != 0) continue;
                observed = true;
                expect(event.aim.z == units(parent_projectile ? 300 : 0),
                    "R-11: bone range adds radius only with a parent projectile; fallback always adds it");
            }
        }
        expect(observed, "R-11: the extended aim selection fires");
    }
    // WWP-20/21/27: a range-1000 laser reaches a radius-300 station at 1250, not 1350.
    for (const auto station_x : {1250, 1300, 1350}) {
        std::vector<std::string> reference;
        for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
            auto weapons = combat(1000);
            auto& weapon = weapons.profiles[0].weapons[0];
            weapon.fire_a = at(0, 0);
            weapon.range = units(1000);
            weapons.footprints = {{station_type, units(300), units(20), units(10)}};
            auto created = tactical::TacticalSession::create(
                setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, station_type, 2, at(station_x, 0))}),
                sensors(), durability(), {}, std::nullopt, weapons);
            expect(static_cast<bool>(created), "WWP-20: station-radius session builds");
            if (!created) continue;
            auto value = std::move(created).value();
            expect(static_cast<bool>(value.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "station attack queued");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            bool fired = false, hit = false, allowance = false;
            std::vector<std::string> hashes;
            for (int tick = 0; tick < 90; ++tick) {
                auto step = value.step(executor);
                expect(static_cast<bool>(step), "WWP-20: station-radius step succeeds");
                if (!step) break;
                hashes.push_back(step.value().state_sha256);
                for (const auto& event : step.value().snapshot->combat_events()) {
                    fired = fired || event.kind == tactical::CombatEventKind::weapon_fired;
                    hit = hit || event.kind == tactical::CombatEventKind::projectile_hit;
                }
                for (const auto& projectile : value.projectiles()) allowance = allowance || projectile.max_travel == units(1300);
            }
            expect(fired == (station_x <= 1300) && hit == (station_x <= 1300) && allowance == (station_x <= 1300),
                "WWP-20/27: inclusive radius-extended firing range and travel reach the station hull");
            if (workers == 1) reference = hashes;
            else expect(hashes == reference, "station-radius acceptance equals every tick on 1/2/4/8 workers");
        }
    }
    {
        namespace d = tactical::detail;
        auto content = combat();
        content.melee_cutoff = units(51);
        std::array<tactical::TargetFootprint, 3> geometry{{{1, units(3), units(3), units(4)},
            {2, units(7), units(3), units(4)}, {3, units(11), units(1), units(1)}}};
        d::CombatWorld world;
        world.table = &content;
        world.units.resize(3);
        for (std::size_t index = 0; index < world.units.size(); ++index) {
            world.units[index].id = index + 1;
            world.units[index].footprint = &geometry[index];
        }
        auto& shooter = world.units[0];
        shooter.profile = &content.profiles[0];
        world.teams = {{3, {2}}};
        auto radius = d::projectile_target_radius(world, shooter, &world.units[1]);
        expect(radius && radius.value() == units(18), "WWP-27: craft and nonformed container radii add");
        tactical::SquadronProfile formation;
        formation.offsets = {at(-10, -20), at(10, 20)};
        const std::array<eawr::sim::EntityId, 2> members{1, 2};
        const auto shape = d::formation_target_footprint(world, members, formation);
        const auto expected = math::length(math::Vec2{units(13), units(24)});
        expect(shape && expected && shape.value().radius == expected.value()
            && shape.value().x_extent == units(13) && shape.value().y_extent == units(24),
            "WWP-21: specialized formation team's ideal box uses base slots and hard extents");
        world.units[2].formation_footprint = shape.value();
        const auto bow = d::target_attack_distance(nullptr, world.units[2], at(-100, 0), units(1000), false);
        const auto beam = d::target_attack_distance(nullptr, world.units[2], at(0, -100), units(1000), false);
        expect(bow && beam && bow.value() == units(1013) && beam.value() == units(1024),
            "A-07: explicitly supplied specialized geometry uses its ideal hard extents");
        // A-07: a deployed target's extents replace the ordinary ones, each axis for itself.
        tactical::TargetFootprint launcher{3, units(11), units(30), units(15)};
        launcher.deployed_beam_extent = units(24);
        auto deployable = world.units[2];
        deployable.formation_footprint.reset();
        deployable.footprint = &launcher;
        const auto reach = [&](const math::Vec3 from) {
            const auto distance = d::target_attack_distance(nullptr, deployable, from, units(1000), false);
            return distance ? distance.value() : Fixed{};
        };
        expect(reach(at(-100, 0)) == units(1030) && reach(at(0, -100)) == units(1015),
            "A-07: a packed launcher uses its ordinary extents");
        deployable.deployed_extents = true;
        expect(reach(at(-100, 0)) == units(1030) && reach(at(0, -100)) == units(1024),
            "A-07: a deployed launcher uses its deployed width and keeps its ordinary length");
        // A-07: a shooter one raw unit from a target whose bow points almost straight up: the bearing and the facing
        // are both below fixed-point resolution, and it measures at the beam.
        auto upright = world.units[2];
        upright.transform.rows[0][0] = Fixed::from_raw(1);
        upright.transform.rows[1][0] = Fixed{};
        const auto touching = d::target_attack_distance(nullptr, upright,
            math::Vec3{Fixed::from_raw(upright.position.x.raw() + 1), upright.position.y, upright.position.z}, units(1000), false);
        expect(touching && touching.value() == units(1024), "A-07: a degenerate bearing measures at the beam");
        const auto extended = d::projectile_target_radius(world, shooter, &world.units[1]);
        expect(extended && extended.value() == math::add(units(7), shape.value().radius).value(), "WWP-27: formed team uses its hard radius");
        content.profiles[0].max_attack_distance = units(51);
        radius = d::projectile_target_radius(world, shooter, &world.units[1]);
        expect(radius && radius.value() == units(7), "WWP-27: melee cutoff is inclusive and omits only team radius");
        content.profiles[0].max_attack_distance = Fixed::from_raw(units(51).raw() + 1);
        radius = d::projectile_target_radius(world, shooter, &world.units[1]);
        expect(radius && radius.value() == extended.value(), "WWP-27: one raw unit above melee cutoff retains team radius");
        tactical::CombatEvent shot;
        shot.origin = at(0, 0, 10); shot.aim = at(1250, 0, 60);
        tactical::ShotProfile profile; profile.speed = units(25); profile.max_travel = units(1000);
        const auto projectile = d::launch_projectile(shot, profile, 1, true, 1, {}, units(300));
        expect(projectile && projectile.value().max_travel == units(1350), "WWP-27: travel also adds muzzle-to-aim height");
    }
    const auto inside = boundary(205); // face at 195
    expect(inside.shots > 0 && inside.hits > 0, "a target just inside the range is hit");
    const auto last_step = boundary(225); // face at 215: past the range, inside the last step
    expect(last_step.shots > 0 && last_step.hits > 0, "the last step hits up to one step past the range (FoC)");
    const auto beyond = boundary(245); // face at 235: past the last step
    expect(beyond.shots > 0 && beyond.hits == 0, "a target beyond the last step is never hit");
}

// A projectile flies straight: another hostile unit in its path takes the hit (DG-32), a friendly
// one does not.
void test_path() {
    auto value = session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, frigate_type, 2, at(400, 0), true),
        unit(3, station_type, 2, at(200, 0), true), unit(4, shooter_type, 1, at(100, 30))}));
    // Only the frigate is a target: make the station unattractive by keeping it out of the scan
    // order is not needed; any hit on the station proves the path rule.
    const auto tally = run(value, 60);
    const auto frigate_health = value.durability_state(2);
    const auto station_health = value.durability_state(3);
    const auto friendly = value.durability_state(4);
    expect(tally.hits > 0 && station_health && station_health->shields.raw() < 100 * one,
        "the unit in the path takes the projectiles");
    expect(frigate_health && frigate_health->shields.raw() == 100 * one, "the unit behind it is shielded by it");
    expect(friendly && friendly->hull.raw() == 2000 * one, "a friendly unit beside the path is never hit");
}

// #636, the projectile broad phase's budget: a station with a 1200-unit box far off the lane makes
// the largest collision reach (the index query's growth) 1800 units, so every shot at the frigate
// takes the station and three corvettes beyond the weapon's range from the index as well. Their own
// reach never meets the shot's segment, so only the frigate reaches the exact tests, and only
// the frigate is hit. The third corvette sits right above the lane, 1600 units up (#718's layer
// heights): the reach test is in 3-D, so a unit planar-on-the-lane is still rejected.
void test_broad_phase_reach() {
    auto table = combat();
    table.profiles[3].collision = tactical::CollisionBox{at(-600, -600, -600), at(600, 600, 600)};
    auto created = tactical::TacticalSession::create(
        setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, frigate_type, 2, at(300, 0), true),
            unit(3, station_type, 2, at(150, 1500), true), unit(4, corvette_type, 2, at(100, 800), true),
            unit(5, corvette_type, 2, at(250, -850), true), unit(6, corvette_type, 2, at(150, 0, 1600), true)}),
        sensors(), durability(), {}, std::nullopt, table);
    expect(static_cast<bool>(created), "broad phase session is created");
    if (!created) return;
    auto value = std::move(created).value();
    const eawr::sim::InlineExecutor executor;
    std::uint64_t steps = 0;
    std::uint64_t candidates = 0;
    std::uint64_t exact = 0;
    std::size_t hits = 0;
    for (int tick = 0; tick < 90; ++tick) {
        const auto flying = value.projectiles().size();
        auto stepped = value.step(executor);
        expect(static_cast<bool>(stepped), "broad phase step succeeds");
        if (!stepped) return;
        expect(stepped.value().projectile_exact_tests <= flying,
            "tick " + std::to_string(tick) + ": a shot tests at most the frigate exactly");
        steps += flying;
        candidates += stepped.value().projectile_candidates;
        exact += stepped.value().projectile_exact_tests;
        for (const auto& event : stepped.value().snapshot->combat_events()) {
            hits += event.kind == tactical::CombatEventKind::projectile_hit && event.target == 2;
        }
    }
    // DG-30: the actual world-box ray admits only the frigate, with no largest-type expansion.
    expect(steps > 0 && candidates <= steps && exact <= candidates && exact < steps,
        "the owned ray tree admits at most one candidate per shot and rejects all far units");
    expect(hits > 0, "the frigate is hit");
    for (const eawr::sim::EntityId id : {3, 4, 5, 6}) {
        const auto health = value.durability_state(id);
        const auto full = id == 3 ? 100 * one : 300 * one;
        expect(health && (id == 3 ? health->shields.raw() : health->hull.raw()) == full, "a far unit is never hit");
    }
}

// #636 against DG-37's worst case: a craft's sphere hits a step that meets its world box, and a
// turned box's world box reaches sqrt(3) times its corner's length from the craft. A station-shaped
// craft with a +-100 box (corner length 173.2) and the Death Star's modifier of 250, turned 45
// degrees about X, has a world box of +-141.4 in Y and Z. It sits 140 units right and 140 up of
// the shooter's path to a frigate: the path crosses the world box 198 units from its centre, beyond
// the corner's length plus half a 25-unit step, and misses the box itself (198 units out along its
// turned diagonal). So only a reach that covers the world box keeps the craft in the exact tests;
// its sphere (radius 35,355) then takes every shot, and the frigate none.
void test_broad_phase_sphere_reach() {
    auto table = combat();
    table.profiles[0].weapons[0].category_restrictions = 4;
    auto& station = table.profiles[3];
    station.category_bits = 4;
    station.collision = tactical::CollisionBox{at(-100, -100, -100), at(100, 100, 100)};
    station.sphere_modifier = units(250);
    auto beside = unit(3, station_type, 2, at(200, 140, 140));
    beside.rotation = math::normalize(math::Quat{decimal("0.38268343"), Fixed{}, Fixed{}, decimal("0.92387953")}).value();
    auto created = tactical::TacticalSession::create(
        setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, frigate_type, 2, at(400, 0), true), beside}), sensors(),
        durability(), {}, std::nullopt, table);
    expect(static_cast<bool>(created), "sphere reach session is created");
    if (!created) return;
    auto value = std::move(created).value();
    const auto tally = run(value, 90);
    const auto frigate_health = value.durability_state(2);
    const auto station_health = value.durability_state(3);
    expect(tally.shots > 0 && tally.hits > 0, "the sphere reach run fires and hits");
    expect(station_health && station_health->shields.raw() < 100 * one,
        "#636: the broad phase keeps a turned craft whose world box the path crosses beyond its corner");
    expect(frigate_health && frigate_health->shields.raw() == 100 * one, "the craft's sphere takes every shot");
}

// WFO-12/14, WCC-03/61 (battle flow G1): a projectile already in flight services before the ship it
// reaches, so a unit it kills, or a weapon hardpoint it destroys, fires nothing in that frame. The
// victims fire every frame, so their loss frame is always a frame in which they would have fired.
void test_lost_shooter_withdraws_shots() {
    auto weapons = combat();
    auto rapid = laser(700, 0);
    rapid.pulse_count = 200;
    rapid.pulse_delay_frames = 1;
    weapons.profiles[2].weapons = {rapid}; // corvette: on its destroyable weapon hardpoint 0
    weapons.profiles[3].weapons = {rapid}; // station: no HardPoints, dies outright
    weapons.profiles[2].max_attack_distance = units(700);
    weapons.profiles[3].max_attack_distance = units(700);
    auto health = durability();
    health.profiles[3].max_hull = units(25);
    health.profiles[3].max_shields = Fixed{};
    health.profiles[3].shield_refresh = Fixed{};
    struct Case {
        tactical::TypeId victim;
        tactical::EventKind loss;
        std::string_view name;
    };
    for (const auto& checked : {Case{station_type, tactical::EventKind::unit_destroyed, "a killed unit"},
             Case{corvette_type, tactical::EventKind::hardpoint_destroyed, "a destroyed weapon hardpoint"}}) {
        const auto staged = setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, checked.victim, 2, at(300, 0), true)});
        auto created = tactical::TacticalSession::create(staged, sensors(), health, {}, std::nullopt, weapons);
        expect(static_cast<bool>(created), "lost-shooter session is created");
        if (!created) continue;
        auto value = std::move(created).value();
        const eawr::sim::InlineExecutor executor;
        std::vector<std::uint64_t> known;
        std::optional<std::uint64_t> lost_tick;
        bool fired_before = false, fired_at_loss = false, launched_at_loss = false;
        for (std::uint64_t tick = 0; tick < 400 && !lost_tick; ++tick) {
            auto stepped = value.step(executor);
            expect(static_cast<bool>(stepped), "lost-shooter step succeeds");
            if (!stepped) break;
            for (const auto& event : stepped.value().snapshot->events()) {
                if (event.kind == checked.loss && event.unit == 2) lost_tick = tick;
            }
            bool fired = false;
            for (const auto& event : stepped.value().snapshot->combat_events()) {
                fired = fired || (event.kind == tactical::CombatEventKind::weapon_fired && event.shooter == 2);
            }
            bool launched = false;
            for (const auto& projectile : value.projectiles()) {
                launched = launched || (projectile.shooter == 2
                    && !std::binary_search(known.begin(), known.end(), projectile.id));
                known.insert(std::upper_bound(known.begin(), known.end(), projectile.id), projectile.id);
            }
            known.erase(std::unique(known.begin(), known.end()), known.end());
            if (lost_tick) {
                fired_at_loss = fired;
                launched_at_loss = launched;
            } else {
                fired_before = fired;
            }
        }
        const std::string name{checked.name};
        expect(lost_tick.has_value() && fired_before, name + ": the victim fires every frame until its loss");
        expect(lost_tick && !fired_at_loss, name + ": no weapon_fired event in the frame it is lost (WFO-12/14)");
        expect(lost_tick && !launched_at_loss, name + ": no projectile launched in the frame it is lost (WCC-03/61)");
        if (checked.victim == corvette_type) {
            const auto survivor = value.durability_state(2);
            expect(survivor && survivor->hull.raw() == 300 * one, name + ": the corvette itself survives");
        }
    }
}


void test_same_frame_retarget_after_kill() {
    // Separate ship/member clocks and hardpoint opportunity admission. Team
    // forwarding's exceptional death notifications remain UFS-06.
    {
        auto content = combat();
        const std::vector<tactical::Player> owners{{1, 1, 1, tactical::player_flag_commandable},
            {2, 2, 2, tactical::player_flag_commandable}};
        const std::vector<tactical::SnapshotPlayer> relationships{{1, 1, false}, {2, 2, false}};
        tactical::detail::CombatWorld world;
        world.players = owners;
        world.relationships = relationships;
        world.table = &content;
        world.frame = 40;
        tactical::detail::CombatUnit self, target;
        self.id = 1; self.owner = self.team = 1; self.profile = &content.profiles[0];
        self.transform = math::identity_matrix();
        target.id = 3; target.owner = target.team = 2; target.visible_to = 1;
        target.profile = &content.profiles[2]; target.position = at(300, 0);
        target.previous_position = target.position;
        target.transform = math::to_matrix(math::identity_quat(), target.position).value();
        world.units = {self, target};
        const std::vector<tactical::SpaceBody> bodies{{3, 2, target.position}};
        world.index = tactical::SpaceIndex::build(bodies).value();
        auto state = tactical::initial_combat(content.profiles[0], 1, 0, 1);
        state.attack_target = 2; state.direct = true; state.next_scan_frame = 40;
        state.weapons[0].countdown = 0;
        state.weapons[0].opportunity.last_scan_frame = 0;
        world.units.front().combat = &state;
        const auto dead = tactical::detail::step_combat(world, world.units.front());
        expect(dead && dead.value().state.attack_target == 0 && dead.value().state.next_scan_frame == 40
            && dead.value().events.empty() && dead.value().state.weapons[0].opportunity.last_scan_frame == 0,
            "WWP-05: dead ordered target blocks death-frame hardpoint opportunity fire and keeps scan references");
        if (dead) {
            state = dead.value().state;
            ++world.frame;
            const auto idle = tactical::detail::step_combat(world, world.units.front());
            expect(idle && !idle.value().events.empty(), "WWP-05: following-frame hardpoint opportunity service is admitted");
        }
        for (const auto deadline : {40U, 45U}) {
            state.attack_target = 2; state.direct = false; state.next_scan_frame = deadline;
            world.frame = 40;
            const auto member = tactical::detail::target_combat(world, world.units.front(), {}, 0, {});
            expect(member.attack_target == 0 && member.next_scan_frame == deadline,
                "FC-41/FS-09: member death rejection preserves its individual scan clock");
            state = member;
            world.frame = 41;
            const auto next = tactical::detail::target_combat(world, world.units.front(), {}, 0, {});
            expect(next.attack_target == (deadline == 40 ? 3U : 0U),
                "FC-41: member replacement obeys its independent deadline after the death turn");
        }
    }
    auto weapons = combat();
    auto rapid = laser(700, tactical::object_weapon);
    rapid.min_recharge_hundredths = 0;
    rapid.max_recharge_hundredths = 0;
    rapid.pulse_count = 200;
    rapid.pulse_delay_frames = 1;
    weapons.profiles[0].weapons = {rapid};
    auto health = durability();
    // A constant damage curve and unit armor modifiers make each hull hit exactly ten.
    health.damage->armor_mods = {units(1), units(1), units(1), units(1)};
    health.damage->diminishing = {{units(0), units(1)}, {units(2), units(1)}};
    health.profiles[3].max_hull = units(10000);
    health.profiles[3].max_shields = Fixed{};
    health.profiles[3].shield_refresh = Fixed{};
    // FS-09/FD-06 and T-05: preserve the periodic scan gate. Calibrate continuous
    // in-flight hits for death on the deadline and five frames before it.
    const auto battle_setup = setup({unit(1, shooter_type, 1, at(0, 0)),
        unit(2, station_type, 2, at(300, 0)), unit(3, corvette_type, 2, at(400, 100))});
    auto probe = tactical::TacticalSession::create(battle_setup, sensors(), health, {}, std::nullopt, weapons);
    expect(static_cast<bool>(probe), "WCC-25: due-scan calibration session is created");
    if (!probe) return;
    auto calibration = std::move(probe).value();
    const eawr::sim::InlineExecutor inline_executor;
    std::optional<std::uint64_t> first_hit;
    std::uint64_t scan_frame = 0;
    // The shooter takes its victim at its first scan (FC-06); the deadline under test is the one that scan sets.
    const auto first_scan = calibration.combat_state(1)->next_scan_frame;
    for (std::uint64_t tick = 0; tick < first_scan + 30 && !first_hit; ++tick) {
        auto stepped = calibration.step(inline_executor);
        expect(static_cast<bool>(stepped), "WCC-25: due-scan calibration step succeeds");
        if (!stepped) return;
        if (tick == first_scan) {
            const auto state = calibration.combat_state(1);
            expect(state && state->attack_target == 2, "WCC-25: calibration holds the nearer victim");
            if (!state) return;
            scan_frame = state->next_scan_frame;
        }
        for (const auto& event : stepped.value().snapshot->combat_events())
            if (event.kind == tactical::CombatEventKind::projectile_hit && event.shooter == 1 && event.target == 2)
                first_hit = tick;
    }
    expect(first_hit && scan_frame >= first_scan + 30 && scan_frame <= first_scan + 45 && *first_hit < scan_frame,
        "WCC-25/T-05: the held target is hit before its ordinary 30..45-frame scan is due");
    if (!first_hit || *first_hit >= scan_frame || scan_frame > first_scan + 45) return;
    for (const auto death_frame : {scan_frame, scan_frame - 5}) {
        health.profiles[3].max_hull = units(10 * static_cast<std::int64_t>(death_frame - *first_hit + 1));
        std::vector<std::string> reference;
        for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
            auto created = tactical::TacticalSession::create(battle_setup,
                sensors(), health, {}, std::nullopt, weapons);
            expect(static_cast<bool>(created), "WCC-25: same-frame retarget session is created");
            if (!created) continue;
            auto value = std::move(created).value();
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            bool killed = false, replacement = false, stale = false;
            const auto replacement_frame = std::max(death_frame + 1, scan_frame);
            for (std::uint64_t tick = 0; tick <= replacement_frame; ++tick) {
                auto stepped = value.step(executor);
                expect(static_cast<bool>(stepped), "WCC-25: retarget step succeeds");
                if (!stepped) break;
                hashes.push_back(stepped.value().state_hash.get());
                for (const auto& event : stepped.value().snapshot->events())
                    killed = killed || (event.kind == tactical::EventKind::unit_destroyed && event.unit == 2);
                if (!killed) continue;
                if (tick == death_frame) {
                    const auto state = value.combat_state(1);
                    expect(state && state->attack_target == 0
                        && state->next_scan_frame == scan_frame,
                        "FS-09/FD-06: death clears the held target without consuming or resetting its deadline");
                }
                if (tick < replacement_frame) {
                    const auto state = value.combat_state(1);
                    expect(state && state->attack_target == 0 && state->next_scan_frame == scan_frame,
                        "FS-09: replacement waits for both the following frame and the retained deadline");
                }
                for (const auto& event : stepped.value().snapshot->combat_events()) {
                    if (event.kind != tactical::CombatEventKind::weapon_fired || event.shooter != 1) continue;
                    if (event.target == 3) {
                        expect(tick == replacement_frame, "FD-06: the replacement shot waits until max(death + 1, deadline)");
                        replacement = true;
                    }
                    stale = stale || event.target == 2;
                }
            }
            expect(killed && replacement && !stale,
                "FD-06: a due pulse fires at the replacement after death, with no stale shot");
            if (workers == 1) reference = hashes;
            else expect(hashes == reference, "WCC-25: same-frame retarget hashes equal on 1/2/4/8 workers");
        }
    }

    // FS-09: a death after the holder's targeting turn is detached at frame
    // end, rather than being rediscovered (and deferred again) on the next turn.
    auto late_weapons = weapons;
    tactical::PrioritySet retained;
    retained.unlisted = units(1000);
    retained.rows = {{corvette_type, units(2)}, {station_type, units(1)}};
    late_weapons.priority_sets = {retained};
    late_weapons.profiles[0].priority_set = 0;
    health.profiles[3].max_hull = units(10000);
    for (const auto death_frame : {scan_frame, scan_frame - 5}) {
        std::vector<std::string> reference;
        for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
            auto created = tactical::TacticalSession::create(battle_setup,
                sensors(), health, {}, std::nullopt, late_weapons);
            expect(static_cast<bool>(created), "FD-06: late-death session is created");
            if (!created) continue;
            auto value = std::move(created).value();
            expect(static_cast<bool>(value.submit({{death_frame, 2, 0}, {2},
                tactical::DamagePayload{units(10000), tactical::hull_target}})),
                "FD-06: post-targeting lethal command is queued");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            const auto replacement_frame = std::max(death_frame + 1, scan_frame);
            bool killed = false, replacement = false;
            for (std::uint64_t tick = 0; tick <= replacement_frame; ++tick) {
                auto stepped = value.step(executor);
                expect(static_cast<bool>(stepped), "FD-06: late-death step succeeds");
                if (!stepped) break;
                hashes.push_back(stepped.value().state_hash.get());
                for (const auto& event : stepped.value().snapshot->events()) {
                    if (event.kind != tactical::EventKind::unit_destroyed || event.unit != 2) continue;
                    expect(tick == death_frame, "FD-06: command kills after targeting on the chosen frame");
                    killed = true;
                }
                const auto state = value.combat_state(1);
                if (tick >= death_frame && tick < replacement_frame) {
                    expect(state && state->attack_target == 0 && state->next_scan_frame == scan_frame,
                        "FS-09: end-frame detachment clears the target and preserves the deadline");
                }
                for (const auto& event : stepped.value().snapshot->combat_events()) {
                    if (event.kind != tactical::CombatEventKind::weapon_fired || event.shooter != 1 || event.target != 3) continue;
                    expect(tick == replacement_frame, "FD-06: late-death replacement fires at max(death + 1, deadline)");
                    replacement = true;
                }
            }
            expect(killed && replacement, "FD-06: completed detachment admits the first due replacement turn");
            if (workers == 1) reference = hashes;
            else expect(hashes == reference, "FD-06: late-death hashes equal on 1/2/4/8 workers");
        }
    }
}

void test_hull_drag_before_fire() {
    auto weapons = combat();
    auto rapid = laser(700, 0);
    rapid.min_recharge_hundredths = 0;
    rapid.max_recharge_hundredths = 0;
    rapid.pulse_count = 200;
    rapid.pulse_delay_frames = 1;
    weapons.profiles[2].weapons = {rapid};
    weapons.profiles[2].max_attack_distance = units(700);
    auto health = durability();
    // The scripted hull hit occurs after fire at tick 2; drag must precede tick 3's pulse.
    const tactical::PlayerCommand damage{{2, 1, 1}, {1}, tactical::DamagePayload{units(270), tactical::hull_target}};
    std::vector<std::string> reference;
    for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
        auto created = tactical::TacticalSession::create(setup({unit(1, corvette_type, 1, at(0, 0)),
            unit(2, shooter_type, 2, at(300, 0), true)}), sensors(), health, {}, std::nullopt, weapons);
        expect(static_cast<bool>(created), "WFO-23: pre-fire hull drag session is created");
        if (!created) continue;
        auto value = std::move(created).value();
        expect(static_cast<bool>(value.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "WFO-23: direct fire is queued");
        expect(static_cast<bool>(value.submit(damage)), "WFO-23: hull damage is queued");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        bool checked = false;
        for (std::uint64_t tick = 0; tick < 8; ++tick) {
            auto stepped = value.step(executor);
            expect(static_cast<bool>(stepped), "WFO-23: hull drag step succeeds");
            if (!stepped) break;
            hashes.push_back(stepped.value().state_hash.get());
            if (tick == 2) {
                const auto state = value.durability_state(1);
                expect(state && state->hull == units(30) && state->hardpoints[0] == units(90),
                    "WFO-23: command damage follows this frame's hull service, ready for next frame's pre-fire drag");
            }
            if (tick != 3) continue;
            const auto state = value.durability_state(1);
            expect(state && state->hardpoints[0] < units(90), "WCC-31: next frame drags standing hardpoint health");
            for (const auto& event : stepped.value().snapshot->combat_events())
                checked = checked || (event.kind == tactical::CombatEventKind::weapon_fired && event.shooter == 1);

        }
        expect(checked, "WFO-23: a standing hardpoint still fires after pre-fire drag");
        if (workers == 1) reference = hashes;
        else expect(hashes == reference, "WFO-23: hull drag hashes equal on 1/2/4/8 workers");
    }
}


void test_hull_drag_lost_weapon_same_frame() {
    auto weapons = combat();
    auto rapid = laser(700, 0);
    rapid.min_recharge_hundredths = 0;
    rapid.max_recharge_hundredths = 0;
    rapid.pulse_count = 200;
    rapid.pulse_delay_frames = 1;
    weapons.profiles[2].weapons = {rapid};
    weapons.profiles[2].max_attack_distance = units(700);
    weapons.profiles[2].hardpoints.push_back({1, at(-15, 0), true});
    auto health = durability();
    // WCC-31: existing nearest-Q24 loss rounding can finish a one-quantum weapon.
    // A separate standing hardpoint keeps this distinct from last-hardpoint destruction.
    health.profiles[2].hardpoints[0].max_health = Fixed::from_raw(1);
    health.profiles[2].hardpoints.push_back({tactical::HardpointRole::engine, true, units(90), {}, {}});
    const tactical::PlayerCommand damage{{2, 1, 1}, {1}, tactical::DamagePayload{units(270), tactical::hull_target}};
    std::vector<std::string> reference;
    for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
        auto created = tactical::TacticalSession::create(setup({unit(1, corvette_type, 1, at(0, 0)),
            unit(2, shooter_type, 2, at(300, 0), true)}), sensors(), health, {}, std::nullopt, weapons);
        expect(static_cast<bool>(created), "WCC-31: rounded drag-loss session is created");
        if (!created) continue;
        auto value = std::move(created).value();
        expect(static_cast<bool>(value.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "WCC-31: direct fire is queued");
        expect(static_cast<bool>(value.submit(damage)), "WCC-31: rounded drag hull hit is queued");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        bool lost = false, fired_before = false, fired_at_loss = false, launched_at_loss = false;
        std::uint64_t previous_projectile = 0;
        for (std::uint64_t tick = 0; tick < 8 && !lost; ++tick) {
            auto stepped = value.step(executor);
            expect(static_cast<bool>(stepped), "WCC-31: rounded drag step succeeds");
            if (!stepped) break;
            hashes.push_back(stepped.value().state_hash.get());
            for (const auto& event : stepped.value().snapshot->events())
                lost = lost || (event.kind == tactical::EventKind::hardpoint_destroyed && event.unit == 1 && event.hardpoint == 0);
            bool fired = false, launched = false;
            for (const auto& event : stepped.value().snapshot->combat_events())
                fired = fired || (event.kind == tactical::CombatEventKind::weapon_fired && event.shooter == 1 && event.weapon == 0);
            for (const auto& projectile : value.projectiles()) {
                launched = launched || (projectile.id > previous_projectile && projectile.shooter == 1 && projectile.weapon == 0);
                previous_projectile = std::max(previous_projectile, projectile.id);
            }
            if (lost) { fired_at_loss = fired; launched_at_loss = launched; }
            else fired_before = fired_before || fired;
        }
        const auto survivor = value.durability_state(1);
        expect(lost && fired_before && survivor && survivor->hull == units(30)
                && survivor->hardpoints[0] == Fixed{} && survivor->hardpoints[1].raw() > 0,
            "WCC-31: rounded drag destroys the firing weapon while its hull and spare hardpoint survive");
        expect(lost && !fired_at_loss && !launched_at_loss,
            "WFO-23/WCC-31: a weapon lost to hull drag neither fires nor launches in its loss frame");
        if (workers == 1) reference = hashes;
        else expect(hashes == reference, "WCC-31: rounded drag-loss hashes equal on 1/2/4/8 workers");
    }
}


void test_opportunity_fire_mark() {
    // POF-01..03: a unit marked by Lua Prevent_Opportunity_Fire picks no target of its own and no scan picks it, so armed
    // enemies in range stay silent. An ordered attack still reaches a marked unit; the hit that lands ends the victim's mark
    // (it was aimed at it) and the shooter's (whatever it hit).
    struct Shot {
        std::uint64_t tick{};
        tactical::CombatEventKind kind{};
        eawr::sim::EntityId shooter{};
        eawr::sim::EntityId target{};
    };
    struct Outcome {
        std::vector<Shot> shots;
        std::vector<std::string> hashes;
        bool replayed{};
        bool restored{};
    };
    constexpr std::uint64_t order_tick = 150;
    constexpr std::uint64_t ticks = 450;
    const auto start = [](const bool bystander) {
        std::vector<tactical::UnitState> list{unit(1, shooter_type, 1, at(0, 0)), unit(2, shooter_type, 2, at(300, 0), true)};
        if (bystander) list.push_back(unit(3, shooter_type, 2, at(300, 100), true));
        return setup(std::move(list));
    };
    const auto play = [&](const bool bystander, const std::optional<eawr::sim::EntityId> marked, const std::size_t workers) {
        auto value = session(start(bystander));
        std::uint64_t sequence = 0;
        if (marked) expect(value.submit({{0, *marked == 1 ? 1U : 2U, sequence++}, {*marked},
            tactical::ScriptPreventOpportunityFirePayload{true}}).has_value(), "POF-01: the mark command submits");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        Outcome outcome;
        for (std::uint64_t tick = 0; tick < ticks; ++tick) {
            if (tick == order_tick) expect(value.submit({{order_tick, 1, sequence++}, {1}, tactical::AttackPayload{2}}).has_value(),
                "POF-02: the attack order submits");
            auto stepped = value.step(executor);
            expect(static_cast<bool>(stepped), "POF-02: the session steps");
            if (!stepped) break;
            outcome.hashes.push_back(stepped.value().state_sha256);
            for (const auto& event : stepped.value().snapshot->combat_events())
                outcome.shots.push_back({event.tick, event.kind, event.shooter, event.target});
            if (tick == 30 && marked && workers == 1) {
                const auto saved = value.save_checkpoint_state();
                if (saved) {
                    auto fresh = session(start(bystander));
                    outcome.restored = fresh.load_checkpoint_state(saved.value()).has_value()
                        && fresh.canonical_state_bytes() == value.canonical_state_bytes();
                }
            }
        }
        if (const auto written = tactical::write_replay(value.record()))
            if (const auto parsed = tactical::parse_replay(written.value()))
                for (const auto& recorded : parsed.value().commands)
                    if (const auto* payload = std::get_if<tactical::ScriptPreventOpportunityFirePayload>(&recorded.payload))
                        outcome.replayed = outcome.replayed || (payload->prevent && marked && recorded.units == std::vector{*marked});
        return outcome;
    };
    const auto fired = [](const Outcome& outcome, const eawr::sim::EntityId shooter, const std::uint64_t from, const std::uint64_t to) {
        return std::any_of(outcome.shots.begin(), outcome.shots.end(), [&](const Shot& shot) {
            return shot.kind == tactical::CombatEventKind::weapon_fired && shot.shooter == shooter && shot.tick >= from && shot.tick < to;
        });
    };
    const auto first_hit = [](const Outcome& outcome, const eawr::sim::EntityId shooter) {
        for (const auto& shot : outcome.shots)
            if (shot.kind == tactical::CombatEventKind::projectile_hit && shot.shooter == shooter) return shot.tick;
        return std::numeric_limits<std::uint64_t>::max();
    };

    const auto open = play(false, std::nullopt, 1);
    expect(fired(open, 1, 0, order_tick) && fired(open, 2, 0, order_tick),
        "POF-02: unmarked ships in range open fire on each other without orders");

    const auto victim = play(false, 2U, 1);
    expect(!fired(victim, 1, 0, order_tick) && !fired(victim, 2, 0, order_tick),
        "POF-02: a marked ship picks no target and no scan picks it, so neither side fires before an order");
    const auto struck = first_hit(victim, 1);
    expect(fired(victim, 1, order_tick, ticks) && struck < ticks, "POF-02: an ordered attack still reaches the marked ship");
    expect(struck < ticks && !fired(victim, 2, 0, struck + 1) && fired(victim, 2, struck + 1, ticks),
        "POF-03: the hit aimed at the marked ship ends its mark, and it then fires back");
    expect(victim.replayed, "POF-01: opcode 63 round-trips through the replay writer and parser");
    expect(victim.restored, "POF-01: a marked session checkpoints and restores its canonical state");

    const auto shooter = play(true, 1U, 1);
    expect(!fired(shooter, 1, 0, order_tick) && !fired(shooter, 2, 0, order_tick) && !fired(shooter, 3, 0, order_tick),
        "POF-02: no enemy scan picks the marked ship and it picks none of its own");
    const auto landed = first_hit(shooter, 1);
    expect(landed < ticks && !fired(shooter, 3, 0, landed + 1) && fired(shooter, 3, landed + 1, ticks),
        "POF-03: the marked ship's own hit ends its mark, so a bystander it never attacked now picks it");
    for (const std::size_t workers : {std::size_t{2}, std::size_t{4}, std::size_t{8}})
        expect(play(true, 1U, workers).hashes == shooter.hashes,
            "POF-01: marked-session hashes agree with " + std::to_string(workers) + " workers");
}


} // namespace damage_test_support
