#include "eawr/platform/collision_debug_overlay_build.hpp"

#include "eawr/sim/math/geometry.hpp"
#include "eawr/sim/math/trig.hpp"
#include "eawr/sim/tactical/land_movement.hpp"
#include "eawr/sim/tactical/land_path.hpp"
#include "eawr/sim/tactical/pathfind.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <span>
#include <utility>

namespace eawr::sim::tactical {
namespace {

using Point = CollisionOverlayPoint;
using Shape = CollisionOverlayShape;
using Use = CollisionOverlayUse;
using Form = CollisionOverlayForm;

constexpr int outline_steps = 48;

double real(const math::Fixed value) noexcept {
    return static_cast<double>(value.raw()) / static_cast<double>(math::Fixed::scale);
}

struct Frame {
    double x{}, y{}, z{};     // centre
    double along_x{1.0}, along_y{}; // unit facing
};

// The curve whose distance from the centre, `angle` away from the facing, is `reach(cos^2 angle)`.
template <typename Reach>
Shape outline(const EntityId object, const Use use, const bool structure, const Frame& frame, const Reach& reach) {
    Shape shape{object, use, Form::outline, structure, {}, {}};
    shape.points.reserve(outline_steps);
    for (int step = 0; step < outline_steps; ++step) {
        const double angle = 2.0 * std::numbers::pi * step / outline_steps;
        const double c = std::cos(angle), s = std::sin(angle), distance = reach(c * c);
        shape.points.push_back({frame.x + distance * (c * frame.along_x - s * frame.along_y),
            frame.y + distance * (c * frame.along_y + s * frame.along_x), frame.z});
    }
    return shape;
}

Shape rectangle(const EntityId object, const bool structure, const Frame& frame, const double along, const double across) {
    Shape shape{object, Use::extents, Form::outline, structure, {}, {}};
    const auto corner = [&](const double a, const double b) {
        shape.points.push_back({frame.x + a * frame.along_x - b * frame.along_y, frame.y + a * frame.along_y + b * frame.along_x,
            frame.z});
    };
    corner(along, across);
    corner(-along, across);
    corner(-along, -across);
    corner(along, -across);
    return shape;
}

// A model box placed by `transform`, through the simulation's own transform_point.
std::optional<Shape> placed_box(const EntityId object, const Use use, const bool structure, const math::Vec3& low,
    const math::Vec3& high, const math::Mat3x4& transform) {
    Shape shape{object, use, Form::box, structure, {}, {}};
    for (unsigned corner = 0; corner < 8; ++corner) {
        const auto at = math::transform_point(transform, {(corner & 1U) != 0 ? high.x : low.x, (corner & 2U) != 0 ? high.y : low.y,
            (corner & 4U) != 0 ? high.z : low.z});
        if (!at) return std::nullopt;
        shape.points.push_back({real(at.value().x), real(at.value().y), real(at.value().z)});
    }
    return shape;
}

Shape world_bounds(const Shape& box) {
    Point low = box.points.front(), high = low;
    for (const auto& point : box.points) {
        low = {std::min(low.x, point.x), std::min(low.y, point.y), std::min(low.z, point.z)};
        high = {std::max(high.x, point.x), std::max(high.y, point.y), std::max(high.z, point.z)};
    }
    Shape shape{box.object, Use::grown, Form::box, box.structure, {}, {}};
    for (unsigned corner = 0; corner < 8; ++corner)
        shape.points.push_back({(corner & 1U) != 0 ? high.x : low.x, (corner & 2U) != 0 ? high.y : low.y,
            (corner & 4U) != 0 ? high.z : low.z});
    return shape;
}

void add_space_movement(const TacticalSession& session, const TacticalSnapshot& snapshot, const CollisionOverlayFilter filter,
    std::vector<Shape>& shapes) {
    const auto instances = snapshot.instances();
    for (const auto& tracked : session.tracked_footprints()) {
        const auto& leaf = tracked.leaf;
        const auto instance = std::lower_bound(instances.begin(), instances.end(), leaf.entity,
            [](const auto& row, const EntityId id) { return row.entity_id < id; });
        if (instance == instances.end() || instance->entity_id != leaf.entity) continue;
        const bool structure = session.motion().find(instance->type_id) == nullptr;
        const Frame frame{real(tracked.centre.x), real(tracked.centre.y), real(instance->fixed_transform.rows[2][3]), real(leaf.facing.x),
            real(leaf.facing.y)};
        const double along = real(leaf.x_extent), across = real(leaf.y_extent);
        // AV-04: the X extent along the facing and the Y extent across it, blended by the squared cosine.
        if (filter.route) {
            shapes.push_back(outline(leaf.entity, Use::route, structure, frame,
                [&](const double c2) { return c2 * along + (1.0 - c2) * across; }));
            if (along != across) shapes.push_back(rectangle(leaf.entity, structure, frame, along, across));
        }
        // Clip the room circle at the two side planes in the ship's current axes.
        if (filter.parking && tracked.parking_radius) {
            const double radius = real(*tracked.parking_radius);
            const auto& pose = instance->fixed_transform.rows;
            const double side = real(tracked.parking_side);
            const Frame parked{real(pose[0][3]), real(pose[1][3]), frame.z,
                real(tracked.parking_facing.x), real(tracked.parking_facing.y)};
            shapes.push_back(outline(leaf.entity, Use::parking, structure, parked, [=](double c2) {
                return side > 0 && side < radius && c2 < 1 ? std::min(radius, side / std::sqrt(1 - c2)) : radius;
            }));
        }
    }
}

void add_land_movement(const LandMovement& movement, const LandOccupancy* grid, std::vector<Shape>& shapes) {
    for (const auto& body : movement.body_shapes()) {
        const auto facing = math::sin_cos_turn(body.facing);
        const Frame frame{real(body.position.x), real(body.position.y), 0.0, real(facing.cosine), real(facing.sine)};
        const double radius = real(body.radius);
        if (radius > 0.0)
            shapes.push_back(outline(body.object, Use::route, body.pad, frame, [&](double) { return radius; }));
        // WLPA-95 tests both boxes, including a generic member opposite a container.
        shapes.push_back(rectangle(body.object, body.pad, frame, real(body.half_x), real(body.half_y)));
    }
    if (grid == nullptr) return;
    for (const auto& occupation : grid->occupations()) {
        Shape shape{occupation.object, Use::blocked, Form::cells, true, {}, {}};
        if (occupation.primary_passability != 0) shape.cells = occupation.primary_cells;
        if (occupation.secondary_passability != 0)
            shape.cells.insert(shape.cells.end(), occupation.secondary_cells.begin(), occupation.secondary_cells.end());
        std::sort(shape.cells.begin(), shape.cells.end());
        shape.cells.erase(std::unique(shape.cells.begin(), shape.cells.end()), shape.cells.end());
        if (!shape.cells.empty()) shapes.push_back(std::move(shape));
    }
}

void add_projectile_shapes(const TacticalSession& session, const TacticalSnapshot& snapshot, std::vector<Shape>& shapes) {
    // On land an object inside another (a garrison, a transport) is out of the hit test: it neither walks nor stands in the grid.
    std::vector<EntityId> walking, standing;
    const auto* movement = session.land_movement();
    if (movement != nullptr) {
        for (const auto& member : movement->members()) walking.push_back(member.object);
        for (const auto& pad : movement->pads()) standing.push_back(pad.object);
        if (const auto* grid = session.land_occupancy())
            for (const auto& row : grid->occupations()) standing.push_back(row.object);
        std::sort(walking.begin(), walking.end());
        std::sort(standing.begin(), standing.end());
    }
    for (const auto& instance : snapshot.instances()) {
        const auto* profile = session.combat().find(instance.type_id);
        if (profile == nullptr || !profile->collision || !profile->living_projectile_collision) continue;
        bool structure = session.motion().find(instance.type_id) == nullptr
            && session.motion().squadrons.find_craft(instance.type_id) == nullptr;
        if (movement != nullptr) {
            structure = !std::binary_search(walking.begin(), walking.end(), instance.entity_id);
            if (structure && !std::binary_search(standing.begin(), standing.end(), instance.entity_id)) continue;
        }
        const auto id = instance.entity_id;
        const auto& placed = instance.fixed_transform;
        const auto& gate = !profile->meshes.empty() && profile->mesh_bounds ? *profile->mesh_bounds : *profile->collision;
        if (auto box = placed_box(id, Use::hull, structure, gate.min, gate.max, placed)) shapes.push_back(std::move(*box));
        const auto* health = session.unit_components(id).durability;
        const auto* limits = session.durability().find(instance.type_id);
        for (const auto& mesh : profile->meshes) {
            if (mesh.shield || mesh.hardpoint == no_hardpoint || mesh.nodes.empty()) continue;
            // DG-38: a destroyed hardpoint's attached model no longer collides.
            const auto source = mesh.source_hardpoint;
            if (source != no_hardpoint && health != nullptr && limits != nullptr && source < limits->hardpoints.size()
                && source < health->hardpoints.size() && limits->hardpoints[source].max_health.raw() > 0
                && health->hardpoints[source].raw() <= 0) continue;
            if (auto box = placed_box(id, Use::hardpoint, structure, mesh.nodes[0].min, mesh.nodes[0].max, placed))
                shapes.push_back(std::move(*box));
        }
        if (profile->sphere_modifier)
            if (const auto box = placed_box(id, Use::grown, structure, profile->collision->min, profile->collision->max, placed))
                shapes.push_back(world_bounds(*box));
    }
}

} // namespace

CollisionOverlayData build_collision_overlay(const TacticalSession& session, const CollisionOverlayFilter filter) {
    CollisionOverlayData data;
    data.tick = session.completed_tick();
    const auto snapshot = session.snapshot();
    if (snapshot == nullptr) return data;
    if (const auto* movement = session.land_movement()) {
        if (filter.route) add_land_movement(*movement, session.land_occupancy(), data.shapes);
    } else if (filter.route || filter.parking) {
        add_space_movement(session, *snapshot, filter, data.shapes);
    }
    if (filter.hull) add_projectile_shapes(session, *snapshot, data.shapes);
    return data;
}

LandNavOverlayData build_land_nav_overlay(const LandOccupancy& grid, const std::uint32_t mask, const math::Fixed radius) {
    const auto& terrain = grid.terrain();
    LandNavOverlayData data;
    data.revision = grid.revision();
    data.mask = mask;
    data.radius = radius;
    data.columns = terrain.width();
    data.rows = terrain.height();
    data.spacing = real(terrain.spacing());
    data.cells.assign(grid.cells().size(), LandNavCell::terrain);
    const auto footprint = land_footprint(radius, terrain.spacing());
    for (std::uint32_t row = 0; row < data.rows; ++row) {
        for (std::uint32_t column = 0; column < data.columns; ++column) {
            if (!grid.admits(column, row, mask)) continue;
            // The search's own test (LP-03): every cell of the footprint around the centre is inside the grid and admits the class.
            const auto low_x = std::int64_t{column} + footprint.low, high_x = std::int64_t{column} + footprint.high;
            const auto low_y = std::int64_t{row} + footprint.low, high_y = std::int64_t{row} + footprint.high;
            const bool fits = low_x >= 0 && low_y >= 0 && high_x < data.columns && high_y < data.rows
                && grid.admits_footprint(static_cast<std::uint32_t>(low_x), static_cast<std::uint32_t>(low_y),
                    static_cast<std::uint32_t>(high_x), static_cast<std::uint32_t>(high_y), mask);
            data.cells[std::size_t{row} * data.columns + column] = fits ? LandNavCell::open : LandNavCell::tight;
        }
    }
    const auto closes = [&](const std::uint32_t bits, const std::span<const std::uint32_t> cells) {
        if ((bits & ~mask) == 0) return;
        for (const auto cell : cells)
            if (cell < data.cells.size() && data.cells[cell] == LandNavCell::terrain) data.cells[cell] = LandNavCell::object;
    };
    for (const auto& occupation : grid.occupations()) {
        closes(occupation.primary_passability, occupation.primary_cells);
        closes(occupation.secondary_passability, occupation.secondary_cells);
    }
    return data;
}

std::optional<LandNavLayer> land_nav_layer(const TacticalSession& session, const EntityId object) {
    const auto* request = session.land_path_request(object);
    if (!request) return std::nullopt;
    return LandNavLayer{request->mask, request->radius};
}

void follow_land_nav_layer(const TacticalSession& session, const std::span<const EntityId> selection, std::optional<LandNavLayer>& layer) {
    for (auto object = selection.rbegin(); object != selection.rend(); ++object)
        if (const auto found = land_nav_layer(session, *object)) { layer = found; return; }
}

std::shared_ptr<const CollisionOverlayData> next_collision_overlay(const TacticalSession& session,
    const CollisionOverlayFilter filter, const std::optional<std::uint64_t> drawn_tick) {
    if (drawn_tick == session.completed_tick()) return nullptr;
    return std::make_shared<const CollisionOverlayData>(build_collision_overlay(session, filter));
}

std::shared_ptr<const LandNavOverlayData> next_land_nav_overlay(const TacticalSession& session, const LandNavLayer layer,
    const std::optional<std::uint64_t> drawn_revision) {
    const auto* grid = session.land_occupancy();
    if (grid == nullptr || drawn_revision == grid->revision()) return nullptr;
    return std::make_shared<const LandNavOverlayData>(build_land_nav_overlay(*grid, layer.mask, layer.radius));
}

} // namespace eawr::sim::tactical
