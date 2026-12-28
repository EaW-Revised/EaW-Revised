#pragma once

// Which abilities of a type switch sub-objects of its model: DEFEND its SHIELD (BP-22), STEALTH and FORCE_CLOAK its cloak
// (WST-12, WLAB-58). Every place that makes a drawn unit asks here, in space and on land.

#include <algorithm>
#include <string_view>

namespace eawr::presentation::godot_backend {

// `type` is the unit row of `ship`, or null without one. The clone under the pointer while a unit is placed never uses an ability.
template <class Ship, class Type>
void mark_ability_shells(Ship& ship, const Type* const type) {
    const auto has = [&](const std::string_view name) {
        return type != nullptr && !ship.placement_preview
            && std::any_of(type->abilities.begin(), type->abilities.end(), [&](const auto& ability) { return ability.type == name; });
    };
    ship.defend_shell = has("DEFEND");
    ship.stealth_shell = has("STEALTH") || has("FORCE_CLOAK");
}

} // namespace eawr::presentation::godot_backend
