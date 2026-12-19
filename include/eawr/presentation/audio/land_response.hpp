#pragma once

#include "eawr/sim/tactical/instance.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <span>
#include <vector>

namespace eawr::presentation::audio {

// BA-L-02. Land selections and orders name command wrappers. Only a physical
// member speaks, including for a one-body company. Roster entries can outlive
// the corresponding snapshot rows. Never substitute a remembered or revealed pose.
struct LandResponseRoster {
    const std::map<sim::EntityId, sim::EntityId>& parent;
    const std::map<sim::EntityId, std::vector<sim::EntityId>>& members;
    std::span<const sim::EntityId> visible;
    sim::tactical::PlayerId local;

    [[nodiscard]] bool seen(const sim::tactical::TacticalInstance* unit) const {
        return unit && !unit->script_hidden && !unit->arrival_hidden() && !unit->stealth_invisible
            && (!unit->durability || unit->durability->hull.raw() > 0)
            && std::binary_search(visible.begin(), visible.end(), unit->entity_id);
    }

    [[nodiscard]] sim::EntityId root(const sim::EntityId id) const {
        const auto found = parent.find(id);
        return found == parent.end() ? id : found->second;
    }

    // Authority belongs to the selected root. The member must still belong to
    // that root and player and have a live, sound-enabled presentation.
    [[nodiscard]] sim::EntityId leader(const sim::EntityId id, const auto& lookup,
                                      const auto& controls, const auto& silent) const {
        const auto* command = lookup(id);
        if (!seen(command) || command->owner != local || command->script_unselectable
            || !controls(*command) || silent(id)) return sim::invalid_entity_id;
        const auto squad = members.find(id);
        if (squad == members.end()) return id; // standalone selectable object
        for (const auto member : squad->second) {
            const auto* body = lookup(member);
            if (seen(body) && body->owner == local && !body->script_unselectable
                && (body->control == sim::tactical::UnitControl::none || controls(*body))
                && root(member) == id && !silent(member)) return member;
        }
        return sim::invalid_entity_id;
    }

    [[nodiscard]] std::vector<sim::EntityId> speakers(std::span<const sim::EntityId> selected,
                                                     const auto& resolve) const {
        std::vector<sim::EntityId> result;
        std::set<sim::EntityId> visited;
        for (const auto unit : selected) {
            const auto id = root(unit);
            if (!visited.insert(id).second) continue;
            const auto speaker = resolve(id);
            if (speaker != sim::invalid_entity_id) result.push_back(speaker);
        }
        return result;
    }
};

} // namespace eawr::presentation::audio
