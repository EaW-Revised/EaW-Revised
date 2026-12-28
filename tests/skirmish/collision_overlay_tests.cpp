// #12420: the collision and navmesh overlays draw what the simulation tests. Each drawn outline is checked against the query it
// stands for (a point just inside it collides, a point just outside does not), the grid against the path search itself, and
// building either overlay leaves the session's state as it was. No GPU.
#include "eawr/platform/collision_debug_overlay_build.hpp"
#include "eawr/sim/tactical/formation.hpp"
#include "eawr/sim/tactical/land_movement.hpp"
#include "eawr/sim/tactical/pathfind.hpp"
#include "eawr/sim/world.hpp"
#include "land_test_support.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace eawr;
using namespace sim::tactical;
using namespace land_test;
using Use = CollisionOverlayUse;
using Form = CollisionOverlayForm;
testing::Checker checks;
void expect(bool ok, const char* message) { checks.check(ok, message, std::cerr); }
template <class T> T take(core::Result<T> result) {
    if (!result) throw std::runtime_error(result.error().message);
    return std::move(result).value();
}
Fixed decimal(const std::string_view text) { return Fixed::from_decimal(text).value(); }
sim::math::Vec3 at3(const std::int64_t x, const std::int64_t y, const std::int64_t z) { return {whole(x), whole(y), whole(z)}; }
double real(const Fixed value) { return static_cast<double>(value.raw()) / static_cast<double>(Fixed::scale); }
Fixed fixed(const double value) { return Fixed::from_raw(static_cast<std::int64_t>(std::llround(value * static_cast<double>(Fixed::scale)))); }

std::vector<CollisionOverlayShape> shapes_of(const CollisionOverlayData& data, const sim::EntityId object, const Use use) {
    std::vector<CollisionOverlayShape> found;
    for (const auto& shape : data.shapes) if (shape.object == object && shape.use == use) found.push_back(shape);
    return found;
}
CollisionOverlayPoint centre_of(const CollisionOverlayShape& shape) {
    CollisionOverlayPoint sum;
    for (const auto& point : shape.points) sum = {sum.x + point.x, sum.y + point.y, sum.z + point.z};
    const auto count = static_cast<double>(shape.points.size());
    return {sum.x / count, sum.y / count, sum.z / count};
}
CollisionOverlayPoint scaled(const CollisionOverlayPoint& centre, const CollisionOverlayPoint& point, const double factor) {
    return {centre.x + (point.x - centre.x) * factor, centre.y + (point.y - centre.y) * factor, centre.z + (point.z - centre.z) * factor};
}

constexpr TypeId ship_type = 21, obstacle_type = 22;

// A long ship (41.8 across its heading, 17.8 along it, as the stock corvette) and an obstacle whose centre is off its position.
MotionTable space_motion() {
    MotionTable table{{whole(15), whole(300)}, {{ship_type, decimal("3.72"), decimal("0.06"), decimal("0.06"), decimal("1.5"), whole(2)}},
        std::nullopt, {}, {}};
    table.avoidance = AvoidanceRules{whole(24), decimal("0.2"), whole(100), decimal("0.8"), whole(15), decimal("0.66"), decimal("1.2"),
        decimal("0.25"), decimal("1.7"), decimal("0.5"), decimal("0.5"), 3500, 6, 90, 45, whole(50)};
    Footprint ship{ship_type, SpaceLayer::corvette, decimal("17.755"), decimal("41.822"), decimal("41.822"), false};
    Footprint obstacle{obstacle_type, SpaceLayer::static_object, Fixed{}, Fixed{}, whole(200), true};
    obstacle.obstacle_offset = at(50, 0);
    table.footprints = {ship, obstacle};
    return table;
}

CollisionMesh plate(const std::int64_t low, const std::int64_t high, const std::uint32_t hardpoint) {
    return collision_mesh({{at3(low, low, low), at3(high, low, low), at3(high, high, high)}, {at3(low, low, low), at3(high, high, high),
        at3(low, high, high)}}, hardpoint, hardpoint, false);
}

