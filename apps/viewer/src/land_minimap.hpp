#pragma once

#include "eawr/core/text.hpp"
#include "eawr/presentation/live/land_ground.hpp"
#include "eawr/presentation/renderer.hpp"
#include "eawr/sim/tactical/land_terrain.hpp"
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

// MM-22: the radar frames the map's authored playable box, squared (MM-02); a map without one frames its height samples.
// LC-85's fog grid extends a further spacing and carries its own origin and top-down rows.
[[nodiscard]] inline ui::MinimapExtents land_minimap_extents(const sim::tactical::LandTerrain& terrain,
    const std::optional<std::array<double, 4>>& playable = std::nullopt) { // min x, min y, max x, max y
    if (playable) return ui::minimap_extents((*playable)[0], (*playable)[2], (*playable)[1], (*playable)[3]);
    const double spacing = static_cast<double>(terrain.spacing().raw()) / sim::math::Fixed::scale;
    return ui::minimap_extents(0, (terrain.width() - 1) * spacing, 0, (terrain.height() - 1) * spacing);
}

// MM-23: the terrain layer is the cell passability in the map environment's colours, built from load-time data only:
// the map's cells, its static objects' occupation and its water plane, never either army.
[[nodiscard]] inline std::vector<std::uint8_t> land_minimap_passability(const sim::tactical::LandTerrain& terrain,
    const std::span<const sim::tactical::LandOccupation> occupations, const ui::MinimapPassabilityColours& colours,
    const ui::MinimapExtents& extents, const std::array<std::uint32_t, 2> size,
    const std::span<const sim::tactical::LandMovementMask> classes = {}) {
    using sim::math::Fixed;
    // The map's passability bits (asset-formats, land passability plane).
    constexpr std::uint32_t steep = 2, obstacle = 4, rebel_wall = 8, empire_wall = 16, water = 32,
        infantry_only = 128, impassable = 256;
    const auto [width, height] = size;
    if (!width || !height) return {};
    const auto cells = terrain.passability();
    // WLPA-03/63: translate primary instances from the binding's numbering before
    // combining them with the map. Only classes with a radar colour contribute.
    std::vector<std::uint32_t> occupied(cells.size());
    for (const auto& row : occupations) {
        if (row.primary_cells.empty()) continue;
        std::uint32_t flags = 0;
        for (const auto& entry : classes) {
            if (!(entry.bits & row.primary_passability)) continue;
            if (core::iequals(entry.name, "Water")) flags |= water;
            else if (core::iequals(entry.name, "Steep")) flags |= steep;
            else if (core::iequals(entry.name, "Obstacle")) flags |= obstacle;
            else if (core::iequals(entry.name, "InfantryOnly")) flags |= infantry_only;
            else if (core::iequals(entry.name, "Impassable")) flags |= impassable;
            else if (core::iequals(entry.name, "RebelWall")) flags |= rebel_wall;
            else if (core::iequals(entry.name, "EmpireWall")) flags |= empire_wall;
        }
        for (const auto cell : row.primary_cells) if (cell < occupied.size()) occupied[cell] |= flags;
    }
    const double spacing = static_cast<double>(terrain.spacing().raw()) / Fixed::scale;
    const auto plane = terrain.water();
    const double level = plane ? static_cast<double>(plane->height.raw()) / Fixed::scale : 0.0;
    const auto fixed = [](double value) { return Fixed::from_raw(std::llround(value * Fixed::scale)); };
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 4U);
    for (std::uint32_t row = 0; row < height; ++row) {
        for (std::uint32_t column = 0; column < width; ++column) {
            auto* pixel = pixels.data() + (static_cast<std::size_t>(row) * width + column) * 4U;
            pixel[3] = 255; // black outside the playable box or the grid
            // The original samples the pixel's top-left corner.
            double x = extents.min_x + column * (extents.max_x - extents.min_x) / width;
            double y = extents.max_y - row * (extents.max_y - extents.min_y) / height;
            x = std::clamp(x, extents.min_x + 0.001, extents.max_x - spacing / 2.0 - 0.001);
            y = std::clamp(y, extents.min_y + 0.001, extents.max_y - spacing / 2.0 - 0.001);
            if (x < extents.playable_min_x || x > extents.playable_max_x || y < extents.playable_min_y
                || y > extents.playable_max_y || x < 0 || y < 0) continue;
            const auto cell_x = static_cast<std::uint32_t>(x / spacing), cell_y = static_cast<std::uint32_t>(y / spacing);
            if (cell_x >= terrain.width() || cell_y >= terrain.height()) continue;
            const auto index = static_cast<std::size_t>(cell_y) * terrain.width() + cell_x;
            const auto bits = cells[index] | occupied[index];
            bool wet = (bits & water) != 0;
            if (!wet && plane && plane->mode != 0) {
                const auto ground = terrain.height_at(fixed(x), fixed(y));
                wet = ground && static_cast<double>(ground->raw()) / Fixed::scale <= level;
            }
            const auto colour = wet ? colours.water
                : (bits & steep) ? colours.steep
                : (bits & obstacle) ? colours.obstacle
                : (bits & infantry_only) ? colours.infantry_only
                : (bits & impassable) ? colours.impassable
                : (bits & (rebel_wall | empire_wall)) ? colours.wall
                : colours.clear;
            pixel[0] = colour.r;
            pixel[1] = colour.g;
            pixel[2] = colour.b;
        }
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
