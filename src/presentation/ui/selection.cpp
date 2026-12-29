#include "eawr/presentation/ui/selection.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace eawr::presentation::ui {

bool can_control(const sim::SeatId local, const sim::tactical::TacticalInstance& instance,
    const std::optional<sim::tactical::BattleControllerPolicy>& policy, const bool shared_authorized) noexcept {
    if (!policy) return true;
    const auto seat = std::lower_bound(policy->seats.begin(), policy->seats.end(), local,
        [](const auto& row, const auto id) { return row.seat < id; });
    if (seat == policy->seats.end() || seat->seat != local || !seat->active || seat->kind != sim::SeatKind::human) return false;
    if (instance.control == sim::tactical::UnitControl::shared_structure)
        return seat->player == instance.owner || shared_authorized;
    if (instance.control == sim::tactical::UnitControl::none && shared_authorized
        && std::none_of(policy->factions.begin(), policy->factions.end(),
            [&](const auto& row) { return row.player == instance.owner; })) return true;
    return seat->player == instance.owner && instance.control == sim::tactical::UnitControl::mobile
        && instance.controller_seat == local;
}

bool hears_unit_feedback(const sim::SeatId local, const sim::tactical::PlayerId local_player,
    const sim::tactical::TacticalInstance& instance, const std::optional<sim::tactical::BattleControllerPolicy>& policy,
    const bool shared_authorized) noexcept {
    if (!policy) return instance.owner == local_player;
    return can_control(local, instance, policy, shared_authorized);
}

std::vector<sim::SeatId> gift_recipients(const sim::SeatId local,
    const std::optional<sim::tactical::BattleControllerPolicy>& policy) {
    std::vector<sim::SeatId> result;
    if (!policy) return result;
    const auto sender = std::find_if(policy->seats.begin(), policy->seats.end(),
        [local](const auto& row) { return row.seat == local; });
    if (sender == policy->seats.end() || !sender->active || sender->kind != sim::SeatKind::human) return result;
    for (const auto& seat : policy->seats)
        if (seat.active && seat.kind == sim::SeatKind::human && seat.player == sender->player && seat.seat != local)
            result.push_back(seat.seat);
    std::sort(result.begin(), result.end());
    return result;
}

std::vector<std::vector<sim::EntityId>> gift_chunks(const sim::SeatId local,
    const std::span<const sim::EntityId> selected, const std::span<const sim::tactical::TacticalInstance> instances,
    const std::optional<sim::tactical::BattleControllerPolicy>& policy) {
    std::vector<std::vector<sim::EntityId>> result;
    if (!policy) return result;
    std::vector<sim::EntityId> roots;
    for (const auto id : selected) {
        const auto unit = std::lower_bound(instances.begin(), instances.end(), id,
            [](const auto& row, const auto entity) { return row.entity_id < entity; });
        if (unit != instances.end() && unit->entity_id == id && unit->control == sim::tactical::UnitControl::mobile
            && (!unit->durability || unit->durability->hull.raw() > 0)
            && can_control(local, *unit, policy)) roots.push_back(id);
    }
    std::sort(roots.begin(), roots.end());
    roots.erase(std::unique(roots.begin(), roots.end()), roots.end());
    for (std::size_t start = 0; start < roots.size(); start += sim::tactical::max_units_per_command) {
        const auto end = std::min(roots.size(), start + sim::tactical::max_units_per_command);
        result.emplace_back(roots.begin() + static_cast<std::ptrdiff_t>(start), roots.begin() + static_cast<std::ptrdiff_t>(end));
    }
    return result;
}

namespace {

[[nodiscard]] bool finite(const Vec3f& value) noexcept {
    return std::isfinite(value[0]) && std::isfinite(value[1]) && std::isfinite(value[2]);
}

// Solves R d = v for the 3x3 rotation-and-scale block of `m` (row-major 3x4).
[[nodiscard]] std::optional<Vec3f> solve(const std::array<float, 12>& m, const Vec3f& v) noexcept {
    const double a = m[0], b = m[1], c = m[2];
    const double d = m[4], e = m[5], f = m[6];
    const double g = m[8], h = m[9], i = m[10];
    const double det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    if (!std::isfinite(det) || std::abs(det) < 1.0e-12) return std::nullopt;
    const double x = (v[0] * (e * i - f * h) - b * (v[1] * i - f * v[2]) + c * (v[1] * h - e * v[2])) / det;
    const double y = (a * (v[1] * i - f * v[2]) - v[0] * (d * i - f * g) + c * (d * v[2] - v[1] * g)) / det;
    const double z = (a * (e * v[2] - v[1] * h) - b * (d * v[2] - v[1] * g) + v[0] * (d * h - e * g)) / det;
    return Vec3f{static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)};
}

[[nodiscard]] const BattleUnit* find(const std::span<const BattleUnit> units, const sim::EntityId entity) noexcept {
    const auto found = std::find_if(units.begin(), units.end(),
        [entity](const BattleUnit& unit) { return unit.entity == entity; });
    return found == units.end() ? nullptr : &*found;
}

} // namespace

