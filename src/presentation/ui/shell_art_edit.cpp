#include "eawr/presentation/ui/shell_art_edit.hpp"

#include <algorithm>
#include <string>

namespace eawr::presentation::ui {
namespace {

using data::ui::ShellTriangle;
using data::ui::ShellVertex;
using Polygon = std::vector<ShellVertex>;

enum class Edge { left, right, bottom, top };

// How far a vertex is on the kept side of the line (>= 0 kept).
float side(const ShellVertex& vertex, const Edge edge, const float at) noexcept {
    switch (edge) {
    case Edge::left: return vertex.position.x - at;      // keep x >= at
    case Edge::right: return at - vertex.position.x;     // keep x <= at
    case Edge::bottom: return vertex.position.y - at;    // keep y >= at
    case Edge::top: return at - vertex.position.y;       // keep y <= at
    }
    return 0.0F;
}

ShellVertex between(const ShellVertex& a, const ShellVertex& b, const float t) noexcept {
    ShellVertex out = a;
    out.position.x = a.position.x + (b.position.x - a.position.x) * t;
    out.position.y = a.position.y + (b.position.y - a.position.y) * t;
    out.position.z = a.position.z + (b.position.z - a.position.z) * t;
    out.uv.x = a.uv.x + (b.uv.x - a.uv.x) * t;
    out.uv.y = a.uv.y + (b.uv.y - a.uv.y) * t;
    return out;
}

Polygon clip(const Polygon& polygon, const Edge edge, const float at) {
    Polygon out;
    for (std::size_t index = 0; index < polygon.size(); ++index) {
        const auto& a = polygon[index];
        const auto& b = polygon[(index + 1) % polygon.size()];
        const float sa = side(a, edge, at), sb = side(b, edge, at);
        if (sa >= 0.0F) out.push_back(a);
        if ((sa > 0.0F && sb < 0.0F) || (sa < 0.0F && sb > 0.0F)) out.push_back(between(a, b, sa / (sa - sb)));
    }
    return out;
}

void fan(const Polygon& polygon, const std::string& texture, std::vector<ShellTriangle>& out) {
    for (std::size_t index = 2; index < polygon.size(); ++index) {
        const auto& a = polygon[0].position;
        const auto& b = polygon[index - 1].position;
        const auto& c = polygon[index].position;
        const float area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
        if (area == 0.0F) continue;
        ShellTriangle triangle;
        triangle.vertices = {polygon[0], polygon[index - 1], polygon[index]};
        triangle.base_texture = texture;
        out.push_back(std::move(triangle));
    }
}

// The polygon minus one rectangle: the part left of it, right of it, and the parts below and above between those.
void cut(const Polygon& polygon, const ShellRect& hole, std::vector<Polygon>& out) {
    const auto keep = [&out](Polygon piece) {
        if (piece.size() >= 3) out.push_back(std::move(piece));
    };
    keep(clip(polygon, Edge::right, hole.x0));
    keep(clip(polygon, Edge::left, hole.x1));
    const auto middle = clip(clip(polygon, Edge::left, hole.x0), Edge::right, hole.x1);
    if (middle.size() < 3) return;
    keep(clip(middle, Edge::top, hole.y0));
    keep(clip(middle, Edge::bottom, hole.y1));
}

Polygon polygon_of(const ShellTriangle& triangle) {
    return {triangle.vertices[0], triangle.vertices[1], triangle.vertices[2]};
}

} // namespace

std::vector<ShellTriangle> outside_rects(const std::span<const ShellTriangle> triangles,
    const std::span<const ShellRect> holes) {
    std::vector<ShellTriangle> out;
    out.reserve(triangles.size());
    for (const auto& triangle : triangles) {
        std::vector<Polygon> pieces{polygon_of(triangle)};
        for (const auto& hole : holes) {
            std::vector<Polygon> next;
            for (const auto& piece : pieces) cut(piece, hole, next);
            pieces = std::move(next);
        }
        for (const auto& piece : pieces) fan(piece, triangle.base_texture, out);
    }
    return out;
}

std::vector<ShellTriangle> inside_rect(const std::span<const ShellTriangle> triangles, const ShellRect& rect,
    const float dx, const float dy) {
    std::vector<ShellTriangle> out;
    for (const auto& triangle : triangles) {
        auto piece = clip(clip(clip(clip(polygon_of(triangle), Edge::left, rect.x0), Edge::right, rect.x1),
            Edge::bottom, rect.y0), Edge::top, rect.y1);
        for (auto& vertex : piece) {
            vertex.position.x += dx;
            vertex.position.y += dy;
        }
        fan(piece, triangle.base_texture, out);
    }
    return out;
}

} // namespace eawr::presentation::ui
