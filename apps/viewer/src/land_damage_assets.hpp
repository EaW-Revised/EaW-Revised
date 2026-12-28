#pragma once

#include "eawr/presentation/ui/pads.hpp"
#include "eawr/sim/commands.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace eawr::presentation::godot_backend {

// Loading only. WBS-03/04: the winning alternate can change at each threshold.
// In particular an occupied pad may first appear at full health as a wreck.
class LandDamageAssets final {
public:
    template<class Stages>
    void add(std::size_t ship, const Stages& stages, std::optional<std::uint32_t> highest) {
        if (!highest || stages.empty()) return;
        const auto select = [&](double health) {
            if (const auto alt = ui::admitted_alternate(ui::damage_alternate(stages, health), highest))
                alternates_[ship].insert(*alt);
        };
        select(1.0);
        for (const auto& stage : stages) {
            const double health = ui::stage_health(stage.health);
            if (health >= 0.0 && health < 1.0) select(health);
        }
    }

    [[nodiscard]] const auto& alternates() const noexcept { return alternates_; }

    template<class Pieces>
    [[nodiscard]] std::vector<sim::AssetId> surfaces(const Pieces& pieces) const {
        std::set<sim::AssetId> seen;
        std::vector<sim::AssetId> result;
        for (const auto& piece : pieces) {
            if (!piece.live || !piece.alternate) continue;
            const auto found = alternates_.find(*piece.live);
            if (found != alternates_.end() && found->second.contains(*piece.alternate)
                && seen.insert(piece.instance.asset_id).second)
                result.push_back(piece.instance.asset_id);
        }
        return result;
    }

private:
    std::map<std::size_t, std::set<std::uint32_t>> alternates_;
};

} // namespace eawr::presentation::godot_backend
