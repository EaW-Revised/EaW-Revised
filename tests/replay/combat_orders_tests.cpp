#include "combat_support.hpp"
#include "eawr/sim/tactical/pathfind.hpp"
#include "../../src/sim/tactical/orders_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace combat_test_support {

void test_order_without_attack_distance() {
    // T-01: a unit without Targeting_Max_Attack_Distance still drops an ordered target that has
    // left the session, and chooses none of its own afterwards.
    auto combat = table();
    combat.profiles[0].max_attack_distance.reset();
    auto value = session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, fighter_type, 2, at(300, 20), true),
                             unit(3, bomber_type, 2, at(420, -30), true)}),
        combat);
    expect(static_cast<bool>(value.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "attack order is queued");
    static_cast<void>(run(value, 30));
    const auto ordered = value.combat_state(1);
    expect(ordered && ordered->attack_target == 2 && ordered->direct,
        "no attack distance: the attack order still sets the direct target");
    expect(static_cast<bool>(value.stage_remove(2)), "the ordered target is removed");
    static_cast<void>(run(value, 2));
    const auto dropped = value.combat_state(1);
    expect(dropped && dropped->attack_target == 0 && !dropped->direct,
        "no attack distance: a removed ordered target is dropped");
    static_cast<void>(run(value, 90));
    expect(value.combat_state(1)->attack_target == 0, "no attack distance: no ship-level target of its own");
}

// --- Orders: closing on a target, attack-move and guard (#452, docs/behaviour/space-orders.md) ---

// T-08: both attackers have speed and turn profiles. Only the shooter has a locomotor for OR-12.
[[nodiscard]] tactical::MotionTable orders_motion() {
    auto motion = turning_motion_all();
    motion.hyperspace_cancel_types = {shooter_type};
    return motion;
}

// The shooter (top speed 3, attack distance `attack`) and the bomber and gunship with motion; the
// sensors reach 5000 so a far target stays visible (T-01 drops a fogged one, OR-08).
[[nodiscard]] tactical::TacticalSession orders_session(
    const tactical::TacticalSetup& value, const std::int64_t attack = 1000, const std::int64_t sensor_range = 5000,
    const std::optional<std::int64_t> guard_range = std::nullopt) {
    auto combat = table();
    combat.profiles[0].max_attack_distance = units(attack);
    auto motion = orders_motion();
    if (guard_range) motion.rules.guard_range = units(*guard_range);
    auto created = tactical::TacticalSession::create(value, sensors(sensor_range), {}, motion, std::nullopt, combat);
    expect(static_cast<bool>(created), "orders session is created");
    return std::move(created).value();
}

[[nodiscard]] tactical::UnitState state_of(const tactical::TacticalSession& value, const eawr::sim::EntityId id) {
    for (const auto& state : value.units()) {
        if (state.entity_id == id) return state;
    }
    return {};
}

[[nodiscard]] double planar(const math::Vec3& a, const math::Vec3& b) {
    return std::hypot(static_cast<double>(a.x.raw() - b.x.raw()) / one, static_cast<double>(a.y.raw() - b.y.raw()) / one);
}

[[nodiscard]] double coordinate(const Fixed value) { return static_cast<double>(value.raw()) / one; }

// Steps `ticks` frames and returns every order event.
std::vector<tactical::Event> run_events(tactical::TacticalSession& value, const std::uint64_t ticks) {
    std::vector<tactical::Event> result;
    const eawr::sim::InlineExecutor executor;
    for (std::uint64_t index = 0; index < ticks; ++index) {
        auto stepped = value.step(executor);
        expect(static_cast<bool>(stepped), "orders step succeeds");
        if (!stepped) break;
        const auto events = stepped.value().snapshot->events();
        result.insert(result.end(), events.begin(), events.end());
    }
    return result;
}