TacticalSession space_session(MotionTable motion = space_motion()) {
    TacticalSetup setup;
    setup.seed = 5;
    setup.content_identity.fill(0x21);
    setup.players = {{1, 1, 1, player_flag_commandable}};
    setup.units = {{1, ship_type, 1, at3(1000, -400, -20), yaw_rotation(whole(30)).value(), {}},
        {2, obstacle_type, 1, at3(-3000, 0, 40), yaw_rotation(whole(90)).value(), {}}};
    DurabilityTable health;
    health.rules = {decimal("0.2"), decimal("0.4"), decimal("0.33")};
    DurabilityProfile hull;
    hull.type_id = ship_type; hull.max_hull = whole(100);
    hull.hardpoints = {{HardpointRole::other, true, whole(50)}};
    health.profiles = {hull};
    CombatTable combat;
    CombatProfile ship;
    ship.type_id = ship_type;
    ship.collision = CollisionBox{at3(-10, -40, -5), at3(12, 44, 8)};
    ship.mesh_bounds = CollisionBox{at3(-11, -41, -6), at3(13, 45, 9)};
    ship.meshes = {plate(-9, 11, no_hardpoint), plate(2, 6, 0)};
    CombatProfile obstacle;
    obstacle.type_id = obstacle_type;
    obstacle.collision = CollisionBox{at3(-150, -90, -30), at3(150, 90, 60)};
    combat.profiles = {ship, obstacle};
    return take(TacticalSession::create(setup, {}, health, motion, std::nullopt, combat));
}

// A point against a stationary cross section. The moving segment itself is checked separately below.
bool path_hit(const TrackedLeaf& leaf, const CollisionOverlayPoint& point) {
    const std::vector<TrackedLeaf> leaves{leaf};
    LinearQuery query;
    query.start = query.end = {fixed(point.x), fixed(point.y)};
    query.facing = {whole(1), Fixed{}};
    if (leaf.entity == 2) return take(find_static_collision(leaves, query)) != 0;
    TrackingLayerView layer;
    layer.windows.push_back(leaves);
    return take(find_linear_collision(layer, 90, query)) != 0;
}

void check_route(const CollisionOverlayData& data, const TrackedLeaf& reference, const char* message) {
    const auto object = reference.entity;
    const auto routes = shapes_of(data, object, Use::route);
    bool same = routes.size() == 1 && routes[0].form == Form::outline && routes[0].points.size() >= 24;
    if (same) {
        const auto centre = centre_of(routes[0]);
        for (const auto& point : routes[0].points)
            same = same && path_hit(reference, scaled(centre, point, 0.99)) && !path_hit(reference, scaled(centre, point, 1.01));
    }
    expect(same, message);
}

// Every corner of a hull box, just inside and just outside, through the projectile's own box test.
void check_hull(const TacticalSession& session, const CollisionOverlayShape& shape, const CollisionBox& box, const sim::EntityId object,
    const char* message) {
    const auto instances = session.snapshot()->instances();
    const auto instance = std::find_if(instances.begin(), instances.end(), [&](const auto& row) { return row.entity_id == object; });
    bool same = shape.form == Form::box && shape.points.size() == 8 && instance != instances.end();
    if (same) {
        const auto centre = centre_of(shape);
        const auto meets = [&](const CollisionOverlayPoint& from, const CollisionOverlayPoint& to) {
            return take(segment_enters_box(box, instance->fixed_transform, {fixed(from.x), fixed(from.y), fixed(from.z)},
                {fixed(to.x), fixed(to.y), fixed(to.z)})).has_value();
        };
        for (const auto& corner : shape.points)
            same = same && meets(scaled(centre, corner, 1.2), scaled(centre, corner, 0.98))
                && !meets(scaled(centre, corner, 1.2), scaled(centre, corner, 1.02));
    }
    expect(same, message);
}

