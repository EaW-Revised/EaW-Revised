#pragma once

#include "eawr/platform/live_session.hpp"
#include "eawr/sim/fog.hpp"

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace eawr::presentation::godot_backend {

// LC-35/36, LC-85: the session supplies top-down visibility rows. The terrain
// renderer samples increasing source Y, with the same byte values (0 dark,
// 255 clear). Its selection key names the individual observer, including
// when allies share ordinary sight but only one has a V-20 reveal.
struct LandFogGrid {
    std::shared_ptr<const platform::LiveFog> source;
    sim::fog::FogGridSet grids;

    [[nodiscard]] bool update(const std::shared_ptr<const platform::LiveFog>& fog,
                              sim::tactical::PlayerId player, std::uint64_t tick) {
        if (!fog || fog->player != player || fog->tick != tick) return false;
        if (source == fog) return true;
        const auto& rules = fog->rules;
        // Immutable row handles are shared across idle ticks.
        if (source && source->player == player && source->rules == rules && source->values == fog->values) {
            source = fog;
            return true;
        }
        if (fog->values.size() != rules.cells_tall) return false;
        std::vector<std::uint8_t> pixels;
        pixels.reserve(static_cast<std::size_t>(rules.cells_wide) * rules.cells_tall);
        auto bottom = rules.map_top.raw();
        for (auto row = fog->values.rbegin(); row != fog->values.rend(); ++row) {
            if (!*row || (*row)->size() != rules.cells_wide) return false;
            pixels.insert(pixels.end(), (*row)->begin(), (*row)->end());
            bottom -= rules.cell_size.raw(); // The installed rules validate both far edges.
        }
        const auto cell = rules.cell_size.raw();
        auto grid = sim::fog::FogGrid::create({
            .team_id = player, .width = rules.cells_wide, .height = rules.cells_tall,
            .origin_x_raw = rules.map_left.raw(), .origin_y_raw = bottom,
            .cell_x_raw = cell, .cell_y_raw = cell, .revision = tick + 1}, pixels);
        if (!grid) return false;
        auto set = sim::fog::FogGridSet::create({std::move(grid).value()});
        if (!set) return false;
        grids = std::move(set).value();
        source = fog;
        return true;
    }
};

} // namespace eawr::presentation::godot_backend