void test_orders_approach() {
    // OR-28: occupation moves around the target, retaining reach. Other dynamic
    // layers do not block a slot; a completely occupied arc has bounded work.
    {
        tactical::Footprint footprint;
        footprint.type_id = shooter_type;
        footprint.layer = tactical::SpaceLayer::capital;
        footprint.radius = footprint.x_extent = footprint.y_extent = units(100);
        tactical::AvoidanceRules avoidance;
        avoidance.occupation_radius = Fixed::from_decimal("1.2").value();
        tactical::TrackingLayerView layer;
        layer.start_frame = 1;
        layer.windows = {{{2, {units(-900), {}}, {units(-900), {}}, {units(1), {}},
            units(200), units(200), units(200), tactical::collision_static}}};
        tactical::CollisionWorld world{90, {&layer, nullptr, nullptr, nullptr}, nullptr};
        const auto slot = at(-900, 0, -290);
        const auto centre = at(0, 0, -290);
        const auto position = at(-2000, 0, -290);
        std::uint32_t candidates{};
        const auto search = [&] {
            return tactical::detail::open_approach_slot(slot, centre, centre, position, units(120), avoidance,
                footprint, world, 1, 1, false, &candidates);
        };
        footprint.parking_room = units(120);
        layer.windows.front().front().parking_room = units(120);
        const auto grouped = search();
        expect(grouped && grouped.value() && planar(*grouped.value(), slot) >= 240.0,
            "two equal attackers at one target do not share parking room");
        footprint.parking_room = {};
        layer.windows.front().front().parking_room = {};
        const auto displaced = search();
        expect(displaced && displaced.value() && *displaced.value() != slot,
            "blocked approach chooses another point around the target");
        if (displaced && displaced.value()) {
            expect(std::abs(planar(*displaced.value(), centre) - 900.0) < 1e-3
                    && displaced.value()->z == slot.z,
                "blocked approach preserves the target ring and height");
        }
        // Both signs of 24 degrees clear this hull. The positive turn from -X wins the tie.
        expect(displaced && displaced.value() && displaced.value()->y < units(0) && candidates == 12,
            "OR-28: the first clear pair is tried in signed arc order");
        // Exercise both grids across the Y cell boundary. Block just the winning point, then
        // move that blocker in place between searches without changing the address of the layer.
        const auto blocker = layer.windows.front().front();
        layer.windows.front().resize(8, blocker);
        std::vector<tactical::TrackedLeaf> statics(8, blocker);
        for (auto& leaf : statics) leaf.start = leaf.end = {units(-822), units(-366)};
        world.statics = &statics;
        const auto opposite = search();
        expect(opposite && opposite.value() && opposite.value()->y > units(0) && candidates == 13,
            "OR-28: a static blocker on the first clear side leaves the opposite point open");
        for (auto& leaf : statics) leaf.start.y = leaf.end.y = units(366);
        const auto restored = search();
        expect(restored && displaced && restored.value() == displaced.value() && candidates == 12,
            "OR-28: a new search sees moved blockers and restores the original first choice");
        world.statics = nullptr;
        layer.windows.front().resize(1);
        world.layers = {nullptr, &layer, nullptr, nullptr};
        const auto other_layer = search();
        expect(other_layer && other_layer.value() && *other_layer.value() == slot,
            "a different dynamic layer leaves the nominal approach slot unchanged");
        world.layers = {};
        world.statics = &layer.windows.front();
        const auto static_block = search();
        expect(static_block && static_block.value() && *static_block.value() != slot,
            "static occupation also moves a slot around the target");
        layer.windows.front().front() = {2, {}, {}, {units(1), {}}, units(5000), units(5000),
            units(5000), tactical::collision_static};
        const auto closed = search();
        expect(closed && !closed.value() && candidates <= 4 * 80,
            "fully occupied rings return no slot within bounded work");

        // An open angular point beyond the motion domain must not become a path
        // destination. Equal obstacle extents give a constant reach (AV-04), so
        // the legal arc is blocked while AV-19 can leave the obstacle upwards.
        const auto edge = tactical::max_motion_coordinate;
        layer.windows.front().front() = {2, {units(edge - 2500), units(-2100)},
            {units(edge - 2500), units(-2100)}, {units(1), {}}, units(3800), units(3800),
            units(3800), tactical::collision_static};
        const auto edge_slot = at(edge - 5, 900);
        const auto edge_centre = at(edge - 10, 0);
        const auto edge_position = at(edge - 5, 2000);
        const auto edge_result = tactical::detail::open_approach_slot(edge_slot, edge_centre, edge_centre, edge_position,
            units(120), avoidance, footprint, world, 1, 1, false, &candidates);
        expect(edge_result && !edge_result.value() && candidates <= 4 * 80,
            edge_result ? "an open point outside the motion domain is rejected by slot placement"
                        : edge_result.error().message);
        avoidance.destination_search_increment = units(50);
        const auto fallback = tactical::nearest_open_position(avoidance, footprint, world, 1, 1,
            {edge_position.x, edge_position.y}, {edge_slot.x, edge_slot.y});
        expect(fallback && fallback.value().x <= units(edge) && fallback.value().y > units(920),
            fallback ? "the original fallback still finds a representable destination beyond the obstacle"
                     : fallback.error().message);

        // OR-28, MV-52: a clear candidate off the map is not taken. The slot on the east edge is off it; the first
        // candidate 5 degrees round the ring is on it.
        world.layers = {};
        world.statics = nullptr;
        world.map_bounds = tactical::MoveBounds{units(-1000), units(-1000), units(1000), units(1000)};
        const auto east_slot = at(1000, 0, -290);
        const auto moved = tactical::detail::open_approach_slot(east_slot, centre, centre, position, units(120), avoidance, footprint, world, 1, 1,
            false, &candidates);
        expect(moved && moved.value() && !(*moved.value() == east_slot)
                && tactical::on_map(moved.value()->x, moved.value()->y, world.map_bounds) && candidates == 2,
            "OR-28: a slot on the east edge moves to the next candidate round the ring, on the map");
        world.map_bounds.reset();
        const auto kept = tactical::detail::open_approach_slot(east_slot, centre, centre, position, units(120), avoidance, footprint, world, 1, 1,
            false, &candidates);
        expect(kept && kept.value() && *kept.value() == east_slot, "OR-28: without bounds the clear slot is kept");

        world.map_bounds = tactical::MoveBounds{units(-1), units(-1), units(998), units(80)};
        world.layers[0] = &layer;
        layer.windows.front().front() = {2, {}, {}, {units(1), {}}, units(800), units(800),
            units(800), tactical::collision_static, units(800), units(800)};
        footprint.parking_room = units(120);
        for (const int side : {90, 120}) {
            footprint.parking_side = units(side);
            const auto slit = tactical::detail::open_approach_slot(east_slot, centre, centre, position,
                units(120), avoidance, footprint, world, 1, 1, false, &candidates);
            expect(slit && slit.value() && slit.value()->x > units(997) && slit.value()->y > units(69)
                && slit.value()->y < units(70), "the original four-degree opening survives a finer arc");
            world.map_bounds = tactical::MoveBounds{units(-1), units(84), units(997), units(90)};
            const auto inner = tactical::detail::open_approach_slot(east_slot, centre, centre, position,
                units(120), avoidance, footprint, world, 1, 1, false, &candidates);
            expect(inner && inner.value() && inner.value()->x > units(996) && inner.value()->y > units(87)
                && inner.value()->y < units(88), "the inner five-degree opening also survives");
            world.map_bounds = tactical::MoveBounds{units(-1), units(-1), units(998), units(80)};
        }
    }

    // OR-28: a ring without room gives way to one nearer the target by the occupation radius plus 200 and that radius
    // again, then to the far side; the occupation radius decides both the room a slot needs and the spacing.
    {
        tactical::Footprint footprint;
        footprint.type_id = shooter_type;
        footprint.layer = tactical::SpaceLayer::capital;
        footprint.radius = footprint.x_extent = footprint.y_extent = units(10);
        tactical::AvoidanceRules avoidance;
        avoidance.occupation_radius = Fixed::from_decimal("1.2").value();
        const auto slot = at(-900, 0);
        const auto centre = at(0, 0);
        const auto position = at(-3000, 0);
        std::uint32_t candidates{};
        // Small blockers every 5 degrees on the unit's side, `radius` from the target.
        const auto fence = [](const double radius) {
            tactical::TrackingLayerView layer;
            layer.start_frame = 1;
            layer.windows.emplace_back();
            for (int degrees = 80; degrees <= 280; degrees += 5) {
                const auto angle = degrees * 3.14159265358979 / 180.0;
                const math::Vec2 point{units(static_cast<std::int64_t>(std::lround(radius * std::cos(angle)))),
                    units(static_cast<std::int64_t>(std::lround(radius * std::sin(angle))))};
                layer.windows.front().push_back({static_cast<eawr::sim::EntityId>(100 + degrees), point, point,
                    {units(1), {}}, units(30), units(30), units(30), tactical::collision_static});
            }
            return layer;
        };
        const auto search = [&](const tactical::TrackingLayerView& layer, const std::int64_t occupation) {
            const tactical::CollisionWorld world{90, {&layer, nullptr, nullptr, nullptr}, nullptr};
            return tactical::detail::open_approach_slot(slot, centre, centre, position, units(occupation), avoidance,
                footprint, world, 1, 1, false, &candidates);
        };
        const auto outer = fence(1000);
        const auto roomy = search(outer, 20);
        expect(roomy && roomy.value() && *roomy.value() == slot, "OR-28: a small occupation radius fits the nominal slot");
        const auto nearer = search(outer, 120);
        expect(nearer && nearer.value() && planar(*nearer.value(), at(-460, 0)) < 1e-3,
            "OR-28: a blocked ring shrinks by twice the occupation radius plus 200, on the direct line");
        const auto near_side = fence(900);
        const auto beyond = search(near_side, 400);
        expect(beyond && beyond.value() && planar(*beyond.value(), at(400, 0)) < 1e-3,
            "OR-28: with no room on the unit's side the slot lies one occupation radius beyond the target");
        // Half the ring's circumference is shorter than the radius: nothing is tried, though all of space is empty.
        const auto oversized = search(tactical::TrackingLayerView{}, 2900);
        expect(oversized && !oversized.value() && candidates == 0, "OR-28: a hull too large for the ring gets no slot");
        // One blocked ring already ends the search when the radius exceeds the ring's own.
        const auto single = search(near_side, 1000);
        expect(single && !single.value() && candidates > 0 && candidates <= 80,
            "OR-28: a large occupation radius leaves only the first ring");

        // The hazard filter reads where the target and the unit are, not the tried point: a slot in an asteroid
        // field is refused, unless the target itself stands in that field.
        footprint.asteroid_damage = true;
        tactical::TrackingLayerView field;
        field.start_frame = 1;
        field.windows = {{{200, {units(-900), {}}, {units(-900), {}}, {units(1), {}},
            units(100), units(100), units(100), tactical::collision_field}}};
        tactical::CollisionWorld world{90, {}, &field.windows.front()};
        const auto avoided = tactical::detail::open_approach_slot(slot, centre, centre, position, units(120), avoidance,
            footprint, world, 1, 1, false, &candidates);
        expect(avoided && avoided.value() && !(*avoided.value() == slot), "OR-28: a slot in an asteroid field is not taken");
        const auto shared = tactical::detail::open_approach_slot(slot, centre, slot, position, units(120), avoidance,
            footprint, world, 1, 1, false, &candidates);
        expect(shared && shared.value() && *shared.value() == slot,
            "OR-28: a target inside the field makes the field no obstacle to the slot");
    }

    // OR-28: no point on a short guard ring can clear these large hulls. The unit then plans to its ward itself, and the
    // open position search (AV-19) ends the path at the first ring point that clears both hulls, 1350 short of it.
    for (const std::uint64_t budget : {1000U, 1U}) {
        const auto decimal = [](const char* text) { return Fixed::from_decimal(text).value(); };
        auto motion = turning_motion_all();
        motion.avoidance = tactical::AvoidanceRules{units(24), decimal("0.2"), units(100), decimal("0.8"),
            units(15), decimal("0.66"), decimal("1.2"), decimal("0.25"), decimal("1.7"), decimal("0.5"),
            decimal("0.5"), 3500, 6, 90, 45, units(50), budget, 4, 1500};
        motion.footprints = {
            {shooter_type, tactical::SpaceLayer::capital, units(600), units(600), units(600), false},
            {bomber_type, tactical::SpaceLayer::capital, units(600), units(600), units(600), false},
        };
        auto combat = table();
        combat.profiles.front().max_attack_distance = units(2000);
        auto made = tactical::TacticalSession::create(
            setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 1, at(3000, 0))}),
            sensors(5000), {}, motion, std::nullopt, combat);
        expect(static_cast<bool>(made), "large-hull guard fixture creates");
        if (!made) continue;
        auto value = std::move(made).value();
        expect(static_cast<bool>(value.submit({{0, 1, 0}, {1}, tactical::GuardPayload{{}, 2}})),
            "large-hull guard order queues");
        static_cast<void>(run(value, 60));
        expect(state_of(value, 1).position.x > units(0),
            "a fully occupied guard ring retains immediate and sliced approach movement");
        const auto heading = value.motion_state(1);
        expect(heading && heading->kind == tactical::MotionKind::path
                && std::abs(coordinate(heading->target.x) - 1650.0) < 1.0 && std::abs(coordinate(heading->target.y)) < 1.0,
            "OR-28: without a slot the unit heads for the unit its order names, not for the blocked slot");
    }

    // OR-07 / OR-25: a static station's last attachment lies beyond its centre.
    // Admission, mapping and the path-end check must agree on that destination.
    for (const bool explicit_hardpoint : {false, true}) {
        std::vector<std::string> reference;
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            auto combat = table();
            combat.profiles[0].max_attack_distance = units(600);
            combat.profiles[0].weapons[0].shot.emplace();
            auto& shot = *combat.profiles[0].weapons[0].shot;
            shot.speed = units(20); shot.damage = units(1); shot.max_travel = units(700);
            combat.profiles[2].hardpoints = {{0, at(-100, 0), true}, {1, at(1000, 0), true}};
            combat.profiles[2].collision = tactical::CollisionBox{at(-50, -50, -50), at(1050, 50, 50)};
            combat.footprints = {{bomber_type, units(50), units(50), units(50)}};
            auto motion = turning_motion_all();
            motion.profiles.erase(motion.profiles.begin() + 1); // stationary target
            motion.profiles.front().max_speed = units(20);
            motion.profiles.front().acceleration = motion.profiles.front().deceleration = units(1);
            tactical::Footprint station;
            station.type_id = bomber_type; station.layer = tactical::SpaceLayer::static_object;
            station.x_extent = station.y_extent = station.radius = units(50);
            motion.footprints = {station};
            tactical::HardpointProfile attachment;
            attachment.destroyable = true; attachment.max_health = units(10000);
            tactical::DurabilityTable health;
            health.damage.emplace(); health.damage->shield_recharge_frames = 30;
            health.profiles.push_back({bomber_type, units(100000), std::nullopt, false, {attachment, attachment}});
            auto made = tactical::TacticalSession::create(
                setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(1000, 0))}),
                sensors(5000), health, motion, std::nullopt, combat);
            expect(static_cast<bool>(made), "far-side station fixture creates");
            if (!made) continue;
            auto value = std::move(made).value();
            expect(static_cast<bool>(value.submit({{0, 2, 0}, {2}, tactical::DamagePayload{units(10000), 0}})),
                "near attachment destruction queues");
            expect(static_cast<bool>(value.submit({{1, 1, 0}, {1},
                tactical::AttackPayload{2, explicit_hardpoint ? 1U : tactical::attack_hull}})),
                "far-side station attack queues");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            bool fired_at_attachment = false;
            std::optional<std::uint64_t> first_plan;
            for (std::uint64_t tick = 0; tick < 400; ++tick) {
                const auto stepped = value.step(executor);
                expect(static_cast<bool>(stepped), "far-side station step succeeds");
                if (!stepped) break;
                hashes.push_back(value.state_sha256());
                const auto path = value.motion_state(1);
                if (tick == 1) {
                    expect(path && path->kind == tactical::MotionKind::path
                        && std::abs(coordinate(path->target.x) - 1415.0) < 1e-3,
                        "first mapping closes to the attachment's slot, not the centre's slot");
                    if (path) first_plan = path->start_tick;
                }
                if (tick > 1 && path && path->kind == tactical::MotionKind::path)
                    expect(first_plan && path->start_tick == *first_plan,
                        "attachment-range endpoint retains its original path through reevaluation");
                for (const auto& event : stepped.value().snapshot->combat_events())
                    fired_at_attachment = fired_at_attachment || (event.kind == tactical::CombatEventKind::weapon_fired
                        && event.shooter == 1 && event.target == 2 && event.target_hardpoint == 1);
            }
            expect(planar(state_of(value, 1).position, at(2000, 0)) <= 650.0 && fired_at_attachment,
                "capital reaches its last far-side attachment and fires");
            const auto remaining = value.durability_state(2);
            expect(remaining && remaining->hardpoints[1] < units(10000),
                "the surviving attachment takes damage");
            expect(state_of(value, 1).order.hardpoint == (explicit_hardpoint ? 1U : tactical::attack_hull),
                "approach preserves the player's ordinary or explicit hardpoint order");
            if (reference.empty()) reference = hashes;
            else expect(hashes == reference, "far-side approach matches every tick on 1/2/4/8 workers");
        }
    }

    // Static attachment prediction is separate from guard and moving-layer tracking.
    std::optional<math::Vec3> moving_parent_slot;
    for (const unsigned mode : {0U, 1U, 2U, 3U, 4U, 5U, 6U, 7U}) {
        auto combat = table();
        combat.profiles[0].max_attack_distance = units(600);
        combat.profiles[2].hardpoints = {{0, at(1000, 0), true}};
        if (mode == 4 || mode == 6) combat.profiles[2].hardpoints.clear();
        combat.footprints = {{bomber_type, units(50), units(50), units(50)}};
        auto motion = turning_motion_all();
        tactical::Footprint destination;
        destination.type_id = bomber_type;
        destination.layer = mode == 1 || mode >= 6
            ? tactical::SpaceLayer::frigate : tactical::SpaceLayer::static_object;
        destination.x_extent = destination.y_extent = destination.radius = units(50);
        motion.footprints = {destination};
        tactical::DurabilityTable health;
        if (mode == 5) {
            tactical::HardpointProfile attachment;
            attachment.destroyable = true; attachment.max_health = units(10000);
            health.rules.hull_vs_hardpoints = units(1);
            health.profiles.push_back({bomber_type, units(100000), std::nullopt, false, {attachment}});
        }
        if (mode >= 6) {
            motion.profiles[1].max_speed = units(1);
            motion.profiles[1].acceleration = motion.profiles[1].deceleration = units(1);
        }
        auto made = tactical::TacticalSession::create(
            setup({unit(1, shooter_type, 1, at(mode == 3 ? -1000 : 0, 0)),
                unit(2, bomber_type, mode == 2 ? 1 : 2, at(1000, 0), mode == 3)}),
            sensors(5000), health, motion, std::nullopt, combat);
        expect(static_cast<bool>(made), "station prediction control creates");
        if (!made) continue;
        auto value = std::move(made).value();
        if (mode == 5)
            expect(static_cast<bool>(value.submit({{0, 2, 0}, {2}, tactical::DamagePayload{units(10000), 0}})),
                "all attachment destruction queues before attack");
        if (mode >= 6)
            expect(static_cast<bool>(value.submit({{0, 2, 0}, {2}, tactical::MovePayload{at(3000, 0)}})),
                "moving target path queues before attack");
        tactical::CommandPayload payload = mode == 2
            ? tactical::CommandPayload{tactical::GuardPayload{at(0, 0), 2}}
            : tactical::CommandPayload{tactical::AttackMovePayload{at(0, 0), 2}};
        expect(static_cast<bool>(value.submit({{1, 1, 0}, {1}, payload})), "prediction control queues");
        static_cast<void>(run(value, 2));
        const auto path = value.motion_state(1);
        if (mode < 6) {
            const double expected_x = mode == 1 || mode == 4 || mode == 5 ? 415.0
                : mode == 2 ? 460.0 : mode == 3 ? -585.0 : 1415.0;
            expect(path && path->kind == tactical::MotionKind::path
                && std::abs(coordinate(path->target.x) - expected_x) < 1e-3,
                "static aim falls back to the parent without standing attachments; guard/tracking stay unchanged");
        } else {
            expect(path && path->kind == tactical::MotionKind::path && coordinate(path->target.x) > 425.0,
                "moving target path prediction advances beyond the at-rest parent slot");
            if (path && mode == 6) moving_parent_slot = path->target;
            if (path && mode == 7)
                expect(moving_parent_slot && path->target == *moving_parent_slot,
                    "a moving-layer attachment leaves tracked parent path prediction unchanged");
        }
    }

    // Losing the chosen attachment must invalidate a completed static approach,
    // even though that endpoint was close enough to the parent's centre.
    {
        auto combat = table();
        combat.profiles[0].max_attack_distance = units(600);
        combat.profiles[2].hardpoints = {{0, at(1000, 0), true}, {1, at(2000, 0), true}};
        combat.footprints = {{bomber_type, units(50), units(50), units(50)}};
        auto motion = turning_motion_all();
        motion.profiles.erase(motion.profiles.begin() + 1);
        motion.profiles.front().max_speed = units(20);
        motion.profiles.front().acceleration = motion.profiles.front().deceleration = units(1);
        tactical::HardpointProfile attachment;
        attachment.destroyable = true; attachment.max_health = units(10000);
        tactical::DurabilityTable health;
        health.profiles.push_back({bomber_type, units(100000), std::nullopt, false, {attachment, attachment}});
        auto made = tactical::TacticalSession::create(
            setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(1000, 0))}),
            sensors(5000), health, motion, std::nullopt, combat);
        expect(static_cast<bool>(made), "replacement approach creates");
        if (made) {
            auto value = std::move(made).value();
            expect(static_cast<bool>(value.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2, 0}})),
                "first attachment attack queues");
            expect(static_cast<bool>(value.submit({{150, 2, 0}, {2}, tactical::DamagePayload{units(10000), 0}})),
                "attachment replacement queues");
            static_cast<void>(run(value, 400));
            expect(planar(state_of(value, 1).position, at(3000, 0)) <= 650.0,
                "destroyed attachment triggers approach to the surviving farther attachment");
        }
    }

    // AT-10 / OR-03 / W-05: centre admission uses the facing-selected hard extent;
    // a hardpoint aim uses the soft radius. Test the inclusive boundary and one raw
    // unit outside it, separately from the shorter mapping slot.
    const auto footprint_session = [](const math::Vec3 position, const bool hardpoint, const bool model_box = false) {
        auto combat = table();
        if (hardpoint) combat.profiles[2].hardpoints = {{0, at(-50, 0), true}};
        combat.footprints = {{bomber_type, units(100), units(200), units(50)}};
        // A model-box type: the pair form holds the box's X half (beam) and Y half (length); the range test reads
        // the single-axis form, length along the bow.
        if (model_box) combat.footprints = {{bomber_type, units(100), units(50), units(200), units(200), units(50)}};
        auto motion = turning_motion_all();
        tactical::Footprint footprint;
        footprint.type_id = bomber_type;
        footprint.x_extent = units(1);
        footprint.y_extent = units(1);
        footprint.radius = units(1); // WWP-21: combat's loaded type geometry takes precedence.
        motion.footprints = {footprint};
        auto created = tactical::TacticalSession::create(
            setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, position)}),
            sensors(5000), {}, motion, std::nullopt, combat);
        expect(static_cast<bool>(created), "range fixture builds");
        return std::move(created).value();
    };
    for (const bool hardpoint : {false, true}) {
        for (const bool outside : {false, true}) {
            auto point = at(hardpoint ? 1150 : 1200, 0);
            if (outside) point.x = Fixed::from_raw(point.x.raw() + 1);
            auto value = footprint_session(point, hardpoint);
            expect(static_cast<bool>(value.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "range order queued");
            static_cast<void>(run(value, 1));
            expect(value.motion_state(1)->kind == (outside ? tactical::MotionKind::path : tactical::MotionKind::none),
                "AT-10: bow hard extent and hardpoint soft radius are inclusive to one raw unit");
        }
    }
    auto beam = footprint_session(at(0, 1050), false);
    expect(static_cast<bool>(beam.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "beam order queued");
    static_cast<void>(run(beam, 1));
    expect(beam.motion_state(1)->kind == tactical::MotionKind::none, "AT-10: beam admission adds Y, not X");
    // AT-10: a long ship from its model box: bow-on the reach adds its length half, beam-on its beam half.
    for (const bool bow : {true, false}) {
        for (const bool outside : {false, true}) {
            auto point = bow ? at(1200, 0) : at(0, 1050);
            (bow ? point.x : point.y) = Fixed::from_raw((bow ? point.x : point.y).raw() + (outside ? 1 : 0));
            auto value = footprint_session(point, false, true);
            expect(static_cast<bool>(value.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "model-box order queued");
            static_cast<void>(run(value, 1));
            expect(value.motion_state(1)->kind == (outside ? tactical::MotionKind::path : tactical::MotionKind::none),
                bow ? "AT-10: bow-on, a model-box type adds its single-axis X (the box's Y half), not the pair's X"
                    : "AT-10: beam-on, a model-box type adds its single-axis Y (the box's X half), not the pair's Y");
        }
    }
    for (const bool outside : {false, true}) {
        auto point = at(805, 0); // fire midpoint X=5, range=700, target soft radius=100
        if (outside) point.x = Fixed::from_raw(point.x.raw() + 1);
        auto value = footprint_session(point, false);
        expect(static_cast<bool>(value.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "fire range order queued");
        const auto shots = run(value, 90);
        const auto fired = std::any_of(shots.begin(), shots.end(), [](const Shot& shot) {
            return shot.kind == tactical::CombatEventKind::weapon_fired && shot.shooter == 1 && shot.target == 2;
        });
        expect(fired == !outside, "W-05: final firing admission includes the soft radius, inclusively");
    }

    // C-01 (OR-03, OR-05): attack distance 600 (inside the 700-unit ion weapon), a stationary enemy
    // 3000 ahead. The order at tick 0 plans a move from frame 1 to the slot 0.9 x 600 = 540 short.
    auto closing = orders_session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(3000, 0), true)}), 600);
    expect(static_cast<bool>(closing.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "attack order is queued");
    static_cast<void>(run(closing, 1));
    const auto plan = closing.motion_state(1);
    expect(plan && plan->kind == tactical::MotionKind::path && plan->start_tick == 1
            && std::abs(coordinate(plan->target.x) - 2460.0) < 1e-3 && plan->target.y.raw() == 0,
        "C-01: a move from frame 1 to the slot (2460, 0)");
    std::uint64_t arrived = 0;
    bool fired_after = false;
    const eawr::sim::InlineExecutor executor;
    for (std::uint64_t tick = 1; tick < 1400; ++tick) {
        auto stepped = closing.step(executor);
        expect(static_cast<bool>(stepped), "orders step succeeds");
        if (!stepped) break;
        const auto motion = closing.motion_state(1);
        if (arrived == 0 && motion && motion->kind != tactical::MotionKind::path) arrived = tick;
        for (const auto& event : stepped.value().snapshot->combat_events()) {
            fired_after = fired_after || (arrived != 0 && event.kind == tactical::CombatEventKind::weapon_fired
                && event.shooter == 1 && event.target == 2);
        }
    }
    const auto stopped = state_of(closing, 1);
    expect(arrived != 0 && std::abs(coordinate(stopped.position.x) - 2460.0) < 1.0 && std::abs(coordinate(stopped.position.y)) < 1e-3,
        "C-01: it stops on the slot, inside its attack distance");
    expect(fired_after, "C-01: once stopped it fires at its target");
    expect(closing.combat_state(1)->attack_target == 2 && closing.combat_state(1)->direct, "C-01: the order stands");

    // C-02 (OR-05): in range at the order, the unit holds: no plan, no approach mapping.
    auto near = orders_session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(500, 0), true)}));
    const auto before = near.state_sha256();
    expect(static_cast<bool>(near.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "attack order is queued");
    static_cast<void>(run(near, 30));
    expect(near.motion_state(1)->kind == tactical::MotionKind::none && state_of(near, 1).position == at(0, 0),
        "C-02: in range, the unit holds");
    static_cast<void>(before);

    // OR-04: the edge of the range is in range, and one raw unit further out is not.
    for (const std::int64_t past : {0, 1}) {
        const math::Vec3 place{Fixed::from_raw(units(600).raw() + past), Fixed{}, Fixed{}};
        auto edge = orders_session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, place, true)}), 600);
        expect(static_cast<bool>(edge.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "attack order is queued");
        static_cast<void>(run(edge, 1));
        expect((edge.motion_state(1)->kind == tactical::MotionKind::none) == (past == 0),
            "OR-04: a unit exactly its attack distance away holds, one raw unit further it approaches");
    }

    // C-03 (OR-06, OR-07): the stopped unit's target flies away along +X; within ten frames of
    // it leaving the attack distance the unit plans a new approach, and it stops in range again.
    auto chase = orders_session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(3000, 0), true)}));
    expect(static_cast<bool>(chase.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "attack order is queued");
    static_cast<void>(run(chase, 900));
    expect(chase.motion_state(1)->kind != tactical::MotionKind::path, "C-03: the unit has stopped at its slot");
    expect(static_cast<bool>(chase.submit({{900, 2, 0}, {2}, tactical::MovePayload{at(4500, 0)}})), "the target's move is queued");
    std::uint64_t left = 0;
    std::uint64_t replanned = 0;
    for (std::uint64_t tick = 900; tick < 1700; ++tick) {
        auto stepped = chase.step(executor);
        expect(static_cast<bool>(stepped), "orders step succeeds");
        if (!stepped) break;
        if (left == 0 && planar(state_of(chase, 1).position, state_of(chase, 2).position) > 1000.0) left = tick;
        const auto motion = chase.motion_state(1);
        if (left != 0 && replanned == 0 && motion && motion->kind == tactical::MotionKind::path) replanned = tick;
    }
    expect(left != 0 && replanned >= left && replanned <= left + 10, "C-03: a new approach within ten frames of leaving range");
    const auto gap = planar(state_of(chase, 1).position, state_of(chase, 2).position);
    expect(gap <= 1000.0 && gap > 850.0 && chase.motion_state(1)->kind != tactical::MotionKind::path,
        "C-03: it stops in range of the target again");
}

