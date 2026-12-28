// The unit under the pointer (WSU-10 to WSU-12) is asked for on every frame. These cases pin that the pick gives exactly
// the answer of a plain walk over every unit and every triangle, and that it does not do that walk's work.

#include "eawr/presentation/ui/selection.hpp"
#include "ui_test_support.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace {
using namespace eawr;
namespace ui = presentation::ui;
using test::ui::expect;

// The rule, written out without any shortcut: every unit, every triangle, the nearest hit of each unit, the highest contact
// of all. Its arithmetic is the reference, so a pick that differs in one bit of one contact fails.
namespace plain {

struct Ray {
    ui::Vec3f origin{};
    ui::Vec3f direction{};
};

bool finite(const ui::Vec3f& v) { return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]); }

std::optional<ui::Vec3f> solve(const std::array<float, 12>& m, const ui::Vec3f& v) {
    const double a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9], i = m[10];
    const double det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    if (!std::isfinite(det) || std::abs(det) < 1.0e-12) return std::nullopt;
    const double x = (v[0] * (e * i - f * h) - b * (v[1] * i - f * v[2]) + c * (v[1] * h - e * v[2])) / det;
    const double y = (a * (v[1] * i - f * v[2]) - v[0] * (d * i - f * g) + c * (d * v[2] - v[1] * g)) / det;
    const double z = (a * (e * v[2] - v[1] * h) - b * (d * v[2] - v[1] * g) + v[0] * (d * h - e * g)) / det;
    return ui::Vec3f{static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)};
}

std::optional<Ray> model_ray(const ui::PickRay& ray, const std::array<float, 12>& m) {
    if (!finite(ray.origin) || !finite(ray.direction)) return std::nullopt;
    const auto origin = solve(m, {ray.origin[0] - m[3], ray.origin[1] - m[7], ray.origin[2] - m[11]});
    const auto direction = solve(m, ray.direction);
    if (!origin || !direction) return std::nullopt;
    return Ray{*origin, *direction};
}

std::optional<double> box(const Ray& ray, const ui::Vec3f& low, const ui::Vec3f& high) {
    double entry = 0.0;
    double leave = std::numeric_limits<double>::infinity();
    for (std::size_t axis = 0; axis < 3; ++axis) if (!(low[axis] <= high[axis])) return std::nullopt;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const double o = ray.origin[axis];
        const double d = ray.direction[axis];
        if (std::abs(d) < 1.0e-12) {
            if (o < low[axis] || o > high[axis]) return std::nullopt;
            continue;
        }
        double t0 = (low[axis] - o) / d;
        double t1 = (high[axis] - o) / d;
        if (t0 > t1) std::swap(t0, t1);
        entry = std::max(entry, t0);
        leave = std::min(leave, t1);
        if (entry > leave) return std::nullopt;
    }
    return entry;
}

