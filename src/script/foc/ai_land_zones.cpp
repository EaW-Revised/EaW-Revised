// The land AI's authored hint zones (docs/behaviour/walks/land-ai.md WLAI-05; docs/research/land/R10-land-ai-threat-plans.md
// LR10-16): the zone table a land battle's AI reads its region targets and its object locations from.

#include "ai_engine.hpp"
#include "eawr/sim/tactical/land_path.hpp"

#include <algorithm>

namespace eawr::script::foc {

std::shared_ptr<const AiLandZones> make_land_zones(std::vector<AiZone> zones, const sim::math::Fixed spacing,
    const std::uint32_t width, const std::uint32_t height) {
    auto table = std::make_shared<AiLandZones>();
    table->spacing = spacing;
    table->width = width;
    table->height = height;
    table->zones = std::move(zones);
    table->cell_zone.assign(static_cast<std::size_t>(width) * height, -1);
    // LR10-16: a cell two zones list belongs to the first of them in map order.
    for (std::size_t index = 0; index < table->zones.size(); ++index) {
        for (const auto key : table->zones[index].cells) {
            const std::uint32_t column = key & 0xffffU;
            const std::uint32_t row = key >> 16;
            if (column >= width || row >= height) continue;
            auto& owner = table->cell_zone[static_cast<std::size_t>(row) * width + column];
            if (owner < 0) owner = static_cast<std::int32_t>(index);
        }
    }
    return table;
}

std::optional<std::size_t> AiLandZones::zone_at(const sim::math::Fixed x, const sim::math::Fixed y) const noexcept {
    const auto column = sim::tactical::land_cell_of(x, spacing, width);
    const auto row = sim::tactical::land_cell_of(y, spacing, height);
    if (!column || !row) return std::nullopt;
    const std::int32_t zone = cell_zone[static_cast<std::size_t>(*row) * width + *column];
    if (zone < 0) return std::nullopt;
    return static_cast<std::size_t>(zone);
}

namespace ai {

Rect zone_rect(const AiLandZones& zones, const AiZone& zone) {
    if (zone.cells.empty()) return Rect{zone.x, zone.y, Real{}, Real{}};
    std::uint32_t left = 0xffffU, right = 0, bottom = 0xffffU, top = 0;
    for (const auto key : zone.cells) {
        left = std::min(left, key & 0xffffU);
        right = std::max(right, key & 0xffffU);
        bottom = std::min(bottom, key >> 16);
        top = std::max(top, key >> 16);
    }
    const Real pitch = numeric::from_fixed(zones.spacing);
    const Real half = to_single(pitch / real(2));
    const auto edge = [&](const std::uint32_t cell) { return to_single(real(static_cast<std::int64_t>(cell)) * pitch - half); };
    const Real x = edge(left), y = edge(bottom);
    return Rect{x, y, to_single(edge(right + 1) - x), to_single(edge(top + 1) - y)};
}

} // namespace ai
} // namespace eawr::script::foc