void test_orders_attack_move() {
    // C-05 (OR-11): an attack-move to a point plans exactly the move to that point.
    const auto start = [] { return setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(2500, 2500), true)}); };
    auto moved = orders_session(start());
    auto attack_moved = orders_session(start());
    expect(static_cast<bool>(moved.submit({{0, 1, 0}, {1}, tactical::MovePayload{at(3000, 0)}})), "move is queued");
    expect(static_cast<bool>(attack_moved.submit({{0, 1, 0}, {1}, tactical::AttackMovePayload{at(3000, 0), 0}})), "attack-move is queued");
    static_cast<void>(run(moved, 1));
    static_cast<void>(run(attack_moved, 1));
    expect(moved.motion_state(1) == attack_moved.motion_state(1), "C-05: the attack-move plans the move's path");
    expect(state_of(attack_moved, 1).order.kind == tactical::OrderKind::attack_move, "C-05: the order is an attack-move");

    // Engage while moving (OR-11): an enemy parked beside the route is fired at as the unit passes,
    // and the unit does not stop; it arrives at its point.
    auto passing = orders_session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(1500, 150), true)}));
    expect(static_cast<bool>(passing.submit({{0, 1, 0}, {1}, tactical::AttackMovePayload{at(3000, 0), 0}})), "attack-move is queued");
    bool fired_moving = false;
    const eawr::sim::InlineExecutor executor;
    for (std::uint64_t tick = 0; tick < 1400; ++tick) {
        auto stepped = passing.step(executor);
        expect(static_cast<bool>(stepped), "orders step succeeds");
        if (!stepped) break;
        const auto motion = passing.motion_state(1);
        for (const auto& event : stepped.value().snapshot->combat_events()) {
            fired_moving = fired_moving || (event.kind == tactical::CombatEventKind::weapon_fired && event.shooter == 1
                && event.target == 2 && motion && motion->kind == tactical::MotionKind::path);
        }
    }
    expect(fired_moving, "attack-move: it fires at the enemy beside its route while it moves");
    expect(planar(state_of(passing, 1).position, at(3000, 0)) < 1.0, "attack-move: it does not stop; it reaches its point");

    // OR-12: an attack-move towards a unit approaches it like an attack, without making it the target.
    auto toward = orders_session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(3000, 0), true)}));
    expect(static_cast<bool>(toward.submit({{0, 1, 0}, {1}, tactical::AttackMovePayload{at(0, 0), 2}})), "attack-move is queued");
    static_cast<void>(run(toward, 1));
    const auto toward_plan = toward.motion_state(1);
    expect(toward_plan && toward_plan->kind == tactical::MotionKind::path && std::abs(coordinate(toward_plan->target.x) - 2100.0) < 1e-3,
        "OR-12: the attack-move approaches the unit's slot");
    expect(!toward.combat_state(1)->direct, "OR-12: the unit is not its ordered target");

    // A friendly guard destination controls facing even when the combat scan chooses
    // an enemy in another direction. Removing the destination ends that influence.
    auto guarded = orders_session(setup({unit(1, shooter_type, 1, at(0, 0)),
        unit(2, bomber_type, 1, at(0, 500)), unit(3, fighter_type, 2, at(-500, 0))}));
    expect(static_cast<bool>(guarded.submit({{0, 1, 0}, {1}, tactical::GuardPayload{at(0, 0), 2}})), "guard destination queued");
    static_cast<void>(run(guarded, 240));
    const auto guarded_state = state_of(guarded, 1);
    const auto guard_yaw = 2.0 * std::atan2(coordinate(guarded_state.rotation.z), coordinate(guarded_state.rotation.w))
        * 180.0 / 3.14159265358979323846;
    expect(std::abs(guard_yaw - 90.0) < 1e-3 && guarded.combat_state(1)->attack_target == 3,
        "WMV-20: friendly destination centre controls facing independently of an enemy combat target");
    expect(static_cast<bool>(guarded.stage_remove(2)), "guard destination removed");
    static_cast<void>(run(guarded, 30));
    expect(state_of(guarded, 1).rotation == guarded_state.rotation, "WMV-20: a removed destination supplies no turn");

    auto point_hold = orders_session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(0, 500))}));
    expect(static_cast<bool>(point_hold.submit({{0, 1, 0}, {1}, tactical::AttackMovePayload{at(0, 0), 0}})), "point hold queued");
    static_cast<void>(run(point_hold, 240));
    expect(state_of(point_hold, 1).rotation == math::identity_quat(), "WMV-20: a point destination supplies no unit-facing turn");

    // WMV-20: a unit destination turns an at-rest ship independently of its scanned
    // combat target. This is the attack-move used by space AI plans, not a direct attack.
    std::vector<std::string> reference;
    for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
        auto held = orders_session(setup({unit(1, shooter_type, 1, at(0, 0)),
            unit(2, bomber_type, 2, at(0, 500), true)}));
        expect(static_cast<bool>(held.submit({{0, 1, 0}, {1}, tactical::AttackMovePayload{at(0, 0), 2}})),
            "WMV-20: unit attack-move is queued");
        const eawr::platform::ThreadWorkerAdapter threaded(workers);
        std::vector<std::string> hashes;
        bool fired = false;
        for (std::uint64_t tick = 0; tick < 240; ++tick) {
            const auto stepped = held.step(threaded);
            expect(static_cast<bool>(stepped), "WMV-20: unit-destination step succeeds");
            if (!stepped) break;
            hashes.push_back(held.state_sha256());
            for (const auto& event : stepped.value().snapshot->combat_events()) {
                fired = fired || (event.kind == tactical::CombatEventKind::weapon_fired
                    && event.shooter == 1 && event.target == 2);
            }
        }
        const auto yaw = tactical::yaw_degrees(state_of(held, 1).rotation);
        expect(yaw && std::abs(coordinate(yaw.value()) - 90.0) < 1e-3,
            "WMV-20: a held ship faces its unit destination");
        expect(state_of(held, 1).position == at(0, 0) && fired,
            "WMV-20: the narrow forward weapon fires after turning in place");
        expect(held.combat_state(1)->direct && held.combat_state(1)->attack_target == 2,
            "OR-12: in reach, the ship locks the unit its attack-move goes toward");
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "WMV-20: every tick matches on 1/2/4/8 workers");
    }

    // OR-12/POF-02: no opportunity fire reaches a unit marked against it, but a ship attack-moving toward it locks it once
    // in reach and fires at it, even when the ship itself is marked. Without the order, an unmarked ship never locks it or
    // fires at it.
    const auto marked = [](const bool ordered) {
        auto value = orders_session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(0, 500), true)}));
        if (ordered) expect(static_cast<bool>(value.submit({{0, 1, 0}, {1}, tactical::ScriptPreventOpportunityFirePayload{true}})),
            "OR-12: the shooter's mark is queued");
        expect(static_cast<bool>(value.submit({{0, 2, 1}, {2}, tactical::ScriptPreventOpportunityFirePayload{true}})),
            "OR-12: the target's mark is queued");
        if (ordered) expect(static_cast<bool>(value.submit({{1, 1, 2}, {1}, tactical::AttackMovePayload{at(0, 0), 2}})),
            "OR-12: the attack-move toward the marked unit is queued");
        bool fired = false;
        for (const auto& shot : run(value, 240))
            fired = fired || (shot.kind == tactical::CombatEventKind::weapon_fired && shot.shooter == 1 && shot.target == 2);
        const auto combat = value.combat_state(1);
        return std::pair{combat && combat->direct && combat->attack_target == 2, fired};
    };
    const auto [locked, fired_locked] = marked(true);
    expect(locked && fired_locked, "OR-12: the ship locks and fires at the marked unit its attack-move goes toward");
    const auto [unordered, fired_unordered] = marked(false);
    expect(!unordered && !fired_unordered, "POF-02: without the order the ship never locks or fires at the marked unit");
}