std::optional<double> triangle(const Ray& ray, const std::array<ui::Vec3f, 3>& corners) {
    using D = std::array<double, 3>;
    const auto sub = [](const ui::Vec3f& a, const ui::Vec3f& b) {
        return D{static_cast<double>(a[0]) - b[0], static_cast<double>(a[1]) - b[1], static_cast<double>(a[2]) - b[2]};
    };
    const auto cross = [](const D& a, const D& b) {
        return D{a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
    };
    const auto dot = [](const D& a, const D& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
    const D direction{ray.direction[0], ray.direction[1], ray.direction[2]};
    const auto edge1 = sub(corners[1], corners[0]);
    const auto edge2 = sub(corners[2], corners[0]);
    const auto p = cross(direction, edge2);
    const double det = dot(edge1, p);
    if (std::abs(det) < 1.0e-12) return std::nullopt;
    const auto s = sub(ray.origin, corners[0]);
    const double u = dot(s, p) / det;
    if (u < 0.0 || u > 1.0) return std::nullopt;
    const auto q = cross(s, edge1);
    const double v = dot(direction, q) / det;
    if (v < 0.0 || u + v > 1.0) return std::nullopt;
    const double t = dot(edge2, q) / det;
    if (!(t >= 0.0)) return std::nullopt;
    return t;
}

std::optional<double> sphere(const ui::PickRay& ray, const ui::Vec3f& centre, const float radius) {
    const double ox = static_cast<double>(ray.origin[0]) - centre[0];
    const double oy = static_cast<double>(ray.origin[1]) - centre[1];
    const double oz = static_cast<double>(ray.origin[2]) - centre[2];
    const double a = static_cast<double>(ray.direction[0]) * ray.direction[0]
        + static_cast<double>(ray.direction[1]) * ray.direction[1] + static_cast<double>(ray.direction[2]) * ray.direction[2];
    if (a < 1.0e-18) return std::nullopt;
    const double b = ox * ray.direction[0] + oy * ray.direction[1] + oz * ray.direction[2];
    const double c = ox * ox + oy * oy + oz * oz - static_cast<double>(radius) * radius;
    const double discriminant = b * b - a * c;
    if (discriminant < 0.0) return std::nullopt;
    const double root = std::sqrt(discriminant);
    if ((-b + root) / a < 0.0) return std::nullopt;
    return std::max((-b - root) / a, 0.0);
}

std::optional<ui::Vec3f> contact(const ui::PickRay& ray, const ui::BattleUnit& unit, std::uint64_t& triangles) {
    std::optional<double> hit;
    const auto local = model_ray(ray, unit.box.model_to_world);
    if (unit.mesh != nullptr && !unit.mesh->triangles.empty()) {
        if (local && box(*local, unit.mesh->low, unit.mesh->high)) {
            for (const auto& corners : unit.mesh->triangles) {
                ++triangles;
                const auto t = triangle(*local, corners);
                if (t && (!hit || *t < *hit)) hit = t;
            }
        }
    } else if (local) {
        hit = box(*local, unit.box.low, unit.box.high);
    }
    if (!hit && unit.sphere_radius > 0.0F && finite(ray.origin) && finite(ray.direction) && finite(unit.position))
        hit = sphere(ray, unit.position, unit.sphere_radius);
    if (!hit) return std::nullopt;
    return ui::Vec3f{static_cast<float>(ray.origin[0] + *hit * ray.direction[0]),
                     static_cast<float>(ray.origin[1] + *hit * ray.direction[1]),
                     static_cast<float>(ray.origin[2] + *hit * ray.direction[2])};
}

std::optional<std::size_t> pick(const ui::PickRay& ray, const std::span<const ui::BattleUnit> units, std::uint64_t& triangles) {
    std::optional<std::size_t> best;
    float best_z = -std::numeric_limits<float>::infinity();
    for (std::size_t index = 0; index < units.size(); ++index) {
        const auto& unit = units[index];
        if (unit.entity == sim::invalid_entity_id || !unit.mouse_sensitive) continue;
        const auto at = contact(ray, unit, triangles);
        if (!at) continue;
        const bool lower = best && (unit.entity < units[*best].entity
            || (unit.entity == units[*best].entity && unit.part < units[*best].part));
        if ((*at)[2] > best_z || ((*at)[2] == best_z && lower)) {
            best_z = (*at)[2];
            best = index;
        }
    }
    return best;
}

} // namespace plain

// The same numbers on every compiler.
struct Numbers {
    std::uint64_t state;
    std::uint64_t next() {
        std::uint64_t z = (state += 0x9E3779B97F4A7C15ULL);
        z = (z ^ (z >> 30U)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27U)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31U);
    }
    float between(const float low, const float high) {
        return low + (high - low) * static_cast<float>(static_cast<double>(next() >> 11U) / 9007199254740992.0);
    }
};

// A closed hull of rings and sides, long along X: `rings * sides * 2` triangles, with a bridge block of flat vertical and
// horizontal faces on top (edge-on to a straight-down ray) and slivers without area, as exported hulls have.
ui::PickMesh hull(const float length, const float width, const float height, const int rings, const int sides) {
    std::vector<std::array<ui::Vec3f, 3>> triangles;
    const auto at = [&](const int ring, const int side) {
        const double along = 3.14159265358979323846 * ring / rings;
        const double around = 2.0 * 3.14159265358979323846 * (side % sides) / sides;
        return ui::Vec3f{static_cast<float>(-std::cos(along) * length), static_cast<float>(std::sin(along) * std::cos(around) * width),
                         static_cast<float>(std::sin(along) * std::sin(around) * height)};
    };
    for (int ring = 0; ring < rings; ++ring) {
        for (int side = 0; side < sides; ++side) {
            triangles.push_back({at(ring, side), at(ring + 1, side), at(ring + 1, side + 1)});
            triangles.push_back({at(ring, side), at(ring + 1, side + 1), at(ring, side + 1)});
        }
    }
    const float x = length * 0.25F, y = width * 0.25F, low = height * 0.5F, top = height * 1.5F;
    const std::array<std::array<float, 2>, 4> corner{{{-x, -y}, {x, -y}, {x, y}, {-x, y}}};
    for (std::size_t i = 0; i < 4; ++i) {
        const auto& a = corner[i];
        const auto& b = corner[(i + 1) % 4];
        triangles.push_back({ui::Vec3f{a[0], a[1], low}, ui::Vec3f{b[0], b[1], low}, ui::Vec3f{b[0], b[1], top}});
        triangles.push_back({ui::Vec3f{a[0], a[1], low}, ui::Vec3f{b[0], b[1], top}, ui::Vec3f{a[0], a[1], top}});
    }
    triangles.push_back({ui::Vec3f{-x, -y, top}, ui::Vec3f{x, -y, top}, ui::Vec3f{x, y, top}});
    triangles.push_back({ui::Vec3f{-x, -y, top}, ui::Vec3f{x, y, top}, ui::Vec3f{-x, y, top}});
    triangles.push_back({ui::Vec3f{-x, 0.0F, top}, ui::Vec3f{0.0F, 0.0F, top}, ui::Vec3f{x, 0.0F, top}});
    triangles.push_back({ui::Vec3f{x, y, top}, ui::Vec3f{x, y, top}, ui::Vec3f{x, y, top}});
    auto mesh = ui::make_pick_mesh(std::move(triangles));
    ui::index_pick_mesh(mesh);
    return mesh;
}

