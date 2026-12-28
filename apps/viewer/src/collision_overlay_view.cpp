#include "collision_overlay_view.hpp"
#include "live_session_view.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace eawr::presentation::godot_backend {
namespace {

using godot::Color;
using godot::Vector3;
using sim::tactical::CollisionOverlayForm;
using sim::tactical::CollisionOverlayPoint;
using sim::tactical::CollisionOverlayUse;
using sim::tactical::LandNavCell;
using sim::tactical::LandTerrain;

constexpr double line_lift = 1.5;  // above the ground, world units (as the F4 overlay)
constexpr double cell_lift = 0.75; // the navmesh lies under the lines

double ground(const LandTerrain& terrain, const double x, const double y) {
    const auto fixed = [](const double value) {
        return sim::math::Fixed::from_raw(static_cast<std::int64_t>(value * sim::math::Fixed::scale));
    };
    const auto height = terrain.height_at(fixed(x), fixed(y));
    return height ? static_cast<double>(height->raw()) / static_cast<double>(sim::math::Fixed::scale) : 0.0;
}

// Render basis (x, z, -y).
Vector3 placed(const CollisionOverlayPoint& point) {
    return Vector3(static_cast<float>(point.x), static_cast<float>(point.z), static_cast<float>(-point.y));
}

Color colour_of(const CollisionOverlayUse use, const bool structure) {
    const Color route = structure ? Color(1.0F, 0.55F, 0.1F) : Color(0.25F, 0.65F, 1.0F);
    const Color hull = structure ? Color(1.0F, 0.95F, 0.2F) : Color(0.2F, 1.0F, 0.3F);
    const auto dim = [](const Color& c) { return Color(c.r * 0.5F, c.g * 0.5F, c.b * 0.5F); };
    switch (use) {
    case CollisionOverlayUse::route: case CollisionOverlayUse::blocked: return route;
    case CollisionOverlayUse::extents: return dim(route);
    case CollisionOverlayUse::parking: return Color(0.75F, 0.35F, 1.0F);
    case CollisionOverlayUse::hull: return hull;
    case CollisionOverlayUse::hardpoint: return Color(1.0F, 0.35F, 0.65F);
    case CollisionOverlayUse::grown: return dim(hull);
    }
    return hull;
}

struct Lines {
    std::vector<Vector3> positions;
    std::vector<Color> colours;
    void segment(const CollisionOverlayPoint& a, const CollisionOverlayPoint& b, const Color& colour) {
        positions.push_back(placed(a)); positions.push_back(placed(b));
        colours.push_back(colour); colours.push_back(colour);
    }
};

// The boundary of a set of grid cells: each cell's edges that no neighbour of the set shares.
void cell_outline(Lines& lines, const std::vector<std::uint32_t>& cells, const LandTerrain& terrain, const Color& colour) {
    const auto columns = terrain.width();
    const double pitch = static_cast<double>(terrain.spacing().raw()) / static_cast<double>(sim::math::Fixed::scale);
    const auto held = [&](const std::int64_t column, const std::int64_t row) {
        return column >= 0 && row >= 0 && column < columns
            && std::binary_search(cells.begin(), cells.end(), static_cast<std::uint32_t>(row * columns + column));
    };
    const auto corner = [&](const double x, const double y) {
        return CollisionOverlayPoint{x, y, ground(terrain, x, y) + line_lift};
    };
    for (const auto cell : cells) {
        const std::int64_t column = cell % columns, row = cell / columns;
        const double low_x = (static_cast<double>(column) - 0.5) * pitch, high_x = low_x + pitch;
        const double low_y = (static_cast<double>(row) - 0.5) * pitch, high_y = low_y + pitch;
        if (!held(column - 1, row)) lines.segment(corner(low_x, low_y), corner(low_x, high_y), colour);
        if (!held(column + 1, row)) lines.segment(corner(high_x, low_y), corner(high_x, high_y), colour);
        if (!held(column, row - 1)) lines.segment(corner(low_x, low_y), corner(high_x, low_y), colour);
        if (!held(column, row + 1)) lines.segment(corner(low_x, high_y), corner(high_x, high_y), colour);
    }
}

} // namespace