// OR-29: the AI's attack positioning detour sends a ship attack-moving on a unit to a point. The ship keeps its order and
// target, locks the target on the way (OR-12), and once its movement there ends the detour ends and its approach to the
// target resumes. A unit without an order on a unit ignores it. The detour round-trips through the replay (opcode 66) and
// a checkpoint taken mid-detour, and every tick matches on 1/2/4/8 workers.
void test_orders_attack_detour() {
    const auto start = [] {
        return setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(800, 1200), true),
            unit(3, shooter_type, 1, at(-3000, -3000))});
    };
    const math::Vec3 point = at(0, 2400);
    std::vector<std::string> reference;
    for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
        auto world = orders_session(start());
        expect(static_cast<bool>(world.submit({{0, 1, 0}, {1}, tactical::AttackMovePayload{at(0, 0), 2}})), "OR-29: the attack-move is queued");
        expect(static_cast<bool>(world.submit({{0, 1, 1}, {3}, tactical::MovePayload{at(-3000, -2000)}})), "OR-29: the other move is queued");
        expect(static_cast<bool>(world.submit({{1, 1, 2}, {1}, tactical::AttackDetourPayload{point}})), "OR-29: the detour is queued");
        expect(static_cast<bool>(world.submit({{1, 1, 3}, {3}, tactical::AttackDetourPayload{point}})), "OR-29: the stray detour is queued");
        const eawr::platform::ThreadWorkerAdapter threaded(workers);
        std::vector<std::string> hashes;
        bool locked_on_way = false, resumed = false;
        std::optional<std::uint64_t> ended;
        for (std::uint64_t tick = 0; tick < 1500; ++tick) {
            const auto stepped = world.step(threaded);
            expect(static_cast<bool>(stepped), "OR-29: the session steps");
            if (!stepped) break;
            hashes.push_back(world.state_sha256());
            const auto state = state_of(world, 1);
            if (tick == 2) {
                expect(state.order.kind == tactical::OrderKind::attack_move && state.order.target == 2 && state.order.detour == point,
                    "OR-29: the detour keeps the attack-move and its target");
                const auto plan = world.motion_state(1);
                expect(plan && plan->kind == tactical::MotionKind::path && planar(plan->target, point) < 1.0,
                    "OR-29: the ship plans its move to the detour point");
                const auto other = state_of(world, 3);
                expect(other.order.kind == tactical::OrderKind::move && !other.order.detour,
                    "OR-29: a unit without an order on a unit ignores the detour");
            }
            if (state.order.detour) {
                const auto combat = world.combat_state(1);
                locked_on_way = locked_on_way || (combat && combat->direct && combat->attack_target == 2);
            } else if (tick > 2 && !ended) {
                ended = tick;
                expect(planar(state.position, point) < 100.0 && state.order.kind == tactical::OrderKind::attack_move
                        && state.order.target == 2, "OR-29: the detour ends at its point and the attack-move stays");
            }
            if (ended) {
                const auto plan = world.motion_state(1);
                resumed = resumed || (plan && plan->kind == tactical::MotionKind::path && planar(plan->target, at(800, 1200)) < 1000.0);
            }
            if (workers == 1 && tick == 100) {
                expect(static_cast<bool>(state.order.detour), "OR-29: the ship is still on its detour at tick 100");
                const auto saved = world.save_checkpoint_state();
                expect(static_cast<bool>(saved), "OR-29: a checkpoint saves mid-detour");
                if (saved) {
                    auto fresh = orders_session(start());
                    expect(fresh.load_checkpoint_state(saved.value()).has_value()
                            && fresh.canonical_state_bytes() == world.canonical_state_bytes(),
                        "OR-29: the checkpoint restores the detour");
                }
            }
        }
        expect(locked_on_way, "OR-29: the ship locks its target on the way (OR-12)");
        expect(ended.has_value(), "OR-29: the detour ends");
        expect(resumed, "OR-29: after the detour the approach to the target resumes");
        if (workers == 1) {
            bool found = false;
            if (const auto written = tactical::write_replay(world.record()))
                if (const auto parsed = tactical::parse_replay(written.value()))
                    for (const auto& recorded : parsed.value().commands)
                        if (const auto* detour = std::get_if<tactical::AttackDetourPayload>(&recorded.payload))
                            found = found || (detour->point == point && recorded.units == std::vector<eawr::sim::EntityId>{1});
            expect(found, "OR-29: opcode 66 round-trips through the replay writer and parser");
        }
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "OR-29: every tick matches on 1/2/4/8 workers");
    }
}

// SAE-10 (legacy #11456): a reinforcement search that finds no place is no command, but the commands of its tick plan against
// what it prepared, so the recording names the tick and its layers and a replay of it equals the battle on every tick. In the
// first case the tick has no other reason to track ships, and the detour avoids them only because of the search; in the second
// a ship despawned after the search still stands in the view of the move ordered after it. The same battle without the search
// goes another way in both, so the search keeps its effect on the live battle.
void test_failed_search_replays() {
    const auto decimal = [](const char* text) { return Fixed::from_decimal(text).value(); };
    auto motion = turning_motion_all();
    motion.avoidance = tactical::AvoidanceRules{units(24), decimal("0.2"), units(100), decimal("0.8"),
        units(15), decimal("0.66"), decimal("1.2"), decimal("0.25"), decimal("1.7"), decimal("0.5"),
        decimal("0.5"), 3500, 6, 90, 45, units(50)};
    motion.footprints = {
        {shooter_type, tactical::SpaceLayer::capital, units(100), units(100), units(100), false},
        {bomber_type, tactical::SpaceLayer::capital, units(100), units(100), units(100), false},
        {gunship_type, tactical::SpaceLayer::capital, units(200), units(200), units(200), false},
    };
    auto combat = table();
    combat.profiles[0].max_attack_distance = units(1000);
    const auto create = [&] {
        auto made = tactical::TacticalSession::create(setup({unit(1, shooter_type, 1, at(0, 0)),
            unit(2, bomber_type, 2, at(0, 4000), true), unit(3, gunship_type, 1, at(1200, 0))}),
            sensors(8000), {}, motion, std::nullopt, combat);
        expect(static_cast<bool>(made), "SAE-10: the failed-search fixture is created");
        return std::move(made).value();
    };
    for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
        const eawr::platform::ThreadWorkerAdapter threaded(workers);
        for (const bool despawn : {false, true}) {
            // The approach is mapped again on some ticks, which track ships anyway: a range of ticks holds others.
            for (std::uint64_t tick = 1; tick <= 12; ++tick) {
                auto live = create();
                auto unsearched = create();
                expect(live.submit({{0, 1, 0}, {1}, tactical::AttackMovePayload{at(0, 0), 2}}).has_value(), "SAE-10: the attack-move is queued");
                expect(live.submit_reinforcement_search({{tick, 1, 1}, {}, tactical::ReinforcePayload{gunship_type, at(0, -2000)}}, {1, 0}).has_value(),
                    "SAE-10: the search is queued");
                if (despawn) {
                    expect(live.submit({{tick, 1, 2}, {3}, tactical::ScriptDespawnPayload{}}).has_value(), "SAE-10: the despawn is queued");
                    expect(live.submit({{tick, 1, 3}, {1}, tactical::MovePayload{at(2400, 0)}}).has_value(), "SAE-10: the move is queued");
                } else {
                    expect(live.submit({{tick, 1, 2}, {1}, tactical::AttackDetourPayload{at(2400, 0)}}).has_value(), "SAE-10: the detour is queued");
                }
                std::vector<std::string> hashes;
                for (std::uint64_t step = 0; step < tick + 40; ++step) {
                    const auto stepped = live.step(threaded);
                    expect(static_cast<bool>(stepped), "SAE-10: the live battle steps");
                    if (!stepped) return;
                    hashes.push_back(stepped.value().state_sha256);
                }
                const auto found = live.reinforcement_search_result(1, 1);
                expect(found && !found->valid, "SAE-10: a player without an account finds no place");
                const auto plan = live.motion_state(1);
                expect(plan && plan->kind == tactical::MotionKind::path && planar(plan->target, at(2400, 0)) < 1.0,
                    "SAE-10: the ship is on its way to the ordered point");
                const auto recording = live.record();
                const auto capital = *tactical::dynamic_layer_index(tactical::SpaceLayer::capital);
                expect(recording.commands.size() == (despawn ? 3U : 2U), "SAE-10: the failed search is no command");
                expect(recording.searched_ticks == std::vector<tactical::SearchedTick>{{tick, 1U << capital}},
                    "SAE-10: the recording names the searched tick and its layer");
                expect(live.record_last_tick().searched_ticks.empty(), "SAE-10: the input for other peers leaves the searches out");
                const auto written = tactical::write_replay(recording);
                expect(static_cast<bool>(written), "SAE-10: the recording is written");
                if (!written) return;
                const auto parsed = tactical::parse_replay(written.value());
                expect(parsed && parsed.value() == recording, "SAE-10: the searched ticks round-trip through the replay writer and parser");
                if (!parsed) return;
                auto loaded = tactical::TacticalSession::from_replay(parsed.value(), sensors(8000), {}, motion, std::nullopt, combat);
                expect(static_cast<bool>(loaded), "SAE-10: the recording loads");
                if (!loaded) return;
                auto& replay = loaded.value();
                expect(replay.record().searched_ticks.empty(), "SAE-10: a replay records a searched tick once it has run");
                bool effect = false;
                for (const auto& command : recording.commands) expect(unsearched.submit(command).has_value(), "SAE-10: the commands are queued without the search");
                for (const auto& hash : hashes) {
                    const auto stepped = unsearched.step(threaded);
                    expect(static_cast<bool>(stepped), "SAE-10: the battle without the search steps");
                    if (!stepped) return;
                    effect = effect || stepped.value().state_sha256 != hash;
                }
                expect(effect, "SAE-10: the failed search has its effect on the live battle");
                std::size_t first = 0;
                for (std::size_t step = 0; step < hashes.size() && first == 0; ++step) {
                    const auto stepped = replay.step(threaded);
                    expect(static_cast<bool>(stepped), "SAE-10: the replay steps");
                    if (!stepped) return;
                    if (stepped.value().state_sha256 != hashes[step]) first = step + 1;
                }
                expect(first == 0, std::string("SAE-10: a battle with a failed search equals its recording (")
                    + (despawn ? "despawn, move" : "detour") + " in tick " + std::to_string(tick) + ", first difference at tick " + std::to_string(first) + ")");
                expect(replay.record() == recording, "SAE-10: the replay records the same battle");
            }
        }
    }
    auto recording = create().record();
    recording.final_tick_count = 5;
    const auto accepted = [&](const std::vector<tactical::SearchedTick>& ticks) {
        recording.searched_ticks = ticks;
        return tactical::validate_replay(recording).has_value();
    };
    expect(accepted({{1, 0}, {4, 15}}), "SAE-10: ordered searched ticks are valid");
    expect(!accepted({{1, 16}}), "SAE-10: an unknown layer is refused");
    expect(!accepted({{5, 1}}), "SAE-10: a searched tick past the recording is refused");
    expect(!accepted({{2, 1}, {2, 1}}), "SAE-10: a repeated searched tick is refused");
}