void space_shapes() {
    auto session = space_session();
    const auto before = session.state_sha256();
    const auto data = build_collision_overlay(session);
    expect(session.state_sha256() == before, "space: building the overlay changes no state");
    expect(!data.shapes.empty() && data.tick == session.completed_tick(), "space: the overlay names its tick");

    for (const auto& unit : session.snapshot()->instances()) {
        const auto state = session.unit_state(unit.entity_id).value();
        const Prediction still{state.position, take(yaw_degrees(state.rotation))};
        const auto leaf = take(tracking_leaf(unit.entity_id, *session.motion().footprint(unit.type_id), still, still));
        check_route(data, leaf, "space: the stationary outline matches the path finder's hit test");
    }
    const auto obstacle = shapes_of(data, 2, Use::route);
    // The offset (50, 0) turned by the obstacle's 90 degrees.
    const auto middle = obstacle.empty() ? CollisionOverlayPoint{} : centre_of(obstacle[0]);
    expect(std::abs(middle.x + 3000.0) < 0.1 && std::abs(middle.y - 50.0) < 0.1 && middle.z == 40.0,
        "space: the obstacle's centre offset turns with it");
    expect(!obstacle.empty() && obstacle[0].structure && !shapes_of(data, 1, Use::route)[0].structure,
        "space: an obstacle is a structure, a ship is not");
    const auto extents = shapes_of(data, 1, Use::extents);
    bool authored = extents.size() == 1 && extents[0].points.size() == 4;
    if (authored) {
        const auto side = [&](const std::size_t a, const std::size_t b) {
            return std::hypot(extents[0].points[a].x - extents[0].points[b].x, extents[0].points[a].y - extents[0].points[b].y);
        };
        authored = std::abs(side(0, 1) - 2 * 17.755) < 0.01 && std::abs(side(1, 2) - 2 * 41.822) < 0.01;
    }
    expect(authored, "space: the dimmed rectangle has the authored half extents, X along the heading and Y across it");

    // FM-04: the slot test is a square query of the occupation radius; the drawn circle has that radius.
    const auto motion = space_motion();
    const auto radius = real(take(occupation_radius(motion.footprints[0], motion.profiles[0].max_speed, motion.profiles[0].rate_of_turn, *motion.avoidance)));
    const auto parking = shapes_of(data, 1, Use::parking);
    bool circle = parking.size() == 1;
    if (circle) for (const auto& point : parking[0].points)
        circle = circle && std::abs(std::hypot(point.x - 1000.0, point.y + 400.0) - radius) < 0.01;
    expect(circle && shapes_of(data, 2, Use::parking).empty(), "space: the parking circle is the planner's slot radius; an obstacle has none");

    const auto hull = shapes_of(data, 1, Use::hull);
    expect(hull.size() == 1, "space: one hull box per ship");
    if (hull.size() == 1) check_hull(session, hull[0], *session.combat().find(ship_type)->mesh_bounds, 1,
        "space: a meshed ship's hull is the box that gates its mesh test, turned with it");
    const auto solid = shapes_of(data, 2, Use::hull);
    if (solid.size() == 1) check_hull(session, solid[0], *session.combat().find(obstacle_type)->collision, 2,
        "space: a type without meshes shows the box its shots test");
    const auto points = shapes_of(data, 1, Use::hardpoint);
    expect(points.size() == 1, "space: a hardpoint with its own collision mesh has its own box, the hull mesh has none");
    if (points.size() == 1) {
        const auto& root = session.combat().find(ship_type)->meshes[1].nodes[0];
        check_hull(session, points[0], {root.min, root.max}, 1, "space: the hardpoint box is its mesh's bounds");
    }

    // The three switches are independent.
    const auto only = [&](const CollisionOverlayFilter filter) { return build_collision_overlay(session, filter); };
    const auto uses = [](const CollisionOverlayData& drawn, const std::vector<Use>& allowed) {
        return !drawn.shapes.empty() && std::all_of(drawn.shapes.begin(), drawn.shapes.end(), [&](const auto& shape) {
            return std::find(allowed.begin(), allowed.end(), shape.use) != allowed.end(); });
    };
    expect(uses(only({true, false, false}), {Use::hull, Use::hardpoint, Use::grown}), "hull alone draws the hull shapes");
    expect(uses(only({false, true, false}), {Use::route, Use::extents, Use::blocked}), "route alone draws the route shapes");
    expect(uses(only({false, false, true}), {Use::parking}), "parking alone draws the parking circles");
    expect(only({false, false, false}).shapes.empty(), "no switch draws nothing");
    expect(next_collision_overlay(session, {}, session.completed_tick()) == nullptr && next_collision_overlay(session, {}, std::nullopt),
        "a drawn tick is not built again");
}

