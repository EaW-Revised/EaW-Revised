#pragma once

#include "eawr/core/text.hpp"
#include "eawr/sim/tactical/abilities.hpp"
#include "eawr/sim/tactical/economy.hpp"
#include "eawr/units/unit_tables.hpp"

#include <algorithm>
#include <optional>

namespace eawr::skirmish::detail {

// LR4-15/16, WBP-25. Resolve the selector against the completed producer
// offering the card. The parent need not be a loaded body. Only this concrete
// stream enters the exact-type scanner, never every variant of the parent.
[[nodiscard]] inline std::optional<sim::tactical::IncomeModifier> land_income_modifier(
    const units::UnitType& producer, const units::UnitType& card, const sim::tactical::TypeId station) {
    using namespace sim::tactical;
    using sim::math::Fixed;
    const auto& p = card.production;
    if (producer.build_pad || producer.under_construction || producer.production.income.size() != 1
        || !p.upgrade_object || p.income_bonuses.empty() || !p.income.empty() || p.level_up || p.increments_tech
        || !p.next_level.empty() || !p.ability_enables.empty() || !p.bounties.empty() || !p.combat_bonuses.empty()
        || !p.stealth_duration_bonuses.empty() || !p.battlefield_bonuses.empty() || !p.retreat_prevention.empty()
        || !card.lua_script.empty() || !card.abilities.empty() || !card.team_abilities.empty()
        || !card.special_abilities.empty() || !card.team_type.empty() || !card.special_unlocks.empty()
        || card.consume_after_special_fire || card.inactive_abilities.size() != p.income_bonuses.size()) return {};

    // PU-08. A shared card can also name an extractor in another domain.
    // Never use list order, or the mere presence of that type in a table.
    const auto one = Fixed::from_raw(Fixed::scale);
    std::optional<IncomeModifier> result;
    for (const auto& bonus : p.income_bonuses) {
        const auto matches = [&](const auto& id) { return core::iequals(id, bonus.target_source); };
        if (!matches(producer.id)
            && std::none_of(producer.variant_chain.begin(), producer.variant_chain.end(), matches)) continue;
        if (!automatic_ability_style(bonus.activation_style, BattleDomain::land, true)) continue;
        // Only a single positive, always-on yield multiplier is supported here.
        if (result || bonus.target_source.empty() || !bonus.initially_enabled || bonus.reverse
            || !bonus.multiplier || *bonus.multiplier <= one || bonus.additive.value_or(Fixed{}) != Fixed{}
            || bonus.interval_multiplier.value_or(one) != one) return {};
        auto& modifier = result.emplace();
        modifier.target_source = station;
        modifier.stacking_category = bonus.stacking_category;
        modifier.percentage = Fixed::from_raw(bonus.multiplier->raw() - one.raw());
        modifier.all_allies = bonus.all_allied_sources;
        modifier.name = core::to_lower(bonus.name);
    }
    return result;
}

// WPR-11/22. Compare actual fixed-point payments after stream normalization.
// A renamed bonus or a rounded-away increase is not a paid improvement.
[[nodiscard]] inline bool land_income_improves(const sim::tactical::EconomyRules& rules,
    const sim::tactical::UpgradeProfile& profile, const sim::tactical::TypeId station) {
    using namespace sim::tactical;
    const auto* stream = rules.earner_stream(station);
    if (!stream || !stream->automatic || !stream->initially_enabled || stream->per_frame.raw() <= 0
        || profile.income_modifiers.size() != 1 || profile.income_modifiers.front().target_source != station) return false;
    const auto rate = [&](const IncomeModifier& modifier) {
        IncomeCategory category{modifier.stacking_category, {}};
        reduce_income_modifier(modifier, {&category, 1});
        return modified_income_per_frame(stream->base_value, stream->interval_seconds, {&category, 1});
    };
    const auto next = rate(profile.income_modifiers.front());
    if (!next || next.value() <= stream->per_frame) return false;
    if (!profile.removes_previous) return true;
    const auto* prior = rules.upgrade(profile.removes_previous);
    if (!prior || prior->income_modifiers.size() != 1 || prior->income_modifiers.front().target_source != station)
        return false;
    const auto previous = rate(prior->income_modifiers.front());
    return previous && previous.value() < next.value();
}

} // namespace eawr::skirmish::detail
