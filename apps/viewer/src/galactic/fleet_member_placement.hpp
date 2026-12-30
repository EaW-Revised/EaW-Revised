#pragma once

#include "eawr/presentation/ui/fleet_cells.hpp"
#include "eawr/presentation/ui/layout.hpp"
#include "eawr/sim/galactic/fleet_intelligence.hpp"
#include <map>

namespace eawr::viewer::galactic {
// The receive component is the visible button spanning linked footprint cells,
// so a hit anywhere in that rectangle names the button's anchor (GHUD-S87).
// Empty rectangles are hidden cells; a drop there retains its authored index.
[[nodiscard]] inline std::size_t fleet_member_target_cell(std::size_t authored,
    std::span<const presentation::ui::PixelRect> buttons, presentation::ui::ReferencePoint point) {
    for (std::size_t cell = 0; cell < buttons.size(); ++cell) {
        const auto& rect = buttons[cell];
        if (rect.width > 0 && rect.height > 0 && point.x >= rect.x && point.y >= rect.y
            && point.x < rect.right() && point.y < rect.bottom()) return cell;
    }
    return authored;
}

// GHUD-S87 / GHUD-S105: a safe target places the stack. On collision use
// the existing stack's anchor, even when no additional footprint would fit.
[[nodiscard]] inline std::optional<std::size_t> fleet_member_cell_drop(
    std::span<const std::optional<presentation::ui::FleetCellCoordinate>> cells,
    std::span<const std::optional<sim::galactic::TypeId>> types,
    std::span<const presentation::ui::FleetCellIcon> kept,
    presentation::ui::FleetCellIcon moving, sim::galactic::TypeId type, std::size_t wanted) {
    if (wanted >= cells.size() || kept.size() != types.size()) return std::nullopt;
    std::optional<std::size_t> matching;
    for (std::size_t group = 0; group < kept.size(); ++group) {
        if (types[group] != type || !kept[group].previous) continue;
        if (kept[group].previous == wanted) return wanted;
        if (!matching) matching = kept[group].previous;
    }
    std::vector<presentation::ui::FleetCellIcon> icons(kept.begin(), kept.end());
    moving.previous = wanted; moving.nearest = true; icons.push_back(moving);
    const auto layout = presentation::ui::fleet_cell_layout(cells, icons);
    if (!layout.groups.back()) return matching;
    const auto resolved = layout.groups.back()->cell;
    if (matching && resolved != wanted) return matching;
    return resolved;
}

// Only the moved units and their matching destination stack share this hint.
inline void remember_fleet_member_drop(std::map<sim::EntityId, std::int64_t>& indices,
    std::span<const sim::EntityId> incoming, std::span<const sim::EntityId> matching,
    std::size_t placement) {
    const auto index = static_cast<std::int64_t>(placement);
    for (const auto member : incoming) indices[member] = index;
    for (const auto member : matching) indices[member] = index;
}
} // namespace eawr::viewer::galactic