// AV-03: build the reference segment from the submission and the plan alone, independently of tracked_footprints.
void check_window(const CollisionOverlayData& data, const TrackedLeaf& segment, const std::uint64_t anchor,
    const sim::math::Vec3& position) {
    const double fraction = static_cast<double>(data.tick - anchor) / 90.0;
    const double x = std::lerp(real(segment.start.x), real(segment.end.x), fraction);
    const double y = std::lerp(real(segment.start.y), real(segment.end.y), fraction);
    const auto route = shapes_of(data, 1, Use::route);
    if (route.size() != 1 || route[0].points.empty()) {
        expect(false, "space: one route curve for the tracked ship");
        return;
    }
    const auto centre = centre_of(route[0]);
    const auto tip = route[0].points.front();
    expect(std::hypot(centre.x - x, centre.y - y) < 0.001
        && std::abs(tip.x - x - real(segment.x_extent) * real(segment.facing.x)) < 0.001
        && std::abs(tip.y - y - real(segment.x_extent) * real(segment.facing.y)) < 0.001,
        "space: the curve uses the interpolated centre and heading of the retained window");
    // Along the segment axis the endpoint reaches agree. Probe the actual moving leaf at this frame.
    if (data.tick == 31) {
        const TrackingLayerView layer{anchor, {{segment}}};
        const auto hit = [&](const double factor) {
            const auto point = scaled(centre, tip, factor);
            LinearQuery query;
            query.start = query.end = {fixed(point.x), fixed(point.y)};
            query.start_frame = query.end_frame = whole(31);
            query.facing = {whole(1), Fixed{}};
            return take(find_linear_collision(layer, 90, query)) != 0;
        };
        expect(hit(0.99) && !hit(1.01), "space: the moving leaf hits at the drawn axial reach at frame 31");
    }
    auto section = segment;
    section.start = section.end = {fixed(x), fixed(y)};
    check_route(data, section, "space: the route cross section matches the independently anchored footprint");
    const auto parking = shapes_of(data, 1, Use::parking);
    const auto parked = parking.size() == 1 ? centre_of(parking[0]) : CollisionOverlayPoint{};
    expect(std::hypot(parked.x - real(position.x), parked.y - real(position.y)) < 0.001,
        "space: the parking circle stays on the actual ship during a turn");
}

// A moving, banking ship: the shapes follow it, and drawing every tick leaves every state hash as in a run without drawing.
void space_motion_and_hashes() {
    const auto fly = [](const bool draw) {
        auto session = space_session();
        std::vector<std::string> hashes;
        expect(static_cast<bool>(session.submit({{0, 1, 0}, {1}, MovePayload{at3(1500, 1500, -20)}})), "space: the move order submits");
        const sim::InlineExecutor serial;
        for (int tick = 0; tick < 120; ++tick) {
            hashes.push_back(take(session.step(serial)).state_sha256);
            if (!draw) continue;
            const auto data = build_collision_overlay(session);
            if (tick % 30 != 0 && tick != 119) continue;
            // The order at tick zero rebuilds the layer at frame 1. No further submission occurs.
            const auto plan = session.motion_state(1).value();
            const auto anchor = tick < 90 ? 1U : 91U;
            const auto sample = [&](const std::uint64_t frame) {
                return take(predict(plan, frame, plan.start_position, plan.start_yaw));
            };
            const auto leaf = take(tracking_leaf(1, *session.motion().footprint(ship_type), sample(anchor), sample(anchor + 90)));
            const auto position = session.unit_state(1)->position;
            check_window(data, leaf, anchor, position);
            if (tick == 30) {
                const auto shifted = take(tracking_leaf(1, *session.motion().footprint(ship_type), sample(31), sample(121)));
                expect(leaf.facing != shifted.facing,
                    "space: restarting this turning window at frame 31 would give a different chord");
            }
            const auto hull = shapes_of(data, 1, Use::hull);
            expect(hull.size() == 1, "space: a moving ship keeps its hull box");
            if (hull.size() == 1) check_hull(session, hull[0], *session.combat().find(ship_type)->mesh_bounds, 1,
                "space: the hull box follows the ship's yaw and bank");
        }
        const auto moved = session.unit_state(1);
        expect(moved && moved->position != at3(1000, -400, -20), "space: the ordered ship moves");
        return hashes;
    };
    expect(fly(true) == fly(false), "space: a drawn battle hashes like an undrawn one");
}