// C-04 (OR-14): a guard within the leash (min(attack distance 1000, guard range)) of the guarded
// unit holds; when the guarded unit moves 3000 away the guard follows and stops 0.9 x the leash
// short of it. No guard range: the hand-built table's retail absent-tag 1000 (WGC-01), so the
// attack distance bounds the leash; 750 set explicitly: the guard range bounds it (orders.cpp min).
void check_guard_leash(const std::optional<std::int64_t> guard_range, const double leash, const std::string& label) {
    auto escort = orders_session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, gunship_type, 1, at(500, 0)),
        unit(3, bomber_type, 2, at(-4000, -4000), true)}), 1000, 5000, guard_range);
    expect(static_cast<bool>(escort.submit({{0, 1, 0}, {1}, tactical::GuardPayload{at(0, 0), 2}})), "guard is queued");
    static_cast<void>(run(escort, 60));
    expect(escort.motion_state(1)->kind == tactical::MotionKind::none && state_of(escort, 1).position == at(0, 0),
        "C-04 " + label + ": within the guard range the guard holds");
    expect(static_cast<bool>(escort.submit({{60, 1, 1}, {2}, tactical::MovePayload{at(3500, 0)}})), "the guarded unit's move is queued");
    double widest = 0.0;
    const eawr::sim::InlineExecutor executor;
    for (std::uint64_t tick = 60; tick < 2400; ++tick) {
        auto stepped = escort.step(executor);
        expect(static_cast<bool>(stepped), "orders step succeeds");
        if (!stepped) break;
        widest = std::max(widest, planar(state_of(escort, 1).position, state_of(escort, 2).position));
    }
    const auto gap = planar(state_of(escort, 1).position, state_of(escort, 2).position);
    expect(gap <= leash && gap >= 0.9 * leash - 1.0 && escort.motion_state(1)->kind != tactical::MotionKind::path,
        "C-04 " + label + ": the guard stops within the leash, at least 0.9 x the leash short of the guarded unit");
    expect(widest > leash, "C-04 " + label + ": the guarded unit outran the leash before the guard caught up");
    expect(!escort.combat_state(1)->direct, "OR-15: a guard gives no attack order");
}

void test_orders_guard() {
    check_guard_leash(std::nullopt, 1000.0, "default guard range 1000");
    check_guard_leash(750, 750.0, "guard range 750");

    // OR-16: a guard of a point is the move to it.
    auto point = orders_session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(2500, 2500), true)}));
    auto moved = orders_session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(2500, 2500), true)}));
    expect(static_cast<bool>(point.submit({{0, 1, 0}, {1}, tactical::GuardPayload{at(1000, 500), 0}})), "point guard is queued");
    expect(static_cast<bool>(moved.submit({{0, 1, 0}, {1}, tactical::MovePayload{at(1000, 500)}})), "move is queued");
    static_cast<void>(run(point, 1));
    static_cast<void>(run(moved, 1));
    expect(point.motion_state(1) == moved.motion_state(1), "OR-16: a point guard plans the move's path");

    // C-06 (OR-17): naming the unit itself is rejected with target_is_unit; a unit that is not live
    // rejects every listed unit with target_not_live.
    auto rejected = orders_session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, gunship_type, 1, at(500, 0))}));
    expect(static_cast<bool>(rejected.submit({{0, 1, 0}, {1, 2}, tactical::GuardPayload{at(0, 0), 2}})), "guard is queued");
    expect(static_cast<bool>(rejected.submit({{0, 1, 1}, {1}, tactical::AttackMovePayload{at(0, 0), 9}})), "attack-move is queued");
    const auto events = run_events(rejected, 1);
    const auto reason_of = [&](const std::uint64_t sequence, const eawr::sim::EntityId id) {
        for (const auto& event : events) {
            if (event.sequence == sequence && event.unit == id) return event.reason;
        }
        return tactical::RejectReason::none;
    };
    expect(reason_of(0, 1) == tactical::RejectReason::none && reason_of(0, 2) == tactical::RejectReason::target_is_unit,
        "C-06: the guarded unit cannot guard itself");
    expect(reason_of(1, 1) == tactical::RejectReason::target_not_live, "C-06: a unit that is not live is rejected");
    expect(state_of(rejected, 1).order.kind == tactical::OrderKind::guard && state_of(rejected, 2).order.kind == tactical::OrderKind::none,
        "C-06: only the accepted unit takes the guard");
}

// Records every partitioned phase a step runs (docs/simulation.md, the phase map).
class OrdersPhaseRecorder final : public eawr::sim::PartitionExecutor {
public:
    [[nodiscard]] std::size_t worker_count() const noexcept override { return 4; }
    [[nodiscard]] eawr::core::Result<void> execute(
        const std::size_t count, const std::function<void(std::size_t)>& partition) const override {
        return inline_executor.execute(count, partition);
    }
    [[nodiscard]] eawr::core::Result<void> execute_phase(const std::string_view phase, const std::size_t count,
        const std::function<void(std::size_t)>& partition) const override {
        if (phase == "orders") orders.push_back(count);
        if (phase == "combat-world") worlds.push_back(count);
        return inline_executor.execute(count, partition);
    }
    mutable std::vector<std::size_t> orders;
    mutable std::vector<std::size_t> worlds;

private:
    eawr::sim::InlineExecutor inline_executor;
};

void test_orders_phase() {
    // OP-03: the approach checks run as the partitioned `orders` phase, in the ticks an approach is
    // due (every 10 frames after the order's tick), and only then.
    auto value = orders_session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(3000, 0), true)}));
    expect(static_cast<bool>(value.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "attack order is queued");
    const OrdersPhaseRecorder recorder;
    std::vector<std::uint64_t> ran;
    for (std::uint64_t tick = 0; tick < 35; ++tick) {
        const auto before = recorder.orders.size();
        expect(static_cast<bool>(value.step(recorder)), "orders phase step succeeds");
        if (recorder.orders.size() != before) ran.push_back(tick);
    }
    expect(ran == std::vector<std::uint64_t>{10, 20, 30}, "the orders phase runs every 10 ticks after the order");
    // Flight reads a pre-hit view; targeting reads the refreshed post-hit view.
    expect(recorder.worlds.size() == 2 * 35 && std::all_of(recorder.worlds.begin(), recorder.worlds.end(),
        [](const std::size_t count) { return count == eawr::sim::tick_partition_count; }),
        "every combat world fills disjoint slots in the named phase with the fixed partition count");
    expect(std::all_of(recorder.orders.begin(), recorder.orders.end(),
               [](const std::size_t count) { return count == eawr::sim::tick_partition_count; }),
        "the orders phase uses the fixed partition count");
}

void test_orders_lost_target() {
    // WMV-13 (#719): the shooter (sensors 1500) attacks a bomber 1400 ahead that flies off to
    // (6000, 0). Once its owner no longer sees the bomber, the shooter flies to its attack slot around
    // where it last saw it (0.9 x 600 = 540 short of it), stops within 40 units of that slot in the
    // plane, holds no target and its order becomes a move; it does not follow the bomber further. 1, 2,
    // 4 and 8 workers end on the same state.
    const auto start = setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(1400, 0), true)});
    std::vector<std::string> finals;
    for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
        auto value = orders_session(start, 600, 1500);
        expect(static_cast<bool>(value.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "lost target: attack is queued");
        expect(static_cast<bool>(value.submit({{0, 2, 0}, {2}, tactical::MovePayload{at(6000, 0)}})), "lost target: move is queued");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::optional<math::Vec3> last_seen;
        std::optional<std::uint64_t> lost;
        std::optional<std::uint64_t> dropped;
        bool seen_before = false; // the session reads sight from the previous frame's snapshot
        for (std::uint64_t tick = 0; tick < 3000; ++tick) {
            const auto stepped = value.step(executor);
            expect(static_cast<bool>(stepped), "lost target: step succeeds");
            if (!stepped) break;
            const auto& snapshot = *stepped.value().snapshot;
            for (const auto& instance : snapshot.instances()) {
                if (instance.entity_id != 2) continue;
                if (seen_before) last_seen = state_of(value, 2).position;
                seen_before = (instance.visible_to & 1U) != 0U;
                if (!seen_before && !lost && last_seen) lost = tick;
            }
            if (!dropped && state_of(value, 1).order.kind == tactical::OrderKind::move) dropped = tick;
        }
        expect(lost.has_value() && last_seen.has_value(), "lost target: the bomber leaves the shooter's sight");
        expect(dropped.has_value() && lost && *dropped > *lost, "lost target: the attack becomes a move after sight is lost");
        const auto shooter = state_of(value, 1);
        const auto combat = value.combat_state(1);
        expect(combat && combat->attack_target == 0, "lost target: the shooter holds no target");
        if (last_seen) {
            const math::Vec3 slot{math::Fixed::from_raw(last_seen->x.raw() - units(540).raw()), last_seen->y, last_seen->z};
            expect(planar(shooter.position, slot) <= 42.0,
                "WMV-13: the shooter stops at its attack slot around the last seen position ("
                    + std::to_string(planar(shooter.position, slot)) + " from it)");
            expect(planar(shooter.position, state_of(value, 2).position) > 1500.0, "lost target: it does not follow the bomber");
        }
        expect(value.motion_state(1) && value.motion_state(1)->kind == tactical::MotionKind::none, "lost target: the shooter stays put");
        finals.push_back(value.state_sha256());
    }
    expect(std::all_of(finals.begin(), finals.end(), [&](const std::string& hash) { return hash == finals[0]; }),
        "lost target: 1, 2, 4 and 8 workers end on the same state");

    // WMV-13, FO-03: the end test is strictly less than 40 in the plane; height does not count.
    const auto raw = [](const std::int64_t value) { return math::Fixed::from_raw(value); };
    const math::Vec3 origin{};
    expect(!tactical::detail::lost_target_reached(origin, at(40, 0)), "WMV-13: exactly 40 units away the order holds");
    expect(!tactical::detail::lost_target_reached(origin, at(24, 32)), "WMV-13: exactly 40 units on a slant, the order holds");
    expect(tactical::detail::lost_target_reached(origin, {raw(units(40).raw() - 1), {}, {}}),
        "WMV-13: just under 40 units the order ends");
    expect(tactical::detail::lost_target_reached(origin, {units(24), units(31), units(900)}),
        "WMV-13: the test is in the plane");
}

