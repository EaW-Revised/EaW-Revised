#pragma once

#include "eawr/sim/math/geometry.hpp"
#include "eawr/sim/math/trig.hpp"
#include "eawr/sim/tactical/land_path.hpp"
#include "eawr/sim/tactical/land_session.hpp"
#include "eawr/sim/tactical/pads.hpp"

#include <algorithm>
#include <optional>

namespace eawr::sim::tactical::session_detail {

// Use the same oriented box as land_refresh_pads. A member must clear
// the whole box by its collision radius. A cursor has no radius.
inline std::optional<bool> land_site_intersects(const UnitState& pad, const LandSessionContent::PadBodyBinding& body,
    math::Vec2 point, math::Fixed radius = {}) {
    const auto half = math::atan2_turn(pad.rotation.z, pad.rotation.w);
    if (!half) return std::nullopt;
    const auto angle = math::sin_cos_turn(math::wrap_turn(math::Fixed::from_raw(2 * half.value().raw())));
    math::Fixed x, y, a, b, u, v, limit_x, limit_y;
    if (!math::try_subtract(point.x, pad.position.x, x) || !math::try_subtract(point.y, pad.position.y, y)
        || !math::try_multiply(x, angle.cosine, a) || !math::try_multiply(y, angle.sine, b) || !math::try_add(a, b, u)
        || !math::try_multiply(y, angle.cosine, a) || !math::try_multiply(x, angle.sine, b) || !math::try_subtract(a, b, v)
        || !math::try_add(body.half_x, radius, limit_x) || !math::try_add(body.half_y, radius, limit_y)) return std::nullopt;
    return u.raw() >= -limit_x.raw() && u <= limit_x && v.raw() >= -limit_y.raw() && v <= limit_y;
}

// A type's authored hard footprint: its pad row, else its console structure row.
inline const LandSessionContent::PadBodyBinding* land_body_row(const LandSessionContent& land, TypeId type) {
    for (const auto* rows : {&land.pad_bodies, &land.console_structures}) {
        const auto row = std::lower_bound(rows->begin(), rows->end(), type,
            [](const auto& entry, TypeId key) { return entry.type < key; });
        if (row != rows->end() && row->type == type) return &*row;
    }
    return nullptr;
}

struct LandBox {
    math::Vec2 centre{};
    math::Fixed cosine{}, sine{}, half_x{}, half_y{};
};

inline std::optional<LandBox> land_box(const UnitState& unit, const LandSessionContent::PadBodyBinding& body) {
    const auto half = math::atan2_turn(unit.rotation.z, unit.rotation.w);
    if (!half) return std::nullopt;
    const auto angle = math::sin_cos_turn(math::wrap_turn(math::Fixed::from_raw(2 * half.value().raw())));
    return LandBox{{unit.position.x, unit.position.y}, angle.cosine, angle.sine, body.half_x, body.half_y};
}

// Separating axes of two oriented rectangles. Boxes that only touch do not overlap.
inline std::optional<bool> land_boxes_overlap(const LandBox& a, const LandBox& b) {
    using math::Fixed;
    const auto magnitude = [](Fixed value) { return value.raw() < 0 ? Fixed::from_raw(-value.raw()) : value; };
    bool valid = true;
    const auto dot = [&](Fixed x, Fixed y, Fixed u, Fixed v) {
        Fixed first, second, sum;
        valid = valid && math::try_multiply(x, u, first) && math::try_multiply(y, v, second) && math::try_add(first, second, sum);
        return sum;
    };
    Fixed dx, dy;
    if (!math::try_subtract(b.centre.x, a.centre.x, dx) || !math::try_subtract(b.centre.y, a.centre.y, dy)) return std::nullopt;
    const auto reach = [&](const LandBox& box, Fixed x, Fixed y) {
        const auto along = magnitude(dot(box.cosine, box.sine, x, y));
        const auto across = magnitude(dot(Fixed::from_raw(-box.sine.raw()), box.cosine, x, y));
        return dot(box.half_x, box.half_y, along, across);
    };
    for (const auto* box : {&a, &b}) {
        const std::pair<Fixed, Fixed> axes[]{{box->cosine, box->sine}, {Fixed::from_raw(-box->sine.raw()), box->cosine}};
        for (const auto& [x, y] : axes) {
            const auto distance = magnitude(dot(dx, dy, x, y));
            Fixed limit;
            const auto first = reach(a, x, y), second = reach(b, x, y);
            if (!math::try_add(first, second, limit) || !valid) return std::nullopt;
            if (distance >= limit) return false;
        }
    }
    return true;
}

inline std::optional<bool> land_sites_overlap(const UnitState& first, const LandSessionContent::PadBodyBinding& body,
    const UnitState& second, const LandSessionContent::PadBodyBinding& other) {
    const auto a = land_box(first, body), b = land_box(second, other);
    if (!a || !b) return std::nullopt;
    return land_boxes_overlap(*a, *b);
}

// Every committed cell under the footprint is dry ground that some movement class can cross, with no map
// obstacle on it. A footprint leaving the grid is refused.
inline bool land_site_passable(const UnitState& unit, const LandSessionContent::PadBodyBinding& body,
    const LandOccupancy& grid, std::uint32_t mask) {
    const auto box = land_box(unit, body);
    const auto& terrain = grid.terrain();
    const auto spacing = terrain.spacing();
    if (!box) return false;
    const auto magnitude = [](math::Fixed value) {
        return value.raw() < 0 ? math::Fixed::from_raw(-value.raw()) : value;
    };
    // The axis-aligned extents of the turned box.
    math::Fixed a, b, reach_x, reach_y, low_x, low_y, high_x, high_y;
    if (!math::try_multiply(body.half_x, magnitude(box->cosine), a) || !math::try_multiply(body.half_y, magnitude(box->sine), b)
        || !math::try_add(a, b, reach_x) || !math::try_multiply(body.half_x, magnitude(box->sine), a)
        || !math::try_multiply(body.half_y, magnitude(box->cosine), b) || !math::try_add(a, b, reach_y)
        || !math::try_subtract(unit.position.x, reach_x, low_x) || !math::try_subtract(unit.position.y, reach_y, low_y)
        || !math::try_add(unit.position.x, reach_x, high_x) || !math::try_add(unit.position.y, reach_y, high_y)) return false;
    const auto first_x = land_cell_of(low_x, spacing, terrain.width()), first_y = land_cell_of(low_y, spacing, terrain.height());
    const auto last_x = land_cell_of(high_x, spacing, terrain.width()), last_y = land_cell_of(high_y, spacing, terrain.height());
    if (!first_x || !first_y || !last_x || !last_y) return false;
    const auto half = math::Fixed::from_raw(spacing.raw() / 2);
    for (auto y = *first_y; y <= *last_y; ++y)
        for (auto x = *first_x; x <= *last_x; ++x) {
            if (grid.admits(x, y, mask)) continue;
            const LandBox cell{{land_cell_centre(x, spacing), land_cell_centre(y, spacing)},
                math::Fixed::from_raw(math::Fixed::scale), {}, half, half};
            if (land_boxes_overlap(*box, cell).value_or(true)) return false;
        }
    return true;
}

// WBP-13/18. Compute the final pose directly, without allocating a temporary
// construction site, paying a bill or manufacturing a completion notification.
inline std::optional<math::Vec3> land_site_position(const UnitState& pad, const CaptureProfile& profile) {
    const auto transform = math::to_matrix(pad.rotation, pad.position);
    if (!transform) return std::nullopt;
    auto attached = math::transform_point(transform.value(), profile.attachment);
    if (!attached) return std::nullopt;
    const auto raised = math::add(attached.value().z, math::Fixed::from_raw(math::Fixed::scale / 10));
    if (!raised) return std::nullopt;
    attached.value().z = raised.value();
    return attached.value();
}

} // namespace eawr::sim::tactical::session_detail