// PC-09: the ship is still waiting, but the far end of the window already follows the published plan.
// Compare the pre-landing picture to the actual plan once it lands.
void space_published_plan() {
    auto motion = space_motion();
    motion.avoidance->search_budget = 1;
    auto session = space_session(motion);
    const sim::InlineExecutor serial;
    const auto start = session.unit_state(1).value();
    expect(static_cast<bool>(session.submit({{0, 1, 0}, {1}, MovePayload{at3(1500, 1500, -20)}})), "space: sliced move submits");
    take(session.step(serial));
    take(session.step(serial));
    expect(session.sliced_searches().searches == 1 && session.motion_state(1)->kind == MotionKind::none,
        "space: the ship is still waiting for its sliced move");
    const auto before = session.state_sha256();
    const auto waiting = build_collision_overlay(session);
    expect(session.state_sha256() == before, "space: reading a published plan leaves the search alone");
    while (session.completed_tick() < 5) take(session.step(serial));
    const auto plan = session.motion_state(1).value();
    const auto yaw = take(yaw_degrees(start.rotation));
    const auto to = take(predict(plan, 91, start.position, yaw));
    const auto segment = take(tracking_leaf(1, motion.footprints[0], {start.position, yaw}, to));
    expect(plan.start_tick == 5 && segment.start != segment.end, "space: the new plan lands inside the original window");
    check_window(waiting, segment, 1, start.position);
}

const auto dt = Fixed::from_ratio(1, 30).value();

LandMovement::Checkpoint one_vehicle(const sim::math::Vec2 start, const sim::math::Vec2 goal) {
    LandMovement::Checkpoint saved;
    saved.contact_settings = {100000, 5, whole(2), whole(120)};
    LandMovingSquad squad;
    squad.object = 1000; squad.collision_class = units::LandCollisionGroup::vehicle;
    squad.position = start; squad.maximum_speed = whole(20); squad.formation_length = whole(8);
    squad.path = {LandPathStatus::found, {start, goal}, distance(start, goal)};
    squad.next_node = 1; squad.order = LandMoveOrder::following;
    saved.squads.push_back(squad);
    LandMovingMember member;
    member.object = 1; member.squad = 0; member.position = start;
    member.profile = {whole(20), whole(45), whole(60), whole(1), whole(6), false, units::LandCollisionGroup::none};
    member.mask = walker; member.hard_x = whole(4); member.hard_y = whole(3);
    saved.members.push_back(member);
    return saved;
}

// The swept pair guard holds a vehicle where its drawn disc meets the build pad's drawn disc.
void land_bodies() {
    auto field = make_field(std::vector<std::string>(9, std::string(21, '.')));
    LandPadBody pad;
    pad.object = 5000; pad.position = at(200, 80); pad.half_x = whole(10); pad.half_y = whole(10);
    auto movement = LandMovement::from_checkpoint(one_vehicle(at(60, 80), at(380, 80)), std::vector{pad}).value();
    const auto saved = movement.checkpoint();
    auto classless = saved;
    classless.squads.front().collision_class = units::LandCollisionGroup::none;
    const auto terrain = LandMovement::from_checkpoint(classless, std::vector{pad}).value();
    const auto contacts = terrain.body_shapes();
    expect(terrain.body_count() == 1 && contacts.size() == 1 && contacts.front().object == pad.object,
        "land: a classless formation owns terrain contacts but only the pad has a collision shape");
    const auto shapes = movement.body_shapes();
    expect(movement.checkpoint() == saved, "land: reading the bodies changes no movement state");
    expect(shapes.size() == 2 && movement.body_count() == 2 && shapes[0].object == 1000 && shapes[0].container && !shapes[0].pad
            && shapes[1].object == 5000 && shapes[1].pad, "land: one body for the squad's container and one for the pad");
    if (shapes.size() != 2) return;
    expect(shapes[0].half_x == whole(4) && shapes[0].half_y == whole(3) && shapes[0].radius == whole(5),
        "land: the container's box is its member's hard box and its disc the diagonal");
    const sim::InlineExecutor serial;
    for (int tick = 0; tick < 600; ++tick) expect(static_cast<bool>(movement.step(field.occupancy, serial, dt)), "land: step");
    const double gap = 200.0 - real(movement.squads()[0].position.x), sum = real(shapes[0].radius) + real(shapes[1].radius);
    expect(gap >= sum - 0.001 && gap < sum + 1.0, "land: the vehicle stops where the two drawn discs touch");
}

