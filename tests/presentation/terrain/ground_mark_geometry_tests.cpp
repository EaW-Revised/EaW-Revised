#include "eawr/presentation/terrain/ground_mark_geometry.hpp"
#include "../../support/check.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <numbers>
#include <set>
#include <string>
#include <vector>

namespace {
using namespace eawr::presentation::terrain;
using Vec3 = std::array<float, 3>;

eawr::testing::Checker checks;
bool expect(const bool condition, const std::string& message) {
    checks.check(condition, message, std::cerr);
    return condition;
}
bool near(const double a, const double b, const double tolerance = 1e-3) { return std::abs(a - b) <= tolerance; }

// 11 x 11 samples 20 apart; the ground is the plane z = slope * x.
struct PlaneGround final : MarkTerrain {
    explicit PlaneGround(const float plane_slope)
        : slope(plane_slope),
          up{-plane_slope / std::sqrt(plane_slope * plane_slope + 1.0F), 0.0F, 1.0F / std::sqrt(plane_slope * plane_slope + 1.0F)} {
        columns = 11;
        rows = 11;
        spacing = 20.0F;
    }
    float sample_height(const std::uint32_t column, std::uint32_t) const override { return slope * static_cast<float>(column) * 20.0F; }
    Vec3 sample_normal(std::uint32_t, std::uint32_t) const override { return up; }
    float height(const float x, float) const override { return slope * x; }
    Vec3 normal(float, float) const override { return up; }
    float slope;
    Vec3 up;
};

PlaneGround ground(const float slope = 0.0F) { return PlaneGround(slope); }

GroundTrack track_kind() {
    GroundTrack track;
    track.half_width = 5.0F;
    track.segment_length = 10.0F;
    track.opacity = 1.0F;
    track.fade_begin_distance = 1000.0F;
    track.fade_end_distance = 2000.0F;
    track.fade_distance_per_second = 10.0F;
    return track;
}

// A track laid point by point, without the model's segmenting.
GroundTrack laid(const std::vector<Vec3>& points) {
    GroundTrack track = track_kind();
    float distance = 0.0F;
    for (std::size_t i = 0; i < points.size(); ++i) {
        if (i > 0) {
            const float dx = points[i][0] - points[i - 1][0], dy = points[i][1] - points[i - 1][1];
            distance += std::sqrt(dx * dx + dy * dy);
        }
        track.points.push_back(points[i]);
        track.distances.push_back(distance);
        track.mitred.push_back(0);
    }
    track.distance = distance;
    return track;
}

double area(const MarkMesh& mesh) {
    double total = 0.0;
    for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const auto& a = mesh.vertices[mesh.indices[i]].position;
        const auto& b = mesh.vertices[mesh.indices[i + 1]].position;
        const auto& c = mesh.vertices[mesh.indices[i + 2]].position;
        total += std::abs((b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])) * 0.5;
    }
    return total;
}

GroundDecal decal(const float x, const float y, const float angle, const float size) {
    GroundDecal mark;
    mark.kind = "SCORCH";
    mark.center = {x, y, 0.0F};
    mark.angle = angle;
    mark.width = size;
    mark.height = size;
    mark.intensity = 1.0F;
    mark.slot_column = 0;
    mark.slot_row = 3;
    mark.slot_count = 16;
    mark.slot_scale = 1;
    mark.render_mode = 7;
    return mark;
}