void CollisionOverlayView::frame(const sim::tactical::CollisionOverlayData& data, const LandTerrain* terrain,
                                 const LiveSessionView& live) {
    if (!mesh_.ready()) return;
    drawn_tick_ = data.tick;
    drawn_.clear();
    Lines lines;
    const auto& seen = live.snapshot_index().visible();
    for (const auto& shape : data.shapes) {
        if (!live.reveal_all() && !std::binary_search(seen.begin(), seen.end(), shape.object)) continue;
        ++drawn_[shape.use];
        const Color colour = colour_of(shape.use, shape.structure);
        if (shape.form == CollisionOverlayForm::cells) {
            if (terrain != nullptr) cell_outline(lines, shape.cells, *terrain, colour);
        } else if (shape.form == CollisionOverlayForm::outline) {
            auto points = shape.points;
            if (terrain != nullptr) for (auto& point : points) point.z = ground(*terrain, point.x, point.y) + line_lift;
            for (std::size_t n = 0; n < points.size(); ++n) lines.segment(points[n], points[(n + 1) % points.size()], colour);
        } else if (shape.points.size() == 8) {
            // Two corners share an edge when their numbers differ in one bit.
            for (std::size_t from = 0; from < 8; ++from)
                for (const std::size_t bit : {1U, 2U, 4U})
                    if ((from & bit) == 0) lines.segment(shape.points[from], shape.points[from | bit], colour);
        }
    }
    mesh_.upload(lines.positions, lines.colours);
}

void LandNavOverlayView::frame(const sim::tactical::LandNavOverlayData& data, const LandTerrain& terrain) {
    if (!mesh_.ready()) return;
    drawn_revision_ = data.revision;
    drawn_.clear();
    std::vector<Vector3> positions;
    std::vector<Color> colours;
    std::vector<float> through;
    positions.reserve(data.cells.size() * 6);
    colours.reserve(data.cells.size() * 6);
    through.reserve(data.cells.size() * 6);
    const auto colour_for = [](const LandNavCell cell) {
        switch (cell) {
        case LandNavCell::open: return Color(0.1F, 0.9F, 0.2F, 0.22F);
        case LandNavCell::tight: return Color(1.0F, 0.9F, 0.1F, 0.35F);
        case LandNavCell::object: return Color(1.0F, 0.5F, 0.0F, 0.45F);
        case LandNavCell::terrain: break;
        }
        return Color(1.0F, 0.1F, 0.1F, 0.35F);
    };
    // A small gap between the cells shows the grid.
    const double half = data.spacing * 0.46;
    for (std::size_t index = 0; index < data.cells.size(); ++index) {
        ++drawn_[data.cells[index]];
        const double x = static_cast<double>(index % data.columns) * data.spacing;
        const double y = static_cast<double>(index / data.columns) * data.spacing;
        const auto corner = [&](const double dx, const double dy) {
            return placed({x + dx, y + dy, ground(terrain, x + dx, y + dy) + cell_lift});
        };
        const std::array<Vector3, 4> square{corner(-half, -half), corner(half, -half), corner(half, half), corner(-half, half)};
        const auto triangle = [&](const Vector3& a, const Vector3& b, const Vector3& c) {
            for (const auto& at : {a, b, c}) positions.push_back(at);
            colours.insert(colours.end(), 3, colour_for(data.cells[index]));
            through.insert(through.end(), 3, data.cells[index] == LandNavCell::object ? 1.0F : 0.0F);
        };
        // The centre is a point of the terrain grid: on a ridge or in a ditch a flat square would cut through the ground there.
        const auto centre = corner(0.0, 0.0);
        if (std::abs(square[0].y + square[2].y - 2.0F * centre.y) < 2.0F && std::abs(square[1].y + square[3].y - 2.0F * centre.y) < 2.0F) {
            triangle(square[0], square[1], square[2]);
            triangle(square[0], square[2], square[3]);
        } else {
            for (std::size_t side = 0; side < 4; ++side) triangle(square[side], square[(side + 1) % 4], centre);
        }
    }
    mesh_.upload(positions, colours, through);
}

} // namespace eawr::presentation::godot_backend
