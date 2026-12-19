#pragma once

#include "eawr/core/text.hpp"
#include "eawr/sim/tactical/land_abilities.hpp"
#include "eawr/skirmish/land_start.hpp"

#include <algorithm>
#include <set>

namespace eawr::skirmish::detail {

// WLAB-02..11: use the effective, validated profile and installed effects.
// A company row for a delegated switch cannot stand in for a member slot.
[[nodiscard]] inline bool usable_land_recharge(const LandStartBindings& bindings, sim::tactical::TypeId type,
    bool container, sim::math::Fixed percentage) {
    using namespace sim::tactical;
    const auto* profile = bindings.abilities.find(type);
    const auto& effects = bindings.land.ability_effects;
    if (!profile || !effects) return false;
    for (const auto& ability : profile->abilities) {
        const auto kind = ability.kind;
        const auto& flags = ability_kind_flags(kind);
        if (flags.team != container && !(container && kind == AbilityKind::spread_out)) continue;
        if (flags.route == AbilityRoute::handler_by_name && (ability.gui_activated_ability_name.empty()
            || std::none_of(profile->special.begin(), profile->special.end(), [&](const auto& handler) {
                return core::iequals(handler.name, ability.gui_activated_ability_name);
            }))) continue;
        if (land_recharge_improves_timer(ability, *effects, percentage)) return true;
    }
    return false;
}

// WPR-51: keep matching physical members. Match a team by its own name or
// mask, then translate to the live company ID used by the switch and timer.
// No binding (a bare economy builder) means no proof of a usable recipient.
inline void bind_land_recharge(sim::tactical::UpgradeBonus& bonus, const units::CombatBonus& source,
    const LandStartBindings* bindings) {
    using namespace sim::tactical;
    std::set<TypeId> recipients;
    if (bindings) for (const auto& binding : bindings->land.companies) {
        const auto& company = binding.company;
        bool forms_team = false;
        for (std::size_t i = 0; i < binding.members.size() && i < company.members.size(); ++i) {
            const auto type = binding.members[i].type;
            if (!type) continue;
            forms_team = forms_team || company.members[i].create_team;
            if (std::binary_search(bonus.applicable.begin(), bonus.applicable.end(), type)
                && usable_land_recharge(*bindings, type, false, bonus.ability_recharge)) recipients.insert(type);
        }
        if (!forms_team || company.direct_object || company.team_type.empty()) continue;
        const bool named = std::any_of(source.types.begin(), source.types.end(),
            [&](const auto& name) { return core::iequals(name, company.team_type); });
        const bool category = std::any_of(source.categories.begin(), source.categories.end(), [&](const auto& name) {
            return std::any_of(company.team_categories.begin(), company.team_categories.end(),
                [&](const auto& mask) { return core::iequals(name, mask); });
        });
        if ((named || category) && usable_land_recharge(*bindings, binding.type, true, bonus.ability_recharge))
            recipients.insert(binding.type);
    }
    bonus.applicable.assign(recipients.begin(), recipients.end());
}

// Admission is shared by a faction's seats. Require a starting company or
// available company offer on each such team, including cross-faction allies.
// A widening replacement must add a recipient outside the previous mask.
[[nodiscard]] inline bool land_recharge_improves(const LandStart& result, const sim::tactical::StationMenu& menu,
    const sim::tactical::BuildOption& option, const sim::tactical::UpgradeProfile& profile) {
    using namespace sim::tactical;
    const auto& rules = result.content.economy;
    const auto& bonus = profile.bonuses.front();
    const UpgradeBonus* previous = nullptr;
    if (profile.removes_previous) {
        const auto* lower = rules.upgrade(profile.removes_previous);
        const auto& prerequisites = option.requirements.prerequisites;
        if (!lower || lower->bonuses.size() != 1
            || std::find(prerequisites.begin(), prerequisites.end(), lower->type) == prerequisites.end()) return false;
        previous = &lower->bonuses.front();
        if (previous->applicable.empty() || previous->ability_recharge != bonus.ability_recharge
            || previous->stacking_category != bonus.stacking_category
            || !std::includes(bonus.applicable.begin(), bonus.applicable.end(),
                previous->applicable.begin(), previous->applicable.end())) return false;
    }
    bool buyer = false;
    for (const auto& seat : result.start.players) {
        if (!seat.lobby || seat.player.faction_id != menu.faction) continue;
        buyer = true;
        std::set<TypeId> companies;
        for (const auto& ally : result.start.players) {
            if (!ally.lobby || ally.player.team_id != seat.player.team_id) continue;
            for (const auto& unit : result.start.setup.units)
                if (unit.owner == ally.player.player_id) companies.insert(unit.type_id);
            for (const auto& producer : rules.menus) {
                if (!producer.station_producer || producer.faction != ally.player.faction_id) continue;
                for (const auto& product : producer.options)
                    if (product.available && product.kind == BuildKind::unit) companies.insert(product.type);
            }
        }
        const auto benefits = [&](TypeId type) {
            return type != menu.station && std::binary_search(bonus.applicable.begin(), bonus.applicable.end(), type)
                && (!previous || !std::binary_search(previous->applicable.begin(), previous->applicable.end(), type));
        };
        const auto& bindings = result.content.land.companies;
        if (std::none_of(bindings.begin(), bindings.end(), [&](const auto& binding) {
                return companies.contains(binding.type) && (benefits(binding.type)
                    || std::any_of(binding.members.begin(), binding.members.end(),
                        [&](const auto& member) { return benefits(member.type); }));
            })) return false;
    }
    return buyer;
}

} // namespace eawr::skirmish::detail
