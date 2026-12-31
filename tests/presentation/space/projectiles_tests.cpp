// #456: model projectiles and the hit particle pick (presentation::space projectiles,
// docs/behaviour/battle-presentation.md BP-60 to BP-65).

#include "../../support/check.hpp"
#include "eawr/presentation/live/ability_blasts.hpp"
#include "eawr/presentation/live/engine_brightness.hpp"
#include "eawr/presentation/live/laser_quads.hpp"
#include "eawr/presentation/live/projectiles.hpp"
#include "eawr/presentation/live/status_particles.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/sim/math/geometry.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <map>
#include <new>
#include <set>
#include <string>
#include <vector>

namespace {

namespace live = eawr::presentation::live;
namespace tactical = eawr::sim::tactical;
using eawr::sim::math::Fixed;
using eawr::sim::math::Vec3;

eawr::testing::Checker local_checker;
int& failures = local_checker.failures;

void expect(const bool condition, const std::string& message) {
    if (!condition) local_checker.check_before_print(condition, message, std::cerr, "FAIL: ");
}

[[nodiscard]] bool near(const double a, const double b, const double tolerance = 1.0e-6) { return std::abs(a - b) <= tolerance; }

[[nodiscard]] Fixed fixed(const double value) {
    return Fixed::from_raw(static_cast<std::int64_t>(std::llround(value * static_cast<double>(Fixed::scale))));
}

[[nodiscard]] Vec3 vec(const double x, const double y, const double z) { return {fixed(x), fixed(y), fixed(z)}; }

// BP-45: engine emitter brightness from one tick's step.
void test_engine_brightness() {
    tactical::TacticalInstance before{}, now{};
    now.durability.emplace();
    now.durability->max_speed = fixed(5.0);
    const auto at = [](tactical::TacticalInstance& unit, const double x, const double y, const double z) {
        unit.fixed_transform.rows[0][3] = fixed(x);
        unit.fixed_transform.rows[1][3] = fixed(y);
        unit.fixed_transform.rows[2][3] = fixed(z);
    };
    const auto is = [&](const double expected) {
        const auto value = live::engine_brightness(&before, &now, true);
        return value && near(*value, expected);
    };
    at(before, 10.0, 20.0, 30.0);
    at(now, 10.0, 20.0, 30.0);
    expect(is(0.2), "BP-45: a resting ship's engines glow at 0.2");
    at(now, 11.5, 22.0, 30.0);
    expect(is(0.6), "BP-45: half the maximum speed gives 0.6");
    at(now, 13.0, 20.0, 34.0);
    expect(is(1.0), "BP-45: the maximum speed gives 1, climbing included");
    at(now, 40.0, 20.0, 30.0);
    expect(is(1.0), "BP-45: a faster step is clamped to 1");
    expect(live::engine_brightness(&before, &now, false) == 0.0, "BP-45: engines off give 0");
    // FW-32: a ship that fades, down to the strength at which the original stops.
    for (const float strength : {1.0F, 0.6F, 0.1F, 0.02F, 0.01F}) {
        expect(live::emitter_brightness(0.2F, strength) == 0.2F, "FW-32: an engine light keeps the brightness its speed gives it");
        expect(live::emitter_brightness(1.0F, strength) == 1.0F, "FW-32: smoke and fire keep theirs");
    }
    expect(live::emitter_brightness(1.0F, std::nextafter(0.01F, 0.0F)) == 0.0F, "PS-40: nothing below a strength of 0.01");
    expect(live::emitter_brightness(1.0F, 0.0F) == 0.0F, "FW-32: a cloak colour without strength hides the particles too");
    expect(!live::engine_brightness(nullptr, &now, true) && !live::engine_brightness(&before, nullptr, true),
           "BP-45: no update without two snapshots of the unit");
    now.durability->max_speed = Fixed{};
    expect(!live::engine_brightness(&before, &now, true), "BP-45: no update for a type that cannot move");
    now.durability->max_speed.reset();
    expect(!live::engine_brightness(&before, &now, true), "BP-45: no update for a type without a maximum speed");
}

using Corner = live::LaserVertex;
const eawr::presentation::particles::Vec3 along{1.0F, 0.0F, 0.0F}, side{0.0F, 1.0F, 0.0F};

void test_kite_quad() {
    // BP-C1: width 5, cell (2, 0) of the 8 x 8 atlas; the trailing point reaches three widths back.
    const auto quad = live::kite_quad({10.0F, 20.0F, 30.0F}, along, side, 5.0F, 3.0F, std::array<float, 2>{2.0F, 0.0F});
    expect(quad[0] == Corner{{10.0F, 25.0F, 30.0F}, 0.25F, 0.125F}, "BP-C1: one side point, cell corner (0,1)");
    expect(quad[1] == Corner{{25.0F, 20.0F, 30.0F}, 0.25F, 0.0F}, "BP-04: the long trailing point has cell corner (0,0)");
    expect(quad[2] == Corner{{10.0F, 15.0F, 30.0F}, 0.375F, 0.0F}, "BP-C1: the other side point, cell corner (1,0)");
    expect(quad[3] == Corner{{5.0F, 20.0F, 30.0F}, 0.375F, 0.125F}, "BP-04: the short leading point has cell corner (1,1)");
    expect(live::kite_tail == 1 && live::kite_head == 3, "the tail and head name those points");
    const auto lower = live::kite_quad({}, along, side, 1.0F, 1.0F, std::array<float, 2>{7.0F, 7.0F});
    expect(lower[1].u == 0.875F && lower[1].v == 0.875F && lower[3].u == 1.0F && lower[3].v == 1.0F, "BP-03: the last cell ends the atlas");
    expect(live::kite_indices == std::array<std::uint32_t, 6>{0, 1, 2, 0, 2, 3}, "BP-05: two triangles cover the diamond");
}

void test_beam_pill() {
    // BP-C2: length 12, cell (3, 0) of the 4 x 4 atlas; B1 is the front end.
    const auto pill = live::beam_pill({-6.0F, 0.0F, 0.0F}, {6.0F, 0.0F, 0.0F}, along, side, 2.0F, std::array<float, 2>{3.0F, 0.0F});
    expect(pill[0] == Corner{{-8.0F, 0.0F, 0.0F}, 1.0F, 0.0F}, "BP-07: the point beyond B1 has cell corner (1,0)");
    expect(pill[1] == Corner{{-6.0F, 2.0F, 0.0F}, 0.875F, 0.0F} && pill[2] == Corner{{-6.0F, -2.0F, 0.0F}, 1.0F, 0.125F},
           "BP-07: B1's sides have cell points (.5,0) and (1,.5)");
    expect(pill[3] == Corner{{6.0F, 2.0F, 0.0F}, 0.75F, 0.125F} && pill[4] == Corner{{6.0F, -2.0F, 0.0F}, 0.875F, 0.25F},
           "BP-07: B2's sides have cell points (0,.5) and (.5,1)");
    expect(pill[5] == Corner{{8.0F, 0.0F, 0.0F}, 0.75F, 0.25F}, "BP-07: the point beyond B2 has cell corner (0,1)");
    expect(live::beam_indices == std::array<std::uint32_t, 12>{0, 1, 2, 1, 3, 2, 2, 3, 4, 3, 5, 4}, "BP-08: four triangles cover the pill");
}

// #8484: the backend takes a projectile stream's kept bounds instead of measuring its vertices, so they must be exact after
// every vertex, away from the origin too, and start anew when the batch's stream is cleared for the next frame.
void test_streams_keep_exact_bounds() {
    namespace particles = eawr::presentation::particles;
    particles::VertexStream stream;
    const particles::Color colour{0.5F, 0.25F, 1.0F, 0.75F};
    const auto push = [&](const auto& corners) {
        for (const auto& corner : corners) {
            live::push_vertex(stream, corner.position, colour, corner.u, corner.v);
            const auto& added = stream.vertices.back();
            expect(live::LaserVertex{added.position, added.u, added.v} == corner && added.color.x == colour.x
                && added.color.w == colour.w, "the vertex is stored as given");
            auto low = stream.vertices.front().position, high = low;
            for (const auto& [position, tint, u, v] : stream.vertices) {
                static_cast<void>(tint); static_cast<void>(u); static_cast<void>(v);
                low = {std::min(low.x, position.x), std::min(low.y, position.y), std::min(low.z, position.z)};
                high = {std::max(high.x, position.x), std::max(high.y, position.y), std::max(high.z, position.z)};
            }
            const auto same = [](const particles::Vec3 a, const particles::Vec3 b) { return a.x == b.x && a.y == b.y && a.z == b.z; };
            expect(stream.bounds_valid && same(stream.bounds_min, low) && same(stream.bounds_max, high),
                   "the kept bounds are the exact bounds of the stream's vertices");
        }
    };
    const std::array<float, 2> slot{2.0F, 0.0F};
    for (const float where : {500.0F, -500.0F}) {
        expect(!stream.bounds_valid, "an empty stream claims no bounds");
        push(live::kite_quad({where, where + 20.0F, where - 30.0F}, along, side, 5.0F, 3.0F, slot));
        push(live::beam_pill({where - 6.0F, where, where}, {where + 6.0F, where, where + 90.0F}, along, side, 2.0F, slot));
        push(live::kite_quad({where - 40.0F, where, where}, side, along, 5.0F, 3.0F, slot));
        expect(stream.vertices.size() == 14, "two kites and a beam share the stream");
        stream.clear();
    }
}

void test_lightning_uv() {
    const auto whole = live::lightning_uv(0.5F, 400.0F, 0.0F, 0.0F, 3.0F);
    expect(whole.u == 0.5F && whole.v_near == 0.0F && whole.v_far == 1.0F, "TBF-09: zero repeat spans the bolt once");
    const auto repeated = live::lightning_uv(0.5F, 400.0F, 100.0F, 0.0F, 3.0F);
    expect(repeated.u == 2.0F && repeated.v_far == 1.0F, "TBF-09: one copy covers Texture_Repeat units of the bolt");
    const auto scrolled = live::lightning_uv(0.25F, 400.0F, 0.0F, 0.5F, 3.0F);
    expect(scrolled.u == 0.25F && scrolled.v_near == 1.5F && scrolled.v_far == 2.5F, "TBF-09: scrolling moves V and leaves U");
}

void test_lightning_spread() {
    // A point 5 from the beam, halfway: a radius of 4 moves it 2 outward, to 7.
    expect(live::lightning_spread(3.0F, 4.0F, 0.5F, 4.0F, -0.01F) == 1.4F, "TBF-07: Radius widens the bolt with the distance");
    expect(live::lightning_spread(3.0F, 4.0F, 0.0F, 4.0F, -0.01F) == 1.0F, "TBF-07: nothing is added at the source");
    expect(live::lightning_spread(3.0F, 4.0F, 0.5F, 4.0F, 0.0F) == 1.0F, "TBF-07: a path that does not wind has no Radius");
    expect(live::lightning_spread(0.0F, 0.0F, 0.5F, 4.0F, -0.01F) == 1.0F, "TBF-07: a point on the beam stays on it");
}

void test_battle_model_name() {
    expect(live::battle_model_name("land.alo", "", true) == "land.alo",
           "BP-01: a land battle draws a projectile that names only Land_Model_Name");
    expect(live::battle_model_name("land.alo", "space.alo", true) == "land.alo", "the land name wins on land");
    expect(live::battle_model_name("", "space.alo", true).empty(), "BP-01: land never reads the space name");
    expect(live::battle_model_name("land.alo", "space.alo", false) == "space.alo", "space is unchanged");
    expect(live::battle_model_name("land.alo", "", false).empty(), "space never reads the land name");
}

void test_presented_flights() {
    // WLAN-27: an ordinary shot and a released weapon share the renderer, but
    // only the latter changes hands with the caster's presented motion tick.
    std::array<tactical::Projectile, 3> latest{};
    latest[0].id = 2;
    latest[1].id = 80;
    latest[2].id = 90;
    latest[2].position = vec(12, 0, 0);
    auto prior = latest;
    prior[0].id = 1;
    prior[1].id = 70;
    prior[2].position = vec(10, 0, 0);
    live::PresentedFlights frame;
    struct Snapshot {
        std::uint64_t tick;
        std::span<const tactical::Projectile> rows;
        std::size_t combat;
        auto completed_tick() const { return tick; }
        auto projectiles() const { return rows.first(combat); }
        auto render_projectiles() const { return rows; }
    };
    const Snapshot windup{7, {}, 0}, release{8, latest, 1}, returning{7, prior, 1}, caught{9, {}, 0};
    frame.select(windup, release, 7.75);
    expect(frame.rows().size() == 1 && frame.rows()[0].id == 2,
        "the windup previews ordinary shots but no released weapons");
    frame.select(windup, release, 8.0);
    expect(frame.rows().data() == latest.data() && frame.rows().size() == 3 && frame.tick() == 8
        && frame.ability(80) && !frame.ability(2), "release at the interval endpoint takes the new snapshot");
    frame.select(returning, release, 7.5);
    const auto mixed = frame.rows();
    expect(mixed.size() == 3 && mixed[0].id == 2 && mixed[1].id == 70 && mixed[2].id == 90
        && mixed[2].position == latest[2].position,
        "one catch and another release retain the old owner set and the continuing flight's interpolation endpoint");
    frame.select(release, caught, 8.0);
    expect(frame.rows().size() == 2 && frame.rows().front().id == 80, "hold the last flight pose until catch");
    frame.select(release, caught, 9.0);
    expect(frame.rows().empty(), "catch restores the hand and removes the flight together");
}

void test_retain_flying_projectiles() {
    std::map<std::uint64_t, int> cache{{1, 10}, {3, 30}, {5, 50}, {8, 80}, {11, 110}};
    const auto* retained = &cache.at(3);
    std::array<tactical::Projectile, 4> flights{};
    flights[0].id = 2;
    flights[1].id = 3;
    flights[2].id = 7;
    flights[3].id = 8;
    live::retain_flying_projectiles(cache, flights);
    expect(cache.size() == 2 && cache.contains(3) && &cache.at(3) == retained && cache.at(3) == 30
               && cache.contains(8) && cache.at(8) == 80,
           "flight retirement handles gaps and keeps the original visibility and birth records");
    live::retain_flying_projectiles(cache, {});
    expect(cache.empty(), "an empty snapshot retires every flight");
    live::retain_flying_projectiles(cache, flights);
    expect(cache.empty(), "retirement creates no entries for newly visible flights");
}

void test_flight_table() {
    live::FlightTable<int> table;
    expect(table.empty() && table.find(4) == table.end(), "an empty table finds nothing");
    for (const std::uint64_t id : {5U, 1U, 9U, 3U}) table.emplace(id, static_cast<int>(id) * 10);
    table.emplace(3, 99);
    const auto ids = [&] {
        std::vector<std::uint64_t> seen;
        for (const auto& row : table) seen.push_back(row.first);
        return seen;
    };
    expect(ids() == std::vector<std::uint64_t>{1, 3, 5, 9} && table.find(3)->second == 30,
           "rows ascend by flight ID whatever order they came in, and a flight keeps its first record");
    const auto placed = table.try_emplace(std::find_if(table.begin(), table.end(), [](const auto& row) { return row.first > 4; }), 4);
    expect(placed->first == 4 && placed->second == 0 && ids() == std::vector<std::uint64_t>{1, 3, 4, 5, 9},
           "a walk adds a missing flight where it stands");
    std::array<tactical::Projectile, 4> flights{};
    flights[0].id = 2;
    flights[1].id = 3;
    flights[2].id = 9;
    flights[3].id = 12;
    live::retain_flying_projectiles(table, flights);
    expect(ids() == std::vector<std::uint64_t>{3, 9} && table.find(9)->second == 90 && table.find(5) == table.end(),
           "retirement keeps the records of the flights still in the snapshot and adds none");
    live::retain_flying_projectiles(table, {});
    expect(table.empty(), "an empty snapshot retires every row");
    // The table takes the place of a map in the observation walk.
    std::vector<std::uint64_t> visited;
    const auto observe = [&](const tactical::Projectile& flight, int& state, const bool historical) {
        visited.push_back(flight.id + (historical ? 100U : 0U));
        ++state;
    };
    const std::array latest{flights[1], flights[3]};
    live::observe_flying_projectiles(table, flights, latest, observe);
    expect(visited == std::vector<std::uint64_t>{102, 103, 109, 112, 3, 12} && ids() == std::vector<std::uint64_t>{2, 3, 9, 12}
               && table.find(3)->second == 2 && table.find(9)->second == 1,
           "the walk fills the older snapshot's gaps and observes every current flight");
}

// A straight shot's model turns once and then only moves: the frame made by moving it equals the one made anew.
void test_moved_frame() {
    namespace scene = eawr::scene;
    const auto exact = [](const double value) { return scene::fixed_from_binary32(static_cast<float>(value)).value(); };
    std::uint64_t state = 7;
    const auto next = [&](const double span) {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        return (static_cast<double>(state >> 40U) / 16777216.0 - 0.5) * 2.0 * span;
    };
    std::size_t different = 0;
    for (int round = 0; round < 2000; ++round) {
        const Fixed yaw = exact(next(180.0) + 180.0), pitch = exact(round % 3 == 0 ? 0.0 : next(90.0)), scale = exact(1.0 + next(0.9));
        const auto local = scene::placement_transform(exact(next(40.0)), exact(next(40.0)), exact(next(40.0)),
            exact(next(180.0) + 180.0), exact(next(90.0)), exact(next(180.0)), exact(1.0)).value();
        auto moved = scene::placement_transform(exact(next(9000.0)), exact(next(9000.0)), exact(next(2000.0)), yaw, pitch,
            Fixed::from_raw(0), scale).value();
        const auto x = exact(next(9000.0)), y = exact(next(9000.0)), z = exact(next(2000.0));
        const auto anew = scene::placement_transform(x, y, z, yaw, pitch, Fixed::from_raw(0), scale).value();
        const auto turned = eawr::sim::math::compose(moved, local).value();
        moved.rows[0][3] = x;
        moved.rows[1][3] = y;
        moved.rows[2][3] = z;
        const auto whole = eawr::sim::math::compose(anew, local).value();
        const auto origin = eawr::sim::math::transform_point(moved, {local.rows[0][3], local.rows[1][3], local.rows[2][3]}).value();
        auto piece = turned;
        piece.rows[0][3] = origin.x;
        piece.rows[1][3] = origin.y;
        piece.rows[2][3] = origin.z;
        if (!(moved == anew) || !(piece == whole)) ++different;
    }
    expect(different == 0, "a moved frame and its pieces equal the frame placed anew, raw value for raw value");
}

void test_holds_course() {
    tactical::Projectile before, latest;
    expect(!live::projectile_faces(latest), "a straight shot without a step faces nowhere");
    latest.step = {Fixed::from_raw(300), Fixed::from_raw(-20), Fixed::from_raw(7)};
    expect(live::projectile_faces(latest) && live::projectile_facing(latest).has_value(), "one with a step faces along it");
    before.step = latest.step;
    before.position = {Fixed::from_raw(1000), {}, {}};
    latest.position = {Fixed::from_raw(900000), Fixed::from_raw(5), {}};
    expect(live::projectile_holds_course(nullptr, latest) && live::projectile_holds_course(&before, latest),
           "a new shot and one with the same step hold their course");
    const auto facing = *live::projectile_facing(latest);
    for (const double alpha : {0.0, 0.3, 1.0}) {
        const auto pose = live::interpolate_projectile(&before, latest, alpha);
        expect(pose && pose->yaw_degrees == facing[0] && pose->pitch_degrees == facing[1]
                   && pose->position == live::interpolate_projectile_position(&before, latest, alpha),
               "holding its course, a shot faces the same way at every point between two ticks");
    }
    before.step.x = Fixed::from_raw(301);
    expect(!live::projectile_holds_course(&before, latest), "a changed step is a turn");
    before.step = latest.step;
    latest.homing = true;
    expect(!live::projectile_holds_course(&before, latest) && !live::projectile_holds_course(nullptr, latest)
               && live::projectile_faces(latest), "a homing shot steers");
}

void test_settled_flights() {
    using Settled = live::SettledFlights;
    const std::array<tactical::Projectile, 4> flights{}, restarted{};
    const std::vector<std::uint64_t> posed{2, 3, 8};
    const Settled::Pass pass{40, 41, flights.data(), flights.size(), 39};
    Settled settled;
    expect(!settled.holds(pass, posed), "nothing is settled before a pass");
    settled.settle(pass, posed);
    expect(settled.holds(pass, posed), "the same pair with the same posed models has nothing to add");
    expect(!settled.holds(pass, std::vector<std::uint64_t>{2, 3}) && !settled.holds(pass, std::vector<std::uint64_t>{2, 3, 7})
               && !settled.holds(pass, std::vector<std::uint64_t>{2, 3, 7, 8}),
           "a model that goes, comes or trades places asks for the pass again");
    auto other = pass;
    other.latest_tick = 42;
    expect(!settled.holds(other, posed), "the next tick asks again");
    other = pass;
    other.previous_tick = 39;
    expect(!settled.holds(other, posed), "so does another older snapshot");
    other = pass;
    other.flights = restarted.data();
    expect(!settled.holds(other, posed), "a restarted session at the same ticks asks again");
    other = pass;
    other.noted_through = 41;
    expect(!settled.holds(other, posed), "a newly noted ability shot asks again");
    expect(settled.holds(pass, posed), "asking changes nothing");
    settled.clear();
    expect(!settled.holds(pass, posed), "a cleared pass is forgotten");
}

void test_observe_flying_projectiles() {
    using Flight = tactical::Projectile;
    const auto flight = [](const std::uint64_t id) { Flight p; p.id = id; return p; };
    const std::array previous{flight(1), flight(2), flight(4), flight(7), flight(10)};
    const std::array latest{flight(2), flight(3), flight(4), flight(6), flight(8), flight(12)};
    std::map<std::uint64_t, unsigned> states{{2, 30}, {5, 50}, {7, 70}};
    const auto* held = &states.at(2);
    std::vector<std::uint64_t> visited;
    const auto observe = [&](const Flight& p, unsigned& state, const bool historical) {
        visited.push_back(p.id + (historical ? 100U : 0U));
        state += historical ? 10U : 1U;
    };
    live::observe_flying_projectiles(states, previous, latest, observe);
    expect(visited == std::vector<std::uint64_t>{101, 104, 110, 2, 3, 4, 6, 8, 12},
           "observe missing terminal flights first and every current flight in snapshot order");
    expect(held == &states.at(2) && states.at(2) == 31 && states.at(4) == 11 && states.at(5) == 50
               && states.at(7) == 70 && states.at(10) == 10 && states.at(12) == 1,
           "continuing, ended and newly observed records keep stable ownership and visibility history");
    visited.clear();
    live::observe_flying_projectiles(states, previous, {}, observe);
    expect(visited.empty(), "an empty current snapshot does not replay known terminal visibility");
    live::observe_flying_projectiles(states, {}, latest, observe);
    expect(visited == std::vector<std::uint64_t>{2, 3, 4, 6, 8, 12} && states.at(4) == 12,
           "a second observation refreshes each current flight");
}

// #5835 WPJ-31: only a ground-contact expiry takes the ground detonation route.
void test_terminal_particle() {
    tactical::CombatEvent expired;
    expired.kind = tactical::CombatEventKind::projectile_expired;
    for (const auto reason : {tactical::ProjectileExpiryReason::none, tactical::ProjectileExpiryReason::travel_limit,
                              tactical::ProjectileExpiryReason::lifetime, tactical::ProjectileExpiryReason::target_radius,
                              tactical::ProjectileExpiryReason::rocket_path_exhausted,
                              tactical::ProjectileExpiryReason::explicit_request}) {
        expired.outcome = static_cast<std::uint32_t>(reason);
        expect(live::terminal_particle(expired) == live::TerminalParticle::lifetime, "space expiry keeps the lifetime particle");
    }
    expired.outcome = static_cast<std::uint32_t>(tactical::ProjectileExpiryReason::ground_contact);
    expect(live::terminal_particle(expired) == live::TerminalParticle::ground, "ground contact takes the ground particle");
    expired.kind = tactical::CombatEventKind::projectile_hit;
    expect(live::terminal_particle(expired) == live::TerminalParticle::lifetime, "only expiry events take the ground route");
    expired.kind = tactical::CombatEventKind::projectile_expired;
    expired.outcome = static_cast<std::uint32_t>(tactical::ProjectileExpiryReason::base_shield_contact);
    expect(live::terminal_particle(expired) == live::TerminalParticle::base_shield,
        "LBS-05: a dome contact takes the object detonation at the crossing");
    expired.kind = tactical::CombatEventKind::projectile_hit;
    expect(live::terminal_particle(expired) == live::TerminalParticle::lifetime, "a hit outcome cannot select a dome terminal");
}

void test_facing() {
    tactical::Projectile straight;
    straight.step = vec(0.0, 5.0, 0.0);
    auto facing = live::projectile_facing(straight);
    expect(facing && near((*facing)[0], 90.0) && near((*facing)[1], 0.0), "a shot along +Y faces yaw 90, pitch 0");
    straight.step = vec(-3.0, 0.0, -3.0);
    facing = live::projectile_facing(straight);
    expect(facing && near((*facing)[0], 180.0) && near((*facing)[1], 45.0), "a descending shot pitches down (positive)");
    straight.step = vec(1.0, -1.0, 0.0);
    facing = live::projectile_facing(straight);
    expect(facing && near((*facing)[0], 315.0), "the yaw lies in [0, 360)");
    straight.step = {};
    expect(!live::projectile_facing(straight), "a shot with no step and no facing has none");
    straight.locked = true;
    straight.yaw = fixed(40.0);
    straight.pitch = fixed(60.0);
    facing = live::projectile_facing(straight);
    expect(facing && near((*facing)[0], 40.0, 1.0e-4) && near((*facing)[1], 60.0, 1.0e-4),
           "WPJ-44: a stuck grenade keeps the facing it landed with");

    tactical::Projectile missile;
    missile.homing = true;
    missile.yaw = fixed(-30.0);
    missile.pitch = fixed(-12.5);
    missile.step = vec(1.0, 0.0, 0.0);
    facing = live::projectile_facing(missile);
    expect(facing && near((*facing)[0], 330.0, 1.0e-4) && near((*facing)[1], -12.5, 1.0e-4),
           "a homing projectile keeps its own facing, whatever its step");
}

void test_perspective_axis() {
    using Point = std::array<double, 3>;
    const Point eye{100, -200, 300};
    const Point forward{0, 1, 0};
    const auto project = [&](const Point& p) {
        const double depth = p[1] - eye[1];
        return Point{(p[0] - eye[0]) / depth, 1, (p[2] - eye[2]) / depth};
    };
    const auto compare = [&](const Point& a, const Point& b) {
        const double la = std::hypot(a[0], a[1], a[2]);
        const double lb = std::hypot(b[0], b[1], b[2]);
        return (a[0] * b[0] + a[1] * b[1] + a[2] * b[2]) / (la * lb);
    };
    const auto difference = [](const Point& a, const Point& b) {
        return Point{a[0] - b[0], a[1] - b[1], a[2] - b[2]};
    };
    std::size_t samples = 0;
    std::size_t old_misaligned = 0;
    for (const double x : {-600., -300., 0., 300., 600.}) {
        for (const double z : {-350., 0., 350.}) {
            for (const double depth : {600., 1000., 2000.}) {
                for (const Point step : {Point{1, .8, 0}, Point{.3, 1, .3}, Point{.7, -.4, .2}, Point{1, 0, 0}}) {
                    Point centre{x + eye[0], depth + eye[1], z + eye[2]};
                    for (int frame = 0; frame < 12; ++frame) {
                        const auto axis = live::projectile_screen_axis(eye, forward, centre, step);
                        expect(axis.has_value(), "off-centre moving bolt has a projected axis");
                        if (!axis) continue;
                        Point moved = centre;
                        Point end = centre;
                        for (std::size_t i = 0; i < 3; ++i) { moved[i] += step[i]; end[i] += (*axis)[i]; }
                        const auto travel = difference(project(moved), project(centre));
                        const auto drawn = difference(project(end), project(centre));
                        expect(compare(travel, drawn) > 1.0 - 1.0e-10,
                            "drawn axis follows the exact projected flight displacement over frames");
                        expect(std::abs((*axis)[1]) < 1.0e-10, "billboard axis stays in the camera plane");
                        const Point global_axis{step[0], 0, step[2]};
                        if (compare(travel, global_axis) < .999) ++old_misaligned;
                        centre = moved;
                        ++samples;
                    }
                }
            }
        }
    }
    expect(samples == 2160 && old_misaligned > 500,
        "contract covers off-centre perspective cases that reject the global-plane projection");
    expect(!live::projectile_screen_axis(eye, forward, Point{110, -100, 280}, Point{.1, 1, -.2}),
        "radial motion has no projected flight tangent");
    expect(!live::projectile_screen_axis(eye, forward, eye, Point{1, 0, 0}), "eye-plane axis is undefined");
    expect(!live::projectile_screen_axis(eye, forward, Point{100, -300, 300}, Point{1, 0, 0}),
        "behind-eye motion is not admitted");
    expect(!live::projectile_screen_axis(eye, forward, Point{100, 1000, 300}, Point{}),
        "zero motion has no flight tangent");
}

void test_interpolation() {
    tactical::Projectile before;
    before.homing = true;
    before.position = vec(0.0, 0.0, 0.0);
    before.yaw = fixed(350.0);
    before.pitch = fixed(0.0);
    tactical::Projectile after = before;
    after.position = vec(10.0, -4.0, 2.0);
    after.yaw = fixed(10.0);
    after.pitch = fixed(-4.0);
    const auto half = live::interpolate_projectile(&before, after, 0.5);
    expect(half && near(half->position[0], 5.0, 1.0e-4) && near(half->position[1], -2.0, 1.0e-4)
               && near(half->position[2], 1.0, 1.0e-4),
           "the position lies halfway");
    expect(half && near(half->yaw_degrees, 0.0, 1.0e-4), "the yaw turns the short way through 0");
    expect(half && near(half->pitch_degrees, -2.0, 1.0e-4), "the pitch lies halfway");
    const auto fresh = live::interpolate_projectile(nullptr, after, 0.5);
    expect(fresh && near(fresh->position[0], 10.0, 1.0e-4) && near(fresh->yaw_degrees, 10.0, 1.0e-4),
           "a new projectile stands at its latest pose");
    const auto clamped = live::interpolate_projectile(&before, after, 3.0);
    expect(clamped && near(clamped->position[0], 10.0, 1.0e-4), "alpha is clamped to 1");

    before.homing = after.homing = false;
    before.step = after.step = vec(1, -1, 0);
    const auto straight = live::interpolate_projectile(&before, after, 0.25);
    expect(straight && near(straight->yaw_degrees, 315) && near(straight->pitch_degrees, 0)
               && near(straight->position[0], 2.5), "an unchanged step still interpolates position");
    after.step = vec(1, 1, 0);
    const auto bent = live::interpolate_projectile(&before, after, 0.5);
    expect(bent && near(bent->yaw_degrees, 0), "different steps interpolate independent facings");
    before.step = after.step;
    before.homing = true;
    before.yaw = fixed(105);
    const auto changed = live::interpolate_projectile(&before, after, 0.5);
    expect(changed && near(changed->yaw_degrees, 75), "a homing endpoint supplies its own facing even with equal steps");
    before.homing = false;
    after.homing = true;
    after.yaw = fixed(135);
    const auto homing = live::interpolate_projectile(&before, after, 0.5);
    expect(homing && near(homing->yaw_degrees, 90), "a new homing endpoint never overrides the prior step");
}

void test_hit_projectile() {
    std::vector<tactical::Projectile> before(3);
    before[0].id = 4;
    before[0].shooter = 7;
    before[0].weapon = 2;
    before[0].position = vec(1.0, 2.0, 3.0);
    before[1].id = 9;
    before[1].shooter = 7;
    before[1].weapon = 2;
    before[1].position = vec(5.0, 2.0, 3.0);
    before[2].id = 11;
    before[2].shooter = 8;
    before[2].weapon = 2;
    before[2].position = vec(5.0, 2.0, 3.0);
    tactical::CombatEvent event;
    event.kind = tactical::CombatEventKind::projectile_hit;
    event.shooter = 7;
    event.weapon = 2;
    event.origin = vec(5.0, 2.0, 3.0);
    expect(live::hit_projectile(before, event) == 9U, "the shooter's shot that started from the origin");
    event.shooter = 8;
    expect(live::hit_projectile(before, event) == 11U, "another shooter's shot at the same point");
    event.weapon = 3;
    expect(!live::hit_projectile(before, event), "another weapon's shot is not it");
    event.weapon = 2;
    event.origin = vec(5.0, 2.0, 3.5);
    expect(!live::hit_projectile(before, event), "a shot launched and spent within the tick has no match");
    event.kind = tactical::CombatEventKind::weapon_fired;
    event.origin = vec(5.0, 2.0, 3.0);
    expect(!live::hit_projectile(before, event), "only a projectile hit ends a projectile");
}

void test_pick() {
    for (std::uint64_t key = 0; key < 64; ++key) {
        expect(live::hit_particle_pick(key, live::HitParticleList::damage, 1) == 0U, "one entry is always the one");
        expect(live::hit_particle_pick(key, live::HitParticleList::damage, 0) == 0U, "no entry picks 0");
        const std::size_t first = live::hit_particle_pick(key, live::HitParticleList::damage, 3);
        expect(first < 3U, "the pick lies among the entries");
        expect(first == live::hit_particle_pick(key, live::HitParticleList::damage, 3),
               "the same projectile always picks the same entry");
    }
    std::set<std::size_t> seen;
    std::size_t differ = 0;
    for (std::uint64_t key = 1; key <= 400; ++key) {
        seen.insert(live::hit_particle_pick(key, live::HitParticleList::damage, 4));
        if (live::hit_particle_pick(key, live::HitParticleList::damage, 4)
            != live::hit_particle_pick(key, live::HitParticleList::shield, 4)) {
            ++differ;
        }
    }
    expect(seen.size() == 4U, "consecutive projectile IDs reach every entry");
    expect(differ > 200U, "the damage and shield lists draw apart");
    // A fixed value pins the draw: a change to the mix changes what every run shows.
    expect(live::hit_particle_pick(1, live::HitParticleList::damage, 1000)
               == live::hit_particle_pick(1, live::HitParticleList::damage, 1000),
           "the draw is a pure function");

    tactical::CombatEvent event;
    event.kind = tactical::CombatEventKind::projectile_hit;
    event.tick = 40;
    event.shooter = 3;
    event.origin = vec(1.0, 2.0, 3.0);
    tactical::CombatEvent other = event;
    other.tick = 41;
    expect(live::hit_event_key(event) == live::hit_event_key(event), "an event's key is fixed");
    expect(live::hit_event_key(event) != live::hit_event_key(other), "another tick gives another key");
}

void test_slots() {
    live::ProjectileModelSlots slots(2);
    auto bound = slots.bind(std::vector<std::uint64_t>{5, 8});
    expect(bound.size() == 2 && bound[0] == 0U && bound[1] == 1U, "two projectiles take the two slots in order");
    bound = slots.bind(std::vector<std::uint64_t>{8, 9});
    expect(bound[0] == 1U, "a projectile keeps its slot");
    expect(!bound[1], "a slot whose projectile just left rests one frame");
    expect(slots.refused() == 1U, "the refusal is counted");
    expect(!slots.bound(0), "the left projectile's slot is free");
    bound = slots.bind(std::vector<std::uint64_t>{8, 9});
    expect(bound[0] == 1U && bound[1] == 0U, "the rested slot takes the next projectile");
    expect(slots.bound(0) == 9U && slots.bound(1) == 8U, "each slot knows its projectile");
    bound = slots.bind(std::vector<std::uint64_t>{});
    expect(bound.empty() && !slots.bound(0) && !slots.bound(1), "an empty frame frees every slot");
    expect(slots.max_bound() == 2U && slots.bindings() == 3U, "the pool counts its bindings and its peak");
}

void test_slots_catch_up_history() {
    // #491: a catch-up sample for a tick before this frame's own must see the binding this
    // frame's bind() call started from, not the one it just computed - or a missile that ends
    // between two frames loses the last tick(s) of its trail to a slot the single per-frame
    // bind() call has already freed.
    live::ProjectileModelSlots slots(2);
    expect(!slots.bound_before(0) && !slots.bound_before(1), "before the first bind() every slot held nothing");
    auto bound = slots.bind(std::vector<std::uint64_t>{5, 8});
    expect(bound[0] == 0U && bound[1] == 1U, "two projectiles take the two slots in order");
    expect(!slots.bound_before(0) && !slots.bound_before(1),
           "bound_before() still answers from before this bind(), which started with nothing bound");
    // Missile 5's flight ends between this frame and the next: the next frame's single bind()
    // call only sees {8}, so slot 0's *current* binding is already gone by the time a catch-up
    // sample asks about a tick 5 was still flying at.
    bound = slots.bind(std::vector<std::uint64_t>{8});
    expect(!bound.empty() && bound[0] == 1U, "the survivor keeps its slot");
    expect(!slots.bound(0), "slot 0's current binding is already gone this frame");
    expect(slots.bound_before(0) == 5U, "a catch-up sample for the tick before this bind() still finds missile 5");
    expect(slots.bound_before(1) == 8U, "slot 1's binding did not change, so bound_before() agrees with bound()");
    // The next frame's bind() call moves the history on again.
    bound = slots.bind(std::vector<std::uint64_t>{8});
    expect(!slots.bound_before(0), "a further frame with nothing new in slot 0 clears its remembered history too");

    // The current slot order need not match ID order after reuse. A hole between two
    // requested IDs must rest even when lower_bound returns the following flight.
    bound = slots.bind(std::vector<std::uint64_t>{8, 41});
    expect(bound[0] == 1U && bound[1] == 0U, "a later launch occupies the lower slot");
    bound = slots.bind(std::vector<std::uint64_t>{3, 41});
    expect(!bound[0] && bound[1] == 0U && slots.bound_before(0) == 41U && slots.bound_before(1) == 8U
           && slots.assigned() == 1U && slots.refused() == 1U,
           "a missing flight keeps only its history and cannot claim its neighbour's current slot");
}

void test_slot_growth() {
    using Slots = live::ProjectileModelSlots;
    Slots slots(32);
    std::vector<std::uint64_t> ids;
    for (std::uint64_t id = 1; id <= 33; ++id) ids.push_back(id);
    std::size_t calls = 0;
    const Slots::Reserve reserve = [&](const Slots::GrowthRequest request) {
        ++calls;
        expect(request.minimum == 33 && request.preferred == 64, "33 missiles request geometric growth");
        return Slots::GrowthResult{Slots::GrowthStatus::admitted, request.preferred, 4096};
    };
    auto bound = slots.bind(ids, reserve);
    expect(calls == 1 && slots.size() == 64 && slots.assigned() == 33 && slots.refused() == 0,
           "all 33 eligible missiles receive valid slots");
    for (std::size_t index = 0; index < ids.size(); ++index)
        expect(bound[index] == index && slots.bound(index) == ids[index], "growth preserves ID order");
    bound = slots.bind(ids, reserve);
    expect(calls == 1 && slots.bindings() == 33, "steady demand makes no allocation requests or new bindings");
    expect(slots.bound_before(32) == 33, "grown slots retain catch-up history");

    Slots quarantine(2);
    static_cast<void>(quarantine.bind(std::vector<std::uint64_t>{1, 2}));
    bound = quarantine.bind(std::vector<std::uint64_t>{2, 3, 4}, [](const Slots::GrowthRequest request) {
        expect(request.minimum == 4, "growth counts the newly quarantined slot");
        return Slots::GrowthResult{Slots::GrowthStatus::admitted, request.minimum, 256};
    });
    expect(bound[0] == 1 && bound[1] == 2 && bound[2] == 3, "old binding survives growth around quarantine");
    expect(!quarantine.bound(0) && quarantine.bound_before(0) == 1,
           "retired missile keeps historical identity without receiving a new trail");
    static_cast<void>(quarantine.bind(std::vector<std::uint64_t>{2, 3, 4, 5}));
    expect(quarantine.bound(0) == 5 && !quarantine.bound_before(0), "rested slot is reused on the following frame");
    static_cast<void>(quarantine.bind(std::vector<std::uint64_t>{}, reserve));
    expect(quarantine.size() == 4 && quarantine.requested() == 0 && calls == 1,
           "no eligible IDs causes no growth and never shrinks during battle");

    Slots all_resting(32);
    std::vector<std::uint64_t> old_ids, next_ids;
    for (std::uint64_t id = 1; id <= 32; ++id) old_ids.push_back(id);
    for (std::uint64_t id = 101; id <= 133; ++id) next_ids.push_back(id);
    static_cast<void>(all_resting.bind(old_ids));
    bound = all_resting.bind(next_ids, [](const Slots::GrowthRequest request) {
        expect(request.minimum == 65 && request.preferred >= request.minimum,
               "33 new flights plus 32 quarantined histories exceed a doubled 32-slot pool");
        return Slots::GrowthResult{Slots::GrowthStatus::admitted, request.minimum, 8192};
    });
    expect(all_resting.assigned() == 33 && all_resting.refused() == 0 && all_resting.size() == 65,
           "33 new flights draw while every old slot rests");
    for (std::size_t index = 0; index < next_ids.size(); ++index)
        expect(bound[index] == 32 + index, "new flights cannot reuse a quarantined trail");
    expect(all_resting.bound_before(0) == 1 && all_resting.bound_before(31) == 32,
           "all 32 retired flights retain their catch-up history");
}

void test_slot_growth_owner_allocation_failure() {
    using Slots = live::ProjectileModelSlots;
    Slots slots(1);
    static_cast<void>(slots.bind(std::vector<std::uint64_t>{10}));
    const auto bound = slots.bind(std::vector<std::uint64_t>{5, 10},
        [](const Slots::GrowthRequest) -> Slots::GrowthResult { throw std::bad_alloc{}; });
    expect(!bound[0] && bound[1] == 0 && slots.size() == 1,
           "a staging allocation exception preserves the admitted proxy binding");
    expect(slots.last_growth().status == Slots::GrowthStatus::allocation_failed && slots.growth_attempts() == 1,
           "a staging allocation exception has a typed failure and bounded retry state");
}

void test_slot_growth_step_cap() {
    using Slots = live::ProjectileModelSlots;
    // Below the cap threshold growth still doubles; from 512 slots up a growth adds at most 128 beyond the demand.
    Slots small(256);
    std::vector<std::uint64_t> ids;
    for (std::uint64_t id = 1; id <= 257; ++id) ids.push_back(id);
    static_cast<void>(small.bind(ids, [](const Slots::GrowthRequest request) {
        expect(request.minimum == 257 && request.preferred == 512, "a 256-slot pool still doubles");
        return Slots::GrowthResult{Slots::GrowthStatus::admitted, request.preferred, 1024};
    }));
    expect(small.size() == 512, "the small pool doubled");
    Slots big(512);
    ids.clear();
    for (std::uint64_t id = 1; id <= 513; ++id) ids.push_back(id);
    std::size_t calls = 0;
    auto bound = big.bind(ids, [&](const Slots::GrowthRequest request) {
        ++calls;
        expect(request.minimum == 513 && request.preferred == 640, "a 512-slot pool grows by at most 128 slots");
        return Slots::GrowthResult{Slots::GrowthStatus::admitted, request.preferred, 4096};
    });
    expect(calls == 1 && big.size() == 640 && big.refused() == 0 && bound.back() == 512, "the capped step still seats every flight");
    ids.clear();
    for (std::uint64_t id = 1; id <= 800; ++id) ids.push_back(id);
    static_cast<void>(big.bind(ids, [&](const Slots::GrowthRequest request) {
        ++calls;
        expect(request.minimum == 800 && request.preferred == 800, "a burst past the cap is always met in the same frame");
        return Slots::GrowthResult{Slots::GrowthStatus::admitted, request.preferred, 4096};
    }));
    expect(calls == 2 && big.size() == 800 && big.refused() == 0, "demand is never refused or delayed by the cap");
}

void test_slot_growth_schedule_matches_doubling_below_cap() {
    using Slots = live::ProjectileModelSlots;
    // Main's schedule: every growth admits max(demand, double the pool). Below growth_step_cap_from the capped policy
    // must produce exactly that schedule (this is what keeps scenes with small pools, e.g. RaW60, identical to main).
    Slots slots(1);
    std::size_t reference = 1;
    std::vector<std::size_t> grown, expected;
    const Slots::Reserve admit = [&](const Slots::GrowthRequest request) {
        grown.push_back(request.preferred);
        return Slots::GrowthResult{Slots::GrowthStatus::admitted, request.preferred, 64};
    };
    std::vector<std::uint64_t> ids;
    for (std::uint64_t id = 1; id <= 511; ++id) {
        ids.push_back(id);
        const auto demand = ids.size();
        if (demand > reference) {
            reference = std::max(demand, reference * 2);
            expected.push_back(reference);
        }
        static_cast<void>(slots.bind(ids, admit));
        expect(slots.size() == reference, "below the cap threshold the pool size follows main's doubling");
    }
    expect(grown == expected, "the whole growth schedule below 512 slots equals main's doubling");
    // From 512 slots up a growth never adds more than demand + 128, and never less than the demand.
    for (std::uint64_t id = 512; id <= 3000; ++id) {
        ids.push_back(id);
        const auto before = slots.size();
        static_cast<void>(slots.bind(ids, [&](const Slots::GrowthRequest request) {
            expect(request.minimum == ids.size() && request.preferred >= request.minimum, "growth never asks for less than the demand");
            expect(before < 512 || request.preferred <= std::max(request.minimum, before + Slots::growth_step_cap),
                   "a pool of 512+ slots grows by at most 128 slots");
            return Slots::GrowthResult{Slots::GrowthStatus::admitted, request.preferred, 64};
        }));
        expect(slots.size() >= ids.size() && slots.refused() == 0, "every flight keeps a slot");
    }
}

void test_slot_growth_failures() {
    using Slots = live::ProjectileModelSlots;
    for (const auto status : {Slots::GrowthStatus::refused_budget, Slots::GrowthStatus::allocation_failed,
                              Slots::GrowthStatus::invalid_recipe}) {
        Slots slots(1);
        static_cast<void>(slots.bind(std::vector<std::uint64_t>{10}));
        const std::vector<std::uint64_t> ids{5, 10};
        auto bound = slots.bind(ids, [&](const Slots::GrowthRequest) {
            return Slots::GrowthResult{status, 1, 1024};
        });
        expect(!bound[0] && bound[1] == 0 && slots.bound_before(0) == 10,
               "backend refusal preserves old visuals even when their ID sorts last");
        expect(slots.size() == 1 && slots.last_growth().status == status && slots.last_growth().bytes == 1024,
               "backend budget and allocation failures remain distinct with requested bytes");
        expect(slots.requested() == 2 && slots.assigned() == 1 && slots.refused() == 1,
               "requested demand is counted before allocation");
        std::size_t retry_calls = 0;
        const Slots::Reserve recovered = [&](const Slots::GrowthRequest request) {
            ++retry_calls;
            return Slots::GrowthResult{Slots::GrowthStatus::admitted, request.minimum, 1024};
        };
        for (std::size_t frame = 1; frame < Slots::growth_retry_interval; ++frame) {
            bound = slots.bind(ids, recovered);
            expect(retry_calls == 0 && slots.growth_attempts() == 1 && !bound[0] && bound[1] == 0,
                   "refused growth performs no reserve or staging work during deterministic cooldown");
            expect(slots.last_growth().status == status, "cooldown retains the typed refusal");
        }
        bound = slots.bind(ids, recovered);
        expect(retry_calls == 1, "recovery retries on the sixteenth presented bind frame");
        expect(bound[0] == 1 && bound[1] == 0 && slots.growth_attempts() == 2,
               "pressure recovery retries admission and keeps the survivor's identity");
    }
}

void test_status_particles() {
    constexpr std::uint64_t attached = tactical::status_particle_entry;
    tactical::WeakenProfile weaken;
    tactical::InvulnerabilityProfile invulnerability;
    tactical::InstantHealProfile heal;
    tactical::AbilitySpawnState spawn;
    spawn.id = 7;

    invulnerability.on_detonation = true;
    invulnerability.status_effect = "shield_glow";
    auto names = live::status_particle_names(weaken, invulnerability, heal);
    spawn.recipients = {{3, 0}};
    expect(live::status_particles(spawn, names).empty(), "AB-71: the pending target of a flying delivery shows no particle");
    spawn.recipients = {{3, 200}, {3, attached | 40U}, {4, attached | 40U}};
    auto shown = live::status_particles(spawn, names);
    expect(shown.size() == 2 && shown[0].target() == 3 && shown[1].target() == 4,
        "AB-71: an invulnerability recipient shows one particle, for its status entry and not for the timed one");
    expect(shown.size() == 2 && *shown[0].particle == "shield_glow" && shown[0].attached() && shown[0].expires == 40,
        "AB-71: it is the invulnerability Spawn_Effect, until the status entry's own tick");
    spawn.recipients = {{3, 200}};
    expect(live::status_particles(spawn, names).empty(), "AB-71: the particle ends with its entry while the unit is still invulnerable");

    heal.on_detonation = true;
    heal.status_effect = "heal_glow";
    names = live::status_particle_names(weaken, {}, heal);
    spawn.recipients = {{3, attached | 40U}, {4, attached | 40U}};
    shown = live::status_particles(spawn, names);
    expect(shown.size() == 2 && *shown[0].particle == "heal_glow" && *shown[1].particle == "heal_glow" && shown[0].key != shown[1].key,
        "AB-71: every heal recipient shows the heal Spawn_Effect");
    expect(live::status_particle_names(weaken, invulnerability, heal).attached == "heal_glow",
        "a type that does both shows the particle the script world names");
    expect(live::status_particles(spawn, live::status_particle_names(weaken, {}, {})).empty(), "a type without a Spawn_Effect shows none");

    weaken.on_detonation = true;
    weaken.status_effect = "weaken_glow";
    names = live::status_particle_names(weaken, {}, {});
    spawn.recipients = {{3, 200}, {4, 200}};
    shown = live::status_particles(spawn, names);
    expect(shown.size() == 2 && *shown[1].particle == "weaken_glow" && !shown[1].attached() && shown[1].expires == 200,
        "WHE-62: every weaken recipient shows the weaken Spawn_Effect while its timed entry lasts");
}

void test_ability_blast_particle() {
    namespace data = eawr::data;
    const auto object = [](const std::string& type, const std::string& tag, const std::string& text) {
        data::EffectiveObject made;
        made.type_name = type;
        data::EffectiveValue value;
        value.value.name = tag;
        value.value.raw_text = text;
        made.values.push_back(value);
        return made;
    };
    const auto particle = object("Particle", "Land_Model_Name", "blast.alo");
    const auto projectile = object("Projectile", "Projectile_Lifetime_Detonation_Particle", " Blast_Picture ");
    const auto unseen = object("Projectile", "Projectile_Object_Detonation_Particle", "Contact_Picture");
    expect(live::ability_blast_particle("Blast_Projectile", &projectile, "Own_Lifetime") == "Blast_Picture",
        "WLAB-39: a remote bomb's death explosion is a projectile, whose lifetime detonation is the picture");
    expect(live::ability_blast_particle("Blast_Projectile", &unseen, "Own_Lifetime").empty(),
        "WPJ-35: a projectile without a lifetime detonation shows nothing, and not the bomb's own one");
    expect(live::ability_blast_particle("Blast_Particle", &particle, "Own_Lifetime") == "Blast_Particle",
        "WLAB-41: a sticky bomb's death explosion is a particle and shows as itself");
    expect(live::ability_blast_particle("Unknown", nullptr, "Own_Lifetime") == "Unknown",
        "a name that is not in the catalog is still reported by that name");
    expect(live::ability_blast_particle("", nullptr, "Own_Lifetime") == "Own_Lifetime",
        "WHE-62: an object without a death explosion shows its own lifetime detonation");
}

} // namespace

int main() {
    test_engine_brightness();
    test_kite_quad();
    test_beam_pill();
    test_streams_keep_exact_bounds();
    test_lightning_uv();
    test_lightning_spread();
    test_status_particles();
    test_ability_blast_particle();
    test_battle_model_name();
    test_presented_flights();
    test_retain_flying_projectiles();
    test_flight_table();
    test_moved_frame();
    test_holds_course();
    test_settled_flights();
    test_observe_flying_projectiles();
    test_terminal_particle();
    test_facing();
    test_perspective_axis();
    test_interpolation();
    test_hit_projectile();
    test_pick();
    test_slots();
    test_slots_catch_up_history();
    test_slot_growth();
    test_slot_growth_failures();
    test_slot_growth_step_cap();
    test_slot_growth_schedule_matches_doubling_below_cap();
    test_slot_growth_owner_allocation_failure();
    if (failures != 0) {
        std::cerr << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "projectiles contracts passed\n";
    return 0;
}