void straight_track() {
    const auto terrain = ground();
    expect(build_track(laid({{0, 0, 0}, {10, 0, 0}}), terrain).vertices.empty(), "LGM-18: two points draw nothing");
    const auto track = laid({{0, 0, 0}, {10, 0, 0}, {20, 0, 0}, {30, 0, 0}, {40, 0, 0}});
    const auto mesh = build_track(track, terrain);
    if (!expect(mesh.vertices.size() == 16 && mesh.indices.size() == 24, "LGM-18: one quad per segment, four vertices each")) return;
    bool sides = true, uv = true, heights = true;
    for (std::size_t i = 0; i < mesh.vertices.size(); ++i) {
        const auto& vertex = mesh.vertices[i];
        sides = sides && near(std::abs(vertex.position[1]), 5.0);
        // LGM-20: each side keeps its edge of the texture, though every second quad takes its corners the other way.
        uv = uv && near(vertex.uv[0], vertex.position[1] < 0.0F ? 0.0 : 1.0);
        uv = uv && near(vertex.uv[1], (i % 4) < 2 ? 0.0 : 1.0);
        const bool end = near(vertex.position[0], 0.0) || near(vertex.position[0], 40.0);
        heights = heights && near(vertex.position[2], end ? 0.1 : 0.0);
    }
    expect(sides, "LGM-18: the strip is the half width to each side");
    expect(uv, "LGM-20: U across the strip, V from 0 to 1 over a segment-length quad");
    expect(heights, "LGM-18/19: end sections 0.1 above the ground, straight joints at the points' own height");
    expect(near(mesh.vertices[0].tangent[0], 0.0) && near(mesh.vertices[0].tangent[1], 1.0),
           "LGM-23: the tangent is the direction of travel turned a quarter left");
    expect(mesh.indices[0] == 0 && mesh.indices[1] == 1 && mesh.indices[2] == 2 && mesh.indices[3] == 2
               && mesh.indices[4] == 3 && mesh.indices[5] == 0,
           "LGM-20: a quad is the triangles 0 1 2 and 2 3 0");

    // LGM-20: a quad's V spans its own length in segment lengths, centred on 0.5.
    const auto stretched = build_track(laid({{0, 0, 0}, {10, 0, 0}, {25, 0, 0}}), terrain);
    expect(stretched.vertices.size() == 8 && near(stretched.vertices[4].uv[1], -0.25) && near(stretched.vertices[6].uv[1], 1.25),
           "LGM-20: a 15-unit quad runs V from -0.25 to 1.25");
}

void track_alpha() {
    const auto terrain = ground();
    auto track = laid({{0, 0, 0}, {10, 0, 0}, {20, 0, 0}, {30, 0, 0}});
    track.opacity = 0.5F;
    const auto mesh = build_track(track, terrain);
    if (!expect(mesh.vertices.size() == 12, "LGM-20: three quads")) return;
    expect(near(mesh.vertices[0].alpha, 0.5) && near(mesh.vertices[3].alpha, 0.5) && near(mesh.vertices[8].alpha, 0.5)
               && near(mesh.vertices[10].alpha, 0.0) && near(mesh.vertices[11].alpha, 0.0),
           "LGM-20: each quad goes from its first point's opacity to the next point's; the newest is 0");
}

void mitred_corner() {
    const auto terrain = ground();
    const auto track = laid({{0, 0, 0}, {10, 0, 0}, {10, 10, 0}, {10, 20, 0}});
    expect(track_corner_mitred(track.points[0], track.points[1], track.points[2]), "LGM-17: a right angle is mitred");
    expect(!track_corner_mitred(track.points[1], track.points[2], track.points[3]), "LGM-17: a straight joint is not");
    expect(!track_corner_mitred({0, 0, 0}, {10, 0, 0}, {20, 1, 0}), "LGM-17: a slight turn is not");
    const auto mesh = build_track(track, terrain);
    if (expect(mesh.vertices.size() == 16, "LGM-19: the mitred point has two sections, so four quads")) {
        const float offset = 5.0F / std::numbers::sqrt2_v<float>;
        bool mitre = true;
        for (std::size_t i : {4U, 5U}) {
            const auto& p = mesh.vertices[i].position;
            mitre = mitre && near(std::abs(p[0] - 10.0F), offset) && near(std::abs(p[1]), offset) && near(p[2], 0.1);
        }
        expect(mitre, "LGM-19: the mitre lies along the mean direction of travel, at the ground");
        expect(area({{mesh.vertices[4], mesh.vertices[5], mesh.vertices[6], mesh.vertices[7]}, {0, 1, 2, 2, 3, 0}}) < 1e-3,
               "LGM-19: the quad between the two sections of a mitred point has no area");
    }

    // LGM-17: laid through the model, the corner and a point that once lay on a zero-length segment stay faded.
    GroundTrack model = track_kind();
    for (const Vec3& point : {Vec3{0, 0, 0}, Vec3{10, 0, 0}, Vec3{20, 0, 0}, Vec3{20, 10, 0}, Vec3{20, 20, 0}})
        model.add_point(point);
    // Each step lands on the new point, so the newest point is there twice (LGM-12) and lies over a zero-length segment.
    if (!expect(model.points.size() == 6 && model.mitred.size() == 6, "LGM-17: one flag per point")) return;
    expect(model.mitred[2] == 1 && model.point_opacity(2) == 0.0F, "LGM-17: the corner's quads start at 0");
    expect(model.mitred[1] == 0 && model.point_opacity(1) > 0.0F, "LGM-17: a straight point keeps its opacity");
    expect(model.mitred[3] == 1 && model.point_opacity(3) == 0.0F,
           "LGM-17: a point that was a corner over a zero-length segment keeps the mark once it runs straight");
}

