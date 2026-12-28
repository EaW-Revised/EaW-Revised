#pragma once

#include "eawr/assets/assets.hpp"
#include "eawr/assets/effect_name.hpp"
#include "eawr/core/text.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace eawr::presentation::animation::land_treads {

[[nodiscard]] inline bool enabled(std::string_view list) {
    constexpr std::string_view separators = ", \t\r\n";
    while (!list.empty()) {
        const auto end = list.find_first_of(separators);
        if (core::iequals(list.substr(0, end), "TREAD_SCROLL")) return true;
        if (end == list.npos) break;
        list.remove_prefix(end + 1);
    }
    return false;
}

[[nodiscard]] inline bool tread_mesh(const std::string_view name) {
    return core::iequals(name, "Tread_L") || core::iequals(name, "Tread_R");
}

struct Drive {
    double lateral{}; // distance left of the model pivot, in model units
    double cycles{};  // signed UV repeats per model unit of forward travel
    bool along_v{};
};

// Model -Y is forward (placement_transform). Use the lowest projected face
// of the belt to find the running UV axis and its direction. The two sides
// can be mirrored, and even the L/R names need not agree with the geometry.
[[nodiscard]] inline std::optional<Drive> bind(const assets::Submesh& surface,
    const std::array<float, 16>& model, const std::string_view rate) {
    if (!assets::same_effect(surface.shader, "MeshBumpColorize.fx") || !surface.skin_bones.empty()) return {};
    const auto authored = core::parse_decimal_double(rate);
    if (!rate.empty() && (!authored || *authored == 0)) return {};
    const auto point = [&](const assets::Vertex& vertex) {
        const auto& p = vertex.position;
        std::array<double, 3> result{};
        for (std::size_t i = 0; i < result.size(); ++i)
            result[i] = model[i] * p.x + model[i + 4] * p.y + model[i + 8] * p.z + model[i + 12];
        return result;
    };
    std::optional<Drive> drive;
    double lowest{}, widest{};
    for (std::size_t i = 0; i + 2 < surface.indices.size(); i += 3) {
        const auto& a = surface.vertices.at(surface.indices[i]);
        const auto& b = surface.vertices.at(surface.indices[i + 1]);
        const auto& c = surface.vertices.at(surface.indices[i + 2]);
        const auto p = point(a), q = point(b), r = point(c);
        const double x = q[0] - p[0], y = q[1] - p[1], u = r[0] - p[0], v = r[1] - p[1];
        const double area = x * v - y * u;
        const double height = p[2] + q[2] + r[2];
        if (!std::isfinite(area) || !std::isfinite(height) || area == 0) continue;
        if (widest > 0 && (height > lowest || (height == lowest && std::abs(area) <= widest))) continue;
        lowest = height;
        widest = std::abs(area);
        drive.reset(); // an unmapped contact face cannot borrow direction from the upper run
        // Differentiate the UV interpolation along -Y at fixed X. A positive
        // sampling offset moves a feature backwards on the ground run.
        const auto gradient = [&](const auto component) {
            const double start = a.texcoord[0].*component;
            return (u * (b.texcoord[0].*component - start) - x * (c.texcoord[0].*component - start)) / area;
        };
        const double du = gradient(&assets::Vec2f::x), dv = gradient(&assets::Vec2f::y);
        if (!std::isfinite(du) || !std::isfinite(dv) || std::abs(du) == std::abs(dv)) continue;
        const bool along_v = std::abs(dv) > std::abs(du);
        const double slope = along_v ? dv : du;
        const double centre = (std::min({p[0], q[0], r[0]}) + std::max({p[0], q[0], r[0]})) / 2;
        drive = Drive{centre, authored ? (slope < 0 ? -*authored : *authored) : slope, along_v};
    }
    return drive;
}

struct Sample {
    double x{}, y{}, heading{}; // source world coordinates and radians
};

struct Motion {
    std::uint64_t owner{};
    std::optional<Sample> previous{};
    double phase{};

    [[nodiscard]] std::array<float, 2> offset(const Drive& drive) const {
        std::array<float, 2> result{};
        result[drive.along_v ? 1 : 0] = static_cast<float>(phase);
        return result;
    }

    // Omission breaks the displacement baseline but preserves the last visible
    // phase. Another occupant of the same slot always starts at authored UVs.
    [[nodiscard]] std::optional<std::array<float, 2>> advance(const Drive& drive,
        const std::uint64_t entity, const Sample& now, const double scale) {
        if (owner != entity) {
            owner = entity;
            previous.reset();
            phase = 0;
        }
        if (previous) {
            const double delta = now.heading - previous->heading;
            const double dx = now.x - previous->x, dy = now.y - previous->y;
            if (dx == 0 && dy == 0 && delta == 0) return {};
            const double turn = std::atan2(std::sin(delta), std::cos(delta));
            const double middle = previous->heading + turn / 2;
            const double forward = dx * std::cos(middle) + dy * std::sin(middle);
            const double distance = forward / scale - drive.lateral * turn;
            const double next = phase + distance * drive.cycles;
            if (std::isfinite(next)) phase = next - std::floor(next);
        }
        previous = now;
        return offset(drive);
    }
};

} // namespace eawr::presentation::animation::land_treads
