#pragma once

#include "eawr/core/flat_id_map.hpp"
#include "eawr/presentation/ui/selection.hpp"

#include <cstddef>
#include <span>
#include <vector>

namespace eawr::presentation::godot_backend {

// WU-20: pick rows are already visibility-filtered. Group only their craft slots,
// retaining both the first pick and the summation order for every icon centre.
// No pointers into the battle input's swappable frame buffers survive a draw.
class SquadronPickIndex final {
public:
    void rebuild(const std::span<const ui::BattleUnit> units) {
        groups_.clear();
        slots_.clear();
        std::size_t total = 0;
        for (const auto& unit : units) {
            if (unit.part == sim::invalid_entity_id) continue;
            ++groups_[unit.entity].count;
            ++total;
        }
        if (total == 0) return;
        slots_.resize(total);
        std::size_t next = 0;
        for (std::size_t i = 0; i < units.size(); ++i) {
            const auto& unit = units[i];
            if (unit.part == sim::invalid_entity_id) continue;
            auto& group = groups_[unit.entity];
            if (group.written == 0) {
                group.begin = next;
                next += group.count;
            }
            slots_[group.begin + group.written++] = i;
        }
    }

    [[nodiscard]] std::span<const std::size_t> slots(const sim::EntityId squadron) const noexcept {
        const auto* entry = groups_.find(squadron);
        if (!entry) return {};
        return std::span<const std::size_t>(slots_).subspan(entry->second.begin, entry->second.count);
    }

private:
    struct Group final {
        std::size_t count{}, begin{}, written{};
    };
    core::FlatIdMap<Group> groups_;
    std::vector<std::size_t> slots_;
};

} // namespace eawr::presentation::godot_backend