struct Battle {
    std::vector<ui::PickMesh> meshes;
    std::vector<ui::BattleUnit> units;
};

// Big ships over and beside each other, squadrons with spheres between them, units with only a box, equal heights, scenery
// the mouse does not see.
Battle battle(Numbers& numbers, const std::size_t count) {
    Battle result;
    result.meshes.reserve(5);
    result.meshes.push_back(hull(600.0F, 180.0F, 90.0F, 40, 24));
    result.meshes.push_back(hull(250.0F, 60.0F, 40.0F, 30, 20));
    result.meshes.push_back(hull(90.0F, 40.0F, 20.0F, 12, 10));
    result.meshes.push_back(hull(6.0F, 5.0F, 1.5F, 6, 6));
    result.meshes.push_back(ui::PickMesh{});
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t kind = i % 8 == 0 ? 0 : i % 8 == 1 ? 1 : i % 8 == 2 ? 2 : i % 8 == 7 ? 4 : 3;
        ui::BattleUnit unit;
        unit.entity = static_cast<sim::EntityId>(1 + (i * 7919) % 100003);
        unit.part = kind == 3 ? static_cast<sim::EntityId>(200000 + i) : sim::invalid_entity_id;
        if (kind == 3 && i % 3 != 0) unit.entity = static_cast<sim::EntityId>(300000 + i / 8);
        unit.mouse_sensitive = i % 29 != 0;
        unit.mesh = kind == 4 ? nullptr : &result.meshes[kind];
        unit.sphere_radius = kind == 3 ? 50.0F : 0.0F;
        const float yaw = numbers.between(-3.2F, 3.2F), tilt = i % 5 == 0 ? numbers.between(-0.6F, 0.6F) : 0.0F;
        const float scale = i % 4 == 0 ? numbers.between(0.4F, 2.5F) : 1.0F;
        const float c = std::cos(yaw), s = std::sin(yaw), k = std::cos(tilt), n = std::sin(tilt);
        const ui::Vec3f place{numbers.between(-3000.0F, 3000.0F), numbers.between(-3000.0F, 3000.0F),
                              i % 3 == 0 ? 0.0F : numbers.between(-400.0F, 300.0F)};
        unit.box.model_to_world = {c * scale, -s * k * scale, s * n * scale, place[0], s * scale, c * k * scale, -c * n * scale,
                                   place[1], 0.0F, n * scale, k * scale, place[2]};
        unit.box.low = {-120.0F, -60.0F, -30.0F};
        unit.box.high = {120.0F, 60.0F, 30.0F};
        unit.position = place;
        result.units.push_back(unit);
    }
    return result;
}