void test_orders_unseen_target() {
    const eawr::sim::InlineExecutor executor;
    const auto weapon_hit = [](const std::vector<Shot>& shots) {
        return std::any_of(shots.begin(), shots.end(), [](const auto& shot) {
            return shot.kind == tactical::CombatEventKind::weapon_fired && shot.shooter == 1 && shot.target == 2;
        });
    };
    const auto dropped = [](const tactical::TacticalSession& value) {
        const auto combat = value.combat_state(1);
        const auto order = state_of(value, 1).order;
        return combat && combat->attack_target == 0 && !combat->direct && order.kind == tactical::OrderKind::move && order.target == 0;
    };

    // OR-08: the bomber stands 900 ahead, inside the shooter's attack distance (1000) and outside its sight (800). The
    // order is given up where the shooter stands, and so is every repeat of it.
    for (const bool repeated : {false, true}) {
        const std::string label = repeated ? " (repeated order)" : "";
        auto hidden = orders_session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(900, 0), true)}), 1000, 800);
        for (std::uint64_t tick = 0; tick < (repeated ? 500U : 1U); tick += 5)
            expect(static_cast<bool>(hidden.submit({{tick, 1, tick}, {1}, tactical::AttackPayload{2}})), "unseen target: attack is queued");
        static_cast<void>(run(hidden, 3));
        expect(dropped(hidden), "OR-08: an attack on an unseen target in range is dropped at once" + label);
        const auto shots = run(hidden, 600);
        expect(dropped(hidden) && !weapon_hit(shots) && planar(state_of(hidden, 1).position, at(0, 0)) < 1.0,
            "OR-08: the shooter stays where it was and holds no target" + label);
    }

    // OR-08: out of range (attack distance 600) the shooter flies to its slot, 540 short of the bomber. With sight 500 it
    // never sees the bomber and gives up there; with sight 800 it sees it on the way, locks it and fires.
    for (const bool sighted : {false, true}) {
        auto far = orders_session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(2000, 0), true)}), 600,
            sighted ? 800 : 500);
        expect(static_cast<bool>(far.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "unseen target: attack is queued");
        const auto shots = run(far, 1500);
        const auto gap = planar(state_of(far, 1).position, at(2000, 0));
        expect(gap > 499.0 && gap < 581.0, "OR-08: the shooter flies to its slot (" + std::to_string(gap) + " from the bomber)");
        if (sighted) {
            const auto combat = far.combat_state(1);
            expect(combat && combat->direct && combat->attack_target == 2 && weapon_hit(shots)
                    && state_of(far, 1).order.kind == tactical::OrderKind::attack,
                "OR-12: a target seen on the way is locked and fired at");
        } else {
            expect(dropped(far) && !weapon_hit(shots), "OR-08: an unseen target is given up at the slot");
        }
    }

    // T-08/OR-12: the gunship has speed and turn tags but no locomotor or base power requirement.
    // The spotter leaves while the order still has an approach. POF-02 rules out an independent scan.
    std::optional<tactical::TacticalReplay> fog_record;
    std::string fog_hash;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto advance = [&](tactical::TacticalSession& battle, int ticks) {
            while (ticks-- > 0) expect(static_cast<bool>(battle.step(executor)), "T-08: fog encounter steps");
        };
        auto gunship = orders_session(setup({unit(1, gunship_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(2000, 0), true),
            unit(3, fighter_type, 1, at(2000, 200))}), 1000, 1200);
        expect(static_cast<bool>(gunship.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "T-08: attack is queued");
        expect(static_cast<bool>(gunship.submit({{0, 1, 1}, {1}, tactical::ScriptPreventOpportunityFirePayload{true}})),
            "T-08: the gunship's scan is disabled");
        advance(gunship, 2);
        expect(gunship.combat_state(1)->direct && gunship.combat_state(1)->attack_target == 2,
            "T-08: the gunship holds the visible ordered target outside its reach");
        expect(static_cast<bool>(gunship.stage_remove(3)), "T-08: the spotter leaves");
        advance(gunship, 2);
        expect(gunship.combat_state(1)->attack_target == 0, "T-01: fog drops the ordered target");
        advance(gunship, 600);
        const auto arrived = state_of(gunship, 1);
        expect(arrived.order.kind == tactical::OrderKind::attack && arrived.order.target == 2
                && planar(arrived.position, at(2000, 0)) <= 1000.0,
            "T-08: the target is back in sight and reach while the order still names it");
        expect(!gunship.combat_state(1)->direct && gunship.combat_state(1)->attack_target == 0,
            "T-08: without a formation the lost target is not locked again");

        if (!fog_record) {
            fog_record = gunship.record();
            fog_hash = gunship.state_sha256();
        }
        expect(gunship.state_sha256() == fog_hash, "T-08: fog state matches on 1/2/4/8 workers");
        expect(gunship.record() == *fog_record, "T-08: identical recording across worker counts");
        const auto bytes = tactical::write_replay(*fog_record);
        expect(static_cast<bool>(bytes), "T-08: fog recording writes");
        if (!bytes) return;
        const auto parsed = tactical::parse_replay(bytes.value());
        expect(static_cast<bool>(parsed), "T-08: fog recording reads");
        if (!parsed) return;
        auto combat = table();
        combat.profiles[0].max_attack_distance = units(1000);
        auto replay = tactical::TacticalSession::from_replay(parsed.value(), sensors(1200), {}, orders_motion(), std::nullopt, combat);
        expect(static_cast<bool>(replay), "T-08: fog replay loads");
        if (!replay) return;
        advance(replay.value(), 2);
        // The scenario removes the spotter outside the player command stream.
        expect(static_cast<bool>(replay.value().stage_remove(3)), "T-08: replay spotter leaves");
        advance(replay.value(), 602);
        expect(replay.value().state_sha256() == gunship.state_sha256(), "T-08: fog replay matches live state");
    }

    // WMV-13: the shooter holds 900 from the bomber (attack distance 1000). The bomber flies (0, 400) in sight and in range,
    // then a shorter sight hides it. The shooter's place moved with the bomber: it flies to its old offset, (0, 400), and
    // not to the bomber's own position.
    auto offset = orders_session(setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(900, 0), true)}), 1000, 990);
    expect(static_cast<bool>(offset.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "moved target: attack is queued");
    expect(static_cast<bool>(offset.submit({{0, 2, 0}, {2}, tactical::MovePayload{at(900, 900)}})), "moved target: move is queued");
    std::optional<math::Vec3> seen;
    bool seen_before = false;
    for (std::uint64_t tick = 0; tick < 2500 && !dropped(offset); ++tick) {
        const auto stepped = offset.step(executor);
        expect(static_cast<bool>(stepped), "moved target: step succeeds");
        if (!stepped) break;
        for (const auto& instance : stepped.value().snapshot->instances()) {
            if (instance.entity_id != 2) continue;
            if (seen_before) seen = state_of(offset, 2).position;
            seen_before = (instance.visible_to & 1U) != 0U;
        }
    }
    expect(dropped(offset) && seen.has_value(), "moved target: the order is given up once sight is lost");
    if (seen) {
        const auto place = state_of(offset, 1).position;
        const math::Vec3 expected{math::Fixed::from_raw(seen->x.raw() - units(900).raw()), seen->y, seen->z};
        expect(planar(expected, at(0, 0)) > 100.0, "moved target: the bomber moved in sight after the mapping");
        expect(planar(place, expected) <= 42.0 && planar(place, *seen) > 800.0,
            "WMV-13: the shooter stops at its own offset from the last seen position (" + std::to_string(planar(place, expected)) + " off)");
    }
}

void test_orders_regained_target() {
    // OR-08, OR-12: the bomber leaves the shooter's sight (1500) while the shooter is under way and comes back before it
    // reaches its slot. The order stands, the approach resumes, and the shooter locks the bomber again inside its attack
    // distance (600). A checkpoint taken while the bomber is hidden continues to the same state.
    const auto start = [] { return setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(1450, 0), true)}); };
    const eawr::sim::InlineExecutor executor;
    auto value = orders_session(start(), 600, 1500);
    expect(static_cast<bool>(value.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "regained target: attack is queued");
    expect(static_cast<bool>(value.submit({{0, 2, 0}, {2}, tactical::MovePayload{at(4000, 0)}})), "regained target: move is queued");
    std::optional<std::uint64_t> lost;
    std::optional<tactical::TacticalSession> restored;
    for (std::uint64_t tick = 0; tick < 4000; ++tick) {
        const auto stepped = value.step(executor);
        expect(static_cast<bool>(stepped), "regained target: step succeeds");
        if (!stepped) break;
        if (restored) {
            const auto continued = restored->step(executor);
            expect(static_cast<bool>(continued), "regained target: the restored session steps");
            if (!continued) break;
        }
        // A-01: the ship also has no lock before it reaches the bomber. Check sight itself.
        if (!lost && tick > 1 && (stepped.value().snapshot->instances().back().visible_to & 1U) == 0U) {
            lost = tick;
            expect(state_of(value, 1).order.kind == tactical::OrderKind::attack, "OR-08: losing sight drops the lock, not the order");
            const auto saved = value.save_checkpoint_state();
            expect(static_cast<bool>(saved), "WMV-13: a checkpoint saves while the target is hidden");
            if (saved) {
                restored.emplace(orders_session(start(), 600, 1500));
                expect(restored->load_checkpoint_state(saved.value()).has_value()
                        && restored->canonical_state_bytes() == value.canonical_state_bytes(),
                    "WMV-13: the checkpoint restores the last seen position and the offset");
            }
            const tactical::PlayerCommand back{{tick + 1, 2, 1}, {2}, tactical::MovePayload{at(2600, 0)}};
            expect(static_cast<bool>(value.submit(back)), "regained target: the return is queued");
            if (restored) expect(static_cast<bool>(restored->submit(back)), "regained target: the restored return is queued");
        }
    }
    const auto combat = value.combat_state(1);
    const auto distance = planar(state_of(value, 1).position, state_of(value, 2).position);
    expect(lost.has_value(), "regained target: the shooter loses sight of the bomber");
    expect(combat && combat->direct && combat->attack_target == 2 && distance > 400.0 && distance <= 601.0
            && state_of(value, 1).order.kind == tactical::OrderKind::attack,
        "OR-12: the shooter closes in and locks the target again (distance " + std::to_string(distance) + ")");
    expect(restored && restored->state_sha256() == value.state_sha256(), "WMV-13: the restored session ends on the same state");
}

void test_orders_workers_and_replay() {
    // The approach, attack-move and guard at 1, 2, 4 and 8 workers end on the same state, and the
    // recording replays to it (opcodes 6 and 7).
    const auto start = setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, gunship_type, 1, at(0, 600)),
        unit(3, bomber_type, 2, at(3000, 0), true), unit(4, shooter_type, 2, at(-2500, 1500), true)});
    const auto orders = [](tactical::TacticalSession& value) {
        expect(static_cast<bool>(value.submit({{0, 1, 0}, {1}, tactical::AttackPayload{3}})), "attack is queued");
        expect(static_cast<bool>(value.submit({{0, 1, 1}, {2}, tactical::GuardPayload{at(0, 0), 1}})), "guard is queued");
        expect(static_cast<bool>(value.submit({{0, 2, 0}, {4}, tactical::AttackMovePayload{at(0, 0), 1}})), "attack-move is queued");
        expect(static_cast<bool>(value.submit({{200, 2, 1}, {3}, tactical::MovePayload{at(3800, 900)}})), "move is queued");
    };
    std::vector<std::string> finals;
    std::optional<tactical::TacticalReplay> recorded;
    for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
        auto value = orders_session(start);
        orders(value);
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        for (int tick = 0; tick < 700; ++tick) {
            const auto stepped = value.step(executor);
            expect(static_cast<bool>(stepped), "worker step succeeds");
            if (!stepped) break;
        }
        finals.push_back(value.state_sha256());
        if (!recorded) recorded = value.record();
    }
    expect(std::all_of(finals.begin(), finals.end(), [&](const std::string& hash) { return hash == finals[0]; }),
        "orders: 1, 2, 4 and 8 workers end on the same state");
    const auto bytes = tactical::write_replay(*recorded);
    expect(static_cast<bool>(bytes), "orders: the recording writes");
    if (!bytes) return;
    const auto parsed = tactical::parse_replay(bytes.value());
    expect(parsed && parsed.value() == *recorded, "orders: attack-move and guard commands round-trip through replay v2");
    if (!parsed) return;
    auto combat = table();
    combat.profiles[0].max_attack_distance = units(1000);
    auto replayed = tactical::TacticalSession::from_replay(parsed.value(), sensors(5000), {}, orders_motion(), std::nullopt, combat);
    expect(static_cast<bool>(replayed), "orders: the recording replays");
    if (!replayed) return;
    static_cast<void>(run(replayed.value(), 700));
    expect(replayed.value().state_sha256() == finals[0], "orders: the replay ends on the same state");
}