ScreenRect drag_rect(const std::array<float, 2> start, const std::array<float, 2> end) noexcept {
    return {std::min(start[0], end[0]), std::min(start[1], end[1]), std::max(start[0], end[0]),
            std::max(start[1], end[1])};
}

float drag_extent(const std::array<float, 2> start, const std::array<float, 2> end) noexcept {
    return std::max(std::abs(start[0] - end[0]), std::abs(start[1] - end[1]));
}

SelectionDrag selection_drag(const bool moved, const bool empty, const float extent, const float threshold) noexcept {
    if (!moved) return SelectionDrag::none;
    if (extent > threshold) return SelectionDrag::box;
    return empty ? SelectionDrag::preview : SelectionDrag::none;
}

namespace {

// The ray in a frame's model space: the frame may carry a uniform scale, so directions are solved
// through the same block and the ray parameter stays the world one.
struct ModelRay {
    Vec3f origin{};
    Vec3f direction{};
};

[[nodiscard]] std::optional<ModelRay> model_ray(const PickRay& ray, const std::array<float, 12>& m) noexcept {
    if (!finite(ray.origin) || !finite(ray.direction)) return std::nullopt;
    const Vec3f offset{ray.origin[0] - m[3], ray.origin[1] - m[7], ray.origin[2] - m[11]};
    const auto origin = solve(m, offset);
    const auto direction = solve(m, ray.direction);
    if (!origin || !direction) return std::nullopt;
    return ModelRay{*origin, *direction};
}

// The ray parameter where it enters the box [low, high] (0 when it starts inside), or nothing.
[[nodiscard]] std::optional<double> box_entry(const ModelRay& ray, const Vec3f& low, const Vec3f& high) noexcept {
    for (std::size_t axis = 0; axis < 3; ++axis) {
        if (!(low[axis] <= high[axis])) return std::nullopt;
    }
    double entry = 0.0;
    double leave = std::numeric_limits<double>::infinity();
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

// The ray parameter where it crosses the triangle, from either side, or nothing.
[[nodiscard]] std::optional<double> triangle_entry(const ModelRay& ray, const std::array<Vec3f, 3>& triangle) noexcept {
    const auto sub = [](const Vec3f& a, const Vec3f& b) {
        return std::array<double, 3>{static_cast<double>(a[0]) - b[0], static_cast<double>(a[1]) - b[1],
                                     static_cast<double>(a[2]) - b[2]};
    };
    const auto cross = [](const std::array<double, 3>& a, const std::array<double, 3>& b) {
        return std::array<double, 3>{a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
    };
    const auto dot = [](const std::array<double, 3>& a, const std::array<double, 3>& b) {
        return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    };
    const std::array<double, 3> direction{ray.direction[0], ray.direction[1], ray.direction[2]};
    const auto edge1 = sub(triangle[1], triangle[0]);
    const auto edge2 = sub(triangle[2], triangle[0]);
    const auto p = cross(direction, edge2);
    const double det = dot(edge1, p);
    if (std::abs(det) < 1.0e-12) return std::nullopt;
    const auto s = sub(ray.origin, triangle[0]);
    const double u = dot(s, p) / det;
    if (u < 0.0 || u > 1.0) return std::nullopt;
    const auto q = cross(s, edge1);
    const double v = dot(direction, q) / det;
    if (v < 0.0 || u + v > 1.0) return std::nullopt;
    const double t = dot(edge2, q) / det;
    if (!(t >= 0.0)) return std::nullopt;
    return t;
}

// The ray parameter where it enters the world-space sphere, or nothing.
[[nodiscard]] std::optional<double> sphere_entry(const PickRay& ray, const Vec3f& centre, const float radius) noexcept {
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
    const double closest = (-b - root) / a;
    const double farthest = (-b + root) / a;
    if (farthest < 0.0) return std::nullopt;
    return std::max(closest, 0.0);
}

// How far a node's box stands off its triangles, as a share of the mesh's size: far more than a hit's rounding, so a
// triangle the ray hits always has its node entered, and entered no later than the hit.
constexpr float node_margin = 1.0e-3F;
constexpr std::uint32_t node_triangles = 8;

// A triangle whose hit point the arithmetic resolves. Slivers and triangles with a coordinate that is not finite are not
// trusted to a box.
[[nodiscard]] bool has_area(const std::array<Vec3f, 3>& triangle) noexcept {
    std::array<double, 3> a{}, b{};
    for (std::size_t axis = 0; axis < 3; ++axis) {
        a[axis] = static_cast<double>(triangle[1][axis]) - triangle[0][axis];
        b[axis] = static_cast<double>(triangle[2][axis]) - triangle[0][axis];
    }
    const double x = a[1] * b[2] - a[2] * b[1], y = a[2] * b[0] - a[0] * b[2], z = a[0] * b[1] - a[1] * b[0];
    const double sides = (a[0] * a[0] + a[1] * a[1] + a[2] * a[2]) * (b[0] * b[0] + b[1] * b[1] + b[2] * b[2]);
    const double area = x * x + y * y + z * z;
    return std::isfinite(sides) && std::isfinite(area) && area > 1.0e-10 * sides;
}

// Adds the node over triangles [first, end), split in the middle. Exporters write a surface as strips, so neighbours in the
// list are neighbours on the hull: no sorting, one look at each triangle, since every type's mesh is built as a battle starts.
void add_nodes(PickMesh& mesh, const std::uint32_t first, const std::uint32_t end, const float margin) {
    const std::size_t at = mesh.nodes.size();
    mesh.nodes.emplace_back();
    PickMesh::Node node;
    if (end - first <= node_triangles) {
        node.first = first;
        node.count = end - first;
        node.low = node.high = mesh.triangles[first][0];
        for (std::uint32_t index = first; index < end; ++index) {
            for (const Vec3f& corner : mesh.triangles[index]) {
                for (std::size_t axis = 0; axis < 3; ++axis) {
                    node.low[axis] = std::min(node.low[axis], corner[axis]);
                    node.high[axis] = std::max(node.high[axis], corner[axis]);
                }
            }
        }
        for (std::size_t axis = 0; axis < 3; ++axis) {
            node.low[axis] -= margin;
            node.high[axis] += margin;
        }
    } else {
        const std::uint32_t middle = first + (end - first) / 2;
        add_nodes(mesh, first, middle, margin);
        const std::size_t second = mesh.nodes.size();
        add_nodes(mesh, middle, end, margin);
        const PickMesh::Node& left = mesh.nodes[at + 1];
        const PickMesh::Node& right = mesh.nodes[second];
        for (std::size_t axis = 0; axis < 3; ++axis) {
            node.low[axis] = std::min(left.low[axis], right.low[axis]);
            node.high[axis] = std::max(left.high[axis], right.high[axis]);
        }
    }
    node.next = static_cast<std::uint32_t>(mesh.nodes.size());
    mesh.nodes[at] = node;
}

// The nearest hit on the mesh's triangles, or nothing. The smallest ray parameter wins, whatever the order they are tested in.
[[nodiscard]] std::optional<double> mesh_entry(const ModelRay& ray, const PickMesh& mesh, PickWork& work) noexcept {
    std::optional<double> hit;
    const auto test = [&](const std::size_t first, const std::size_t end) {
        work.triangles += end - first;
        for (std::size_t index = first; index < end; ++index) {
            const auto t = triangle_entry(ray, mesh.triangles[index]);
            if (t && (!hit || *t < *hit)) hit = t;
        }
    };
    if (mesh.nodes.empty()) {
        test(0, mesh.triangles.size());
        return hit;
    }
    test(0, mesh.loose);
    for (std::size_t at = 0; at < mesh.nodes.size();) {
        const PickMesh::Node& node = mesh.nodes[at];
        const auto entry = box_entry(ray, node.low, node.high);
        if (!entry || (hit && *entry > *hit)) {
            at = node.next;
            continue;
        }
        if (node.count != 0) test(node.first, std::size_t{node.first} + node.count);
        ++at;
    }
    return hit;
}

// The pick ray with what every unit's world box needs of it.
struct WorldRay {
    std::array<double, 3> origin{};
    std::array<double, 3> inverse{};
    std::array<bool, 3> flat{};
    double size{}; // how large the origin's coordinates are
};

[[nodiscard]] WorldRay world_ray(const PickRay& ray) noexcept {
    WorldRay result;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        result.origin[axis] = ray.origin[axis];
        result.flat[axis] = std::abs(static_cast<double>(ray.direction[axis])) < 1.0e-12;
        result.inverse[axis] = result.flat[axis] ? 0.0 : 1.0 / ray.direction[axis];
        result.size += std::abs(result.origin[axis]);
    }
    return result;
}

// What a unit's mesh or box can give at most, from its upright world box with room for the rounding of the exact test. Only
// a sure miss is a miss: values that are not numbers leave both answers open.
struct Reach {
    bool missed{};
    double top{};    // no contact is higher
    double margin{};
};

[[nodiscard]] Reach reach(const WorldRay& ray, const std::array<float, 12>& m, const Vec3f& low, const Vec3f& high) noexcept {
    std::array<double, 3> centre{}, half{};
    double size = ray.size;
    for (std::size_t row = 0; row < 3; ++row) {
        centre[row] = m[row * 4 + 3];
        for (std::size_t axis = 0; axis < 3; ++axis) {
            const double turn = m[row * 4 + axis];
            centre[row] += turn * 0.5 * (static_cast<double>(low[axis]) + high[axis]);
            half[row] += std::abs(turn) * 0.5 * (static_cast<double>(high[axis]) - low[axis]);
        }
        size += std::abs(centre[row]) + half[row];
    }
    Reach result;
    result.margin = 1.0e-4 * size;
    result.top = centre[2] + half[2] + result.margin;
    double entry = 0.0;
    double leave = std::numeric_limits<double>::infinity();
    for (std::size_t row = 0; row < 3; ++row) {
        const double room = half[row] + result.margin;
        const double offset = centre[row] - ray.origin[row];
        if (ray.flat[row]) {
            result.missed = result.missed || std::abs(offset) > room;
            continue;
        }
        const double middle = offset * ray.inverse[row];
        const double wide = room * std::abs(ray.inverse[row]);
        entry = std::max(entry, middle - wide);
        leave = std::min(leave, middle + wide);
    }
    result.missed = result.missed || entry > leave;
    return result;
}

[[nodiscard]] Vec3f along(const PickRay& ray, const double t) noexcept {
    return Vec3f{static_cast<float>(ray.origin[0] + t * ray.direction[0]),
                 static_cast<float>(ray.origin[1] + t * ray.direction[1]),
                 static_cast<float>(ray.origin[2] + t * ray.direction[2])};
}

} // namespace

PickMesh make_pick_mesh(std::vector<std::array<Vec3f, 3>> triangles) {
    PickMesh mesh;
    mesh.triangles = std::move(triangles);
    if (mesh.triangles.empty()) return mesh;
    mesh.low = mesh.triangles.front()[0];
    mesh.high = mesh.low;
    for (const auto& triangle : mesh.triangles) {
        for (const Vec3f& corner : triangle) {
            for (std::size_t axis = 0; axis < 3; ++axis) {
                mesh.low[axis] = std::min(mesh.low[axis], corner[axis]);
                mesh.high[axis] = std::max(mesh.high[axis], corner[axis]);
            }
        }
    }
    return mesh;
}

void index_pick_mesh(PickMesh& mesh) {
    if (mesh.indexed) return;
    mesh.indexed = true;
    const auto sound = std::stable_partition(mesh.triangles.begin(), mesh.triangles.end(),
        [](const auto& triangle) { return !has_area(triangle); });
    if (mesh.triangles.size() > std::numeric_limits<std::uint32_t>::max() || sound == mesh.triangles.end()) return;
    mesh.loose = static_cast<std::uint32_t>(sound - mesh.triangles.begin());
    float size = 0.0F;
    for (auto triangle = sound; triangle != mesh.triangles.end(); ++triangle) {
        for (const Vec3f& corner : *triangle) for (const float value : corner) size = std::max(size, std::abs(value));
    }
    mesh.nodes.reserve((mesh.triangles.size() - mesh.loose) / 2 + 1); // a split run has more than 8, so its leaves at least 4
    add_nodes(mesh, mesh.loose, static_cast<std::uint32_t>(mesh.triangles.size()), size * node_margin);
}

std::optional<double> mesh_contact(const PickRay& ray, const std::array<float, 12>& model_to_world,
                                   const PickMesh& mesh) noexcept {
    const auto local = model_ray(ray, model_to_world);
    if (!local || !box_entry(*local, mesh.low, mesh.high)) return std::nullopt;
    PickWork unread;
    return mesh_entry(*local, mesh, unread);
}

std::optional<Vec3f> ray_box_contact(const PickRay& ray, const UnitBox& box) noexcept {
    const auto local = model_ray(ray, box.model_to_world);
    if (!local) return std::nullopt;
    const auto entry = box_entry(*local, box.low, box.high);
    if (!entry) return std::nullopt;
    return along(ray, *entry);
}

namespace {

[[nodiscard]] bool has_mesh(const BattleUnit& unit) noexcept { return unit.mesh != nullptr && !unit.mesh->triangles.empty(); }

// `missed`: the caller knows that the ray passes the unit's mesh or box.
[[nodiscard]] std::optional<Vec3f> contact_of(const PickRay& ray, const BattleUnit& unit, const bool missed,
                                              PickWork& work) noexcept {
    std::optional<double> hit;
    if (!missed) {
        ++work.volumes;
        const auto local = model_ray(ray, unit.box.model_to_world);
        // WSU-11: the collidable meshes, triangle by triangle after a bounds check.
        if (local && has_mesh(unit)) {
            if (box_entry(*local, unit.mesh->low, unit.mesh->high)) hit = mesh_entry(*local, *unit.mesh, work);
        } else if (local) {
            hit = box_entry(*local, unit.box.low, unit.box.high);
        }
    }
    // WSU-10, WSU-12: the override sphere only where the collision geometry is missed.
    if (!hit && unit.sphere_radius > 0.0F && finite(ray.origin) && finite(ray.direction) && finite(unit.position)) {
        hit = sphere_entry(ray, unit.position, unit.sphere_radius);
    }
    if (!hit) return std::nullopt;
    return along(ray, *hit);
}

} // namespace

std::optional<Vec3f> pick_contact(const PickRay& ray, const BattleUnit& unit) noexcept {
    PickWork unread;
    return contact_of(ray, unit, false, unread);
}

std::optional<std::size_t> pick_index(const PickRay& ray, const std::span<const BattleUnit> units,
                                      PickWork* const work) noexcept {
    PickWork unread;
    PickWork& done = work != nullptr ? *work : unread;
    std::optional<std::size_t> best;
    float best_z = -std::numeric_limits<float>::infinity();
    if (!finite(ray.origin) || !finite(ray.direction)) return best;
    const WorldRay world = world_ray(ray);
    for (std::size_t index = 0; index < units.size(); ++index) {
        const BattleUnit& unit = units[index];
        if (unit.entity == sim::invalid_entity_id || !unit.mouse_sensitive) continue;
        const bool mesh = has_mesh(unit);
        const Reach most = reach(world, unit.box.model_to_world, mesh ? unit.mesh->low : unit.box.low,
                                 mesh ? unit.mesh->high : unit.box.high);
        const bool sphere = unit.sphere_radius > 0.0F;
        if (most.missed && !sphere) continue;
        // Nothing of this unit reaches the best contact so far. A sphere counts too: it answers where the mesh is missed.
        if (most.top < best_z
            && (!sphere || static_cast<double>(unit.position[2]) + unit.sphere_radius + most.margin < best_z)) continue;
        const auto contact = contact_of(ray, unit, most.missed, done);
        if (!contact) continue;
        const bool lower = best && (unit.entity < units[*best].entity
            || (unit.entity == units[*best].entity && unit.part < units[*best].part));
        if ((*contact)[2] > best_z || ((*contact)[2] == best_z && lower)) {
            best_z = (*contact)[2];
            best = index;
        }
    }
    return best;
}

std::optional<sim::EntityId> pick_unit(const PickRay& ray, const std::span<const BattleUnit> units) noexcept {
    const auto index = pick_index(ray, units);
    if (!index) return std::nullopt;
    return units[*index].entity;
}

std::vector<sim::EntityId> hover_highlight_targets(const std::span<const BattleUnit> units,
                                                   const std::optional<std::size_t> hovered) {
    std::vector<sim::EntityId> targets;
    if (!hovered || *hovered >= units.size()) return targets;
    const BattleUnit& under = units[*hovered];
    if (under.part == sim::invalid_entity_id) {
        if (under.selectable) targets.push_back(under.entity);
        return targets;
    }
    for (const BattleUnit& unit : units)
        if (unit.entity == under.entity && unit.part != sim::invalid_entity_id && unit.selectable) targets.push_back(unit.part);
    return targets;
}

std::optional<Vec3f> battle_plane_point(const PickRay& ray) noexcept {
    if (!finite(ray.origin) || !finite(ray.direction) || std::abs(ray.direction[2]) < 1.0e-9F) return std::nullopt;
    const float t = -ray.origin[2] / ray.direction[2];
    if (!std::isfinite(t)) return std::nullopt;
    return Vec3f{ray.origin[0] + t * ray.direction[0], ray.origin[1] + t * ray.direction[1], 0.0F};
}

RightRelease right_release(const std::optional<std::array<float, 2>> press, const std::array<float, 2> release,
    const float drag_select_distance, const float drag_click_distance) noexcept {
    if (!press) return RightRelease::ignored;
    const float extent = drag_extent(*press, release);
    if (!(extent > drag_click_distance)) return RightRelease::click;
    return extent < drag_select_distance ? RightRelease::compass : RightRelease::cancel;
}

std::optional<sim::math::Fixed> compass_yaw(const Vec3f& press, const Vec3f& release) noexcept {
    if (!finite(press) || !finite(release)) return std::nullopt;
    const double dx = static_cast<double>(release[0]) - press[0];
    const double dy = static_cast<double>(release[1]) - press[1];
    if (dx == 0.0 && dy == 0.0) return std::nullopt;
    constexpr double degrees = 180.0 / 3.14159265358979323846;
    const auto tenths = static_cast<std::int64_t>(std::round(std::atan2(dy, dx) * degrees * 10.0));
    const auto wrapped = (tenths % 3600 + 3600) % 3600;
    return sim::math::Fixed::from_ratio(wrapped, 10).value();
}

bool compass_visible(const std::optional<std::array<float, 2>> press,
    const std::array<float, 2> cursor, const double held_seconds, const float drag_select_distance,
    const float drag_click_distance) noexcept {
    return held_seconds >= 0.5
        && right_release(press, cursor, drag_select_distance, drag_click_distance) == RightRelease::compass;
}

std::optional<Vec3f> facing_point(const Vec3f& press, const Vec3f& release, const float range) noexcept {
    const float dx = release[0] - press[0];
    const float dy = release[1] - press[1];
    if (!std::isfinite(dx) || !std::isfinite(dy) || !std::isfinite(range) || !(range > 0.0F) || (dx == 0.0F && dy == 0.0F)) {
        return std::nullopt;
    }
    if (!std::isfinite(press[0]) || !std::isfinite(press[1]) || std::abs(press[0]) > facing_target_limit
        || std::abs(press[1]) > facing_target_limit) {
        return std::nullopt;
    }
    constexpr double pi = 3.14159265358979323846;
    // 0.1 degree, the precision of the retail heading.
    const double degrees = std::round(std::atan2(static_cast<double>(dy), static_cast<double>(dx)) * (180.0 / pi) * 10.0) / 10.0;
    const double radians = degrees * (pi / 180.0);
    const double cosine = std::cos(radians);
    const double sine = std::sin(radians);
    // Cut the range where the line leaves the box the simulation accepts, so the order always arrives valid.
    double reach = range;
    const auto bound = [&](const double from, const double step) {
        if (std::abs(step) < 1.0e-12) return;
        const double room = ((step > 0.0 ? static_cast<double>(facing_target_limit) : -static_cast<double>(facing_target_limit)) - from) / step;
        reach = std::min(reach, room);
    };
    bound(static_cast<double>(press[0]), cosine);
    bound(static_cast<double>(press[1]), sine);
    if (!(reach > 0.0) || (reach < range && reach < static_cast<double>(facing_target_min_range))) return std::nullopt;
    return Vec3f{press[0] + static_cast<float>(cosine * reach), press[1] + static_cast<float>(sine * reach), 0.0F};
}

CompassPlan compass_plan(const std::optional<Vec3f>& press, const Vec3f& release, const bool on_selected, const bool space) noexcept {
    if (!press) return {};
    CompassPlan plan{CompassPlan::Kind::move, *press, {}};
    if (on_selected && space) {
        if (const auto toward = facing_point(*press, release)) {
            plan.kind = CompassPlan::Kind::face;
            plan.toward = *toward;
        }
    }
    return plan;
}

bool allied_inspectable(const BattleUnit& unit, const bool ally_of_local) noexcept {
    return ally_of_local && !unit.neutral && !unit.own && !unit.hostile && unit.part == sim::invalid_entity_id
        && !unit.locomotion && !unit.decoration;
}

const BattleUnit* inspect_click(const std::span<const BattleUnit> units, const std::optional<sim::EntityId> picked,
                                const bool armed, const Modifiers modifiers) noexcept {
    if (!picked || armed || modifiers.shift || modifiers.ctrl || modifiers.alt) return nullptr;
    const auto found = std::find_if(units.begin(), units.end(), [&](const BattleUnit& unit) { return unit.entity == *picked; });
    return found != units.end() && found->allied_inspectable ? &*found : nullptr;
}

RightClick right_click(const OrderMode mode, const BattleUnit* over, const bool over_selected, const bool face_drag) noexcept {
    switch (mode) {
    case OrderMode::waypoint: return RightClick::disarm;
    case OrderMode::attack:
        return over != nullptr && over->hostile ? RightClick::order : RightClick::disarm;
    case OrderMode::move:
    case OrderMode::attack_move:
    case OrderMode::guard:
        return RightClick::order;
    case OrderMode::none:
        break;
    }
    // #10195: a face drag (press on a selected ship, in space, compass range) released over the selected ship is still the
    // turn in place; the release target only rules out a plain click.
    if (face_drag && over != nullptr && over->own && over_selected) return RightClick::order;
    if (over != nullptr && ((over->own && over_selected) || (!over->own && !over->hostile))) return RightClick::nothing;
    return RightClick::order;
}

const BattleUnit* right_click_target(const BattleUnit* over, const bool map_object) noexcept {
    return over != nullptr && map_object && over->neutral && !over->hostile && !over->own ? nullptr : over;
}

void Selection::add(const sim::EntityId entity) { append(entity); }

bool Selection::append(const sim::EntityId entity) {
    ++membership_operations_;
    if (!members_.insert(entity).second) return false;
    selected_.push_back(entity);
    return true;
}

void Selection::adopt(std::vector<sim::EntityId> next) {
    selected_ = std::move(next);
    members_.clear();
    members_.reserve(selected_.size());
    members_.insert(selected_.begin(), selected_.end());
    membership_operations_ += selected_.size();
}

void Selection::unique_in_order(std::vector<sim::EntityId>& members) {
    std::unordered_set<sim::EntityId> seen;
    seen.reserve(members.size());
    std::erase_if(members, [&](const sim::EntityId entity) {
        ++membership_operations_;
        return !seen.insert(entity).second;
    });
}

bool Selection::click(const std::optional<sim::EntityId> picked, const Modifiers modifiers,
                      const std::span<const BattleUnit> units, const ScreenRect& viewport) {
    const BattleUnit* unit = picked ? find(units, *picked) : nullptr;
    if (unit == nullptr) {
        if (picked || selected_.empty()) return false;
        clear();
        return true;
    }
    if (!unit->own || !unit->controlled || !unit->selectable || unit->selection_denied || unit->neutral) {
        // FoC: another player's unit gives no select action; with nothing selected the click
        // falls through to the deselect, which has nothing to clear.
        return false;
    }
    if (modifiers.shift) {
        ++membership_operations_;
        if (members_.erase(unit->entity) != 0) std::erase(selected_, unit->entity);
        else append(unit->entity);
        return true;
    }
    if (modifiers.ctrl) return type_on_screen(unit->type, units, viewport);
    if (selected_.size() == 1 && selected_.front() == unit->entity) return false;
    adopt({unit->entity});
    return true;
}

bool Selection::double_click(const std::optional<sim::EntityId> picked, const std::span<const BattleUnit> units,
                             const ScreenRect& viewport) {
    const BattleUnit* unit = picked ? find(units, *picked) : nullptr;
    if (unit == nullptr || !unit->own || !unit->controlled || !unit->selectable || unit->selection_denied || unit->neutral) return false;
    // WSU-18: the picked object's type; for a craft, the craft type, whose objects select as their
    // squadrons (the squadron's first craft stands for the one under the pointer; M2 squadrons are
    // of one craft type).
    if (unit->part != sim::invalid_entity_id) return craft_type_on_screen(unit->part_type, units, viewport);
    return type_on_screen(unit->type, units, viewport);
}

bool Selection::box(const ScreenRect& rect, const bool shift, const std::span<const BattleUnit> units,
                    const std::span<const SquadronIcon> icons) {
    bool icon_found = false;
    for (const SquadronIcon& icon : icons) {
        if (!icon.own || !icon.selectable || !rect.contains_quad(icon.rect)) continue;
        add(icon.entity);
        icon_found = true;
    }
    bool found = false;
    for (const BattleUnit& unit : units) {
        if (!unit.own || !unit.controlled || !unit.selectable || unit.selection_denied || unit.neutral || !unit.locomotion || unit.decoration
            || !unit.screen || !rect.contains_origin(*unit.screen)) continue;
        if (!shift && !found) clear();
        found = true;
        add(unit.entity);
    }
    return found || icon_found;
}

bool Selection::all(const std::span<const BattleUnit> units) {
    std::vector<sim::EntityId> next;
    for (const BattleUnit& unit : units) {
        // S-5a: global admission has no projection or pointer-sensitivity test.
        if (unit.entity == sim::invalid_entity_id || !unit.own || !unit.controlled || !unit.selectable || unit.selection_denied || unit.neutral
            || !unit.locomotion || unit.decoration) continue;
        next.push_back(unit.entity);
    }
    return replace(next);
}

bool Selection::bulk(const std::span<const BattleUnit> units, const std::optional<ScreenRect> viewport,
                     const bool include_heroes) {
    std::vector<sim::EntityId> next;
    for (const auto& unit : units) {
        if (unit.entity == sim::invalid_entity_id || !unit.own || !unit.controlled || !unit.selectable || unit.selection_denied
            || unit.neutral || !unit.locomotion || unit.decoration || (unit.hero && !include_heroes)) continue;
        if (viewport) {
            if (!unit.selection_bounds) continue;
            const auto& bounds = *unit.selection_bounds;
            if (bounds[2] < viewport->min_x || bounds[0] >= viewport->max_x
                || bounds[3] < viewport->min_y || bounds[1] >= viewport->max_y) continue;
        }
        next.push_back(unit.entity);
    }
    return replace(next);
}

bool Selection::type_on_screen(const sim::tactical::TypeId type, const std::span<const BattleUnit> units,
                               const ScreenRect& viewport) {
    bool added = false;
    for (const BattleUnit& unit : units) {
        if (!unit.own || !unit.controlled || !unit.selectable || unit.selection_denied || unit.neutral || unit.decoration || unit.type != type
            || !unit.screen || !viewport.contains_origin(*unit.screen)) continue;
        if (append(unit.entity)) added = true;
    }
    return added;
}

bool Selection::craft_type_on_screen(const sim::tactical::TypeId craft_type, const std::span<const BattleUnit> units,
                                     const ScreenRect& viewport) {
    bool added = false;
    for (const BattleUnit& unit : units) {
        if (!unit.own || !unit.controlled || !unit.selectable || unit.selection_denied || unit.neutral || unit.decoration
            || unit.part == sim::invalid_entity_id || unit.part_type != craft_type) continue;
        if (!unit.screen || !viewport.contains_origin(*unit.screen)) continue;
        if (append(unit.entity)) added = true;
    }
    return added;
}

void Selection::retain_sorted(const std::span<const sim::EntityId> alive) {
    if (selected_.empty() && std::all_of(groups_.begin(), groups_.end(),
            [](const auto& group) { return group.empty(); })) return;
    const auto gone = [this, alive](const sim::EntityId entity) {
        const auto found = std::lower_bound(alive.begin(), alive.end(), entity,
            [this](const sim::EntityId candidate, const sim::EntityId target) {
                ++membership_operations_;
                return candidate < target;
            });
        ++membership_operations_;
        return found == alive.end() || *found != entity;
    };
    std::erase_if(selected_, [this, &gone](const sim::EntityId entity) {
        if (!gone(entity)) return false;
        members_.erase(entity);
        return true;
    });
    for (auto& group : groups_) {
        std::erase_if(group, [this, &gone](const sim::EntityId entity) {
            if (!gone(entity)) return false;
            group_numbers_.erase(entity);
            return true;
        });
    }
}

bool Selection::remove_sorted(const std::span<const sim::EntityId> refused) {
    if (refused.empty() || selected_.empty()) return false;
    const auto before = selected_.size();
    std::erase_if(selected_, [this, refused](const sim::EntityId entity) {
        ++membership_operations_;
        if (!std::binary_search(refused.begin(), refused.end(), entity)) return false;
        members_.erase(entity);
        return true;
    });
    return selected_.size() != before;
}

bool Selection::replace(const std::span<const sim::EntityId> units) {
    std::vector<sim::EntityId> next(units.begin(), units.end());
    unique_in_order(next);
    if (next == selected_) return false;
    adopt(std::move(next));
    return true;
}

void Selection::replace_entity(const sim::EntityId previous, const sim::EntityId replacement) {
    const auto transfer = [=, this](std::vector<sim::EntityId>& members) {
        std::replace(members.begin(), members.end(), previous, replacement);
        unique_in_order(members);
    };
    transfer(selected_);
    adopt(std::move(selected_));

    const auto group = group_of(previous);
    if (!group) return;
    transfer(groups_[*group]);
    group_numbers_.erase(previous);
    const auto [number, inserted] = group_numbers_.try_emplace(replacement, *group);
    if (!inserted && number->second != *group) {
        // As in restore_groups, the first group in numeric order keeps the unit.
        std::erase(groups_[std::max(*group, number->second)], replacement);
        number->second = std::min(*group, number->second);
    }
}

void Selection::owner_changed(const sim::EntityId entity, const sim::tactical::PlayerId previous,
    const sim::tactical::PlayerId current, const sim::tactical::PlayerId observer) {
    if (previous == current || previous != observer) return;
    ++membership_operations_;
    if (members_.erase(entity) != 0) std::erase(selected_, entity);
    for (auto& members : groups_) std::erase(members, entity);
    group_numbers_.erase(entity);
}

void Selection::controller_changed(const sim::EntityId entity, const sim::SeatId previous,
    const sim::SeatId current, const sim::SeatId observer) {
    owner_changed(entity, previous.value, current.value, observer.value);
}

void Selection::assign_group(const std::size_t group) {
    for (const auto entity : groups_.at(group)) group_numbers_.erase(entity);
    for (auto& members : groups_) {
        std::erase_if(members, [this](const sim::EntityId entity) {
            ++membership_operations_;
            return members_.contains(entity);
        });
    }
    groups_.at(group) = selected_;
    for (const auto entity : selected_) group_numbers_[entity] = group;
}

void Selection::restore_groups(Groups saved) {
    groups_ = std::move(saved);
    group_numbers_.clear();
    for (std::size_t group = 0; group < groups_.size(); ++group) {
        std::erase_if(groups_[group], [this, group](const sim::EntityId entity) {
            ++membership_operations_;
            return entity == sim::invalid_entity_id || !group_numbers_.try_emplace(entity, group).second;
        });
    }
}

std::optional<std::size_t> Selection::group_of(const sim::EntityId entity) const noexcept {
    const auto found = group_numbers_.find(entity);
    return found == group_numbers_.end() ? std::nullopt : std::optional<std::size_t>(found->second);
}

std::optional<Vec3f> Selection::recall_group(const std::size_t group, const bool add, const double logical_frame,
                                             const std::span<const BattleUnit> alive) {
    if (!add) clear();
    return selected_group(group, logical_frame, alive);
}

std::optional<Vec3f> Selection::add_to_group(const std::size_t group, const double logical_frame,
                                             const std::span<const BattleUnit> alive) {
    auto& members = groups_.at(group);
    for (std::size_t other = 0; other < groups_.size(); ++other) {
        if (other == group) continue;
        std::erase_if(groups_[other], [this](const sim::EntityId entity) {
            ++membership_operations_;
            return members_.contains(entity);
        });
    }
    std::unordered_set<sim::EntityId> present(members.begin(), members.end());
    membership_operations_ += members.size();
    for (const sim::EntityId entity : selected_) {
        ++membership_operations_;
        if (present.insert(entity).second) members.push_back(entity);
        group_numbers_[entity] = group;
    }
    return selected_group(group, logical_frame, alive);
}

std::optional<Vec3f> Selection::selected_group(const std::size_t group, const double logical_frame,
                                               const std::span<const BattleUnit> alive) {
    double sum_x = 0.0;
    double sum_y = 0.0;
    std::size_t count = 0;
    // The first standing unit of an ID answers for it, as a scan of `alive` would.
    std::unordered_map<sim::EntityId, const BattleUnit*> standing;
    if (!groups_.at(group).empty()) {
        standing.reserve(alive.size());
        for (const BattleUnit& unit : alive) standing.try_emplace(unit.entity, &unit);
        membership_operations_ += alive.size();
    }
    for (const sim::EntityId entity : groups_.at(group)) {
        ++membership_operations_;
        const auto found = standing.find(entity);
        if (found == standing.end()) continue;
        const BattleUnit* unit = found->second;
        if (!unit->controlled) continue;
        add(entity);
        sum_x += unit->position[0];
        sum_y += unit->position[1];
        ++count;
    }
    std::optional<Vec3f> focus;
    if (count > 0 && last_group_ == group && logical_frame >= last_group_frame_
        && logical_frame - last_group_frame_ < control_group_double_tap_frames) {
        focus = Vec3f{static_cast<float>(sum_x / static_cast<double>(count)),
                      static_cast<float>(sum_y / static_cast<double>(count)), 0.0F};
    }
    last_group_ = group;
    last_group_frame_ = logical_frame;
    return focus;
}

} // namespace eawr::presentation::ui