void plain_decal() {
    const auto terrain = ground();
    const auto mesh = build_decal(decal(100.0F, 100.0F, 0.0F, 20.0F), terrain);
    expect(!mesh.vertices.empty() && mesh.indices.size() % 3 == 0, "LGM-21: a decal on the ground has triangles");
    expect(near(area(mesh), 400.0, 0.01), "LGM-21: the clipped polygons cover the rectangle once");
    bool inside = true, lifted = true, uv = true;
    for (const auto& vertex : mesh.vertices) {
        inside = inside && vertex.position[0] >= 89.999F && vertex.position[0] <= 110.001F && vertex.position[1] >= 89.999F
            && vertex.position[1] <= 110.001F;
        lifted = lifted && near(vertex.position[2], 1.0);
        // LGM-22: slot (0, 3) of a 4 x 4 grid; U grows along X from the corner at (90, 110), V toward -Y.
        uv = uv && near(vertex.uv[0], (vertex.position[0] - 90.0) / 20.0 * 0.25) && near(vertex.uv[1], 0.75 + (110.0 - vertex.position[1]) / 20.0 * 0.25);
    }
    expect(inside, "LGM-21: nothing outside the rectangle");
    expect(lifted, "LGM-21: 1 unit above the ground");
    expect(uv, "LGM-22: the slot's cell of the atlas");
    std::set<std::array<float, 3>> unique;
    for (const auto& vertex : mesh.vertices) unique.insert(vertex.position);
    expect(unique.size() == mesh.vertices.size(), "LGM-21: corners at one position share one vertex");
    expect(!mesh.vertices.empty() && near(mesh.vertices[0].tangent[0], 1.0) && near(mesh.vertices[0].tangent[2], 0.0),
           "LGM-23: the decal's X axis");
}

void turned_decal() {
    const auto terrain = ground();
    const float angle = std::numbers::pi_v<float> / 4.0F;
    const auto mesh = build_decal(decal(100.0F, 100.0F, angle, 20.0F), terrain);
    expect(near(area(mesh), 400.0, 0.01), "LGM-21: a turned decal covers its rectangle");
    bool inside = true;
    for (const auto& vertex : mesh.vertices) {
        const float dx = vertex.position[0] - 100.0F, dy = vertex.position[1] - 100.0F;
        inside = inside && std::abs(dx * std::cos(angle) + dy * std::sin(angle)) <= 10.001F
            && std::abs(-dx * std::sin(angle) + dy * std::cos(angle)) <= 10.001F;
    }
    expect(inside, "LGM-21: the turned rectangle bounds the polygons");
    expect(!mesh.vertices.empty() && near(mesh.vertices[0].tangent[0], std::cos(angle))
               && near(mesh.vertices[0].tangent[1], std::sin(angle)),
           "LGM-23: a square decal's tangent turns with it");

    auto large = decal(100.0F, 100.0F, 0.0F, 40.0F);
    large.slot_column = 2;
    large.slot_row = 1;
    large.slot_scale = 2;
    const auto big = build_decal(large, terrain);
    float low_u = 9.0F, high_u = -9.0F, low_v = 9.0F, high_v = -9.0F;
    for (const auto& vertex : big.vertices) {
        low_u = std::min(low_u, vertex.uv[0]);
        high_u = std::max(high_u, vertex.uv[0]);
        low_v = std::min(low_v, vertex.uv[1]);
        high_v = std::max(high_v, vertex.uv[1]);
    }
    expect(near(low_u, 0.5) && near(high_u, 1.0) && near(low_v, 0.25) && near(high_v, 0.75),
           "LGM-22: Slot_Scale 2 spans two cells each way");
}