// --- Attack orders on one hardpoint (#531, docs/behaviour/space-orders.md OR-20 to OR-26) -------

constexpr tactical::TypeId capital_type = 6;

// A target with four targetable hardpoints: 0 and 1 abeam, 2 amidships (the nearest to a shooter
// dead ahead), 3 far off to one side (outside the shooter's cone).
[[nodiscard]] tactical::CombatTable hardpoint_table() {
    auto result = table();
    result.profiles.push_back(tactical::CombatProfile{capital_type, bomber_bit, std::nullopt, std::nullopt, {}, {},
        {{0, at(0, -60), true}, {1, at(0, 60), true}, {2, at(0, 0), true}, {3, at(0, -400), true}}});
    return result;
}

[[nodiscard]] tactical::DurabilityTable hardpoint_durability() {
    tactical::HardpointProfile hardpoint;
    hardpoint.role = tactical::HardpointRole::weapon;
    hardpoint.destroyable = true;
    hardpoint.max_health = units(100);
    tactical::DurabilityTable durability;
    durability.profiles.push_back(
        {capital_type, units(100000), std::nullopt, false, {hardpoint, hardpoint, hardpoint, hardpoint}});
    return durability;
}

[[nodiscard]] std::vector<tactical::SensorProfile> hardpoint_sensors() {
    auto result = sensors();
    result.push_back({capital_type, units(2000)});
    return result;
}

[[nodiscard]] tactical::TacticalSession hardpoint_session(const tactical::TypeId target_type = capital_type) {
    auto created = tactical::TacticalSession::create(
        setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, target_type, 2, at(300, 0))}),
        hardpoint_sensors(), hardpoint_durability(), {}, std::nullopt, hardpoint_table());
    expect(static_cast<bool>(created), "hardpoint session is created");
    return std::move(created).value();
}

[[nodiscard]] std::vector<Shot> fired(const std::vector<Shot>& shots, const std::uint64_t after = 0) {
    std::vector<Shot> result;
    for (const auto& shot : shots) {
        if (shot.kind == tactical::CombatEventKind::weapon_fired && shot.tick > after) result.push_back(shot);
    }
    return result;
}

[[nodiscard]] bool all_at(const std::vector<Shot>& shots, const std::uint32_t hardpoint) {
    return !shots.empty() && std::all_of(shots.begin(), shots.end(), [hardpoint](const Shot& shot) {
        return shot.target == 2 && shot.hardpoint == hardpoint;
    });
}

void test_hardpoint_orders() {
    // OR-24: an attack on the unit picks its nearest standing hardpoint, the one amidships.
    auto hull = hardpoint_session();
    expect(static_cast<bool>(hull.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "hull attack is queued");
    expect(all_at(fired(run(hull, 300)), 2), "an attack on the unit fires at its nearest hardpoint");
    expect(hull.combat_state(1)->attack_hardpoint == tactical::no_hardpoint, "a hull attack orders no hardpoint");

    // OR-20, OR-25: an attack on hardpoint 0 fires at hardpoint 0 alone.
    auto ordered = hardpoint_session();
    expect(static_cast<bool>(ordered.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2, 0}})), "hardpoint attack is queued");
    expect(all_at(fired(run(ordered, 300)), 0), "an attack on a hardpoint fires at that hardpoint");
    const auto state = ordered.combat_state(1);
    expect(state && state->direct && state->attack_target == 2 && state->attack_hardpoint == 0,
        "the order keeps the target and its hardpoint");
    expect(state_of(ordered, 1).order.kind == tactical::OrderKind::attack && state_of(ordered, 1).order.hardpoint == 0,
        "the unit's order records the hardpoint");

    // OR-23: when the ordered hardpoint dies the unit goes back to the target's nearest hardpoint and
    // keeps attacking the unit.
    auto killed = hardpoint_session();
    expect(static_cast<bool>(killed.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2, 0}})), "hardpoint attack is queued");
    expect(all_at(fired(run(killed, 60)), 0), "before its death the ordered hardpoint is fired at");
    expect(static_cast<bool>(killed.submit({{60, 1, 1}, {2}, tactical::DamagePayload{units(100), 0}})),
        "the ordered hardpoint's destruction is queued");
    const auto after = fired(run(killed, 400), 62);
    expect(all_at(after, 2), "after the ordered hardpoint dies the nearest one is fired at");
    const auto survivor = killed.combat_state(1);
    expect(survivor && survivor->direct && survivor->attack_target == 2 && survivor->attack_hardpoint == tactical::no_hardpoint,
        "the attack on the unit goes on with no ordered hardpoint");

    // OR-25: a hardpoint no weapon can point at is not fired at, and no other point is picked.
    auto arc = hardpoint_session();
    expect(static_cast<bool>(arc.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2, 3}})), "out-of-arc attack is queued");
    expect(fired(run(arc, 400)).empty(), "a hardpoint outside every weapon's arc is not fired at, nor is another");
    expect(arc.combat_state(1)->attack_hardpoint == 3, "the order stays while the hardpoint stands");

    // OR-21: the order names a targetable, standing hardpoint of the target's type.
    const auto rejection = [](tactical::TacticalSession value, const tactical::PlayerCommand& command) {
        expect(static_cast<bool>(value.submit(command)), "the attack is queued");
        const auto events = run_events(value, 2);
        return std::any_of(events.begin(), events.end(), [](const tactical::Event& event) {
            return event.kind == tactical::EventKind::order_rejected && event.reason == tactical::RejectReason::hardpoint_invalid;
        });
    };
    expect(rejection(hardpoint_session(), {{0, 1, 0}, {1}, tactical::AttackPayload{2, 9}}),
        "a hardpoint the type does not have is rejected");
    expect(rejection(hardpoint_session(fighter_type), {{0, 1, 0}, {1}, tactical::AttackPayload{2, 0}}),
        "a type without hardpoints has none to attack");
    auto gone = hardpoint_session();
    expect(static_cast<bool>(gone.submit({{0, 1, 0}, {2}, tactical::DamagePayload{units(100), 1}})), "damage is queued");
    static_cast<void>(run(gone, 5));
    expect(static_cast<bool>(gone.submit({{5, 1, 1}, {1}, tactical::AttackPayload{2, 1}})), "attack is queued");
    const auto gone_events = run_events(gone, 2);
    expect(std::any_of(gone_events.begin(), gone_events.end(), [](const tactical::Event& event) {
        return event.kind == tactical::EventKind::order_rejected && event.reason == tactical::RejectReason::hardpoint_invalid;
    }), "a destroyed hardpoint is rejected");

    // Another order ends the hardpoint order with the attack (OR-23).
    auto stopped = hardpoint_session();
    expect(static_cast<bool>(stopped.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2, 0}})), "hardpoint attack is queued");
    static_cast<void>(run(stopped, 20));
    expect(static_cast<bool>(stopped.submit({{20, 1, 1}, {1}, tactical::StopPayload{}})), "stop is queued");
    static_cast<void>(run(stopped, 2));
    expect(stopped.combat_state(1)->attack_hardpoint == tactical::no_hardpoint && !stopped.combat_state(1)->direct,
        "a stop clears the ordered hardpoint");
    expect(state_of(stopped, 1).order.hardpoint == tactical::attack_hull, "a stop leaves no ordered hardpoint");
}

void test_ship_hardpoint_handoff() {
    // T-10: a ship's attack on the unit (a movement formation) takes the ship's best hardpoint, the
    // one amidships, holds it and hands it to its weapon hardpoints; the handoff is checkpointed
    // (+16384 on the child-state domain); once that hardpoint dies the next best is taken and handed.
    // A ship has a space locomotor: a motion profile alone gives an object without one (T-08).
    const auto ship_motion = [] {
        auto motion = turning_motion();
        motion.hyperspace_cancel_types = {shooter_type};
        return motion;
    };
    const auto make = [&] {
        auto created = tactical::TacticalSession::create(
            setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, capital_type, 2, at(300, 0))}),
            hardpoint_sensors(), hardpoint_durability(), ship_motion(), std::nullopt, hardpoint_table());
        expect(static_cast<bool>(created), "T-10: the ship session is created");
        return std::move(created).value();
    };
    auto live = make();
    expect(static_cast<bool>(live.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "T-10: the hull attack is queued");
    expect(all_at(fired(run(live, 60)), 2), "T-10: the ship's weapons fire at the hardpoint it took");
    const auto held = live.combat_state(1);
    expect(held && held->attack_hardpoint == 2 && held->handed_target == 2 && held->handed_hardpoint == 2,
        "T-10: the ship holds its best hardpoint and hands it to its weapon hardpoints");
    const auto saved = live.save_checkpoint_state();
    expect(saved && saved.value().size() >= 4, "T-10: the checkpoint is saved");
    if (!saved || saved.value().size() < 4) return;
    const auto& bytes = saved.value();
    const auto domain = static_cast<std::uint32_t>(bytes[0]) | (static_cast<std::uint32_t>(bytes[1]) << 8U)
        | (static_cast<std::uint32_t>(bytes[2]) << 16U) | (static_cast<std::uint32_t>(bytes[3]) << 24U);
    expect(domain >= 38U + 16384U, "T-10: a handoff selects the +16384 child-state domain");
    auto fresh = tactical::TacticalSession::from_replay(live.record(), hardpoint_sensors(), hardpoint_durability(),
        ship_motion(), std::nullopt, hardpoint_table());
    expect(static_cast<bool>(fresh), "T-10: a fresh session exists");
    if (!fresh) return;
    auto restored = std::move(fresh).value();
    expect(static_cast<bool>(restored.load_checkpoint_state(bytes)), "T-10: the checkpoint loads");
    expect(restored.combat_state(1) == live.combat_state(1), "T-10: the restored handoff matches");
    const auto resaved = restored.save_checkpoint_state();
    expect(resaved && resaved.value() == bytes, "T-10: the checkpoint round-trips");
    expect(restored.canonical_state_bytes() == live.canonical_state_bytes(), "T-10: the restored state hashes alike");
    const auto with_domain = [&](const std::uint32_t value) {
        auto copy = bytes;
        for (std::size_t i = 0; i < 4; ++i) copy[i] = static_cast<std::uint8_t>((value >> (8U * i)) & 255U);
        auto target = tactical::TacticalSession::from_replay(live.record(), hardpoint_sensors(), hardpoint_durability(),
            ship_motion(), std::nullopt, hardpoint_table());
        return target && static_cast<bool>(target.value().load_checkpoint_state(copy));
    };
    expect(!with_domain(domain + 8192U), "T-10: the +8192 domain (EX-63) without a held carried object is refused");

    for (auto* value : {&live, &restored})
        expect(static_cast<bool>(value->submit({{60, 1, 1}, {2}, tactical::DamagePayload{units(100), 2}})),
            "T-10: the held hardpoint's destruction is queued");
    const auto after = fired(run(live, 200), 62);
    const auto replaced = live.combat_state(1);
    expect(replaced && replaced->attack_hardpoint != 2 && replaced->attack_hardpoint != tactical::no_hardpoint
            && replaced->handed_hardpoint == replaced->attack_hardpoint,
        "T-10: the destroyed hardpoint is replaced by the next best and handed on");
    expect(replaced && all_at(after, replaced->attack_hardpoint), "T-10: every later shot goes to the replacement");
    static_cast<void>(run(restored, 200));
    expect(restored.canonical_state_bytes() == live.canonical_state_bytes(), "T-10: the restored run follows the live run");
}

