// #147 foliage wind contracts (docs/behaviour/vegetation-effects.md W-01..W-09,
// docs/behaviour/p1-effective-environment.md R-WX-01). Expected values are
// evaluated independently in float64 from the rules, not from this
// implementation's output.

#include "../../support/check.hpp"

#include "eawr/presentation/lighting/caster_reach.hpp"
#include "eawr/presentation/lighting/clump_turn.hpp"
#include "eawr/presentation/lighting/light_axis.hpp"
#include "eawr/presentation/lighting/wind.hpp"
#include "eawr/presentation/space/view_cull.hpp"

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string_view>
#include <vector>

namespace {

namespace wind = eawr::presentation::lighting::wind;
namespace assets = eawr::assets;

eawr::testing::Checker local_checker;
int& failures = local_checker.failures;

void expect(const bool condition, const std::string_view message) {
    local_checker.check(condition, message, std::cerr);
}

bool near(const float left, const double right, const double tolerance = 2e-5) {
    return std::abs(static_cast<double>(left) - right) <= tolerance;
}

bool near(const assets::Vec3f& left, const double x, const double y, const double z,
          const double tolerance = 2e-5) {
    return near(left.x, x, tolerance) && near(left.y, y, tolerance) && near(left.z, z, tolerance);
}

assets::RawField float_mini(const std::uint32_t id, const float value, const std::size_t size = 4) {
    assets::RawField field;
    field.id = id;
    const auto raw = std::bit_cast<std::uint32_t>(value);
    for (std::size_t index = 0; index < size; ++index) {
        field.bytes.push_back(static_cast<std::byte>(index < 4 ? (raw >> (8U * index)) & 0xFFU : 0x7FU));
    }
    return field;
}

wind::Matrix translation(const float x, const float y, const float z) {
    return {1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F, x, y, z, 1.0F};
}

void environment_cases() {
    assets::EnvironmentDescriptor record;
    auto parsed = wind::environment_wind(record);
    expect(parsed.heading_degrees == 0.0F && parsed.speed == 2.0F && near(parsed.vector, 2.0, 0.0, 0.0),
           "an environment without wind minis keeps heading 0 and speed 2.0: wind (2, 0, 0)");

    // C-09: heading 90 degrees and speed 4 point along +Y.
    record.fields = {float_mini(0x2b, 90.0F), float_mini(0x2c, 4.0F)};
    parsed = wind::environment_wind(record);
    expect(near(parsed.vector, 0.0, 4.0, 0.0, 1e-5), "heading 90 and speed 4 give (0, 4, 0), not the light convention");

    // R-DEC-02/03: last complete occurrence wins, a short mini is skipped, a
    // longer one is read as its prefix; a non-finite value keeps the last read.
    record.fields = {float_mini(0x2c, 5.06F), float_mini(0x2c, 7.0F, 2), float_mini(0x2c, 3.0F, 6),
                     float_mini(0x2c, std::numeric_limits<float>::quiet_NaN())};
    parsed = wind::environment_wind(record);
    expect(parsed.speed == 3.0F && near(parsed.vector, 3.0, 0.0, 0.0),
           "the last readable speed mini wins; a short or non-finite one is ignored, a long one read as its prefix");
    record.fields = {float_mini(0x2b, 180.0F), float_mini(0x2c, 0.0F)};
    parsed = wind::environment_wind(record);
    expect(parsed.speed == 0.0F && near(parsed.vector, 0.0, 0.0, 0.0), "speed 0 is no wind at any heading");
}

void clock_cases() {
    expect(wind::advance_clock(0.0F, 0.5F) == 0.5F, "the clock advances by the frame delta");
    expect(wind::advance_clock(2.0F, 3.0F) == 3.0F, "a frame advances the clock by at most 1 s");
    expect(near(wind::advance_clock(28799.5F, 1.0F), 0.5), "the clock wraps at 28800 s");
    expect(wind::advance_clock(4.0F, -1.0F) == 4.0F && wind::advance_clock(4.0F, 0.0F) == 4.0F
               && wind::advance_clock(4.0F, std::numeric_limits<float>::infinity()) == 4.0F
               && wind::advance_clock(4.0F, std::numeric_limits<float>::quiet_NaN()) == 4.0F,
           "a negative, zero or non-finite delta does not move the clock");
}

void bend_cases() {
    const assets::Vec3f wind_vector{2.0F, -1.0F, 0.0F};
    expect(near(wind::bend_vector(wind_vector, 0.0F, 0.0F, 0.0F), 1.0, -0.5, 0.0),
           "at the grid origin and t = 0 the bend is half the wind");
    expect(near(wind::bend_vector(wind_vector, 0.0F, 0.0F, 0.75F), 2.0, -1.0, 0.0),
           "a quarter of the 3 s period later the bend is the whole wind");
    expect(near(wind::bend_vector(wind_vector, 250.0F, 250.0F, 0.0F), 1.0, -0.5, 0.0, 1e-4),
           "at (250, 250) the spatial phase is a whole turn");
    const double phased = 0.01804870116788193;
    expect(near(wind::bend_vector(wind_vector, 125.0F, 250.0F, 0.0F), 2.0 * phased, -phased, 0.0),
           "at (125, 250) the phase is 2 pi sin(pi / 4)");
    const double later = 0.8861365921013894;
    expect(near(wind::bend_vector(wind_vector, 125.0F, 250.0F, 1.3F), 2.0 * later, -later, 0.0),
           "the bend at t = 1.3 s");
    expect(near(wind::bend_vector(wind_vector, 125.0F, 250.0F, 3001.3F), 2.0 * later, -later, 0.0, 1e-3),
           "the bend repeats every 3 s, also late in the clock");
}

void box_cases() {
    // 90 degrees about +Z, scale 2, then translated by (10, 0, 0).
    const wind::Matrix turned{0.0F, 2.0F, 0.0F, 0.0F, -2.0F, 0.0F, 0.0F, 0.0F,
                              0.0F, 0.0F, 2.0F, 0.0F, 10.0F, 0.0F, 0.0F, 1.0F};
    const wind::Box box{{1.0F, 2.0F, 3.0F}, {1.0F, 0.5F, 2.0F}};
    const wind::Box moved = wind::transform_box(box, turned);
    expect(near(moved.centre, 6.0, 2.0, 6.0) && near(moved.half_extent, 1.0, 2.0, 4.0),
           "a box moves its centre and sums its half extents through the absolute matrix");
    const float c = std::cos(0.5F), s = std::sin(0.5F);
    const wind::Matrix tilted{c, s, 0.0F, 0.0F, -s, c, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F};
    const wind::Box spun = wind::transform_box({{0.0F, 0.0F, 0.0F}, {2.0F, 1.0F, 1.0F}}, tilted);
    expect(near(spun.half_extent, 2.0 * std::cos(0.5) + std::sin(0.5), 2.0 * std::sin(0.5) + std::cos(0.5), 1.0),
           "a rotated box grows to the axis-aligned box of its corners");

    assets::Model model;
    model.bones.resize(2);
    assets::Mesh canopy;
    canopy.bounds_min = {-1.0F, -1.0F, 0.0F};
    canopy.bounds_max = {1.0F, 1.0F, 10.0F};
    canopy.bone = 0;
    assets::Mesh shadow;
    shadow.visible = false;
    shadow.bounds_min = {0.0F, 0.0F, 0.0F};
    shadow.bounds_max = {2.0F, 2.0F, 4.0F};
    shadow.bone = 1;
    model.meshes = {canopy, shadow};
    const std::array<wind::Matrix, 2> bones{translation(0.0F, 0.0F, 0.0F), translation(0.0F, 0.0F, 8.0F)};
    const auto bent = wind::model_bend_box(model, bones);
    expect(bent && near(bent->centre, 0.5, 0.5, 6.0) && near(bent->half_extent, 1.5, 1.5, 6.0),
           "the bend box is the union of every mesh box under its bone, a hidden mesh included");
    model.meshes[1].bone = -1;
    const auto unbound = wind::model_bend_box(model, bones);
    expect(unbound && near(unbound->centre, 0.5, 0.5, 5.0) && near(unbound->half_extent, 1.5, 1.5, 5.0),
           "a mesh without a bone keeps its authored box");
    model.meshes.clear();
    expect(!wind::model_bend_box(model, bones), "a model without meshes has no bend box");
}

void inverse_cases() {
    const wind::Matrix turned{0.0F, 2.0F, 0.0F, 0.0F, -2.0F, 0.0F, 0.0F, 0.0F,
                              0.0F, 0.0F, 2.0F, 0.0F, 10.0F, 3.0F, -4.0F, 1.0F};
    const auto inverse = wind::invert_affine(turned);
    bool identity = inverse.has_value();
    if (inverse) {
        for (int row = 0; row < 4; ++row) {
            for (int column = 0; column < 4; ++column) {
                double sum = 0.0;
                for (int k = 0; k < 4; ++k) {
                    sum += static_cast<double>((*inverse)[static_cast<std::size_t>(k * 4 + row)])
                        * static_cast<double>(turned[static_cast<std::size_t>(column * 4 + k)]);
                }
                identity = identity && std::abs(sum - (row == column ? 1.0 : 0.0)) < 1e-5;
            }
        }
    }
    expect(identity, "an affine matrix times its inverse is the identity");
    wind::Matrix flat = turned;
    flat[10] = 0.0F;
    expect(!wind::invert_affine(flat), "a singular matrix has no inverse");
}

void tree_and_grass_cases() {
    expect(near(wind::tree_offset(0.6F, {1.0F, 2.0F, 0.0F}, 24.0F, 48.0F), 0.15, 0.3, 0.0),
           "Tree.fx moves a vertex by BendScale x bend x z^2 / H^2");
    expect(near(wind::tree_offset(0.6F, {1.0F, 2.0F, 0.0F}, -24.0F, 48.0F), 0.15, 0.3, 0.0),
           "the tree bend follows z squared below the pivot too");
    expect(near(wind::tree_offset(1.0F, {1.0F, 0.0F, 0.0F}, 5.0F, 0.0F), 0.0, 0.0, 0.0),
           "a model without height does not bend");

    const auto naboo = wind::grass_wave(0.07F, 2.0F);
    expect(near(naboo.normalized_speed, 0.014) && near(naboo.time_scale, 0.13725)
               && near(naboo.bend_bias, 0.14) && near(naboo.bend_scale, 10.147),
           "Grass.fx at BendScale 0.07 in a 2.0 wind: time scale 0.13725 (a 7.29 s period), bend 0.14 + 10.147 a");
    const auto still = wind::grass_wave(1.0F, 0.0F);
    expect(still.time_scale == 0.125F && still.bend_bias == 0.0F && still.bend_scale == 10.0F,
           "without wind the grass wave keeps its minimum rate");
    expect(near(wind::grass_anim(0.125F, 0.0F, 5.0F, 0.0F), 0.9999998414659172),
           "the wave phase adds (x + y) / 20 of a turn");
    expect(near(wind::grass_anim(0.125F, 2.0F, 0.0F, 0.0F), 0.9999998414659172),
           "the wave phase adds the time scale times the clock");

    expect(near(wind::grass_offset(1.0F, {0.0F, 4.0F, 0.0F}, 0.0F, 0.0F, 0.0F, 0.0F), 0.0, 11.1, 0.0),
           "a grass tip (v = 0) in a 4.0 wind at wave 0.5 moves (4 + 14.2 x 0.5) along the wind");
    expect(near(wind::grass_offset(1.0F, {0.0F, 4.0F, 0.0F}, 0.0F, 0.0F, 0.0F, 1.0F), 0.0, 0.0, 0.0),
           "a grass base (v = 1) stays put");
    expect(near(wind::grass_offset(1.0F, {0.0F, 0.0F, 0.0F}, 1.0F, 0.0F, 0.0F, 0.0F), 0.0, 0.0, 0.0),
           "without wind the grass does not move");
}

// G-10. Every place a corner can have, by a full turn and all wind directions, against the box of the land map (the turn through the
// bone, the placement, then the wind) and against what the engine makes of its box and margin.
namespace turn = eawr::presentation::lighting::clump_turn;

turn::Place after(const turn::Place& outer, const turn::Place& inner) {
    turn::Place result{};
    for (std::size_t column = 0; column < 4; ++column) for (std::size_t row = 0; row < 3; ++row) {
        for (std::size_t k = 0; k < 3; ++k) result[4 * column + row] += outer[4 * k + row] * inner[4 * column + k];
        if (column == 3) result[12 + row] += outer[12 + row];
    }
    result[15] = 1.0F;
    return result;
}

bool holds(const turn::Box& box, const std::array<double, 3>& point) {
    for (std::size_t axis = 0; axis < 3; ++axis) {
        if (point[axis] < static_cast<double>(box.low[axis]) - 0.02 || point[axis] > static_cast<double>(box.high[axis]) + 0.02) return false;
    }
    return true;
}

void card_cases() {
    struct Corner { assets::Vec3f at; std::array<float, 2> middle; float v; };
    const std::array corners{Corner{{90.0F, 0.0F, 0.0F}, {0.0F, 0.0F}, 1.0F}, Corner{{110.0F, 0.0F, 30.0F}, {0.0F, 0.0F}, 0.0F}, // weights zero
        Corner{{-12.0F, 5.0F, 25.0F}, {-20.0F, 4.0F}, 0.2F}, Corner{{7.0F, 7.0F, 3.0F}, {7.0F, 7.0F}, 1.5F}};
    const std::array<turn::Place, 4> bones{turn::unmoved,
        turn::Place{2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 1},                              // twice the size
        turn::Place{2, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1},                              // twice as wide
        turn::Place{0.3F, 1.7F, 0.4F, 0, -1.2F, 0.2F, 0.9F, 0, 0.5F, -0.4F, 0.8F, 0, 30, -20, 5, 1}}; // leaning, uneven, elsewhere
    const std::array<turn::Place, 5> objects{turn::unmoved,
        turn::Place{0.5F, 0, 0, 0, 0, 0.5F, 0, 0, 0, 0, 0.5F, 0, 700, 300, 40, 1},                // half the size
        turn::Place{0.5F, 0, 0, 0, 0, 3, 0, 0, 0, 0, 1.5F, 0, -50, 20, 0, 1},                     // uneven
        turn::Place{0, 0.5F, 0, 0, -2, 0, 0, 0, 0, 0, 1.3F, 0, 10, 10, 10, 1},                    // uneven and turned
        turn::Place{0.0001F, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}};                       // very thin
    const std::array<std::array<float, 2>, 5> winds{{{4.0F, 5.0F}, {0.25F, 2.0F}, {1.0F, 10.0F}, {-3.0F, 5.0F}, {4.0F, 0.0F}}}; // BendScale, speed
    float tip = 0.0F;
    for (const auto& corner : corners) tip = std::max(tip, std::abs(1.0F - corner.v));
    bool map = true, engine = true, sphere = true, sensible = true;
    for (const auto& bone : bones) for (const auto& object : objects) for (const auto& [bend_scale, speed] : winds) {
        const float push = turn::wind_push(bend_scale, speed, tip);
        turn::Box local; // as the land map and the mesh upload make it
        for (const auto& corner : corners) turn::hold_turn(local, bone, corner.at, corner.middle);
        turn::Box world = turn::carried(local, object);
        for (const std::size_t axis : {std::size_t{0}, std::size_t{1}}) { world.low[axis] -= push; world.high[axis] += push; }
        turn::Box roomy = local; // the engine grows its box on every side, and then moves it
        const auto room = turn::room_before(object, push);
        for (std::size_t axis = 0; axis < 3; ++axis) { roomy.low[axis] -= room[axis]; roomy.high[axis] += room[axis]; }
        const turn::Box seen = turn::carried(roomy, object);
        for (std::size_t axis = 0; axis < 3; ++axis) { // the engine's box is never more than the push larger than the land map's
            sensible = sensible && seen.low[axis] > world.low[axis] - push - 0.1F && seen.high[axis] < world.high[axis] + push + 0.1F;
        }
        // The renderer's own view check: the sphere about the box, and the wind in the world.
        const std::array<float, 3> half{(local.high[0] - local.low[0]) / 2, (local.high[1] - local.low[1]) / 2, (local.high[2] - local.low[2]) / 2};
        std::array<double, 3> centre{};
        for (std::size_t axis = 0; axis < 3; ++axis) centre[axis] = static_cast<double>(object[axis] * (local.low[0] + half[0])
            + object[4 + axis] * (local.low[1] + half[1]) + object[8 + axis] * (local.low[2] + half[2]) + object[12 + axis]);
        const double radius = static_cast<double>(eawr::presentation::space::stretched_radius(std::hypot(half[0], half[1], half[2]),
            {object[0], object[1], object[2]}, {object[4], object[5], object[6]}, {object[8], object[9], object[10]}) + push);
        const turn::Place all = after(object, bone);
        for (const auto& corner : corners) for (int step = 0; step < 72; ++step) {
            const double angle = step * 3.14159265358979 / 36.0;
            const double x = static_cast<double>(corner.at.x - corner.middle[0]), y = static_cast<double>(corner.at.y - corner.middle[1]);
            const std::array<double, 3> turned{static_cast<double>(corner.middle[0]) + std::cos(angle) * x - std::sin(angle) * y,
                static_cast<double>(corner.middle[1]) + std::sin(angle) * x + std::cos(angle) * y, static_cast<double>(corner.at.z)};
            std::array<double, 3> stands{};
            for (std::size_t axis = 0; axis < 3; ++axis) stands[axis] = static_cast<double>(all[axis]) * turned[0]
                + static_cast<double>(all[4 + axis]) * turned[1] + static_cast<double>(all[8 + axis]) * turned[2] + static_cast<double>(all[12 + axis]);
            for (int heading = 0; heading < 12; ++heading) for (const double wave : {0.0, 0.5, 1.0}) {
                const double w = static_cast<double>(bend_scale) * static_cast<double>(speed) / 10.0;
                const double shift = speed > 0.0F ? (1.0 - static_cast<double>(corner.v)) * (10.0 * w + (10.0 + 10.5 * w) * wave) : 0.0; // G-05
                const double way = heading * 3.14159265358979 / 6.0;
                const std::array<double, 3> point{stands[0] + shift * std::cos(way), stands[1] + shift * std::sin(way), stands[2]};
                map = map && holds(world, point);
                engine = engine && holds(seen, point);
                sphere = sphere && std::hypot(point[0] - centre[0], point[1] - centre[1], point[2] - centre[2]) <= radius + 0.02;
            }
        }
    }
    expect(map, "the land map's box holds every turn of a card and every push of the wind, at any scale");
    expect(engine, "so does the engine's box with its margin");
    expect(sphere, "and the sphere of the view check");
    expect(sensible, "the engine's box stays sensible in the world, also for a very thin object");

    turn::Box card; // not larger than needed: x 90 to 110 about the origin, twice as wide by its bone
    for (const float x : {90.0F, 110.0F}) turn::hold_turn(card, bones[2], {x, 0.0F, 0.0F}, {0.0F, 0.0F});
    expect(near(card.low[0], -220.0, 1e-3) && near(card.high[0], 220.0, 1e-3) && near(card.low[1], -110.0, 1e-3) && near(card.high[2], 0.0),
           "the box of a card is what its whole turn covers and no more");
    expect(near(turn::wind_push(4.0F, 5.0F, 1.0F), 51.0) && near(turn::wind_push(1.0F, 10.0F, 1.0F), 30.5) && turn::wind_push(4.0F, 0.0F, 1.0F) == 0.0F,
           "BendScale 4 in a wind of 5 pushes a tip up to 51, and without a wind nothing moves");
    expect(near(turn::room_before(objects[1], 51.0F)[0], 102.0, 1e-3) && near(turn::room_before(turn::unmoved, 51.0F)[2], 51.0, 1e-3),
           "an object of half the size needs twice the room");
    const auto thin = turn::room_before(objects[4], 51.0F);
    expect(near(thin[0], 510000.0, 1.0) && near(thin[1], 51.0, 1e-3) && near(thin[2], 51.0, 1e-3),
           "a thin object gets much room along its thin axis only");
    const turn::Place flat{0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    expect(std::isinf(turn::room_before(flat, 51.0F)[0]) && turn::room_before(flat, 0.0F) == std::array<float, 3>{},
           "a flat object must not be left out while the wind blows, and without a wind it needs nothing");
    turn::Box broken;
    turn::hold_turn(broken, turn::unmoved, {1.0F, 2.0F, 3.0F}, {std::numeric_limits<float>::quiet_NaN(), 0.0F});
    expect(broken.empty(), "a weight that is no number does not spoil the box");
}

// T-10. The axes a bone ends with, composed as the renderer does it, for bones that stand, lean and are stretched or mirrored.
void light_axis_cases() {
    namespace light_axis = eawr::presentation::lighting;
    using Axis = std::array<float, 3>;
    using Axes = light_axis::BoneAxes;
    const std::array<Axes, 5> bones{{{{{1.0F, 0.0F, 0.0F}, {0.0F, 1.0F, 0.0F}, {0.0F, 0.0F, 1.0F}}},
        {{{0.0F, 0.0F, -3.0F}, {0.0F, 2.0F, 0.0F}, {0.5F, 0.0F, 0.0F}}},                   // turned, every axis stretched differently
        {{{0.6F, 0.8F, 0.0F}, {-0.8F, 0.6F, 0.0F}, {0.0F, 0.0F, 1.0F}}},                   // leaning
        {{{1.0F, 0.0F, 0.0F}, {0.4F, 1.5F, 0.0F}, {0.0F, 0.3F, 2.0F}}},                    // sheared
        {{{-1.0F, 0.0F, 0.0F}, {0.0F, 1.0F, 0.0F}, {0.0F, 0.0F, 1.0F}}}}};                 // mirrored
    const std::array<Axis, 4> lights{{{0.5F, 0.7F, 0.5F}, {-0.9F, 0.1F, 0.2F}, {0.0F, 0.6F, -0.8F}, {3.0F, 4.0F, 1.0F}}};
    bool faces = true, upright = true, even = true;
    for (const auto& bone : bones) for (const auto& light : lights) {
        const auto turn = light_axis::turn_to_light(bone, light);
        if (!turn) { faces = false; continue; }
        Axes made{};
        for (std::size_t column = 0; column < 3; ++column) for (std::size_t row = 0; row < 3; ++row) for (std::size_t k = 0; k < 3; ++k)
            made[column][row] += bone[k][row] * (*turn)[column][k];
        const float size = light_axis::axis_length(bone[1]);
        faces = faces && near(light_axis::axis_dot(made[0], light), 0.0, 1e-4) && light_axis::axis_dot(made[2], light) > 0.0F;
        for (std::size_t row = 0; row < 3; ++row) upright = upright && near(made[1][row], static_cast<double>(bone[1][row]), 1e-5);
        for (std::size_t column = 0; column < 3; ++column) {
            even = even && near(light_axis::axis_length(made[column]), static_cast<double>(size), 1e-4)
                && near(light_axis::axis_dot(made[column], made[(column + 1) % 3]), 0.0, 1e-4);
        }
    }
    expect(faces, "the back of a light-axis bone faces the light as far as a turn about its upright axis goes");
    expect(upright, "its upright axis stays");
    expect(even, "the turned axes stand straight on each other and are as long as the upright one");
    const Axes flat{{{1.0F, 0.0F, 0.0F}, {0.0F, 1.0F, 0.0F}, {0.0F, 0.0F, 0.0F}}};
    expect(!light_axis::turn_to_light(bones[0], {0.0F, 1.0F, 0.0F}) && !light_axis::turn_to_light(bones[0], {0.0F, 0.0F, 0.0F})
            && !light_axis::turn_to_light(flat, {0.0F, 0.0F, 1.0F}),
        "a light along the upright axis, no light and a flattened bone give no turn");
    expect(light_axis::axes_usable(bones[1]) && !light_axis::axes_usable(flat) && !light_axis::axes_usable(Axes{}),
        "only a flattened or collapsed bone has to be tried again");
}

// DEV-64: which objects cast, by the ground in view and the light.
void caster_reach_cases() {
    using namespace eawr::presentation::lighting::caster_reach;
    const auto meets = [](const double left, const double right, const double tolerance) { return std::abs(left - right) < tolerance; };
    // Straight down from a height of 100: the picture is 200 units wide on the ground.
    const View down{.eye = {0.0F, 100.0F, 0.0F}, .target = {0.0F, 0.0F, 0.0F}, .up = {0.0F, 0.0F, -1.0F}, .half_tan_y = 0.5, .aspect = 2.0, .nearest = 1.0, .farthest = 1000.0};
    const Ground plain{.low = {-5000.0F, 0.0F, -5000.0F}, .high = {5000.0F, 0.0F, 5000.0F}};
    expect(meets(sunward_edge(down, plain, {0.8, 0.6, 0.0}), 80.0, 1e-3), "the ground in view ends at the edge of the picture on the sunny side");
    expect(meets(sunward_edge(down, plain, {0.6, 0.8, 0.0}), 79.8, 1e-3), "under a high sun the lens itself is the furthest point");
    const Ground narrow{.low = {-5000.0F, 0.0F, -5000.0F}, .high = {40.0F, 0.0F, 5000.0F}};
    expect(meets(sunward_edge(down, narrow, {1.0, 0.0, 0.0}), 40.0, 1e-3), "there is no ground beyond the map");
    View flat = down;
    flat.target = {100.0F, 80.0F, 0.0F};
    flat.up = {0.0F, 1.0F, 0.0F};
    const double ahead = sunward_edge(flat, plain, {1.0, 0.0, 0.0});
    expect(ahead > 900.0 && ahead < 1200.0, "towards the sun the view goes on to its last depth");
    expect(sunward_edge(flat, plain, {-1.0, 0.0, 0.0}) < 0.0, "with the sun behind the camera only what is near the lens counts");
    const double limit = 80.0 + default_distance;
    const Point light{0.8, 0.6, 0.0};
    expect(!beyond(limit, light, {300.0F, 60.0F, 0.0F, 20.0F}) && !beyond(limit, light, {340.0F, 40.0F, 0.0F, 20.0F}), "what stands near the view casts, also when only its edge does");
    expect(beyond(limit, light, {700.0F, 200.0F, 0.0F, 60.0F}), "a building on a far hill does not");
    expect(!beyond(limit, light, {-900.0F, 200.0F, 0.0F, 10.0F}), "away from the light nothing is left out");
    // A camera that trembles by a few units changes nothing, one that moves on does so once.
    double present = 300.0;
    bool still = true;
    for (int frame = 0; frame < 40; ++frame) {
        const double next = held(present, 296.0 + (frame % 2 == 0 ? 3.0 : -3.0));
        still = still && (frame == 0 || meets(next, present, 1e-9));
        present = next;
    }
    expect(still, "a trembling view leaves the limit where it is");
    expect(meets(held(300.0, 350.0), 350.0, 1e-9) && meets(held(300.0, 200.0), 200.0 + slack, 1e-9) && meets(held(300.0, 295.0), 300.0, 1e-9),
        "it grows at once and shrinks with the slack");
}

} // namespace

int main() {
    environment_cases();
    clock_cases();
    bend_cases();
    box_cases();
    inverse_cases();
    tree_and_grass_cases();
    card_cases();
    light_axis_cases();
    caster_reach_cases();
    if (failures != 0) {
        std::cerr << failures << " foliage wind contract(s) failed\n";
        return 1;
    }
    std::cout << "foliage wind contracts passed\n";
    return 0;
}