// The grid overlay against the search: a cell is open exactly when a path may end on it.
void land_grid() {
    auto field = make_field({"................", "................", "....##..........", "....##....~~~...", "..........~~~...",
        "................", "...iii..........", "...iii..........", "................", "................"});
    LandOccupation building;
    building.object = 77; building.primary_passability = wall;
    for (const std::uint32_t row : {6U, 7U}) for (const std::uint32_t column : {10U, 11U}) building.primary_cells.push_back(row * field.columns + column);
    const sim::InlineExecutor serial;
    expect(static_cast<bool>(field.occupancy.commit({building}, serial)), "land: the building joins the grid");
    const auto matches = [&](const std::string_view layer, const Fixed radius) {
        const auto mask = field.terrain->movement_mask(layer).value();
        const auto data = build_land_nav_overlay(field.occupancy, mask, radius);
        bool same = data.cells.size() == std::size_t{field.columns} * field.rows && data.spacing == 20.0;
        for (std::uint32_t cell = 0; same && cell < data.cells.size(); ++cell) {
            // A path that ends in its own start cell is never refused, so that cell is asked for from another one.
            const bool home = cell == 4 * field.columns + 2;
            LandPathRequest query = request(*field.terrain, home ? 0 : 2, home ? 0 : 4, cell % field.columns, cell / field.columns, layer);
            query.radius = radius;
            const bool closed = plan(field, query).status == LandPathStatus::destination_blocked;
            same = closed == (data.cells[cell] != LandNavCell::open);
        }
        return same;
    };
    bool every = true;
    for (const auto& mask : field.terrain->movement_masks()) for (const std::int64_t radius : {0, 15, 35})
        every = every && matches(mask.name, whole(radius));
    expect(every, "land: a cell is open exactly where the path search accepts a destination, for each layer and radius");

    const auto cell = [&](const LandNavOverlayData& data, const std::uint32_t column, const std::uint32_t row) {
        return data.cells[std::size_t{row} * data.columns + column];
    };
    const auto walkers = build_land_nav_overlay(field.occupancy, walker, Fixed{});
    const auto hovers = build_land_nav_overlay(field.occupancy, hover, Fixed{});
    const auto soldiers = build_land_nav_overlay(field.occupancy, infantry, Fixed{});
    expect(cell(walkers, 11, 3) == LandNavCell::terrain && cell(hovers, 11, 3) == LandNavCell::open, "land: water is closed for walkers only");
    expect(cell(walkers, 4, 6) == LandNavCell::terrain && cell(soldiers, 4, 6) == LandNavCell::open, "land: rough ground is open for infantry only");
    expect(cell(walkers, 10, 6) == LandNavCell::object && cell(walkers, 4, 2) == LandNavCell::terrain, "land: a building and the map close cells apart");
    expect(cell(build_land_nav_overlay(field.occupancy, walker, whole(15)), 9, 6) == LandNavCell::tight, "land: beside the building a wide mover does not fit");

    // Live data: the building falls, the grid's revision moves and its cells open.
    expect(static_cast<bool>(field.occupancy.commit({}, serial)), "land: the building leaves the grid");
    const auto cleared = build_land_nav_overlay(field.occupancy, walker, Fixed{});
    expect(cleared.revision != walkers.revision && cell(cleared, 10, 6) == LandNavCell::open, "land: a fallen building opens its cells");
}

// A generic member seven units east of the container. Their soft radii do not change as the member turns.
void generic_contact(TacticalSetup setup, TacticalContent content) {
    auto generic = content.land.companies.front();
    generic.type = 14;
    generic.company.id = "synthetic-generic";
    generic.company.team_locomotor = "TEAM_LOCOMOTOR";
    generic.members.front().hard_x = whole(9);
    generic.members.front().hard_y = whole(2);
    content.land.companies.push_back(generic);
    setup.units.push_back({3, generic.type, 1, at3(207, 200, 0), sim::math::identity_quat(), {}});
    const sim::InlineExecutor serial;
    for (const bool turned : {false, true}) {
        setup.units.back().rotation = take(yaw_rotation(whole(turned ? 90 : 0)));
        auto session = take(TacticalSession::create(setup, content));
        take(session.step(serial)); // publish member occupancy for discovery
        take(session.step(serial));
        const auto& movement = *session.land_movement();
        testing::require(movement.members().size() == 2 && movement.squads().size() == 2 && movement.squads()[1].generic_team,
            "a generic team stands beside the container");
        const auto id = movement.members().back().object;
        const auto data = build_collision_overlay(session, {false, true, false});
        const auto boxes = shapes_of(data, id, Use::extents);
        const auto corners = turned
            ? std::array{at(205, 209), at(205, 191), at(209, 191), at(209, 209)}
            : std::array{at(216, 202), at(198, 202), at(198, 198), at(216, 198)};
        bool matches = boxes.size() == 1 && boxes[0].points.size() == 4;
        for (std::size_t i = 0; matches && i < corners.size(); ++i)
            matches = std::hypot(boxes[0].points[i].x - real(corners[i].x), boxes[0].points[i].y - real(corners[i].y)) < 0.001;
        expect(matches && shapes_of(data, id, Use::route).size() == 1 && shapes_of(data, 1, Use::extents).size() == 1,
            "land: the generic member has its own rotated hard box and disc beside the container box");
        const auto contact = std::ranges::any_of(movement.contacts(), [&](const auto& row) {
            return row.first == 1 && row.second == id && row.kind == LandContactKind::stopped_stopped;
        });
        expect(contact == !turned, "land: turning the generic member a quarter turn separates the idle contact boxes");
    }
}

