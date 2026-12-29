#pragma once

#include "eawr/presentation/ui/selection.hpp"
#include "eawr/sim/tactical/land_session.hpp"

#include <algorithm>

namespace eawr::presentation::ui {

// Apply to both selection roots and the clicked body. Community selection and a
// retained fog model alone give no authority over a host or its passengers.
[[nodiscard]] inline bool land_garrison_controlled(const sim::tactical::TacticalInstance& unit,
    const sim::tactical::PlayerId player, const bool controlled, const std::span<const sim::EntityId> visible) {
    return controlled && unit.owner == player && !unit.arrival_hidden() && !unit.script_hidden
        && !unit.script_unselectable && (!unit.durability || unit.durability->hull.raw() > 0)
        && std::binary_search(visible.begin(), visible.end(), unit.entity_id);
}

// The release ray hit this exact body. Selecting a member selects its root, but two
// members of one team can have different passengers and different entrance poses.
[[nodiscard]] inline std::optional<TacticalIntent> land_garrison_click(const BattleUnit& hit,
    const RightRelease gesture, const OrderMode mode, const Modifiers modifiers,
    const std::span<const sim::EntityId> selected,
    const sim::tactical::LandSessionContent& content, const bool allied = false) {
    // LR8-20: an ally's community-property host (`allied`) takes entrants although the player does not control it.
    if (gesture != RightRelease::click || mode != OrderMode::none || modifiers.ctrl || modifiers.alt || modifiers.shift
        || selected.empty() || hit.entity == sim::invalid_entity_id || !hit.own || (!hit.controlled && !allied) || hit.hostile
        || hit.neutral || !hit.mouse_sensitive || (!hit.selectable && !hit.unloading) || hit.selection_denied || hit.decoration) return {};
    const bool member = hit.part != sim::invalid_entity_id;
    const auto hosts = [&](const sim::tactical::TypeId type) {
        const auto& bindings = content.garrisons;
        const auto binding = std::lower_bound(bindings.begin(), bindings.end(), type,
            [](const auto& row, const auto key) { return row.type < key; });
        return binding != bindings.end() && binding->type == type && binding->data.host;
    };
    auto host = hit.entity;
    if (member && hosts(hit.part_type)) {
        host = hit.part;
    } else {
        if (!hosts(hit.type)) return {};
        // A root can inherit the first member's role. Never turn a click on a different
        // body into a second hold unless the team itself declares a host.
        if (member && std::none_of(content.companies.begin(), content.companies.end(), [&](const auto& row) {
            return row.type == hit.type && row.company.team_garrison.host;
        })) return {};
    }

    TacticalIntent intent;
    if (selected.size() == 1 && selected.front() == hit.entity) {
        intent.verb = TacticalVerb::land_unload;
        intent.units = {host};
    } else {
        intent.verb = TacticalVerb::land_garrison;
        intent.target = host;
        intent.units.assign(selected.begin(), selected.end());
        std::erase(intent.units, hit.entity);
        std::erase(intent.units, host);
    }
    return intent;
}

} // namespace eawr::presentation::ui