void same_answer_less_work() {
    Numbers numbers{4645};
    std::uint64_t all = 0;
    ui::PickWork work;
    std::size_t rays = 0, picked = 0, wrong = 0, wrong_contacts = 0;
    for (int scene = 0; scene < 4; ++scene) {
        const auto fight = battle(numbers, 400);
        for (int i = 0; i < 500; ++i, ++rays) {
            ui::PickRay ray;
            // A tactical camera, the straight-down view, a low battle camera inside the fight, and a ray from within.
            const auto& near = fight.units[numbers.next() % fight.units.size()].position;
            const ui::Vec3f aim{near[0] + numbers.between(-80.0F, 80.0F), near[1] + numbers.between(-80.0F, 80.0F), near[2]};
            if (i % 4 == 0) ray.origin = {aim[0], aim[1], 4000.0F};
            else if (i % 4 == 1) ray.origin = {aim[0] - 1500.0F, aim[1] + 200.0F, 2500.0F};
            else if (i % 4 == 2) ray.origin = {aim[0] + numbers.between(-900.0F, 900.0F), aim[1] - 700.0F, numbers.between(-200.0F, 200.0F)};
            else ray.origin = {near[0], near[1], near[2]};
            const float stretch = numbers.between(0.0005F, 0.002F);
            ray.direction = i % 4 == 0 ? ui::Vec3f{0.0F, 0.0F, -1.0F}
                : i % 4 == 3 ? ui::Vec3f{numbers.between(-1.0F, 1.0F), numbers.between(-1.0F, 1.0F), numbers.between(-1.0F, 1.0F)}
                             : ui::Vec3f{(aim[0] - ray.origin[0]) * stretch, (aim[1] - ray.origin[1]) * stretch, (aim[2] - ray.origin[2]) * stretch};
            const auto expected = plain::pick(ray, fight.units, all);
            const auto actual = ui::pick_index(ray, fight.units, &work);
            if (expected) ++picked;
            if (expected != actual) ++wrong;
            if (i % 10 == 0) {
                std::uint64_t ignored = 0;
                for (const auto& unit : fight.units)
                    if (plain::contact(ray, unit, ignored) != ui::pick_contact(ray, unit)) ++wrong_contacts;
            }
        }
    }
    std::cout << "pick: " << rays << " rays, " << picked << " picks, triangles " << work.triangles << " of " << all
              << ", volumes entered " << work.volumes << " of " << rays * 400 << '\n';
    expect(picked > rays / 2, "the scenes put units under the pointer");
    expect(wrong == 0, "every pick is the one the plain walk makes");
    expect(wrong_contacts == 0, "every contact point is the plain walk's, bit for bit");
    expect(work.triangles * 10 < all, "the pick tests less than a tenth of the triangles the plain walk tests");
    expect(work.volumes * 5 < rays * 400, "the pick enters less than a fifth of the units");
}

void odd_input() {
    constexpr float nan = std::numeric_limits<float>::quiet_NaN();
    constexpr float infinity = std::numeric_limits<float>::infinity();
    const auto good = hull(100.0F, 50.0F, 20.0F, 10, 10);
    auto triangles = good.triangles;
    triangles.push_back({ui::Vec3f{nan, 0.0F, 0.0F}, ui::Vec3f{1.0F, nan, 0.0F}, ui::Vec3f{0.0F, 1.0F, nan}});
    triangles.push_back({ui::Vec3f{infinity, 0.0F, 0.0F}, ui::Vec3f{1.0F, 0.0F, 0.0F}, ui::Vec3f{0.0F, 1.0F, 0.0F}});
    auto broken = ui::make_pick_mesh(std::move(triangles));
    ui::index_pick_mesh(broken);
    expect(broken.indexed && broken.loose >= 4 && !broken.nodes.empty(), "slivers and broken triangles stand outside the nodes");
    const auto bare = ui::make_pick_mesh(good.triangles); // without nodes: every triangle is tested, the answer is the same
    expect(!bare.indexed && bare.nodes.empty(), "a mesh has no nodes until it is asked for them");
    std::vector<ui::BattleUnit> units(5);
    for (std::size_t i = 0; i < units.size(); ++i) {
        units[i].entity = static_cast<sim::EntityId>(10 - i);
        units[i].box.low = {-10.0F, -10.0F, -10.0F};
        units[i].box.high = {10.0F, 10.0F, 10.0F};
    }
    units[0].mesh = &broken;
    units[1].mesh = &bare;
    units[2].box.model_to_world = {}; // no volume left
    units[2].sphere_radius = 30.0F;
    units[3].box.model_to_world[3] = nan;
    units[4].box.high = {-20.0F, 10.0F, 10.0F}; // an empty box
    const std::array rays{ui::PickRay{{0.0F, 0.0F, 500.0F}, {0.0F, 0.0F, -1.0F}}, ui::PickRay{{60.0F, 3.0F, 500.0F}, {0.0F, 0.0F, -1.0F}},
        ui::PickRay{{0.0F, 0.0F, 500.0F}, {0.0F, 0.0F, 1.0F}}, ui::PickRay{{0.0F, 0.0F, 500.0F}, {0.0F, 0.0F, 0.0F}},
        ui::PickRay{{nan, 0.0F, 500.0F}, {0.0F, 0.0F, -1.0F}}, ui::PickRay{{0.0F, 0.0F, 500.0F}, {0.0F, infinity, -1.0F}}};
    for (const auto& ray : rays) {
        std::uint64_t ignored = 0;
        expect(ui::pick_index(ray, units) == plain::pick(ray, units, ignored), "odd geometry and odd rays pick as the plain walk does");
        for (const auto& unit : units)
            expect(ui::pick_contact(ray, unit) == plain::contact(ray, unit, ignored), "odd geometry gives the plain walk's contact");
    }
    expect(!ui::pick_index(rays[0], {}), "no units, no pick");
}

} // namespace

int main() {
    same_answer_less_work();
    odd_input();
    return test::ui::failures() == 0 ? 0 : 1;
}