void ground_decal() {
    const auto sloped = build_decal(decal(100.0F, 100.0F, 0.3F, 30.0F), ground(0.5F));
    bool on_ground = !sloped.vertices.empty();
    for (const auto& vertex : sloped.vertices) on_ground = on_ground && near(vertex.position[2], 0.5 * vertex.position[0] + 1.0);
    expect(on_ground, "LGM-21: the polygons follow the terrain's triangles");
    expect(!sloped.vertices.empty() && near(sloped.vertices[0].tangent[2], 0.5 * std::cos(0.3F) / std::sqrt(1.0 + 0.25 * std::cos(0.3F) * std::cos(0.3F)), 1e-3),
           "LGM-23: the tangent is lifted onto the slope");
    const auto edge = build_decal(decal(0.0F, 0.0F, 0.0F, 20.0F), ground());
    expect(near(area(edge), 100.0, 0.01), "LGM-21: only the part over the map's grid is drawn");
    expect(build_decal(decal(100.0F, 100.0F, 0.0F, 0.0F), ground()).vertices.empty(), "LGM-21: a decal without size has none");
}

void colours_and_order() {
    const auto alpha = decal_colour(7, 0.3F);
    const auto additive = decal_colour(1, 0.3F);
    const auto modulate = decal_colour(3, 0.3F);
    expect(near(alpha[0], 1.0) && near(alpha[3], 0.3), "LGM-22: a diffuse alpha decal is white at its opacity");
    expect(near(additive[0], 0.3) && near(additive[3], 0.3), "LGM-22: an additive decal darkens with its opacity");
    expect(near(modulate[0], 0.7) && near(modulate[3], 0.3), "LGM-22: a modulate decal lightens as it fades");

    std::vector<GroundDecal> decals(4);
    decals[0].render_mode = 12;
    decals[1].render_mode = 7;
    decals[2].render_mode = 12;
    decals[3].render_mode = 1;
    expect(decal_draw_order(decals) == std::vector<std::size_t>{3, 1, 0, 2},
           "LGM-24: by render mode, lowest first, then in placement order");
    expect(!decal_drawn(12, 2) && decal_drawn(12, 3) && decal_drawn(7, 0), "LGM-24: bump decals need shader detail 3");
}

void bump_rule() {
    const Vec3 tangent{1, 0, 0}, normal{0, 0, 1}, white{1, 1, 1};
    const Vec3 sun = {0.6F, 0.0F, 0.8F};
    const auto flat = bump_mark_colour({0.5F, 0.5F, 1.0F, 1.0F}, tangent, normal, sun, white, 1.0F);
    expect(near(flat[0], 0.5) && near(flat[1], 0.5) && near(flat[2], 0.5), "LGM-23: flat ground under the mark stays as it was");
    const auto low_sun = bump_mark_colour({0.5F, 0.5F, 1.0F, 1.0F}, tangent, normal, {0.98F, 0.0F, 0.2F}, white, 1.0F);
    expect(near(low_sun[0], 0.5), "LGM-23: flat is neutral whatever the sun's height");
    const float lean = 0.5F + 0.5F * 0.6F;
    const auto toward = bump_mark_colour({lean, 0.5F, 0.5F + 0.5F * 0.8F, 1.0F}, tangent, normal, sun, white, 1.0F);
    const auto away = bump_mark_colour({1.0F - lean, 0.5F, 0.5F + 0.5F * 0.8F, 1.0F}, tangent, normal, sun, white, 1.0F);
    expect(toward[0] > 0.6F && away[0] < 0.4F, "LGM-23: a slope facing the sun brightens the ground, one facing away darkens it");
    const auto masked = bump_mark_colour({1.0F - lean, 0.5F, 0.9F, 0.0F}, tangent, normal, sun, white, 1.0F);
    const auto faded = bump_mark_colour({1.0F - lean, 0.5F, 0.9F, 1.0F}, tangent, normal, sun, white, 0.0F);
    expect(near(masked[0], 0.5) && near(faded[0], 0.5), "LGM-23: the texture's alpha and the vertex alpha scale the relief");
    const auto turned = bump_mark_colour({lean, 0.5F, 0.5F + 0.5F * 0.8F, 1.0F}, {-1, 0, 0}, normal, sun, white, 1.0F);
    expect(near(turned[0], away[0]), "LGM-23: the tangent turns the relief: the same texel with the tangent reversed faces away");
    const auto tinted = bump_mark_colour({lean, 0.5F, 0.9F, 1.0F}, tangent, normal, sun, {1.0F, 0.5F, 0.0F}, 1.0F);
    expect(tinted[0] > tinted[1] && near(tinted[2], 0.5), "LGM-23: the sun's diffuse colour tints the relief");
}

} // namespace

int main() {
    straight_track();
    track_alpha();
    mitred_corner();
    plain_decal();
    turned_decal();
    ground_decal();
    colours_and_order();
    bump_rule();
    return checks.finish();
}
