#pragma once

#include "eawr/battle/start.hpp"
#include "eawr/core/object_type_crc.hpp"
#include "eawr/units/unit_tables.hpp"

#include <algorithm>
#include <set>
#include <vector>

// (legacy #13212) The godot.log "undrawn live unit" line is for a live object nobody draws. A land object without a model
// slot of its own can still be in the picture: the map's static copy of a placed object the session does not take over,
// and a company container, which draws through its members.
namespace eawr::presentation::godot_backend {

class UndrawnElsewhere final {
public:
    UndrawnElsewhere() = default;

    UndrawnElsewhere(const battle::BattleStart& start, const units::UnitTables& tables) {
        // A map object keeps its map record unless the session binds it (then it never reaches the no-slot line) or the
        // start removed the record (then it has no live object).
        for (const auto& unit : start.units)
            if (unit.role == battle::UnitRole::map_object && unit.map_record) map_placed_.push_back(unit.state.entity_id);
        std::sort(map_placed_.begin(), map_placed_.end());
        // A company with no member list is its own one drawn object, so it stays a real gap.
        for (const auto& company : tables.land_companies)
            if (!company.direct_object) companies_.insert(core::object_type_crc(company.id));
    }

    [[nodiscard]] bool drawn(const sim::EntityId entity, const sim::tactical::TypeId type) const {
        return std::binary_search(map_placed_.begin(), map_placed_.end(), entity) || companies_.contains(type);
    }

private:
    std::vector<sim::EntityId> map_placed_;
    std::set<sim::tactical::TypeId> companies_;
};

} // namespace eawr::presentation::godot_backend