// A land battle: a squad, and a headquarters that closes cells and has a hull.
void land_session() {
    auto field = make_field(std::vector<std::string>(40, std::string(40, '.')));
    constexpr TypeId company_type = 11, member_type = 12, building_type = 13;
    TacticalContent content;
    content.domain = BattleDomain::land; content.land_terrain = field.terrain;
    content.land.clear_bit = clear;
    content.land.contacts = {4096, 1, Fixed::from_ratio(1, 3).value(), whole(1)};
    LandCompanyBinding binding;
    binding.type = company_type; binding.company.id = "synthetic-company";
    binding.company.team_max_speed = whole(60); binding.company.max_squad_size = 1;
    binding.company.team_collision_class = units::LandCollisionGroup::infantry;
    binding.effective_team_max_speed = whole(60);
    binding.formation_spacing = Fixed::from_ratio(1, 5).value();
    units::LandCompanyMember member;
    member.type = "synthetic-member"; member.kind = units::LandObjectKind::infantry;
    member.create_team = true; member.movement_class = "infantry"; member.max_speed = whole(80);
    member.locomotor = "synthetic-walking";
    binding.company.members.push_back(member);
    binding.members.push_back({member_type, {whole(80), whole(120), whole(150), whole(2), whole(3), false,
        units::LandCollisionGroup::infantry}, 0, {}, {}, {}});
    content.land.companies.push_back(std::move(binding));
    content.land.static_objects = {building_type};
    LandOccupation footprint;
    footprint.object = 2; footprint.primary_passability = wall;
    for (const std::uint32_t row : {20U, 21U}) for (const std::uint32_t column : {20U, 21U}) footprint.primary_cells.push_back(row * field.columns + column);
    content.land.occupations.push_back(footprint);
    CombatProfile building;
    building.type_id = building_type;
    building.collision = CollisionBox{at3(-20, -15, 0), at3(20, 15, 30)};
    content.combat.profiles = {building};
    TacticalSetup setup;
    setup.domain = BattleDomain::land; setup.seed = 49; setup.content_identity[0] = 7;
    setup.players = {{1, 1, 1, player_flag_commandable}, {2, 2, 2, player_flag_commandable}};
    setup.units = {{1, company_type, 1, at3(200, 200, 0), sim::math::identity_quat(), {}},
        {2, building_type, 1, at3(410, 410, 0), yaw_rotation(whole(40)).value(), {}}};
    generic_contact(setup, content);

    // One squad whose two members differ in both radius and movement mask.
    auto& company = content.land.companies.front();
    company.company.max_squad_size = 2;
    company.formation_spacing = whole(1);
    member.type = "synthetic-wide";
    member.movement_class = "walker";
    company.company.members.push_back(member);
    constexpr TypeId wide_type = 15;
    auto wide = company.members.front();
    wide.type = wide_type;
    wide.locomotion.radius = whole(15);
    company.members.push_back(wide);
    DurabilityProfile health;
    health.type_id = wide_type;
    health.max_hull = whole(10);
    content.durability.profiles.push_back(health);
    auto session = take(TacticalSession::create(setup, content));
    const sim::InlineExecutor serial;
    for (int tick = 0; tick < 3; ++tick) take(session.step(serial));

    const auto before = session.state_sha256();
    const auto data = build_collision_overlay(session);
    const auto* movement = session.land_movement();
    testing::require(movement->members().size() == 2 && movement->squads().size() == 1, "two members share a squad");
    const auto squad = movement->squads()[0].object;
    const auto layer = land_nav_layer(session, squad);
    const auto grid = next_land_nav_overlay(session, layer.value_or(LandNavLayer{}), std::nullopt);
    expect(session.state_sha256() == before, "land: building both overlays changes no state");

    const auto bodies = movement->body_shapes();
    const auto disc = shapes_of(data, squad, Use::route);
    bool round = bodies.size() == 1 && disc.size() == 1 && !disc[0].structure;
    if (round) for (const auto& point : disc[0].points)
        round = round && std::abs(std::hypot(point.x - real(bodies[0].position.x), point.y - real(bodies[0].position.y)) - real(bodies[0].radius)) < 0.01;
    expect(round, "land: the squad's route shape is its contact disc");
    const auto closed = shapes_of(data, 2, Use::blocked);
    expect(closed.size() == 1 && closed[0].structure && closed[0].cells == footprint.primary_cells, "land: the building shows the cells it closes");
    const auto hull = shapes_of(data, 2, Use::hull);
    expect(hull.size() == 1 && hull[0].structure, "land: the building has a hull box");
    if (hull.size() == 1) check_hull(session, hull[0], *content.combat.profiles[0].collision, 2, "land: the building's hull is the box its shots test");
    expect(std::none_of(data.shapes.begin(), data.shapes.end(), [](const auto& shape) { return shape.use == Use::parking; }),
        "land: there is no parking circle");
    expect(layer == LandNavLayer{walker, whole(15)} && land_nav_layer(session, movement->members()[0].object) == layer
            && !land_nav_layer(session, 2), "land: a squad and its member name the class and radius its searches use, a building none");
    expect(grid && grid->cells[20U * field.columns + 20U] == LandNavCell::object
            && layer && next_land_nav_overlay(session, *layer, grid->revision) == nullptr, "land: the live grid holds the building and is not rebuilt unchanged");

    const auto survivor = movement->members()[0].object, casualty = movement->members()[1].object;
    expect(static_cast<bool>(session.submit({{session.completed_tick(), 1, 0}, {casualty}, DamagePayload{whole(10)}})),
        "land: damage the wide member");
    take(session.step(serial));
    testing::require(!session.unit_state(casualty) && session.land_movement()->members().size() == 1, "only the narrow member remains");
    const auto selected = land_nav_layer(session, survivor);
    expect(selected == layer && land_nav_layer(session, squad) == layer && !land_nav_layer(session, casualty),
        "land: both selection routes retain the original mask and radius after the casualty");
    // `navmesh` follows the selection: its last object with a class counts, and without one the last answer stays.
    std::optional<LandNavLayer> followed;
    follow_land_nav_layer(session, {}, followed);
    follow_land_nav_layer(session, std::vector<sim::EntityId>{2}, followed);
    expect(!followed, "land: no selection, or only a building, names no class");
    follow_land_nav_layer(session, std::vector<sim::EntityId>{squad, 2}, followed);
    expect(followed == layer, "land: a building selected after the squad leaves the squad's class");
    const LandNavLayer other{infantry, whole(3)};
    followed = other;
    follow_land_nav_layer(session, {}, followed);
    follow_land_nav_layer(session, std::vector<sim::EntityId>{casualty, 2}, followed);
    expect(followed == other, "land: a cleared selection, a building or a dead unit keeps the last class");
    follow_land_nav_layer(session, std::vector<sim::EntityId>{casualty, squad}, followed);
    expect(followed == layer, "land: the next unit replaces it");
    const auto adjacent = 20U * field.columns + 19U;
    const auto after = next_land_nav_overlay(session, selected.value(), std::nullopt);
    const auto narrow = build_land_nav_overlay(*session.land_occupancy(), infantry, whole(3));
    expect(after && after->cells[adjacent] == LandNavCell::tight && narrow.cells[adjacent] == LandNavCell::open,
        "land: the retained radius still meets the wall where the surviving member alone would fit");

    expect(static_cast<bool>(session.submit({{session.completed_tick(), 1, 1}, {squad}, MovePayload{at3(380, 400, 0)}})),
        "land: submit a single-squad move beside the wall");
    const auto step = take(session.step(serial));
    const auto* search = session.land_path_request(squad);
    LandPathArena arena;
    expect(search && search->end == centre(19, 20)
        && LandPathBackend::plan(*session.land_occupancy(), arena, *search).status == LandPathStatus::destination_blocked
        && std::ranges::any_of(step.diagnostics, [](const auto& d) { return d.message == "land move path search ended without a route"; }),
        "land: the following single-squad search rejects that same destination");
}
} // namespace

int main() {
    try {
        space_shapes();
        space_motion_and_hashes();
        space_published_plan();
        land_bodies();
        land_grid();
        land_session();
    } catch (const std::exception& error) {
        expect(false, error.what());
    }
    return checks.finish();
}
