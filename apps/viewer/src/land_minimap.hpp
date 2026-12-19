#pragma once

#include "eawr/core/text.hpp"
#include "eawr/presentation/live/land_ground.hpp"
#include "eawr/presentation/renderer.hpp"
#include "eawr/presentation/ui/minimap.hpp"
#include "eawr/units/land_companies.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace eawr::presentation::godot_backend {

// The camera and picking end at the last height sample. LC-85's fog grid
// extends a further spacing and carries its own origin and top-down rows.
[[nodiscard]] inline ui::MinimapExtents land_minimap_extents(const sim::tactical::LandTerrain& terrain) {
    const double spacing = static_cast<double>(terrain.spacing().raw()) / sim::math::Fixed::scale;
    return ui::minimap_extents(0, (terrain.width() - 1) * spacing, 0, (terrain.height() - 1) * spacing);
}

// Static project relief palette. Use only the map's immutable heights and water,
// never the rendered scene, current occupation, model slots or either army.
[[nodiscard]] inline std::vector<std::uint8_t> land_minimap_relief(const sim::tactical::LandTerrain& terrain,
    const ui::MinimapExtents& extents, const std::array<std::uint32_t, 2> size) {
    using sim::math::Fixed;
    const auto [width, height] = size;
    if (!width || !height) return {};
    const auto count = static_cast<std::size_t>(width) * height;
    std::vector<std::uint8_t> pixels(count * 4U);
    std::vector<double> elevations(count);
    double low = 0, high = 0;
    bool first = true;
    const auto fixed = [](double value) { return Fixed::from_raw(std::llround(value * Fixed::scale)); };
    for (std::uint32_t row = 0; row < height; ++row) {
        const double y = extents.max_y - (row + 0.5) * (extents.max_y - extents.min_y) / height;
        for (std::uint32_t col = 0; col < width; ++col) {
            const double x = extents.min_x + (col + 0.5) * (extents.max_x - extents.min_x) / width;
            const auto z = terrain.height_at(fixed(x), fixed(y));
            if (!z) continue; // letterbox outside the rectangle
            const auto index = static_cast<std::size_t>(row) * width + col;
            elevations[index] = static_cast<double>(z->raw()) / Fixed::scale;
            low = first ? elevations[index] : std::min(low, elevations[index]);
            high = first ? elevations[index] : std::max(high, elevations[index]);
            first = false;
            pixels[index * 4 + 3] = 255;
        }
    }
    const double dx = (extents.max_x - extents.min_x) / width;
    const double dy = (extents.max_y - extents.min_y) / height;
    for (std::size_t i = 0; i < count; ++i) {
        auto* pixel = pixels.data() + i * 4;
        if (!pixel[3]) continue;
        const double z = elevations[i];
        const double level = high > low ? (z - low) / (high - low) : 0;
        const double west = i % width && pixels[(i - 1) * 4 + 3] ? elevations[i - 1] : z;
        const double north = i >= width && pixels[(i - width) * 4 + 3] ? elevations[i - width] : z;
        const double shade = std::clamp((z - west) / dx + (z - north) / dy, -1.0, 1.0) * 32;
        const bool submerged = terrain.water() && z < static_cast<double>(terrain.water()->height.raw()) / Fixed::scale;
        pixel[0] = static_cast<std::uint8_t>(submerged ? 40 : 76 + 92 * level + shade);
        pixel[1] = static_cast<std::uint8_t>(submerged ? 100 : 138 + 20 * level + shade);
        pixel[2] = static_cast<std::uint8_t>(submerged ? 146 : 65 + 66 * level + shade);
    }
    return pixels;
}

[[nodiscard]] inline auto land_minimap_ground(const FixedCamera& camera, const sim::tactical::LandTerrain& terrain) {
    // Use the current pivot plane for off-map corners so MM-09 can clip
    // them at the edge. For rays crossing terrain use the same hits as picking.
    auto corners = ui::minimap_ground_corners(camera, camera.target[1]);
    if (corners) for (auto& corner : *corners) {
        const ui::Vec3f eye{camera.eye[0], -camera.eye[2], camera.eye[1]};
        const ui::PickRay ray{eye, {static_cast<float>(corner[0]) - eye[0],
            static_cast<float>(corner[1]) - eye[1], camera.target[1] - eye[2]}};
        if (const auto hit = live::land_ground_point(terrain, ray)) corner = {(*hit)[0], (*hit)[1]};
    }
    return corners;
}

// LC-02: even an unteamed vehicle has a command wrapper. Keep the physical
// object's identity in that case. Formed teams use their root and authored
// style. Only current, visible members may contribute to a team's position.
template<class Lookup>
[[nodiscard]] std::optional<ui::MinimapUnit> land_minimap_contact(const sim::EntityId root,
    const units::LandCompany* company, const std::span<const sim::EntityId> roster, Lookup lookup) {
    std::optional<ui::MinimapUnit> leader;
    std::size_t count = 0;
    double x = 0, y = 0;
    bool permitted = false;
    bool team = roster.size() > 1;
    for (const auto id : roster) {
        auto member = lookup(id);
        if (!member) continue; // dead or no longer deployed
        if (!leader && !team && company) {
            const auto entry = std::find_if(company->members.begin(), company->members.end(),
                [&](const auto& row) { return core::iequals(row.type, member->type); });
            team = entry != company->members.end() && entry->create_team;
        }
        if (!team) return member;
        const auto& state = member->radar;
        if (!state.alive || state.limbo || state.model_hidden || state.radar_faded || !state.locally_visible
            || (member->hostile && (state.jammed || state.stealthed || !state.display_enemies))) {
            if (!leader) return std::nullopt;
            continue;
        }
        x += member->x;
        y += member->y;
        ++count;
        permitted |= member->team_radar_visible.value_or(false);
        if (!leader) leader = std::move(member);
    }
    if (!leader || !permitted) return std::nullopt;
    leader->id = root;
    leader->team = true;
    leader->team_radar_visible = true;
    if (company && !company->team_type.empty()) leader->type = company->team_type;
    leader->x = x / static_cast<double>(count);
    leader->y = y / static_cast<double>(count);
    return leader;
}

} // namespace eawr::presentation::godot_backend