void test_ship_attack_order_handoff() {
    // A-01/A-02: a ship's attack order out of its reach leaves the ship unlocked and hands the target only to the
    // weapon hardpoint without opportunity fire while targeting, which fires at it from its own range. The ship
    // and its other hardpoint take it when the formation locks it in reach (OR-12). The split is checkpointed
    // (+524288 on the child-state domain).
    const auto ship_motion = [] {
        auto motion = turning_motion();
        motion.hyperspace_cancel_types = {shooter_type};
        return motion;
    };
    const auto combat = [] {
        auto result = hardpoint_table();
        for (auto& profile : result.profiles) {
            if (profile.type_id != shooter_type) continue;
            profile.max_attack_distance = units(300);
            auto held = profile.weapons.front();
            held.hardpoint = 1;
            held.range = units(1200);
            held.min_recharge_hundredths = held.max_recharge_hundredths = 50; // its spawn countdown ends inside the window
            held.opportunity_when_targeting = false;
            profile.weapons.push_back(held);
            profile.hardpoints.push_back({1, at(5, 0), true});
        }
        return result;
    };
    const auto make = [&] {
        auto created = tactical::TacticalSession::create(
            setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, capital_type, 2, at(1000, 0))}),
            hardpoint_sensors(), hardpoint_durability(), ship_motion(), std::nullopt, combat());
        expect(static_cast<bool>(created), "A-02: the ship session is created");
        return std::move(created).value();
    };
    auto live = make();
    expect(static_cast<bool>(live.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "A-02: the attack is queued");
    const auto early = fired(run(live, 60));
    expect(!early.empty() && std::all_of(early.begin(), early.end(), [](const Shot& shot) { return shot.target == 2; }),
        "A-02: the hardpoint without opportunity fire while targeting fires at the order's target out of the ship's reach");
    const auto split = live.combat_state(1);
    expect(split && !split->direct && split->attack_target != 2, "A-01: out of reach the order does not lock the ship's target");
    expect(split && split->ordered_split && split->ordered_target == 2 && split->ordered_hardpoint == tactical::no_hardpoint
            && split->handed_target == 0,
        "A-02: the order's target is handed only to the hardpoints without opportunity fire while targeting");
    const auto saved = live.save_checkpoint_state();
    expect(saved && saved.value().size() >= 4, "A-02: the checkpoint is saved");
    if (!saved || saved.value().size() < 4) return;
    const auto& bytes = saved.value();
    const auto domain = static_cast<std::uint32_t>(bytes[0]) | (static_cast<std::uint32_t>(bytes[1]) << 8U)
        | (static_cast<std::uint32_t>(bytes[2]) << 16U) | (static_cast<std::uint32_t>(bytes[3]) << 24U);
    expect(domain >= 38U + 524288U, "A-02: an order's handoff selects the +524288 child-state domain");
    auto fresh = tactical::TacticalSession::from_replay(live.record(), hardpoint_sensors(), hardpoint_durability(),
        ship_motion(), std::nullopt, combat());
    expect(static_cast<bool>(fresh), "A-02: a fresh session exists");
    if (!fresh) return;
    auto restored = std::move(fresh).value();
    expect(static_cast<bool>(restored.load_checkpoint_state(bytes)), "A-02: the checkpoint loads");
    expect(restored.combat_state(1) == live.combat_state(1), "A-02: the restored handoff matches");
    const auto resaved = restored.save_checkpoint_state();
    expect(resaved && resaved.value() == bytes, "A-02: the checkpoint round-trips");
    expect(restored.canonical_state_bytes() == live.canonical_state_bytes(), "A-02: the restored state hashes alike");
    const auto with_domain = [&](const std::uint32_t value) {
        auto copy = bytes;
        for (std::size_t i = 0; i < 4; ++i) copy[i] = static_cast<std::uint8_t>((value >> (8U * i)) & 255U);
        auto target = tactical::TacticalSession::from_replay(live.record(), hardpoint_sensors(), hardpoint_durability(),
            ship_motion(), std::nullopt, combat());
        return target && static_cast<bool>(target.value().load_checkpoint_state(copy));
    };
    expect(!with_domain(domain + 262144U), "A-02: a claimed arrival hold (+262144) with none is refused");

    static_cast<void>(run(live, 600));
    static_cast<void>(run(restored, 600));
    const auto locked = live.combat_state(1);
    expect(locked && locked->direct && locked->attack_target == 2 && locked->handed_target == 2 && !locked->ordered_split
            && locked->ordered_target == 0,
        "OR-12: in reach the formation locks the target and hands it to every weapon hardpoint, ending the split");
    expect(restored.canonical_state_bytes() == live.canonical_state_bytes(), "A-02: the restored run follows the live run");
}

void test_handed_target_owner_change() {
    // T-10, TL-12: a handed target goes when the ship changes owner, also to a player who is still an
    // enemy of that target, and when the target joins the ship's side. The gun may fire on its own only
    // while it has no target, so a stale one silences it.
    // The target has hardpoints: a ship hands its guns only a target it can take a hardpoint of.
    auto combat = hardpoint_table();
    auto& gun = combat.profiles[0].weapons[0];
    gun.opportunity_when_idle = true;
    gun.opportunity_when_targeting = false;
    gun.cone_width = gun.cone_height = units(170);
    auto motion = turning_motion();
    motion.hyperspace_cancel_types = {shooter_type}; // a ship, not an object without a locomotor (T-08)
    struct Case {
        std::string_view name;
        eawr::sim::EntityId moved;
        tactical::PlayerId new_owner;
        tactical::PlayerId fighter_owner;
    };
    for (const auto& entry : {Case{"the ship changes owner", 1, 2, 1}, Case{"the target changes owner", 2, 1, 2},
             Case{"the ship goes to a third player", 1, 3, 3}}) {
        const bool still_enemy = entry.new_owner == 3; // player 3 is in a team of its own, so hostile to player 2
        const std::string name = "T-10, " + std::string(entry.name) + ": ";
        std::string first_hash;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto battle = setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, capital_type, 2, at(300, 0)),
                unit(3, fighter_type, entry.fighter_owner, at(250, 60))});
            if (still_enemy) battle.players.push_back({3, 3, 3, tactical::player_flag_commandable});
            auto created = tactical::TacticalSession::create(battle, hardpoint_sensors(), hardpoint_durability(),
                motion, std::nullopt, combat);
            expect(static_cast<bool>(created), name + "the session is created");
            if (!created) return;
            auto value = std::move(created).value();
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            // Steps `ticks` frames and counts the ship's shots at `target`.
            const auto shots = [&](const int ticks, const eawr::sim::EntityId target) {
                std::size_t count = 0;
                for (int tick = 0; tick < ticks; ++tick) {
                    const auto stepped = value.step(executor);
                    expect(static_cast<bool>(stepped), name + "the step succeeds");
                    if (!stepped) break;
                    for (const auto& event : stepped.value().snapshot->combat_events())
                        count += event.kind == tactical::CombatEventKind::weapon_fired && event.shooter == 1 && event.target == target;
                }
                return count;
            };
            expect(static_cast<bool>(value.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), name + "the attack is queued");
            expect(shots(60, 2) > 0, name + "the gun fires at the ordered target");
            expect(value.combat_state(1)->handed_target == 2, name + "the lock hands the target to the gun");
            expect(static_cast<bool>(value.submit({{60, 1, 1}, {entry.moved}, tactical::ScriptChangeOwnerPayload{entry.new_owner}})),
                name + "the change of owner is queued");
            if (still_enemy) {
                static_cast<void>(shots(1, 2)); // read before the ship picks a new target, one step later
                expect(value.combat_state(1)->attack_target == eawr::sim::invalid_entity_id, name + "the ship has no new target yet");
            } else {
                expect(shots(3, 2) == 0, name + "the gun does not fire at its own side");
            }
            const auto after = value.combat_state(1);
            expect(after && after->handed_target == eawr::sim::invalid_entity_id
                && after->handed_hardpoint == tactical::no_hardpoint, name + "the handed target is dropped");
            const auto later = shots(300, 3);
            if (!still_enemy) expect(later > 0, name + "the gun fires at the remaining enemy");
            if (first_hash.empty()) first_hash = value.state_sha256();
            else expect(first_hash == value.state_sha256(), name + "1, 2, 4 and 8 workers end on the same state");
        }
    }
}

void test_hardpoint_orders_replay() {
    // An attack on a unit keeps opcode 3 and its bytes; an attack on a hardpoint is opcode 12. Both
    // round-trip, and a recording replays to the state the live session ended on, at every worker count.
    const tactical::PlayerCommand hull_command{{0, 1, 0}, {1}, tactical::AttackPayload{2}};
    const tactical::PlayerCommand hardpoint_command{{0, 1, 0}, {1}, tactical::AttackPayload{2, 1}};
    tactical::TacticalReplay replay;
    replay.setup = setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, capital_type, 2, at(300, 0))});
    replay.final_tick_count = 10;
    for (const tactical::PlayerCommand& land_command : {
            tactical::PlayerCommand{{0, 1, 0}, {1}, tactical::LandGarrisonPayload{2, 3}},
            tactical::PlayerCommand{{0, 1, 0}, {1}, tactical::LandUnloadPayload{2, false}},
            tactical::PlayerCommand{{0, 1, 0}, {1}, tactical::LandUnloadPayload{0, true}}}) {
        replay.commands = {land_command};
        const auto encoded = tactical::write_replay(replay);
        const auto parsed = encoded ? tactical::parse_replay(encoded.value())
            : eawr::core::Result<tactical::TacticalReplay>::failure({});
        expect(parsed && parsed.value().commands == std::vector<tactical::PlayerCommand>{land_command},
            "land garrison command round-trips");
    }
    replay.commands = {hull_command};
    const auto hull_bytes = tactical::write_replay(replay);
    replay.commands = {hardpoint_command};
    const auto hardpoint_bytes = tactical::write_replay(replay);
    expect(hull_bytes && hardpoint_bytes, "both replays write");
    if (!hull_bytes || !hardpoint_bytes) return;
    // The command table follows the setup: a hardpoint attack is 8 bytes longer, and its opcode is 12.
    expect(hardpoint_bytes.value().size() == hull_bytes.value().size() + 8, "opcode 12 adds a hardpoint index and a reserved word");
    const auto parsed_hull = tactical::parse_replay(hull_bytes.value());
    const auto parsed_hardpoint = tactical::parse_replay(hardpoint_bytes.value());
    expect(parsed_hull && parsed_hull.value().commands == std::vector<tactical::PlayerCommand>{hull_command},
        "a hull attack round-trips as opcode 3");
    expect(parsed_hardpoint && parsed_hardpoint.value().commands == std::vector<tactical::PlayerCommand>{hardpoint_command},
        "a hardpoint attack round-trips as opcode 12");
    // The hardpoint index is the u32 before the unit list (header 8 bytes, one unit 8 bytes) and the
    // reserved word after it; opcode 12 naming the hull is not a valid spelling of an attack on the unit.
    auto forged = hardpoint_bytes.value();
    std::fill(forged.end() - 24, forged.end() - 20, std::uint8_t{0xff});
    expect(!tactical::parse_replay(forged), "opcode 12 naming the hull is refused");
    // The target is the u64 before the index: zero is refused (docs/replay-format.md).
    auto no_target = hardpoint_bytes.value();
    std::fill(no_target.end() - 32, no_target.end() - 24, std::uint8_t{0});
    expect(!tactical::parse_replay(no_target), "opcode 12 without a target is refused");
    // The opcode byte sits 36 bytes from the end. 9 to 11 belong to the purchasing commands and are
    // not this parser's yet; 13 is past the last opcode.
    for (const std::uint8_t opcode : {std::uint8_t{9}, std::uint8_t{11}, std::uint8_t{13}}) {
        auto unknown = hardpoint_bytes.value();
        expect(unknown[unknown.size() - 36] == 12, "the fixture's opcode byte is where the test expects it");
        unknown[unknown.size() - 36] = opcode;
        expect(!tactical::parse_replay(unknown), "an opcode nothing handles is refused: " + std::to_string(opcode));
    }

    std::vector<std::string> finals;
    std::optional<tactical::TacticalReplay> recorded;
    for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
        auto value = hardpoint_session();
        expect(static_cast<bool>(value.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2, 1}})), "hardpoint attack is queued");
        expect(static_cast<bool>(value.submit({{80, 1, 1}, {2}, tactical::DamagePayload{units(100), 1}})), "damage is queued");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        for (int tick = 0; tick < 300; ++tick) {
            const auto stepped = value.step(executor);
            expect(static_cast<bool>(stepped), "worker step succeeds");
            if (!stepped) break;
        }
        finals.push_back(value.state_sha256());
        if (!recorded) recorded = value.record();
    }
    expect(std::all_of(finals.begin(), finals.end(), [&](const std::string& hash) { return hash == finals[0]; }),
        "hardpoint orders: 1, 2, 4 and 8 workers end on the same state");
    const auto bytes = tactical::write_replay(*recorded);
    expect(static_cast<bool>(bytes), "the recording writes");
    if (!bytes) return;
    const auto parsed = tactical::parse_replay(bytes.value());
    expect(parsed && parsed.value() == *recorded, "the recording round-trips");
    if (!parsed) return;
    auto replayed = tactical::TacticalSession::from_replay(
        parsed.value(), hardpoint_sensors(), hardpoint_durability(), {}, std::nullopt, hardpoint_table());
    expect(static_cast<bool>(replayed), "the recording replays");
    if (!replayed) return;
    static_cast<void>(run(replayed.value(), 300));
    expect(replayed.value().state_sha256() == finals[0], "the replay ends on the same state");
}


} // namespace combat_test_support
