#include "eawr/presentation/terrain/ground_mark_geometry.hpp"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <numeric>

namespace eawr::presentation::terrain {
namespace {

using Vec3 = std::array<float, 3>;

constexpr std::int32_t bump_render_mode = 12;

[[nodiscard]] Vec3 sub(const Vec3& a, const Vec3& b) noexcept { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
[[nodiscard]] float length(const Vec3& a) noexcept { return std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]); }
[[nodiscard]] float dot(const Vec3& a, const Vec3& b) noexcept { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
[[nodiscard]] Vec3 cross(const Vec3& a, const Vec3& b) noexcept {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
[[nodiscard]] Vec3 unit(Vec3 a) noexcept {
    const float size = length(a);
    if (size > 0.0F)
        for (auto& axis : a) axis *= 1.0F / size;
    return a;
}

// LGM-18: the left and right vertices of the cross sections, in strip order, and how many sections each point has.
struct Sections final {
    std::vector<Vec3> vertices;
    std::vector<std::uint32_t> per_point;
};

// LGM-18: the section square to the end segment, at the first point (index 0) or at the last (index count - 2).
void end_section(const GroundTrack& track, const MarkTerrain& ground, const std::size_t index, Sections& out) {
    const auto& p0 = track.points[index];
    const auto& p1 = track.points[index + 1];
    const float dy = p0[1] - p1[1];
    float x = 0.0F;
    float y = 1.0F;
    if (dy != 0.0F) {
        x = 1.0F;
        y = (p1[0] - p0[0]) / dy;
        const float size = std::sqrt(y * y + 1.0F);
        if (size > 0.0F) {
            x = 1.0F / size;
            y = x * y;
        }
    }
    y *= track.half_width;
    x *= track.half_width;
    if (((p1[1] - (y + p1[1])) * p0[0] - (p0[1] - (y + p1[1])) * p1[0]) + (x + p1[0]) * dy > 0.0F) {
        x = -x;
        y = -y;
    }
    const std::size_t at = index == 0 ? 0 : track.points.size() - 1;
    const auto& point = track.points[at];
    const float lx = point[0] + x, ly = point[1] + y, rx = point[0] - x, ry = point[1] - y;
    out.vertices.push_back({lx, ly, ground.height(lx, ly) + 0.1F});
    out.vertices.push_back({rx, ry, ground.height(rx, ry) + 0.1F});
    out.per_point[at] = 1;
}

// LGM-19: the section at an inner point: along the corner's bisector, long enough to keep the width on both segments;
// at a mitred corner two sections lie along the mean direction of travel instead, at the ground.
void joint_section(const GroundTrack& track, const MarkTerrain& ground, const std::size_t index, Sections& out) {
    const auto& prev = track.points[index - 1];
    const auto& cur = track.points[index];
    const auto& next = track.points[index + 1];
    float ax = cur[0] - prev[0], ay = cur[1] - prev[1];
    float bx = cur[0] - next[0], by = cur[1] - next[1];
    if (const float size = std::sqrt(ay * ay + ax * ax); size > 0.0F) {
        ax *= 1.0F / size;
        ay *= 1.0F / size;
    }
    if (const float size = std::sqrt(by * by + bx * bx); size > 0.0F) {
        bx *= 1.0F / size;
        by *= 1.0F / size;
    }
    const float mx = ax - bx, my = ay - by;
    const float scale = (2.0F / std::sqrt(my * my + mx * mx)) * track.half_width;
    float sx = 0.0F, sy = 1.0F;
    if (my != 0.0F) {
        sx = 1.0F;
        sy = (bx - ax) / my;
        if (const float size = std::sqrt(sy * sy + 1.0F); size > 0.0F) {
            sx = 1.0F / size;
            sy = sx * sy;
        }
    }
    sx *= scale;
    sy *= scale;
    float ox = 0.0F, oy = 1.0F;
    if (mx != 0.0F) {
        ox = 1.0F;
        oy = my / mx;
        if (const float size = std::sqrt(oy * oy + 1.0F); size > 0.0F) {
            ox = 1.0F / size;
            oy = ox * oy;
        }
    }
    ox *= track.half_width;
    oy *= track.half_width;
    const float corner_y = sy + cur[1];
    const float corner_x = sx + cur[0];
    if (((cur[1] - corner_y) * prev[0] - (prev[1] - corner_y) * cur[0]) + corner_x * (prev[1] - cur[1]) > 0.0F) {
        sx = -sx;
        sy = -sy;
    }
    if (!track_corner_mitred(prev, cur, next)) {
        out.vertices.push_back({cur[0] + sx, cur[1] + sy, cur[2]});
        out.vertices.push_back({cur[0] - sx, cur[1] - sy, cur[2]});
        out.per_point[index] = 1;
        return;
    }
    const float offset_y = oy + cur[1];
    if (((cur[1] - offset_y) * prev[0] - (prev[1] - offset_y) * cur[0]) + (ox + cur[0]) * (prev[1] - cur[1]) > 0.0F) {
        ox = -ox;
        oy = -oy;
    }
    const float lx = cur[0] + ox, ly = cur[1] + oy, rx = cur[0] - ox, ry = cur[1] - oy;
    const Vec3 left{lx, ly, ground.height(lx, ly) + 0.1F};
    const Vec3 right{rx, ry, ground.height(rx, ry) + 0.1F};
    out.vertices.insert(out.vertices.end(), {left, right, right, left});
    out.per_point[index] = 2;
}

// LGM-23: the track's direction at a point (toward the next one), turned a quarter to the left, as the bump tangent.
[[nodiscard]] Vec3 track_tangent(const GroundTrack& track, const std::size_t index) noexcept {
    const auto& point = track.points[index];
    const auto& next = track.points[index + 1];
    float y = point[1] - next[1];
    float x = next[0] - point[0];
    if (const float size = y * y + x * x; size > 0.0F) {
        y *= 1.0F / std::sqrt(size);
        x *= 1.0F / std::sqrt(size);
    }
    return {y, x, 0.0F};
}

// LGM-21: a convex polygon with a normal per corner.
struct Polygon final {
    std::vector<Vec3> points;
    std::vector<Vec3> normals;
};

// LGM-21: a vertical side of the decal's rectangle: `normal` points out, a point is inside when normal . p - d < 0.
struct Side final {
    Vec3 normal{};
    float d{};
    [[nodiscard]] float distance(const Vec3& p) const noexcept { return dot(normal, p) - d; }
};

// LGM-21: keeps the part of the polygon inside the side; new corners take the normals blended and normalized.
void clip(Polygon& polygon, const Side& side) {
    const Polygon in = polygon;
    polygon.points.clear();
    polygon.normals.clear();
    const std::size_t count = in.points.size();
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t next = (i + 1) % count;
        const Vec3& a = in.points[i];
        const Vec3& b = in.points[next];
        const bool b_inside = side.distance(b) < 0.0F;
        const bool a_inside = side.distance(a) < 0.0F;
        const auto crossing = [&] {
            const float denominator = dot(side.normal, sub(b, a));
            const float t = std::abs(denominator) < 0.0001F ? 0.0F : -side.distance(a) / denominator;
            const Vec3 point{a[0] * (1.0F - t) + b[0] * t, a[1] * (1.0F - t) + b[1] * t, a[2] * (1.0F - t) + b[2] * t};
            const Vec3& na = in.normals[i];
            const Vec3& nb = in.normals[next];
            const Vec3 normal = unit({(nb[0] - na[0]) * t + na[0], (nb[1] - na[1]) * t + na[1], (nb[2] - na[2]) * t + na[2]});
            polygon.points.push_back(point);
            polygon.normals.push_back(normal);
        };
        if (!a_inside) {
            if (b_inside) {
                crossing();
                polygon.points.push_back(b);
                polygon.normals.push_back(in.normals[next]);
            }
        } else if (!b_inside) {
            crossing();
        } else {
            polygon.points.push_back(b);
            polygon.normals.push_back(in.normals[next]);
        }
    }
}

} // namespace

MarkMesh build_track(const GroundTrack& track, const MarkTerrain& ground) {
    MarkMesh mesh;
    const std::size_t count = track.points.size();
    if (count <= 2 || !(track.segment_length > 0.0F)) return mesh;
    Sections sections;
    sections.per_point.assign(count, 1);
    end_section(track, ground, 0, sections);
    for (std::size_t i = 1; i + 1 < count; ++i) joint_section(track, ground, i, sections);
    end_section(track, ground, count - 2, sections);

    const float scale = 1.0F / track.segment_length;
    std::size_t index = 0;
    std::uint32_t quad = 0;
    float alpha = track.point_opacity(0);
    for (std::size_t i = 0; i + 1 < count; ++i) {
        const float next_alpha = track.point_opacity(i + 1);
        const Vec3 tangent = track_tangent(track, i);
        for (std::uint32_t section = 0; section < sections.per_point[i]; ++section) {
            // LGM-20: every second quad takes its corners the other way round, which flips its texture across.
            const bool even = (quad++ & 1U) == 0U;
            const std::array<std::size_t, 4> corner = even
                ? std::array<std::size_t, 4>{index, index + 1, index + 3, index + 2}
                : std::array<std::size_t, 4>{index + 1, index, index + 2, index + 3};
            index += 2;
            const Vec3& a = sections.vertices[corner[0]];
            const Vec3& b = sections.vertices[corner[1]];
            const Vec3& c = sections.vertices[corner[2]];
            const Vec3& d = sections.vertices[corner[3]];
            const float left = length(sub(d, a)) * scale * 0.5F;
            const float right = length(sub(c, b)) * scale * 0.5F;
            const auto base = static_cast<std::uint32_t>(mesh.vertices.size());
            const auto vertex = [&](const Vec3& at, const float u, const float v, const float opacity) {
                mesh.vertices.push_back({at, ground.normal(at[0], at[1]), tangent, {u, v}, opacity});
            };
            vertex(a, even ? 0.0F : 1.0F, 0.5F - left, alpha);
            vertex(b, even ? 1.0F : 0.0F, 0.5F - right, alpha);
            vertex(c, even ? 1.0F : 0.0F, right + 0.5F, next_alpha);
            vertex(d, even ? 0.0F : 1.0F, left + 0.5F, next_alpha);
            mesh.indices.insert(mesh.indices.end(), {base, base + 1, base + 2, base + 2, base + 3, base});
        }
        alpha = next_alpha;
    }
    return mesh;
}

MarkMesh build_decal(const GroundDecal& decal, const MarkTerrain& ground) {
    MarkMesh mesh;
    if (!(decal.width > 0.0F) || !(decal.height > 0.0F) || decal.slot_count <= 0 || ground.columns < 2 || ground.rows < 2
        || !(ground.spacing > 0.0F))
        return mesh;
    // LGM-21: the rectangle: X along the angle by the width, Y across it by the height, centred on the decal.
    const float c = std::cos(decal.angle), s = std::sin(decal.angle);
    const Vec3 axis_u{decal.width * c, decal.width * s, 0.0F};
    const Vec3 axis_v{decal.height * s, -decal.height * c, 0.0F};
    const Vec3 origin{decal.center[0] - (axis_u[0] + axis_v[0]) * 0.5F, decal.center[1] - (axis_u[1] + axis_v[1]) * 0.5F,
                      0.0F};
    const std::array<Vec3, 4> corners{origin,
                                      Vec3{origin[0] + axis_v[0], origin[1] + axis_v[1], 0.0F},
                                      Vec3{origin[0] + axis_u[0] + axis_v[0], origin[1] + axis_u[1] + axis_v[1], 0.0F},
                                      Vec3{origin[0] + axis_u[0], origin[1] + axis_u[1], 0.0F}};
    float min_x = corners[0][0], max_x = min_x, min_y = corners[0][1], max_y = min_y;
    for (const auto& corner : corners) {
        min_x = std::min(min_x, corner[0]);
        max_x = std::max(max_x, corner[0]);
        min_y = std::min(min_y, corner[1]);
        max_y = std::max(max_y, corner[1]);
    }
    const float half_x = (max_x - min_x) * 0.5F, half_y = (max_y - min_y) * 0.5F;
    const float inverse = 1.0F / ground.spacing;
    const auto first = [](const float value, const std::uint32_t samples) {
        return static_cast<std::uint32_t>(std::clamp<long long>(static_cast<long long>(std::floor(value)), 0,
                                                                static_cast<long long>(samples) - 1));
    };
    const std::uint32_t x0 = first((decal.center[0] - half_x) * inverse, ground.columns);
    const std::uint32_t x1 = first((decal.center[0] + half_x) * inverse + 1.0F, ground.columns);
    const std::uint32_t y0 = first((decal.center[1] - half_y) * inverse, ground.rows);
    const std::uint32_t y1 = first((decal.center[1] + half_y) * inverse + 1.0F, ground.rows);
    if (x1 <= x0 || y1 <= y0) return mesh;

    // LGM-21: the four sides, in the order the original clips them, each facing out of the rectangle.
    std::array<Side, 4> sides;
    for (std::size_t i = 0; i < 4; ++i) {
        const Vec3& from = corners[(i + 1) % 4];
        const Vec3& to = corners[i];
        Vec3 normal = unit({to[1] - from[1], from[0] - to[0], 0.0F});
        float d = dot(normal, from);
        if (dot(normal, {decal.center[0], decal.center[1], 0.0F}) - d > 0.0F) {
            normal = {-normal[0], -normal[1], 0.0F};
            d = -d;
        }
        sides[i] = {normal, d};
    }

    // LGM-22: the atlas slot: the grid has the square root of the slot count cells a side.
    const float cells = std::sqrt(static_cast<float>(decal.slot_count));
    const float scale = static_cast<float>(decal.slot_scale);
    const float u_size = dot(axis_u, axis_u), v_size = dot(axis_v, axis_v);
    // LGM-23: the tangent: the transform's first row, lifted onto the ground's slope at the centre (for a square decal, its X axis).
    const Vec3 centre_normal = ground.normal(decal.center[0], decal.center[1]);
    const float tz = centre_normal[2] != 0.0F ? -((axis_v[0] * centre_normal[1] + axis_u[0] * centre_normal[0]) / centre_normal[2]) : 0.0F;
    const Vec3 tangent = unit({axis_u[0], axis_v[0], tz});

    const auto add_vertex = [&](const Vec3& at, const Vec3& normal) {
        for (std::size_t i = 0; i < mesh.vertices.size(); ++i) {
            if (mesh.vertices[i].position == at) {
                mesh.indices.push_back(static_cast<std::uint32_t>(i));
                return;
            }
        }
        const Vec3 offset{at[0] - origin[0], at[1] - origin[1], 0.0F};
        const float u = dot(offset, axis_u) / u_size, v = dot(offset, axis_v) / v_size;
        mesh.vertices.push_back({at, normal, tangent,
                                 {(static_cast<float>(decal.slot_column) + u * scale) / cells,
                                  (static_cast<float>(decal.slot_row) + v * scale) / cells},
                                 1.0F});
        mesh.indices.push_back(static_cast<std::uint32_t>(mesh.vertices.size() - 1));
    };
    const auto lifted = [](const Vec3& p) { return Vec3{p[0], p[1], p[2] + 1.0F}; };
    const auto fan = [&](const Polygon& polygon) {
        if (polygon.points.size() < 3) return;
        const Vec3 head = lifted(polygon.points[0]);
        for (std::size_t i = 1; i + 1 < polygon.points.size(); ++i) {
            add_vertex(head, polygon.normals[0]);
            add_vertex(lifted(polygon.points[i]), polygon.normals[i]);
            add_vertex(lifted(polygon.points[i + 1]), polygon.normals[i + 1]);
        }
    };
    const auto sample = [&](const std::uint32_t x, const std::uint32_t y) {
        return Vec3{static_cast<float>(x) * ground.spacing, static_cast<float>(y) * ground.spacing, ground.sample_height(x, y)};
    };
    const auto clipped = [&](std::initializer_list<std::array<std::uint32_t, 2>> triangle) {
        Polygon polygon;
        for (const auto& [x, y] : triangle) {
            polygon.points.push_back(sample(x, y));
            polygon.normals.push_back(ground.sample_normal(x, y));
        }
        for (const Side& side : sides) clip(polygon, side);
        fan(polygon);
    };
    for (std::uint32_t y = y0; y < y1; ++y) {
        for (std::uint32_t x = x0; x < x1; ++x) {
            clipped({{x, y}, {x + 1, y}, {x + 1, y + 1}});
            clipped({{x, y}, {x + 1, y + 1}, {x, y + 1}});
        }
    }
    return mesh;
}

std::array<float, 4> decal_colour(const std::int32_t render_mode, float opacity) noexcept {
    opacity = std::clamp(opacity, 0.0F, 1.0F);
    switch (render_mode) {
    case 3:
    case 6: return {1.0F - opacity, 1.0F - opacity, 1.0F - opacity, opacity};
    case 1:
    case 4: return {opacity, opacity, opacity, opacity};
    default: return {1.0F, 1.0F, 1.0F, opacity};
    }
}

std::vector<std::size_t> decal_draw_order(const std::span<const GroundDecal> decals) {
    std::vector<std::size_t> order(decals.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::stable_sort(order.begin(), order.end(),
                     [&](const std::size_t a, const std::size_t b) { return decals[a].render_mode < decals[b].render_mode; });
    return order;
}

bool decal_drawn(const std::int32_t render_mode, const std::int32_t shader_detail) noexcept {
    return render_mode != bump_render_mode || shader_detail >= 3;
}

std::array<float, 3> bump_mark_colour(const std::array<float, 4>& texel, const std::array<float, 3>& tangent,
                                      const std::array<float, 3>& normal, const std::array<float, 3>& toward_light,
                                      const std::array<float, 3>& light_diffuse, const float vertex_alpha) noexcept {
    const Vec3 across = cross(normal, tangent);
    const Vec3 light = unit({dot(tangent, toward_light), dot(across, toward_light), dot(normal, toward_light)});
    const Vec3 bump{texel[0] * 2.0F - 1.0F, texel[1] * 2.0F - 1.0F, texel[2] * 2.0F - 1.0F};
    const float relief = std::clamp(dot(bump, light), 0.0F, 1.0F) - light[2];
    const float weight = relief * texel[3] * vertex_alpha;
    return {0.5F + weight * light_diffuse[0], 0.5F + weight * light_diffuse[1], 0.5F + weight * light_diffuse[2]};
}

} // namespace eawr::presentation::terrain
