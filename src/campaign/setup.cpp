#include "eawr/campaign/load_notes.hpp"
#include "eawr/campaign/load_setup.hpp"
#include "eawr/campaign/setup.hpp"
#include "eawr/campaign/starting_forces.hpp"
#include "eawr/campaign/control.hpp"

#include "eawr/core/sha256.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/data/ui/text_database.hpp"
#include "eawr/sim/galactic/production.hpp"
#include "eawr/sim/galactic/observer.hpp"
#include "eawr/sim/galactic/income.hpp"
#include "eawr/sim/galactic/victory.hpp"

#include <algorithm>
#include <array>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <functional>
#include <set>
#include <utility>
#include <tuple>

namespace eawr::campaign {
namespace gc = sim::galactic;
gc::ObserverPlayer prepare_observer_player(const data::galactic::Faction& faction, gc::ObserverPlayer live) {
    // WGUI-98: canonical definition identity after name lookup, not player/faction ordinal.
    const auto canonical = [&](std::string_view name) {
        return faction.name.size() == name.size() && std::equal(faction.name.begin(), faction.name.end(), name.begin(),
            [](char a, char b) {
                if (a >= 'a' && a <= 'z') a = static_cast<char>(a - 'a' + 'A');
                if (b >= 'a' && b <= 'z') b = static_cast<char>(b - 'a' + 'A');
                return a == b;
            });
    };
    live.canonical_empire = canonical("Empire");
    live.default_intelligence = gc::faction_default_intelligence(canonical("Rebel"), canonical("Underworld"));
    if (faction.minimum_visible_base_level) live.minimum_visible_base_level = *faction.minimum_visible_base_level;
    if (faction.benefits_from_corruption) live.benefits_from_corruption = *faction.benefits_from_corruption;
    return live;
}
gc::ObserverPlanet prepare_observer_planet(const data::galactic::Planet& planet, gc::ObserverPlanet live) {
    // WGUI-10/103: independent effective inherited base-stealth gates.
    if (planet.planet_starbase_stealth) live.space_stealth = *planet.planet_starbase_stealth;
    if (planet.planet_groundbase_stealth) live.ground_stealth = *planet.planet_groundbase_stealth;
    return live;
}
core::Result<gc::EconomicPlanet> prepare_economic_planet(const units::GalacticEconomicType& input,
    gc::PlanetId id, bool destroyed, bool intimidation) {
    if (!id || !input.mining_colony) {
        core::Diagnostic d; d.code = std::string(gc::diagnostic_codes::invalid_setup);
        d.message = "economic planet requires a sourced mining-colony flag";
        return core::Result<gc::EconomicPlanet>::failure(std::move(d));
    }
    return core::Result<gc::EconomicPlanet>::success({id, *input.mining_colony, destroyed, intimidation});
}
namespace {
bool economic_same(const std::string_view a, const std::string_view b) {
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c; };
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [&](char x, char y) { return lower(x) == lower(y); });
}
bool automatic_activation_style(const std::string_view style) {
    return economic_same(style, "Galactic_Automatic") || economic_same(style, "Global_Automatic");
}
bool known_activation_style(const std::string_view style) {
    constexpr std::array<std::string_view, 11> others{"Combat_Automatic", "Space_Automatic", "Ground_Automatic", "Skirmish_Automatic",
        "Ground_Activated", "Hero_Detected", "Combat_Imminent", "Special_Attack", "Take_Damage", "User_Input", "Invalid"};
    return automatic_activation_style(style)
        || std::any_of(others.begin(), others.end(), [&](const auto other) { return economic_same(style, other); });
}
template <class Names> bool economic_contains(const Names& names, const std::string_view name) {
    return std::any_of(names.begin(), names.end(), [&](const auto& value) { return economic_same(value, name); });
}
// WGEP-73: All is the authored full category mask. Empty masks have no
// intersection, and either nonempty side can contain the full mask.
template <class Left, class Right> bool economic_intersects(const Left& left, const Right& right) {
    return !left.empty() && !right.empty() && (economic_contains(left, "All") || economic_contains(right, "All")
        || std::any_of(left.begin(), left.end(), [&](const auto& category) { return economic_contains(right, category); }));
}
std::string economic_lower(const std::string_view text) {
    std::string result(text);
    for (auto& c : result) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    return result;
}
} // namespace

struct EconomicTargetContext::Impl {
    Impl(std::vector<const units::GalacticType*> targets, const std::span<const EconomicTypeBinding> rows)
        : types(std::move(targets)), bindings(rows) {
        types_by_name.reserve(types.size());
        for (const auto* type : types) types_by_name.try_emplace(economic_lower(type->name), type);
    }
    std::vector<const units::GalacticType*> types;
    // Case-insensitive name -> the FIRST type of that name.
    std::unordered_map<std::string, const units::GalacticType*> types_by_name;
    std::span<const EconomicTypeBinding> bindings;
    // Case-insensitive name -> the FIRST binding of that name (the order of the plain scan it replaces).
    std::unordered_map<std::string, const EconomicTypeBinding*> by_name;
    bool indexed{};
    const units::GalacticEconomicType* cached_for{};
    // One selected target; its binding is looked up when a player's call first needs it, and then kept for the others.
    struct Target final { const units::GalacticType* type{}; const EconomicTypeBinding* bound{}; bool looked_up{}; };
    // Per reduction ability of cached_for: the target types its categories and exclusions select, whatever the faction.
    std::vector<std::optional<std::vector<Target>>> selected;

    const EconomicTypeBinding* binding(const std::string_view name) {
        if (!indexed) {
            indexed = true;
            by_name.reserve(bindings.size());
            for (const auto& row : bindings) by_name.try_emplace(economic_lower(row.name), &row);
        }
        const auto at = by_name.find(economic_lower(name));
        return at == by_name.end() ? nullptr : at->second;
    }
    const units::GalacticType* target(const std::string_view name) const {
        const auto at = types_by_name.find(economic_lower(name));
        return at == types_by_name.end() ? nullptr : at->second;
    }
    std::vector<Target>& category_targets(const units::GalacticEconomicType& input, const std::size_t index) {
        if (cached_for != &input || selected.size() != input.reductions.size()) {
            cached_for = &input;
            selected.assign(input.reductions.size(), std::nullopt);
        }
        auto& entry = selected[index];
        if (entry) return *entry;
        const auto& ability = input.reductions[index];
        auto& found = entry.emplace();
        // Membership only: a long exclusion list costs one lookup per type (#12702).
        std::unordered_set<std::string> excluded;
        for (const auto& name : ability.excluded_types) excluded.insert(economic_lower(name));
        for (const auto* type : types) {
            if (economic_intersects(type->category_mask, ability.included_categories)
                && !economic_intersects(type->category_mask, ability.excluded_categories)
                && !excluded.contains(economic_lower(type->name))) found.push_back({type});
        }
        return found;
    }
};
EconomicTargetContext::EconomicTargetContext(const units::GalacticTypeTable& types, const std::span<const EconomicTypeBinding> bindings)
    : impl_([&] {
        std::vector<const units::GalacticType*> rows;
        rows.reserve(types.types.size());
        for (const auto& type : types.types) rows.push_back(&type);
        return std::make_unique<Impl>(std::move(rows), bindings);
    }()) {}
EconomicTargetContext::EconomicTargetContext(std::vector<const units::GalacticType*> types, const std::span<const EconomicTypeBinding> bindings)
    : impl_(std::make_unique<Impl>(std::move(types), bindings)) {}
const units::GalacticType* EconomicTargetContext::target(const std::string_view name) const { return impl_->target(name); }
EconomicTargetContext::~EconomicTargetContext() = default;

core::Result<gc::EconomicType> prepare_economic_type(const units::GalacticEconomicType& input,
    gc::TypeId id, std::string_view faction, const units::GalacticTypeTable& types,
    std::span<const EconomicTypeBinding> bindings, std::optional<gc::PlayerId> source_owner) {
    EconomicTargetContext context(types, bindings);
    return prepare_economic_type(input, id, faction, context, source_owner);
}
core::Result<gc::EconomicType> prepare_economic_type(const units::GalacticEconomicType& input,
    gc::TypeId id, std::string_view faction, EconomicTargetContext& context, std::optional<gc::PlayerId> source_owner) {
    auto& shared = *context.impl_;
    const auto fail = [&](std::string_view reason = {}) {
        core::Diagnostic d; d.code = std::string(gc::diagnostic_codes::invalid_setup);
        d.message = "economic profile " + input.name + " requires authored values and resolved target types";
        if (!reason.empty()) d.message += ": " + std::string(reason);
        return core::Result<gc::EconomicType>::failure(std::move(d));
    };
    if (!id) return fail();
    const auto same = economic_same;
    gc::EconomicType result; result.type = id;
    // WGEP-166: validation forces Galactic_Automatic and clamps >= 1 to 1;
    // negative percentages remain authored penalties. Only planetary data owns
    // this effect. Distinct named abilities share the planet's aggregate ledger row.
    if (same(input.object_class, "Planet")) for (const auto& ability : input.technology_prices) {
        if (!ability.initially_enabled || !ability.reduction) return fail();
        if (!*ability.initially_enabled) continue;
        const auto reduction = std::min(*ability.reduction, sim::math::Fixed::from_raw(sim::math::Fixed::scale));
        auto total = sim::math::add(result.technology_price_reduction.value_or(sim::math::Fixed{}), reduction);
        if (!total) return fail();
        result.technology_price_reduction = total.value();
    }
    const auto active = [&](const units::GalacticInitialStealth& ability) -> core::Result<bool> {
        if (!ability.initially_enabled) return core::Result<bool>::failure(fail().error());
        if (!*ability.initially_enabled) return core::Result<bool>::success(false);
        if (!known_activation_style(ability.activation_style)) return core::Result<bool>::failure(fail().error());
        return core::Result<bool>::success(automatic_activation_style(ability.activation_style));
    };
    const auto gambling_active = active(input.gambling_activation);
    if (!gambling_active) return fail();
    // WGEP-168: each enabled Planet_Income_Bonus_Ability block is its own income source, kept at its authored position.
    for (std::size_t position = 0; position < input.mining_blocks.size(); ++position) {
        const auto& block = input.mining_blocks[position];
        const auto block_active = active(block.activation);
        if (!block_active) return fail();
        if (!block_active.value()) continue;
        if (!block.percentage || !block.absolute || !block.multiplier) return fail("invalid mining parameters");
        const gc::PlanetIncomeAbility profile{*block.percentage, *block.absolute, *block.multiplier};
        if (!result.mining) { result.mining = profile; result.mining_ability = static_cast<std::uint32_t>(position); }
        else result.more_mining.push_back({static_cast<std::uint32_t>(position), profile});
    }
    if (input.gambling && gambling_active.value()) {
        if (!input.gambling_chance || !input.gambling_minimum || !input.gambling_maximum || !input.gambling_interval)
            return fail("invalid gambling parameters");
        std::uint32_t frames{};
        if (input.gambling_interval->raw() > 0) {
            const auto raw = input.gambling_interval->raw();
            if (raw > std::int64_t{32767} * sim::math::Fixed::scale / gc::galactic_frames_per_second) return fail();
            frames = static_cast<std::uint32_t>((raw * gc::galactic_frames_per_second + sim::math::Fixed::scale / 2) / sim::math::Fixed::scale);
        }
        result.gambling = gc::GamblingIncomeAbility{*input.gambling_chance, *input.gambling_minimum, *input.gambling_maximum, frames};
    }
    // WGEP-163: data-driven; an authored-true halt without a duration registers a zero-length
    // halt (unqualified default, never an invented value). The type table turns an authored zero or
    // negative duration into ten seconds (LSA-27), so a negative one is no authored value and refuses.
    if (input.credit_halt && *input.credit_halt) {
        const auto seconds = input.credit_halt_seconds.value_or(sim::math::Fixed{});
        if (seconds.raw() < 0) return fail();
        result.credit_halt = gc::CreditHaltAbility{seconds};
    }
    for (std::size_t ability_index = 0; ability_index < input.reductions.size(); ++ability_index) {
        const auto& ability = input.reductions[ability_index];
        // WGEP-93: enabled reduction abilities apply during object
        // initialization; disabled profiles have no effect.
        if (!ability.initially_enabled) return fail();
        if (!*ability.initially_enabled) continue;
        // WGEP-180: validation forces every other known activation style to galactic automatic.
        if (!known_activation_style(ability.activation_style)) return fail();
        // LSA-24: a signed 32-bit key; a negative one is a category of its own. The income rows keep its bits.
        const bool category_valid = ability.category && *ability.category >= std::numeric_limits<std::int32_t>::min()
            && *ability.category <= std::numeric_limits<std::int32_t>::max();
        // A forced ability with a malformed value stays without effect, so a mod campaign that authors one still loads.
        if (!automatic_activation_style(ability.activation_style) && (!category_valid || !ability.reduction || !ability.galaxy_wide)) continue;
        if (!category_valid)
            return fail("invalid Stacking_Category");
        if (!ability.reduction) return fail(ability.price ? "invalid Price_Reduction_Percentage" : "invalid Time_Reduction_Percentage");
        if (!ability.galaxy_wide) return fail("invalid Galaxy_Wide");
        // WGEP-180: a price percentage of 1 or more is replaced by 1. What a time percentage of 1 or more becomes is open
        // (WGEP-180, U-15), so it stays as authored.
        const auto reduction = ability.price ? std::min(*ability.reduction, sim::math::Fixed::from_raw(sim::math::Fixed::scale)) : *ability.reduction;
        // Adds one target; false when a priced target has no identity.
        const auto affect = [&](const units::GalacticType& type, const auto& binding) {
            if (ability.price && (!type.build_cost_credits || type.build_cost_credits->raw() <= 0)) return true;
            const EconomicTypeBinding* at = binding();
            if (!at || !at->type) return false;
            result.reductions.push_back({at->type, static_cast<std::uint32_t>(*ability.category), reduction, ability.price, *ability.galaxy_wide, source_owner});
            return true;
        };
        // The category part of the selection does not depend on the faction: it is computed once per ability and
        // shared by every player's call; only the affiliation test is made here.
        const bool planet_source = same(input.object_class, "Planet");
        for (auto& target : shared.category_targets(input, ability_index)) {
            if (!planet_source && !economic_contains(target.type->affiliation, faction)) continue;
            if (!affect(*target.type, [&] {
                    if (!target.looked_up) { target.bound = shared.binding(target.type->name); target.looked_up = true; }
                    return target.bound;
                })) return fail("missing identity for target " + target.type->name);
        }
        // Explicit entries bypass category/exclusion/affiliation checks.
        for (const auto& name : ability.included_types) {
            // CGS-21: unresolved explicit references contribute no target; the
            // remaining entries and abilities still apply.
            if (const auto* type = shared.target(name); type && !affect(*type, [&] { return shared.binding(type->name); }))
                return fail("missing identity for target " + type->name);
        }
    }
    const auto key = [](const auto& row) { return std::tuple{row.type, row.price, row.category, row.galaxy_wide, row.source_owner}; };
    std::sort(result.reductions.begin(), result.reductions.end(), [&](const auto& a, const auto& b) { return key(a) < key(b); });
    std::vector<gc::EconomicReduction> reductions;
    for (const auto& row : result.reductions) {
        if (!reductions.empty() && key(reductions.back()) == key(row))
            reductions.back().reduction = std::max(reductions.back().reduction, row.reduction);
        else reductions.push_back(row);
    }
    result.reductions = std::move(reductions);
    return core::Result<gc::EconomicType>::success(std::move(result));
}
static std::string census_key(std::string text) {
    for (auto& c : text) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return text;
}
core::Result<CensusIdentities> census_identities(const std::span<const FleetTypeBinding> bindings) {
    CensusIdentities identities;
    for (const auto& binding : bindings) {
        if (!binding.id || !identities.emplace(census_key(binding.original_type), binding.id).second) {
            core::Diagnostic d; d.code = std::string(gc::diagnostic_codes::invalid_setup); d.severity = core::Severity::error;
            d.message = "census requires unique nonzero original-type bindings";
            return core::Result<CensusIdentities>::failure(std::move(d));
        }
    }
    return core::Result<CensusIdentities>::success(std::move(identities));
}
core::Result<gc::CensusType> prepare_census_type(const units::GalacticType& type, gc::TypeId id,
    std::span<const FleetTypeBinding> bindings, core::LoadNoteBuffer* notes) {
    auto identities = census_identities(bindings);
    if (!identities) return core::Result<gc::CensusType>::failure(identities.error());
    return prepare_bound_census_type(type, id, identities.value(), notes);
}
core::Result<gc::CensusType> prepare_bound_census_type(const units::GalacticType& type, gc::TypeId id,
    const CensusIdentities& identities, core::LoadNoteBuffer* notes) {
    // WGEP-69: the table resolves variant inheritance; GC ignores tactical overrides.
    const auto authored_population = sim::math::Fixed::from_integer(type.population_value.value_or(sim::math::Fixed{}).trunc_to_integer()).value();
    const auto population = sim::math::Fixed::from_raw(std::clamp(authored_population.raw(), std::int64_t{0}, std::int64_t{1} << 40));
    const auto authored_capacity = type.additional_population_capacity.value_or(0);
    const auto additional_capacity = std::clamp(authored_capacity, static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::min()),
        static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::max()));
    if (population != authored_population) campaign_type_note(notes, "EAWR-LOAD-1010", type, "Population_Value",
        std::to_string(authored_population.trunc_to_integer()), std::to_string(population.trunc_to_integer()));
    if (additional_capacity != authored_capacity) campaign_type_note(notes, "EAWR-LOAD-1010", type, "Additional_Population_Capacity",
        std::to_string(authored_capacity), std::to_string(additional_capacity));
    if (id == 0) {
        core::Diagnostic d; d.code = std::string(gc::diagnostic_codes::invalid_setup); d.severity = core::Severity::error;
        d.logical_path = type.file;
        d.message = "census " + type.name + ": rejected Population_Value=" + std::to_string(population.trunc_to_integer())
            + ", Additional_Population_Capacity=" + std::to_string(additional_capacity) + ", type id=" + std::to_string(id);
        return core::Result<gc::CensusType>::failure(std::move(d));
    }
    gc::CensusType result{id, population, additional_capacity};
    const auto behaves = [&](std::string_view name) {
        return std::find(type.behavior.begin(), type.behavior.end(), name) != type.behavior.end();
    };
    // WGP-191: resolved galactic type metric, without tactical team-size scaling.
    result.history = gc::HistoryType{type.ai_combat_power.value_or(sim::math::Fixed{}),
        behaves("FLEET") || behaves("SQUADRON"), behaves("TRANSPORT"), behaves("SQUADRON") || behaves("DUMMY_SPACE_FIGHTER_SQUADRON")};
    const auto& normalized = census_key;
    // GHUD-S93: retain permission on every bound type, including transports and cargo.
    const auto sale = normalized(type.sellable);
    if (!sale.empty() && sale != "SELLABLE_DEFAULT" && sale != "SELLABLE_ALWAYS" && sale != "SELLABLE_NEVER") {
        core::Diagnostic d; d.code = std::string(gc::diagnostic_codes::invalid_setup);
        d.message = "unknown authored sale policy";
        return core::Result<gc::CensusType>::failure(std::move(d));
    }
    result.sale_policy = sale == "SELLABLE_ALWAYS" ? 1 : sale == "SELLABLE_NEVER" ? 2 : 0;
    result.named_hero = type.named_hero.value_or(false);
    result.superweapon = std::any_of(type.category_mask.begin(), type.category_mask.end(),
        [&](const auto& category) { return normalized(category) == "SUPER"; });
    result.authored_price = type.build_cost_credits.value_or(sim::math::Fixed{});
    auto names = type.company_units;
    if (!type.company_transport.empty()) names.push_back(type.company_transport);
    names.insert(names.end(), type.squadron_units.begin(), type.squadron_units.end());
    for (const auto& name : names) {
        const auto at = identities.find(normalized(name));
        if (at == identities.end()) {
            campaign_type_note(notes, "EAWR-LOAD-1012", type, "Composite_Members", name,
                "unbound member omitted", "unknown", core::LoadCategory::unknown_degrade, core::LoadAction::skipped_object);
            continue;
        }
        result.members.push_back(at->second);
    }
    std::sort(result.members.begin(), result.members.end());
    result.members.erase(std::unique(result.members.begin(), result.members.end()), result.members.end());
    result.company = std::find(type.behavior.begin(), type.behavior.end(), "DUMMY_GROUND_COMPANY") != type.behavior.end();
    if (result.company) {
        const auto at = identities.find(normalized(type.company_transport));
        if (at == identities.end()) { // CGS-31: no members is still a company
            campaign_type_note(notes, "EAWR-LOAD-1012", type, "Company_Transport", type.company_transport,
                "invalid company omitted from creation", "unknown", core::LoadCategory::unknown_degrade, core::LoadAction::skipped_object);
            result.company = false;
            return core::Result<gc::CensusType>::success(std::move(result));
        }
        result.transport = at->second;
    }
    return core::Result<gc::CensusType>::success(std::move(result));
}
core::Result<gc::CensusType> prepare_census_planet(const data::galactic::Planet& planet, gc::TypeId id,
    std::optional<sim::math::Fixed> combat_power, core::LoadNoteBuffer* notes) {
    units::GalacticType original;
    original.name = planet.name; original.file = planet.file;
    const auto authored_population = planet.population_value.value_or(0);
    const auto effective_population = std::clamp(authored_population, std::int64_t{0},
        (std::int64_t{1} << 40) / sim::math::Fixed::scale);
    if (authored_population != effective_population) campaign_type_note(notes, "EAWR-LOAD-1010", planet,
        "Population_Value", std::to_string(authored_population), std::to_string(effective_population));
    auto population = sim::math::Fixed::from_integer(effective_population);
    if (!population) return core::Result<gc::CensusType>::failure(population.error());
    original.population_value = population.value();
    original.additional_population_capacity = planet.additional_population_capacity;
    auto result = prepare_census_type(original, id, {}, notes);
    if (result) {
        if (combat_power) result.value().history->power = *combat_power;
        else result.value().history.reset();
    }
    return result;
}
gc::CensusPlayer prepare_census_player(const data::galactic::Faction& faction, gc::PlayerId id,
    std::vector<gc::PlanetId> unusable_planets) {
    return {id, faction.base_population_capacity.value_or(0), faction.ai_uses_galactic_pop_cap.value_or(false), std::move(unusable_planets)};
}
std::optional<sim::math::Fixed> production_seconds(const units::GalacticType& type, const ProductionPreparation& inputs) {
    using sim::math::Fixed;
    if (inputs.tutorial) return Fixed::from_integer(5).value(); // WGEP-32: hardcoded tutorial duration
    auto seconds = type.build_time_seconds.value_or(Fixed{});
    for (auto factor : {*inputs.time_multiplier, *inputs.base_tech_multiplier, *inputs.ai_time_multiplier, *inputs.corruption_time_multiplier})
        seconds = gc::production_product(seconds, factor);
    const auto factories = Fixed::from_integer(*inputs.factory_count);
    if (!factories || !sim::math::try_divide(seconds, factories.value(), seconds)) return std::nullopt;
    return seconds;
}
core::Result<gc::ProductionOffer> prepare_production_offer(const units::GalacticType& type,
    gc::ProductionOffer admission, const ProductionPreparation& inputs, core::LoadNoteBuffer* notes) {
    using sim::math::Fixed;
    constexpr std::int64_t max_retail_base_level = 5; // LSA-09: base levels 0..5; unusual authored values remain accepted.
    const auto fail = [&](const char* why) {
        core::Diagnostic d; d.code = std::string(gc::diagnostic_codes::invalid_setup);
        d.severity = core::Severity::error; d.message = "production offer requires sourced price/time and complete modifier inputs: " + type.name + " (" + why + ")";
        return core::Result<gc::ProductionOffer>::failure(std::move(d));
    };
    if (!inputs.price_multiplier
        || !inputs.corruption_price_multiplier || !inputs.tech_purchase_multiplier || !inputs.time_multiplier
        || !inputs.base_tech_multiplier || !inputs.ai_time_multiplier || !inputs.corruption_time_multiplier
        || !inputs.factory_count || *inputs.factory_count < 1) return fail("modifier inputs");
    // WGEP-42: authoring supplies an unsigned target, not an increment/flag.
    if (type.build_advances_tech_level) {
        const auto authored = *type.build_advances_tech_level;
        const auto target = authored < 0
            ? static_cast<std::int64_t>(static_cast<std::uint32_t>(std::clamp(authored,
                static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::min()), std::int64_t{-1})))
            : std::min(authored, static_cast<std::int64_t>(std::numeric_limits<std::uint32_t>::max()));
        if (target != authored) campaign_type_note(notes, "EAWR-LOAD-1000", type, "Build_Advances_Tech_Level",
            std::to_string(authored), std::to_string(target), "LSA-08 / WGEP-42: unsigned target parser bits",
            core::LoadCategory::retail_accepts, core::LoadAction::accepted);
        if (target > 0) { admission.kind = gc::ProductionKind::technology; admission.target_tech = target; }
    }
    // WGEP-92: defaults apply at consumption, never to hashed authored facts.
    auto price = type.build_cost_credits.value_or(Fixed{});
    admission.authored_price = price; // GHUD-S57: the card's price colour compares against this, not the scaled price
    // GHUD-S84: explicit Sellable_Always permits default-excluded types.
    const auto& sale = type.sellable;
    const bool always = economic_same(sale, "sellable_always"), never = economic_same(sale, "sellable_never");
    if (!sale.empty() && !always && !never && !economic_same(sale, "sellable_default")) return fail("sale policy");
    const bool superweapon = economic_contains(type.category_mask, "super");
    admission.sellable = always || (!never
        && !type.named_hero.value_or(false) && !superweapon);
    for (auto factor : {*inputs.price_multiplier, *inputs.corruption_price_multiplier,
            admission.kind == gc::ProductionKind::technology ? *inputs.tech_purchase_multiplier : Fixed::from_raw(Fixed::scale)}) {
        price = gc::production_product(price, factor);
    }
    // WGEP-30: positive sub-credit prices become one; half ties go away from zero.
    admission.price = gc::production_price(price);
    const auto seconds = production_seconds(type, inputs);
    if (!seconds) return fail("factory division");
    admission.seconds = *seconds;
    const auto level = [&](std::int64_t value, std::string_view tag, bool unusual) {
        const auto effective = std::clamp(value, static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::min()),
            static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::max()));
        if (effective != value || unusual) campaign_type_note(notes, "EAWR-LOAD-1001", type, tag,
            std::to_string(value), std::to_string(effective), "LSA-09: parsed levels reach availability comparison",
            core::LoadCategory::retail_accepts, core::LoadAction::accepted);
        return effective;
    };
    if (type.tech_level) admission.tech = level(*type.tech_level, "Tech_Level", *type.tech_level < 0);
    // WGEP-69: GC population is the original type's integer, never a tactical override.
    admission.population = sim::math::Fixed::from_integer(type.population_value.value_or(sim::math::Fixed{}).trunc_to_integer()).value();
    const auto authored_population = admission.population;
    admission.population = Fixed::from_raw(std::clamp(admission.population.raw(), std::int64_t{0}, std::int64_t{1} << 40));
    if (admission.population != authored_population) campaign_type_note(notes, "EAWR-LOAD-1010", type, "Population_Value",
        std::to_string(authored_population.trunc_to_integer()), std::to_string(admission.population.trunc_to_integer()));
    if (type.required_ground_base_level) admission.required_ground_level = level(*type.required_ground_base_level, "Required_Ground_Base_Level", *type.required_ground_base_level < 0 || *type.required_ground_base_level > max_retail_base_level);
    if (type.required_star_base_level) admission.required_space_level = level(*type.required_star_base_level, "Required_Star_Base_Level", *type.required_star_base_level < 0 || *type.required_star_base_level > max_retail_base_level);
    if (type.base_level) admission.base_level = level(*type.base_level, "Base_Level", *type.base_level < 0 || *type.base_level > max_retail_base_level);
    if (type.build_limit_current_per_player) admission.current_limit = *type.build_limit_current_per_player;
    if (type.build_limit_lifetime_per_player) admission.lifetime_limit = *type.build_limit_lifetime_per_player;
    if (type.build_initially_locked) admission.initially_locked = *type.build_initially_locked;
    if (type.build_requires_initial_placement) admission.requires_initial_placement = *type.build_requires_initial_placement;
    return core::Result<gc::ProductionOffer>::success(std::move(admission));
}
namespace {
std::string key(std::string_view text) {
    std::string result(text);
    for (auto& c : result) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return result;
}
template <typename T> core::Result<T> invalid(std::string message, std::string_view file = {}) {
    core::Diagnostic d;
    d.code = std::string(gc::diagnostic_codes::invalid_setup);
    d.severity = core::Severity::error;
    d.logical_path = std::string(file);
    d.message = "campaign setup: " + std::move(message);
    return core::Result<T>::failure(std::move(d));
}
class Identity {
public:
    void integer(std::uint64_t n) {
        for (unsigned shift = 0; shift < 64; shift += 8) bytes.push_back(static_cast<std::uint8_t>(n >> shift));
    }
    void text(std::string_view s) { integer(s.size()); bytes.insert(bytes.end(), s.begin(), s.end()); }
    std::vector<std::uint8_t> bytes;
};
std::int64_t authored_number(std::span<const data::galactic::FactionNumber> rows,
    std::string_view faction, std::int64_t absent) {
    const auto found = std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return key(row.faction) == key(faction); });
    return found == rows.end() ? absent : found->value;
}
bool source_integer(std::int64_t value) {
    return value >= std::numeric_limits<std::int32_t>::min() && value <= std::numeric_limits<std::int32_t>::max();
}
core::Result<sim::EntityId> placement_frontier(const StartingForcePlacement& placed, const sim::EntityId first_free,
    const StartingForceRequest& request, gc::GalacticSetup& setup, const CampaignSetupPlan& plan) {
    std::set<sim::EntityId> ids;
    const auto resolve_type = [&](gc::TypeId type) -> core::Result<void> {
        auto& traits = setup.fleet_control->types;
        const auto position = std::lower_bound(traits.begin(), traits.end(), type,
            [](const auto& row, gc::TypeId id) { return row.type < id; });
        if (position != traits.end() && position->type == type) return core::Result<void>::success();
        auto resolved = plan.resolve_fleet_type(type);
        if (!resolved) return core::Result<void>::failure(resolved.error());
        traits.insert(position, resolved.value());
        return core::Result<void>::success();
    };
    const auto claim = [&](sim::EntityId id) {
        return id >= first_free && id < placed.next_id && ids.insert(id).second;
    };
    for (const auto& fleet : placed.fleets) {
        if (!claim(fleet.id) || fleet.owner != request.owner || fleet.orbit != request.planet || fleet.members.empty())
            return invalid<sim::EntityId>("placement provider returned an invalid fleet for " + request.original_type);
        for (const auto& member : fleet.members) {
            if (!claim(member.id)) return invalid<sim::EntityId>("placement provider returned an invalid member for " + request.original_type);
            if (auto resolved = resolve_type(member.type); !resolved) return core::Result<sim::EntityId>::failure(resolved.error());
        }
    }
    for (const auto& unit : placed.detached_units) {
        if (!claim(unit.member.id) || unit.owner != request.owner || unit.planet != request.planet)
            return invalid<sim::EntityId>("placement provider returned an invalid detached unit for " + request.original_type);
        if (auto resolved = resolve_type(unit.member.type); !resolved) return core::Result<sim::EntityId>::failure(resolved.error());
    }
    for (const auto& unit : placed.landed) {
        if (!claim(unit.id) || unit.owner != request.owner)
            return invalid<sim::EntityId>("placement provider returned an invalid landed force");
        if (auto resolved = resolve_type(unit.type); !resolved) return core::Result<sim::EntityId>::failure(resolved.error());
    }
    for (const auto& object : placed.structures) {
        if (!claim(object.id) || object.owner != request.owner || object.kind != gc::ProductionKind::structure)
            return invalid<sim::EntityId>("placement provider returned an invalid structure");
        if (!plan.original_type(object.type)) return invalid<sim::EntityId>("placement provider returned an unbound structure type");
    }
    // CGS-10: a base that a structure brought cleared it again; its identity stays used.
    for (const auto id : placed.cleared_structures)
        if (!claim(id)) return invalid<sim::EntityId>("placement provider returned an invalid cleared structure");
    for (const auto& contents : placed.contents) for (const auto& child : contents.children) {
        if (!claim(child.id)) return invalid<sim::EntityId>("placement provider duplicated a nested member");
        if (auto resolved = resolve_type(child.type); !resolved) return core::Result<sim::EntityId>::failure(resolved.error());
    }
    std::set<sim::EntityId> original_ids;
    for (const auto& original : placed.originals) {
        if (!ids.contains(original.id) || !original_ids.insert(original.id).second
            || original.owner != request.owner || original.planet != request.planet || original.dead || original.delete_pending)
            return invalid<sim::EntityId>("placement provider returned invalid original-type metadata");
        if (!plan.original_type(original.original_type))
            return invalid<sim::EntityId>("placement provider returned unbound original metadata");
    }
    if (placed.next_id < first_free || placed.next_id == std::numeric_limits<sim::EntityId>::max()
        || placed.next_id - first_free != ids.size() || placed.created != !ids.empty())
        return invalid<sim::EntityId>("placement provider must account for every allocated identity and live creation");
    return core::Result<sim::EntityId>::success(placed.next_id);
}
} // namespace

const units::GalacticType* CampaignSetupPlan::original_type(gc::TypeId type) const noexcept {
    const auto binding = std::lower_bound(type_bindings_.begin(), type_bindings_.end(), type,
        [](const auto& row, gc::TypeId id) { return row.id < id; });
    return binding == type_bindings_.end() || binding->id != type ? nullptr : bound_types_.find(binding->original_type);
}
core::Result<gc::FleetTypeTraits> CampaignSetupPlan::resolve_fleet_type(gc::TypeId type) const {
    const auto binding = std::lower_bound(type_bindings_.begin(), type_bindings_.end(), type,
        [](const auto& row, gc::TypeId id) { return row.id < id; });
    if (binding == type_bindings_.end() || binding->id != type)
        return invalid<gc::FleetTypeTraits>("placement provider returned an unbound type identity " + std::to_string(type));
    auto traits = build_fleet_type_traits(bound_types_, std::span(&*binding, 1));
    if (!traits) return core::Result<gc::FleetTypeTraits>::failure(traits.error());
    return core::Result<gc::FleetTypeTraits>::success(traits.value().front());
}

namespace {

core::Result<void> plan_fiscal_setup(const data::galactic::GalacticData& data, const CampaignSetupOptions& options, const auto* campaign,
    auto& model, auto& fiscal_setup, core::LoadNoteBuffer& notes) {
    const auto* cap = data.constant("Credit_Cap_Per_Planet");
    // #10518: an omitted constant keeps the code default, here and below.
    if (cap && !cap->number) return invalid<void>("non-numeric Credit_Cap_Per_Planet", campaign->file);
    const auto credit_cap = cap ? *cap->number : sim::math::Fixed::from_raw(5000 * sim::math::Fixed::scale);
    fiscal_setup = gc::FiscalSetup{credit_cap, *options.fiscal_players, {}};
    // WGEP-05: current, intact planet basic income. Destroyed/blocked state,
    // alignment, politics, trade and structure modifiers are separate seams.
    for (const auto& planet : model.value().planets) {
        const auto named = std::find_if(model.value().names.begin(), model.value().names.end(),
            [&](const auto& row) { return row.id == planet.id; });
        const auto* source = data.planet(named->name);
        if (!source) return invalid<void>("missing planet type " + named->name, campaign->file);
        // WGEP-05: an omitted Planet_Credit_Value keeps the type's constructor default, 0.
        fiscal_setup->planets.push_back({planet.id, source->planet_credit_value.value_or(sim::math::Fixed{})});
    }
    // Old/synthetic data without the new constant group keeps the legacy slice.
    const auto* maximum_bonus = data.constant("MaxCreditIncomeAlignmentBonus");
    const auto* maximum_penalty = data.constant("MaxCreditIncomeAlignmentPenalty");
    const auto* curve = data.constant("Political_Income_Curve");
    if (maximum_bonus || maximum_penalty || curve) {
        // WGEP-07/63: each omitted constant keeps the code default on its own: zero maxima, a curve with no points.
        if ((maximum_bonus && !maximum_bonus->number) || (maximum_penalty && !maximum_penalty->number))
            return invalid<void>("non-numeric WGEP-07 alignment income constant", campaign->file);
        auto points = gc::parse_income_curve(curve ? std::string_view{curve->text} : std::string_view{}, true);
        if (!points) return core::Result<void>::failure(points.error());
        if (std::adjacent_find(points.value().begin(), points.value().end(),
            [](const auto& a, const auto& b) { return a.x == b.x; }) != points.value().end()) {
            campaign_load_note(&notes, "EAWR-LOAD-1238", nullptr, "GameConstants", "Political_Income_Curve",
                "stable authored-order ties (project fallback)", "tie order unverified (WGEP-63/U-03)",
                core::LoadCategory::unknown_degrade, core::LoadAction::accepted);
        }
        auto& rules = fiscal_setup->contributions.emplace();
        if (maximum_bonus) rules.maximum_alignment_bonus = *maximum_bonus->number;
        if (maximum_penalty) rules.maximum_alignment_penalty = *maximum_penalty->number;
        rules.political_curve = std::move(points.value());
        const auto alignment = [](std::string_view name) -> std::optional<gc::IncomeAlignment> {
            if (key(name) == "NEUTRAL") return gc::IncomeAlignment::neutral;
            if (key(name) == "LIGHT") return gc::IncomeAlignment::light;
            if (key(name) == "DARK") return gc::IncomeAlignment::dark;
            return std::nullopt;
        };
        for (const auto& player : options.players) {
            const auto value = alignment(data.faction(player.faction)->force_alignment);
            if (!value) return invalid<void>("invalid or absent Force_Alignment", campaign->file);
            rules.factions.push_back({player.player.player_id, *value});
        }
        for (const auto& planet : model.value().planets) {
            const auto named = std::find_if(model.value().names.begin(), model.value().names.end(),
                [&](const auto& row) { return row.id == planet.id; });
            const auto* source = data.planet(named->name);
            // CGS-16: a planet type that authors no alignment keeps the type default (invalid alignment, strength 0);
            // the data owns the refusal only for an authored name that is not Light/Neutral/Dark.
            const auto value = source->force_alignment.empty() ? std::optional{gc::IncomeAlignment::invalid} : alignment(source->force_alignment);
            if (!value) return invalid<void>("unknown planet alignment name", source->file);
            rules.planets.push_back({planet.id, *value, source->force_strength.value_or(sim::math::Fixed{})});
        }
        for (const auto& route : model.value().routes) {
            const auto named = std::find_if(model.value().names.begin(), model.value().names.end(),
                [&](const auto& row) { return row.id == route.id; });
            const auto* source = data.trade_route(named->name);
            if (!source || !source->credit_gain_factor) return invalid<void>("missing Credit_Gain_Factor", campaign->file);
            rules.routes.push_back({route.id, *source->credit_gain_factor});
        }
    }
    return core::Result<void>::success();
}

core::Result<void> plan_location_requests(const auto* campaign, gc::PlayerId neutral, auto& planets,
    auto& galaxy_setup, auto& locations) {
    std::set<std::string> authored;
    for (const auto& name : campaign->locations) {
        const auto id = planets.find(*authored.insert(key(name)).first);
        CampaignLocation location{name, neutral, std::nullopt};
        if (id != planets.end()) location.planet = *std::find_if(galaxy_setup.planets.begin(), galaxy_setup.planets.end(),
            [&](const auto& row) { return row.id == id->second; });
        locations.push_back(std::move(location));
    }
    if (campaign->locations.empty() || std::any_of(campaign->planets.begin(), campaign->planets.end(), [&](const auto& name) {
            return !authored.contains(key(name));
        })) return invalid<void>("planet list is not a subset of authored Locations", campaign->file);
    return core::Result<void>::success();
}

// CGS-05: a record naming a type that resolves to no object is reported and skipped; the campaign still starts.
void unknown_record_type(const auto* campaign, auto& diagnostics, const std::string_view tag, const std::string& location,
    const std::string& type) {
    core::Diagnostic diagnostic;
    diagnostic.code = "campaign_unknown_" + std::string(tag) + "_type";
    diagnostic.severity = core::Severity::warning;
    diagnostic.logical_path = campaign->file;
    diagnostic.message = campaign->name + ": " + std::string(tag) + " at " + location + " names unknown type " + type
        + "; the record is skipped (CGS-05)";
    diagnostics.push_back(std::move(diagnostic));
}

core::Result<void> plan_starting_placements(const auto* campaign, const CampaignSetupOptions& options, const units::GalacticTypeTable& types,
    auto& locations, auto& original_types, auto& type_ids, auto& players, auto& referenced_types,
    auto& placement_plan, auto& force_plan, auto& diagnostics) {
    // WGS-70: per matching planet, special placements precede stored force traversal. Missing
    // or inactive owners are skipped before consulting the placement provider.
    for (const auto& location : locations) {
        if (!location.planet) continue;
        std::set<gc::TypeId> marked;
        for (const auto& record : campaign->special_case_production) {
            if (key(record.location) != key(location.original_type)) continue;
            const auto original = original_types.find(key(record.type));
            if (original == original_types.end()) {
                unknown_record_type(campaign, diagnostics, "Special_Case_Production", record.location, record.type);
                continue;
            }
            const auto* type = original->second;
            const auto id = type_ids.find(key(record.type));
            if (id == type_ids.end()) return invalid<void>("missing original identity for " + record.type, campaign->file);
            referenced_types.insert(id->second);
            // WGS-72: use the inherited/authored value before the shared false default.
            if (!type->build_requires_initial_placement.value_or(false)) continue;
            if (marked.insert(id->second).second) placement_plan.push_back({location.planet->id, id->second});
        }
        for (const auto& record : campaign->starting_forces) {
            if (key(record.location) != key(location.original_type)) continue;
            const auto owner = players.find(key(record.faction));
            if (owner == players.end() || !owner->second->active) continue;
            const auto id = type_ids.find(key(record.type));
            if (id == type_ids.end()) {
                // Debug build: the placement pass skips a record whose unit type did not resolve at load.
                unknown_record_type(campaign, diagnostics, "Starting_Forces", record.location, record.type);
                continue;
            }
            // CGS-09: creation dispatches on the dummy behaviours; any other type is "unknown", returns null and the
            // pass goes on with the next record.
            const auto& behavior = original_types.find(key(record.type))->second->behavior;
            if (!campaign_behavior_creates(behavior)) {
                unknown_record_type(campaign, diagnostics, "Starting_Forces", record.location, record.type + " (no creation behaviour, CGS-09)");
                continue;
            }
            if (!campaign_type_creatable(types, record.type)) {
                // CGS-08: the placement pass would create a composite with a null transport or member.
                unknown_record_type(campaign, diagnostics, "Starting_Forces", record.location, record.type + " (a composite member does not resolve)");
                continue;
            }
            referenced_types.insert(id->second);
            const auto player = owner->second->player.player_id;
            const bool human = std::any_of(options.seats.begin(), options.seats.end(), [=](const auto& seat) {
                return seat.player == player && seat.kind == gc::SeatKind::human;
            });
            force_plan.push_back({location.planet->id, player, id->second, record.type, human,
                sim::math::Fixed::from_raw(sim::math::Fixed::scale)});
        }
    }
    return core::Result<void>::success();
}

void plan_home_locations(const auto* campaign, const CampaignSetupOptions& options, auto& planets, auto& homes) {
    for (const auto& binding : options.players) {
        CampaignHome home{binding.player.player_id, {}, std::nullopt};
        const auto record = std::find_if(campaign->home_locations.begin(), campaign->home_locations.end(),
            [&](const auto& row) { return key(row.faction) == key(binding.faction); });
        if (record != campaign->home_locations.end()) {
            home.original_type = record->name;
            if (const auto planet = planets.find(key(record->name)); planet != planets.end()) home.planet = planet->second;
        }
        homes.push_back(std::move(home));
    }
}

core::Result<void> plan_player_resources(const data::galactic::GalacticData& data, const auto* campaign, const CampaignSetupOptions& options,
    auto& homes, auto& type_ids, auto& referenced_types, auto& credits_plan,
    auto& tech_plan, auto& hero_plan) {
    for (std::size_t index = 0; index < options.players.size(); ++index) {
        const auto& binding = options.players[index];
        const auto* faction = data.faction(binding.faction);
        const auto amount = options.custom ? options.custom->credits : authored_number(campaign->starting_credits, binding.faction, 0);
        // WGS-74: the runtime custom-credit getter supplies a signed 32-bit integer.
        if (options.custom && !source_integer(amount))
            return invalid<void>("custom credits do not fit the source integer", campaign->file);
        auto credits = sim::math::Fixed::from_integer(amount);
        if (!credits) return invalid<void>("starting credits are outside the represented numeric range", campaign->file);
        credits_plan.push_back({binding.player.player_id, credits.value()});
        auto current = options.custom ? options.custom->starting_tech : authored_number(campaign->starting_tech_levels, binding.faction, 0);
        // WGS-73: max-tech getter's missing-record default is the code value 5.
        auto maximum = options.custom ? options.custom->maximum_tech : authored_number(campaign->max_tech_levels, binding.faction, 5);
        if (!source_integer(current) || !source_integer(maximum)) return invalid<void>("tech input does not fit the source integer", campaign->file);
        // WGS-76: the faction constructor initializes this adjustment to zero.
        if (options.custom && faction->displayed_tech_level_adjustment.value_or(0) != 0) {
            --current; --maximum; // WGS-13: subtract exactly one, regardless of adjustment magnitude/sign.
            if (!source_integer(current) || !source_integer(maximum)) return invalid<void>("custom tech adjustment exceeds the source integer", campaign->file);
        }
        tech_plan.push_back({binding.player.player_id, current, maximum});
        const auto& home = homes[index];
        if (options.resolved_rules_flavour() == CampaignRulesFlavour::multiplayer && (!options.custom || options.custom->allow_heroes) && home.planet) {
            for (const auto& original : faction->multiplayer_campaign_heroes) {
                const auto type = type_ids.find(key(original));
                if (type == type_ids.end()) return invalid<void>("missing original identity for multiplayer hero " + original, campaign->file);
                referenced_types.insert(type->second);
                hero_plan.push_back({binding.player.player_id, *home.planet, type->second, original});
            }
        }
    }
    return core::Result<void>::success();
}

void plan_fleet_traits(const CampaignSetupOptions& options, auto& referenced_types, auto& bound_types,
    auto& diagnostics, auto& galaxy_setup) {
    for (const auto& binding : options.types) {
        if (!referenced_types.contains(binding.id)) continue;
        auto traits = build_fleet_type_traits(bound_types, std::span(&binding, 1));
        if (!traits) {
            // Planning records placement intent without deciding fleet movement. An unresolved
            // trait is diagnosed and absent from the live table; placement_frontier refuses a
            // provider that tries to create a persistent member with that unresolved identity.
            auto diagnostic = traits.error();
            diagnostic.severity = core::Severity::warning;
            diagnostics.push_back(std::move(diagnostic));
        } else {
            galaxy_setup.fleet_control->types.push_back(traits.value().front());
        }
    }
}

core::Result<void> plan_victory_setup(const data::galactic::GalacticData& data, const auto* campaign, const CampaignSetupOptions& options,
    auto& original_types, auto& type_ids, auto& planets, auto& model,
    auto& bound_types, auto& galaxy_setup) {
    gc::VictoryAuthoring authoring;
    const auto parse_conditions = [&](const auto& names, auto& out) -> core::Result<void> {
        for (const auto& name : names) {
            const auto n = key(name);
            if (n == "GALACTIC_ALL_PLANETS_CONTROLLED") out.push_back(gc::VictoryKind::all_planets);
            else if (n == "GALACTIC_CONTROL_NAMED_PLANETS") out.push_back(gc::VictoryKind::named_planets);
            else if (n == "GALACTIC_CYCLES_ELAPSED") out.push_back(gc::VictoryKind::cycles);
            else if (n == "GALACTIC_SUPER_WEAPON_DESTRUCTION") out.push_back(gc::VictoryKind::destroy_superweapon);
            else if (n == "GALACTIC_OPPONENT_CONTROLS_NO_PLANETS") out.push_back(gc::VictoryKind::no_enemy_planets);
            else if (n == "GALACTIC_CREDITS_ACCRUED") out.push_back(gc::VictoryKind::credits);
            else if (n == "GALACTIC_PERCENTAGE_CONTROL") out.push_back(gc::VictoryKind::control_fraction);
            else if (n == "GALACTIC_CONQUER_ENEMY_HOMEWORLD_AND_LEADER") out.push_back(gc::VictoryKind::homeworld_and_leader);
            else if (n == "GALACTIC_SUPER_WEAPON_DESTROYS_LAST_ENEMY_PLANET") out.push_back(gc::VictoryKind::superweapon_last_planet);
            else if (n == "GALACTIC_SUPER_WEAPON_KILLS_ENEMY_LEADER") out.push_back(gc::VictoryKind::superweapon_kill_leader);
            else if (n == "GALACTIC_KILL_ENEMY_LEADER") out.push_back(gc::VictoryKind::kill_leader);
            else return invalid<void>("unsupported authored victory condition " + name, campaign->file);
        }
        return core::Result<void>::success();
    };
    if (auto parsed = parse_conditions(campaign->human_victory_conditions, authoring.human); !parsed)
        return core::Result<void>::failure(parsed.error());
    if (auto parsed = parse_conditions(campaign->ai_victory_conditions, authoring.ai); !parsed)
        return core::Result<void>::failure(parsed.error());
    const auto one = sim::math::Fixed::from_raw(sim::math::Fixed::scale);
    authoring.human_parameters = {campaign->human_victory_credit_target.value_or(0), campaign->human_victory_cycle_limit.value_or(0),
        campaign->human_victory_galactic_control.value_or(one), campaign->human_victory_faction_names,
        campaign->human_victory_leader_names, campaign->human_victory_planet_names};
    authoring.ai_parameters = {campaign->ai_victory_credit_target.value_or(0), campaign->ai_victory_cycle_limit.value_or(0),
        campaign->ai_victory_galactic_control.value_or(one), campaign->ai_victory_faction_names,
        campaign->ai_victory_leader_names, campaign->ai_victory_planet_names};
    gc::VictoryContext context;
    context.multiplayer = options.resolved_rules_flavour() == CampaignRulesFlavour::multiplayer;
    gc::PlayerId starting{};
    for (const auto& binding : options.players) {
        const auto* faction = data.faction(binding.faction);
        gc::VictoryPlayer p; p.player = binding.player.player_id; p.faction = faction->name;
        p.neutral = faction->is_neutral.value_or(false); p.playable = faction->is_playable.value_or(false);
        p.human = std::any_of(options.seats.begin(), options.seats.end(), [&](const auto& seat) { return seat.player == p.player && seat.kind == gc::SeatKind::human; });
        p.ai = std::any_of(options.seats.begin(), options.seats.end(), [&](const auto& seat) { return seat.player == p.player && seat.kind == gc::SeatKind::ai; });
        // WGS-08/WGS-20, WBF-35: single-player AI control comes from the campaign's AI_Player_Control rows. A playable faction
        // with no row has no controller, so it is neither human nor AI-controlled and gains no AI-owner exemption in
        // opponent-controls-no-planets. Multiplayer selects its AI from Basic_AI instead (GCMP-AI-01), so it keeps the seat kind.
        if (p.ai && !context.multiplayer)
            p.ai = std::any_of(campaign->ai_player_control.begin(), campaign->ai_player_control.end(),
                [&](const auto& row) { return key(row.faction) == key(faction->name); });
        if (key(binding.faction) == key(campaign->starting_active_player)) starting = p.player;
        for (const auto& other : options.players) if (key(other.faction) == key(faction->primary_enemy)) p.primary_enemy = other.player.player_id;
        p.planet_leader_unit = faction->faction_leader;
        if (const auto company = original_types.find(key(faction->faction_leader_company)); company != original_types.end()
            && !company->second->company_units.empty()) p.leader_unit = company->second->company_units.front();
        if (const auto t = type_ids.find(key(faction->faction_leader_company)); t != type_ids.end()) p.leader_company = t->second;
        if (const auto t = type_ids.find(key(p.leader_unit)); t != type_ids.end()) p.leader_unit_type = t->second;
        if (const auto t = type_ids.find(key(p.planet_leader_unit)); t != type_ids.end()) p.planet_leader_type = t->second;
        if (const auto home = planets.find(key(faction->home_planet)); home != planets.end()) p.home = home->second;
        context.players.push_back(std::move(p));
    }
    for (const auto& named : model.value().names) {
        const auto p = std::find_if(galaxy_setup.planets.begin(), galaxy_setup.planets.end(), [&](const auto& row) { return row.id == named.id; });
        if (p == galaxy_setup.planets.end()) continue;
        context.types.push_back({named.name, named.id});
        context.planets.push_back({named.id, named.id, p->owner, p->owner, p->owner, false});
    }
    // WGS-25: a valid original planet type with no active instances remains resolvable.
    gc::TypeId next_victory_type = model.value().next_id;
    std::set<std::string> listed;
    for (const auto& type : context.types) listed.insert(key(type.name));
    for (const auto& original : data.planets)
        if (listed.insert(key(original.name)).second)
            context.types.push_back({original.name, next_victory_type++});
    // Political relations and leader lifecycle remain owning-provider inputs, gathered live.
    for (const auto& p : context.players) context.relations.push_back({p.player, p.player, true});
    for (std::size_t i = 0; i < bound_types.types.size(); ++i)
        if (bound_types.types[i].superweapon_killer.value_or(false)) context.superweapon_killers.push_back(options.types[i].id);
    galaxy_setup.victory = gc::install_victory(authoring, context, starting);
    return core::Result<void>::success();
}

void seal_campaign_identity(const auto* campaign, const CampaignSetupOptions& options, auto& galaxy_setup) {
    // Coordinator-reserved identity domain. Explicit bindings and owner activity join the
    // selected definition/content, so two menus selecting different roots cannot alias.
    Identity identity;
    identity.text("eawr-campaign-setup-v2");
    identity.bytes.insert(identity.bytes.end(), galaxy_setup.content_identity.begin(), galaxy_setup.content_identity.end());
    identity.text(key(campaign->name));
    identity.integer(options.players.size());
    for (const auto& player : options.players) {
        identity.integer(player.player.player_id); identity.integer(player.player.faction_id);
        identity.integer(player.player.flags); identity.text(key(player.faction)); identity.integer(player.active ? 1 : 0);
    }
    identity.integer(options.types.size());
    for (const auto& type : options.types) { identity.integer(type.id); identity.text(key(type.original_type)); }
    identity.integer(options.mode == CampaignSetupMode::multiplayer ? 1 : 0);
    identity.integer(options.resolved_rules_flavour() == CampaignRulesFlavour::multiplayer ? 1 : 0);
    identity.integer(options.custom ? 1 : 0);
    if (options.custom) {
        identity.integer(static_cast<std::uint64_t>(options.custom->credits));
        identity.integer(static_cast<std::uint64_t>(options.custom->starting_tech));
        identity.integer(static_cast<std::uint64_t>(options.custom->maximum_tech));
        identity.integer(options.custom->allow_heroes ? 1 : 0);
        // Written only when chosen, so every setup from before the option keeps its identity.
        if (options.custom->auto_resolve != CampaignCustomOptions::auto_resolve_ask) {
            identity.text("auto-resolve"); identity.integer(options.custom->auto_resolve);
        }
    }
    if (options.seat_control) {
        // Seat control belongs to transport, independently of campaign rules.
        identity.text("seat-control");
        identity.integer(options.seat_control->teams.size());
        for (const auto& team : options.seat_control->teams) {
            identity.integer(team.side); identity.integer(team.lead.value); identity.integer(team.observer_ai ? 1 : 0);
        }
        identity.integer(options.seat_control->controllers.size());
        for (const auto& controller : options.seat_control->controllers) {
            identity.integer(controller.player); identity.integer(static_cast<std::uint64_t>(controller.kind));
            identity.integer(static_cast<std::uint64_t>(controller.dropout));
            identity.integer(controller.configuration.size());
            identity.bytes.insert(identity.bytes.end(), controller.configuration.begin(), controller.configuration.end());
        }
    }
    if (options.pause_policy) {
        // Appended only when chosen explicitly; the mode default is already part of the identity above.
        identity.text("pause-policy");
        identity.integer(static_cast<std::uint64_t>(options.pause_policy->fleet_management));
        identity.integer(static_cast<std::uint64_t>(options.pause_policy->surface_deploy));
        identity.integer(static_cast<std::uint64_t>(options.pause_policy->fleet_move));
    }
    galaxy_setup.campaign_identity = core::sha256(identity.bytes);
}

} // namespace

core::Result<CampaignSetupPlan> plan_campaign_setup(const data::galactic::GalacticData& data,
    const units::GalacticTypeTable& types, const std::string_view campaign_name, const CampaignSetupOptions& options) {
    const auto* authored_campaign = data.campaign(campaign_name);
    if (!authored_campaign) return invalid<CampaignSetupPlan>("unknown selected campaign " + std::string(campaign_name));
    auto owned_campaign = *authored_campaign;
    const auto* campaign = &owned_campaign;
    core::LoadNoteBuffer load_buffer;
    // PlanetGraph has a bounded dense work domain. Trim its source lists before
    // graph construction, not the live identities and dependent tables afterward.
    if (owned_campaign.planets.size() > campaign_max_planets) {
        setup_load_note(load_buffer, "EAWR-LOAD-1036", campaign->name, "Planets",
            std::to_string(owned_campaign.planets.size()), std::to_string(campaign_max_planets) + "; later locations and their forces omitted", core::LoadAction::skipped_placement);
        std::set<std::string> dropped;
        for (std::size_t i = campaign_max_planets; i < owned_campaign.planets.size(); ++i) dropped.insert(key(owned_campaign.planets[i]));
        owned_campaign.planets.resize(campaign_max_planets);
        for (const auto& name : owned_campaign.planets) dropped.erase(key(name));
        std::erase_if(owned_campaign.locations, [&](const auto& name) { return dropped.contains(key(name)); });
    }
    if (owned_campaign.trade_routes.size() > 500'000) {
        std::set<std::string> listed;
        for (const auto& name : owned_campaign.planets) listed.insert(key(name));
        std::set<std::pair<std::string, std::string>> pairs;
        const auto authored_count = owned_campaign.trade_routes.size();
        std::erase_if(owned_campaign.trade_routes, [&](const auto& name) {
            const auto* route = data.trade_route(name);
            if (!route) return false;
            auto a = key(route->point_a), b = key(route->point_b);
            if (!listed.contains(a) || !listed.contains(b) || a == b) return false;
            if (b < a) std::swap(a, b);
            if (pairs.contains({a, b})) return false;
            if (pairs.size() == 500'000) return true;
            pairs.emplace(std::move(a), std::move(b)); return false;
        });
        if (authored_count != owned_campaign.trade_routes.size()) setup_load_note(load_buffer, "EAWR-LOAD-1036", campaign->name, "Trade_Routes",
            std::to_string(authored_count), "first 500000 distinct live links; later links omitted", core::LoadAction::skipped_object);
    }
    if (options.mode != CampaignSetupMode::single_player && options.mode != CampaignSetupMode::multiplayer)
        return invalid<CampaignSetupPlan>("unknown galactic mode", campaign->file);
    if (options.resolved_rules_flavour() != CampaignRulesFlavour::single_player
        && options.resolved_rules_flavour() != CampaignRulesFlavour::multiplayer)
        return invalid<CampaignSetupPlan>("unknown campaign rules flavour", campaign->file);
    if (options.seat_control && options.mode != CampaignSetupMode::multiplayer)
        return invalid<CampaignSetupPlan>("seat control requires multiplayer mode", campaign->file);
    // WGS-75: campaign staging resets custom options on selection and exposes its
    // option dialog only for definitions that support it. Omission retains WGP-74's true default.
    if (options.custom && !campaign->supports_custom_settings.value_or(true))
        return invalid<CampaignSetupPlan>("selected definition does not admit custom campaign options", campaign->file);
    if (options.custom && options.custom->auto_resolve != CampaignCustomOptions::auto_resolve_ask
        && (options.custom->auto_resolve != CampaignCustomOptions::auto_resolve_always
            || options.mode != CampaignSetupMode::single_player
            || options.resolved_rules_flavour() != CampaignRulesFlavour::single_player))
        return invalid<CampaignSetupPlan>("unsupported auto-resolve option", campaign->file);
    if (const auto refusal = sim::galactic::auto_resolve_selection_refusal(options.auto_resolve_selection); !refusal.empty())
        return invalid<CampaignSetupPlan>(refusal, campaign->file);
    CampaignSetupPlan plan;
    plan.player_bindings_ = options.players;
    if (options.mode == CampaignSetupMode::single_player) plan.solo_reference_human_ = options.solo_reference_human;
    for (const auto& seat : options.seats) if (seat.active && seat.kind == gc::SeatKind::human)
        plan.human_observers_.push_back(seat.player);
    std::sort(plan.human_observers_.begin(), plan.human_observers_.end());
    plan.human_observers_.erase(std::unique(plan.human_observers_.begin(), plan.human_observers_.end()), plan.human_observers_.end());
    if (plan.human_observers_.empty() && plan.solo_reference_human_) plan.human_observers_.push_back(*plan.solo_reference_human_);
    plan.mode_ = options.mode;
    plan.rules_flavour_ = options.resolved_rules_flavour();
    plan.vote_timeout_seconds_ = options.vote_timeout_seconds;
    if (options.custom) plan.auto_resolve_ = options.custom->auto_resolve;
    // GOBS-01 / WGS-04: campaign definition construction defaults auto-reveal true.
    plan.observer_auto_reveal_ = campaign->planet_auto_reveal.value_or(true);
    if (const auto* delay = data.constant("Planet_Reveal_Delay_Time")) plan.observer_reveal_delay_ = delay->number;
    plan.campaign_name_ = campaign->name;
    plan.galaxy_.networked_transport = options.mode == CampaignSetupMode::multiplayer;
    plan.galaxy_.seed = options.forced_seed.value_or(options.seed);
    plan.galaxy_.seats = options.seats;
    plan.galaxy_.seat_control = options.seat_control;
    plan.galaxy_.debug_commands = options.debug_commands; // DC-7 #8374
    plan.galaxy_.pending_retreat_allowed = options.pending_retreat_allowed; // DEV-43
    plan.galaxy_.untagged_story_events = options.untagged_story_events; // WST-D1
    plan.galaxy_.space_fleet_grouping = options.space_fleet_grouping;
    plan.galaxy_.auto_resolve_always = options.auto_resolve_always; // WAR-01
    plan.galaxy_.auto_resolve_selection = options.auto_resolve_selection; // #3148
    plan.debug_spawn_types_ = options.debug_spawn_types;
    std::map<std::string, const CampaignPlayerBinding*> players;
    std::set<gc::FactionId> faction_ids;
    gc::PlayerId neutral{};
    for (const auto& binding : options.players) {
        const auto* faction = data.faction(binding.faction);
        if (!faction || binding.player.faction_id == 0 || !faction_ids.insert(binding.player.faction_id).second
            || !players.emplace(key(faction->name), &binding).second)
            return invalid<CampaignSetupPlan>("unknown or multiply bound faction " + binding.faction, campaign->file);
        // The first neutral binding is THE neutral (owner of unowned planets, root of the control state); a mod's further
        // neutral factions (free-mode team slots) are players too and own nothing (CGS-24).
        if (faction->is_neutral.value_or(false) && neutral == 0) {
            if (!binding.active) return invalid<CampaignSetupPlan>("root needs one active neutral player", campaign->file);
            neutral = binding.player.player_id;
        }
        plan.galaxy_.players.push_back(binding.player);
    }
    if (neutral == 0) return invalid<CampaignSetupPlan>("root needs one active neutral player", campaign->file);
    if (options.solo_reference_human && std::none_of(options.players.begin(), options.players.end(), [&](const auto& binding) {
            return binding.active && binding.player.player_id == *options.solo_reference_human;
        })) return invalid<CampaignSetupPlan>("local observer is not an active bound player", campaign->file);
    for (const auto& seat : options.seats) {
        const auto player = std::find_if(options.players.begin(), options.players.end(),
            [&](const auto& row) { return row.player.player_id == seat.player; });
        if (player == options.players.end() || (seat.active && !player->active))
            return invalid<CampaignSetupPlan>("active seat names an absent or inactive player", campaign->file);
    }
    // WGS-02/03: only a new root starts its allocator at one. Child construction never calls here.
    auto model = build_campaign_galaxy(data, types, *campaign, neutral, 1);
    if (!model) return core::Result<CampaignSetupPlan>::failure(model.error());
    plan.diagnostics_ = model.value().diagnostics;
    plan.galaxy_.planets = model.value().planets;
    plan.galaxy_.routes = model.value().routes;
    for (const auto& route : model.value().routes) {
        const auto named = std::find_if(model.value().names.begin(), model.value().names.end(),
            [&](const auto& row) { return row.id == route.id; });
        if (named == model.value().names.end()) return invalid<CampaignSetupPlan>("galaxy model has an unnamed route", campaign->file);
        plan.route_names_.push_back(named->name);
    }
    plan.galaxy_.content_identity = model.value().content_identity;
    plan.galaxy_.rules.maximum_fleet_movement_distance = model.value().maximum_movement_distance;
    plan.first_free_ = model.value().next_id;
    const auto* fiscal = data.constant("Fiscal_Cycle_Time_In_Secs");
    if (fiscal && !fiscal->number) return invalid<CampaignSetupPlan>("non-numeric Fiscal_Cycle_Time_In_Secs", campaign->file);
    auto frames = gc::fiscal_cycle_frames(fiscal ? *fiscal->number : sim::math::Fixed::from_raw(60 * sim::math::Fixed::scale));
    if (!frames) return core::Result<CampaignSetupPlan>::failure(frames.error());
    plan.galaxy_.rules.fiscal_cycle_frames = frames.value();
    plan.galaxy_.fleet_control.emplace();
    // WGM-07 deviation (owner default): single player and co-op manage their forces during a player pause;
    // a versus lobby, or a multiplayer setup that does not say, keeps retail's refusal.
    plan.galaxy_.fleet_control->pause = options.pause_policy ? *options.pause_policy
        : options.mode == CampaignSetupMode::single_player || (options.seat_control && options.seat_control->teams.size() <= 1)
            ? gc::PausePolicy::admit_all() : gc::PausePolicy{};
    std::map<std::string, const units::GalacticType*> original_types;
    for (const auto& type : types.types) original_types.emplace(key(type.name), &type);
    std::map<std::string, gc::TypeId> type_ids;
    gc::TypeId previous{};
    for (const auto& binding : options.types) {
        const auto original = original_types.find(key(binding.original_type));
        if (original == original_types.end() || binding.id <= previous
            || !type_ids.emplace(key(binding.original_type), binding.id).second)
            return invalid<CampaignSetupPlan>("unknown, unordered or multiply bound original type " + binding.original_type, campaign->file);
        previous = binding.id;
        plan.bound_types_.types.push_back(*original->second);
        // WGM-100: the loader has already resolved inheritance; only a chain omission
        // receives the shared true default. Keep explicit and inherited false values.
        auto& resolved = plan.bound_types_.types.back();
        if (!resolved.can_hyperspace_without_ability) resolved.can_hyperspace_without_ability = true;
    }
    plan.bound_types_.rebuild_name_index(); // original_type() looks types up by name for every binding
    plan.type_bindings_ = options.types;
    std::set<gc::TypeId> referenced_types;
    std::map<std::string, gc::PlanetId> planets;
    for (const auto& planet : model.value().planets) {
        const auto named = std::find_if(model.value().names.begin(), model.value().names.end(), [&](const auto& row) { return row.id == planet.id; });
        // WGS-184 qualifies route lookup only. Full setup duplicate Locations
        // continuation (including repeated force placement) remains unverified;
        // see campaign-setup.md before relaxing this binding boundary.
        if (named == model.value().names.end() || !planets.emplace(key(named->name), planet.id).second)
            return invalid<CampaignSetupPlan>("galaxy model has missing or duplicate planet names", campaign->file);
    }
    if (options.fiscal_players) {
        if (auto phase = plan_fiscal_setup(data, options, campaign, model, plan.fiscal_, load_buffer); !phase)
            return core::Result<CampaignSetupPlan>::failure(phase.error());
        normalize_campaign_fiscal(*plan.fiscal_, plan.galaxy_.planets.size(), load_buffer, campaign->name);
    }
    if (auto phase = plan_location_requests(campaign, neutral, planets, plan.galaxy_, plan.locations_); !phase)
        return core::Result<CampaignSetupPlan>::failure(phase.error());
    if (auto phase = plan_starting_placements(campaign, options, types, plan.locations_, original_types, type_ids, players, referenced_types, plan.initial_placements_, plan.forces_, plan.diagnostics_); !phase)
        return core::Result<CampaignSetupPlan>::failure(phase.error());
    plan_home_locations(campaign, options, planets, plan.homes_);
    if (auto phase = plan_player_resources(data, campaign, options, plan.homes_, type_ids, referenced_types, plan.credits_, plan.tech_, plan.heroes_); !phase)
        return core::Result<CampaignSetupPlan>::failure(phase.error());
    plan_fleet_traits(options, referenced_types, plan.bound_types_, plan.diagnostics_, plan.galaxy_);
    if (auto phase = plan_victory_setup(data, campaign, options, original_types, type_ids, planets, model, plan.bound_types_, plan.galaxy_); !phase)
        return core::Result<CampaignSetupPlan>::failure(phase.error());
    if (auto valid = gc::validate_setup(plan.galaxy_); !valid) return core::Result<CampaignSetupPlan>::failure(valid.error());
    seal_campaign_identity(campaign, options, plan.galaxy_);
    core::LoadNoteCollector load_collector; load_collector.merge(load_buffer);
    plan.load_notes_ = load_collector.snapshot();
    return core::Result<CampaignSetupPlan>::success(std::move(plan));
}

bool campaign_behavior_creates(const std::span<const std::string> behavior) {
    // A type with no behaviour list at all is a placeholder, not an authored object; only a type that names behaviours
    // and none of the creation ones is skipped.
    return behavior.empty() || std::any_of(behavior.begin(), behavior.end(), [](const auto& role) {
        return role == "DUMMY_STAR_BASE" || role == "DUMMY_GROUND_BASE" || role == "DUMMY_GROUND_STRUCTURE"
            || role == "DUMMY_ORBITAL_STRUCTURE" || role == "DUMMY_GROUND_COMPANY"
            || role == "DUMMY_SPACE_FIGHTER_SQUADRON" || role == "DUMMY_STARSHIP";
    });
}

bool campaign_type_creatable(const units::GalacticTypeTable& types, const std::string_view name) {
    std::set<std::string> visiting;
    const std::function<bool(std::string_view)> creatable = [&](const std::string_view current) {
        const auto* type = types.find(current);
        if (!type) return false;
        if (!visiting.insert(key(current)).second) return true; // a cycle adds no unresolved member
        bool ok = true;
        // A ground company needs its transport; CGS-31: it may list no members.
        if (std::find(type->behavior.begin(), type->behavior.end(), "DUMMY_GROUND_COMPANY") != type->behavior.end()
            && type->company_transport.empty()) ok = false;
        for (const auto* names : {&type->company_units, &type->squadron_units})
            for (const auto& member : *names) ok = ok && creatable(member);
        if (!type->company_transport.empty()) ok = ok && creatable(type->company_transport);
        visiting.erase(key(current));
        return ok;
    };
    return creatable(name);
}

std::vector<std::string> campaign_referenced_types(const data::galactic::GalacticData& data, const std::string_view campaign) {
    std::vector<std::string> names;
    std::set<std::string> seen;
    const auto add = [&](const std::string& name) {
        if (!name.empty() && seen.insert(key(name)).second) names.push_back(name);
    };
    if (const auto* source = data.campaign(campaign)) {
        for (const auto& record : source->starting_forces) add(record.type);
        for (const auto& record : source->special_case_production) add(record.type);
    }
    return names;
}

struct DefaultPlayerNames::Lazy {
    const vfs::Vfs* filesystem{};
    const data::galactic::GalacticData* data{};
    std::once_flag loaded;
    std::optional<data::ui::TextDatabase> texts;
};
DefaultPlayerNames::DefaultPlayerNames(const vfs::Vfs& filesystem, const data::galactic::GalacticData& data)
    : lazy_(std::make_shared<Lazy>()) {
    lazy_->filesystem = &filesystem; lazy_->data = &data;
}
std::string DefaultPlayerNames::name(std::string_view faction) const {
    const auto* row = lazy_->data->faction(faction);
    if (!row || row->text_id.empty()) return {};
    std::call_once(lazy_->loaded, [&] {
        auto texts = data::ui::load_language_text_database(*lazy_->filesystem, "english");
        if (texts) lazy_->texts = std::move(texts).value();
    });
    const auto* entry = lazy_->texts ? lazy_->texts->find(row->text_id) : nullptr;
    return entry ? data::ui::to_utf8(entry->value) : row->text_id;
}

core::Result<CampaignSetupPlan> plan_live_campaign_setup(const vfs::Vfs& filesystem,
    const data::galactic::GalacticData& data, const units::GalacticTypeTable& types,
    std::string_view campaign, CampaignSetupOptions options, std::string_view difficulty) {
    core::LoadNoteBuffer load_buffer;
    // Names supplied by the binding win: a multiplayer roster carries the HOST's resolved names (the agreement refuses an unnamed
    // default player before it plans). Only a local, non-agreed plan reads this machine's own text database.
    {
        const DefaultPlayerNames names(filesystem, data);
        for (auto& binding : options.players)
            if (binding.display_name.empty()) binding.display_name = names.name(binding.faction);
    }
    auto document = data::load_document(filesystem, "data/xml/difficultyadjustments.xml");
    std::optional<sim::math::Fixed> multiplier;
    if (document) for (const auto& adjustment : document.value().root.children) {
        const auto name = std::find_if(adjustment.attributes.begin(), adjustment.attributes.end(),
            [](const auto& attribute) { return key(attribute.name) == "NAME"; });
        if (name == adjustment.attributes.end() || key(name->value) != key(difficulty)) continue;
        for (const auto& node : adjustment.children) if (key(node.name) == "CREDIT_MULTIPLIER") {
            data::tag_trace::used(&node);
            if (data::retail::is_placeholder(node.raw_text)) continue; // ML-24: an empty copy changes nothing
            auto value = data::fixed_value(node);
            if (!value || value.value().raw() < 0) {
                multiplier = sim::math::Fixed::from_raw(sim::math::Fixed::scale);
                campaign_load_note(&load_buffer, "EAWR-LOAD-1022", &node, difficulty, "Credit_Multiplier", "1");
            } else multiplier = value.value();
        }
    }
    // A missing file, difficulty or tag recovers as a malformed multiplier does: the neutral factor one, noted.
    if (!multiplier) {
        multiplier = sim::math::Fixed::from_raw(sim::math::Fixed::scale);
        campaign_load_note(&load_buffer, "EAWR-LOAD-1022", nullptr, difficulty, "Credit_Multiplier", "1");
    }
    options.fiscal_players.emplace();
    const auto one = sim::math::Fixed::from_raw(sim::math::Fixed::scale);
    for (const auto& binding : options.players) {
        const auto* faction = data.faction(binding.faction);
        if (!faction) return invalid<CampaignSetupPlan>("unknown fiscal faction " + binding.faction);
        const bool playable = binding.active && !faction->is_neutral.value_or(false) && faction->is_playable.value_or(false);
        if (playable && !faction->can_control_planets)
            return invalid<CampaignSetupPlan>("missing Can_Control_Planets for " + binding.faction);
        const bool eligible = playable && faction->can_control_planets.value_or(false);
        const auto controller = std::find_if(options.seats.begin(), options.seats.end(),
            [&](const auto& seat) { return seat.active && seat.player == binding.player.player_id; });
        if (eligible && controller == options.seats.end())
            return invalid<CampaignSetupPlan>("missing active fiscal controller for " + binding.faction);
        const bool human = std::any_of(options.seats.begin(), options.seats.end(), [&](const auto& seat) {
            return seat.active && seat.player == binding.player.player_id && seat.kind == gc::SeatKind::human;
        });
        // WGEP-16 also scales AI refunds; eligibility gates planet collection,
        // independently of the account's positive-addition difficulty policy.
        const bool ai = controller != options.seats.end() && !human;
        options.fiscal_players->push_back({binding.player.player_id, eligible, ai ? *multiplier : one});
    }
    auto planned = plan_campaign_setup(data, types, campaign, options);
    if (!planned) return planned;
    auto& plan = planned.value();
    core::LoadNoteCollector load_collector;
    for (const auto& note : plan.load_notes()) load_collector.append(note);
    load_collector.merge(load_buffer); plan.load_notes_ = load_collector.snapshot();
    plan.galaxy_.fiscal = plan.fiscal_;
    plan.galaxy_.player_economy.emplace();
    for (const auto& credit : plan.credits_) {
        const auto count = std::count_if(plan.galaxy_.planets.begin(), plan.galaxy_.planets.end(),
            [&](const auto& planet) { return planet.owner == credit.player; });
        const auto planets = sim::math::Fixed::from_integer(std::max<std::int64_t>(1, count));
        sim::math::Fixed cap;
        if (!planets || !sim::math::try_multiply(planets.value(), plan.fiscal_->credit_cap_per_planet, cap))
            return invalid<CampaignSetupPlan>("live credit cap exceeds represented range");
        // WGS-74: initial credit assignment is not clamped. Tech/story unlocks
        // still require the owning assignment provider (WGS-13/WGS-U08).
        plan.galaxy_.player_economy->players.push_back({credit.player, credit.amount, cap, 0, 0});
    }
    if (auto valid = gc::validate_setup(plan.galaxy_); !valid)
        return core::Result<CampaignSetupPlan>::failure(valid.error());
    return planned;
}

core::Result<void> initialize_layout_observer(const data::galactic::GalacticData& data,
    const CampaignSetupPlan& plan, const gc::PlayerId local_player, gc::GalacticSetup& setup) {
    if (setup.observer || !setup.fleets.empty() || setup.movement || setup.control || setup.production
        || !setup.fleet_control || !setup.fleet_control->detached_units.empty() || setup.planets != plan.galaxy().planets)
        return invalid<void>("observer_layout_only requires the untouched neutral campaign layout");
    const auto local = std::find_if(plan.player_bindings().begin(), plan.player_bindings().end(), [&](const auto& row) {
        return row.active && row.player.player_id == local_player;
    });
    if (local == plan.player_bindings().end()) return invalid<void>("layout observer requires an active bound local player");
    if (!plan.observer_reveal_delay() || !setup.rules.maximum_fleet_movement_distance || !plan.observer_auto_reveal())
        return invalid<void>("layout observer requires authored reveal delay, range and auto-reveal policy");
    gc::ObserverSetup observer; observer.human_observers = {local_player}; observer.solo_reference_human = local_player;
    observer.reveal_delay_seconds = *plan.observer_reveal_delay();
    observer.automatic_reveal_range = *setup.rules.maximum_fleet_movement_distance;
    for (const auto& binding : plan.player_bindings()) {
        const auto* faction = data.faction(binding.faction);
        if (!faction) return invalid<void>("layout observer faction metadata is absent");
        gc::ObserverPlayer player; player.player = binding.player.player_id;
        // observer_layout_nonlocal: this preview publishes local discovery only;
        // AI and other client initialization require their own live producers.
        player.ai = player.player != local_player; player.allies = {player.player};
        // observer_layout_empty_bases: there are no constructed bases in this
        // untouched layout. An absent faction threshold grants no size inference.
        player.minimum_visible_base_level = std::numeric_limits<std::int64_t>::max();
        observer.players.push_back(prepare_observer_player(*faction, std::move(player)));
    }
    // Resolve layout identities once; do not rescan every location per planet.
    std::map<gc::PlanetId, std::string_view> planet_sources;
    for (const auto& location : plan.locations())
        if (location.planet) planet_sources.emplace(location.planet->id, location.original_type);
    for (const auto& planet : setup.planets) {
        const auto location = planet_sources.find(planet.id);
        if (location == planet_sources.end()) return invalid<void>("layout observer planet metadata is absent");
        const auto* source = data.planet(location->second);
        if (!source) return invalid<void>("layout observer planet metadata is unresolved");
        gc::ObserverPlanet facts; facts.planet = planet.id;
        // WGS-09: real freshly created layout owner, before the uninstalled
        // placement/control providers. No authored force record becomes ownership.
        facts.allegiance = facts.target_owner = facts.current_owner = facts.current_controller = planet.owner;
        facts.automatic_reveal = *plan.observer_auto_reveal();
        observer.planets.push_back(prepare_observer_planet(*source, std::move(facts)));
    }
    auto staged = setup; staged.observer = std::move(observer);
    const auto home = std::find_if(plan.homes().begin(), plan.homes().end(), [&](const auto& row) { return row.player == local_player; });
    auto initialized = gc::initialize_campaign_observer(staged, home == plan.homes().end() ? std::nullopt : home->planet);
    if (!initialized) return initialized;
    setup.observer = std::move(staged.observer);
    return core::Result<void>::success();
}

CampaignRoot::CampaignRoot(CampaignSetupPlan plan, GameSession game, std::vector<CampaignCreditCap> caps)
    : plan_(std::move(plan)), game_(std::move(game)), caps_(std::move(caps)) {}
core::Result<CampaignRoot> CampaignRoot::create(CampaignSetupPlan plan, const CampaignSetupServices& services) {
    core::LoadNoteBuffer load_buffer;
    core::LoadNoteCollector load_collector;
    for (const auto& note : plan.load_notes()) load_collector.append(note);
    if (!services.location || (!services.political_control && !services.initial_political_control && !services.stock_starting_forces) || !services.credit_cap || !services.home)
        return invalid<CampaignRoot>("unimplemented location/control/credit-cap/home setup provider");
    if (!plan.tech().empty() && !services.assign_tech)
        return invalid<CampaignRoot>("unimplemented tech/story/production setup provider");
    if (!plan.multiplayer_heroes().empty() && !services.stock_starting_forces && (!services.home_has_production || !services.owned_original_types || !services.place_hero))
        return invalid<CampaignRoot>("unimplemented multiplayer hero/home-production provider");
    if (!plan.initial_placements().empty() && !services.mark_initial_placement && !services.stock_starting_forces)
        return invalid<CampaignRoot>("unimplemented initial-placement setup provider");
    if (!plan.forces().empty() && !services.place && !services.stock_starting_forces)
        return invalid<CampaignRoot>("unimplemented WGS-U08 nested placement provider");
    if (!services.unify_human_guard_fleets && !services.stock_starting_forces && std::any_of(plan.forces().begin(), plan.forces().end(), [](const auto& row) { return row.human; }))
        return invalid<CampaignRoot>("unimplemented human guard-fleet unification provider");
    auto setup = plan.galaxy();
    // WGS-08/09: the live layout convenience must not expose its prepared
    // accounts before root placement/control/cap passes. Root assigns credits
    // and installs fiscal policy below, after the owning setup providers run.
    setup.player_economy.reset();
    setup.fiscal.reset();
    std::optional<CampaignPlacementContext> placement_context;
    if (services.stock_starting_forces) {
        if (!services.placement_context || services.place || services.production || services.census || services.unify_human_guard_fleets)
            return invalid<CampaignRoot>("stock starting forces require one owning placement context");
        auto prepared = services.placement_context(plan);
        if (!prepared) return core::Result<CampaignRoot>::failure(prepared.error());
        placement_context = std::move(prepared).value();
        auto omitted = normalize_campaign_census(placement_context->census, load_buffer, plan.campaign_name());
        placement_context->omitted_templates.insert(omitted.begin(), omitted.end());
        auto nested = prepare_initial_nested_creation(*services.stock_starting_forces, &load_buffer, &placement_context->omitted_templates);
        if (!nested) return core::Result<CampaignRoot>::failure(nested.error());
        placement_context->production.nested_creation = std::move(nested).value();
        // An unusable company is a construction limitation, not a reason to
        // reject every campaign that happens to load its authored type.
        for (auto& row : placement_context->census.types) if (row.company) {
            const auto transport = std::lower_bound(placement_context->movement.types.begin(),
                placement_context->movement.types.end(), row.transport,
                [](const auto& type, auto id) { return type.type < id; });
            if (transport == placement_context->movement.types.end() || transport->type != row.transport || !transport->transport) {
                const auto binding = std::find_if(services.stock_starting_forces->bindings.begin(),
                    services.stock_starting_forces->bindings.end(), [&](const auto& value) { return value.id == row.type; });
                setup_load_note(load_buffer, "EAWR-LOAD-1300",
                    binding == services.stock_starting_forces->bindings.end() ? std::to_string(row.type) : binding->original_type,
                    "Company_Transport_Unit", std::to_string(row.transport), "company construction omitted",
                    core::LoadAction::skipped_object);
                placement_context->omitted_templates.insert(row.type);
                row.company = false; row.transport = 0;
            }
        }
        // Census and production share the same authored composites. Disable the
        // affected template and its ancestors, rather than inventing live children.
        omit_unusable_templates(*placement_context->production.nested_creation, placement_context->omitted_templates);
        normalize_campaign_offers(placement_context->production, load_buffer, plan.campaign_name());
        if (!placement_context->control.state.empty() || !placement_context->control.captured_types.empty()
            || !placement_context->control.absent_forces.empty() || !placement_context->movement.contents.empty()
            || !placement_context->census.objects.empty())
            return invalid<CampaignRoot>("stock placement context must be fresh");
        for (const auto& planet : placement_context->control.planets)
            if (planet.ground_base.level || planet.starbase.level || !planet.landed.empty() || !planet.special_control.empty())
                return invalid<CampaignRoot>("stock placement context already contains forces");
        for (const auto& planet : placement_context->production.planets)
            if (!planet.objects.empty() || !planet.queues[0].empty() || !planet.queues[1].empty() || planet.starbase_type)
                return invalid<CampaignRoot>("stock placement context already contains production");
        setup.control = placement_context->control; setup.movement = placement_context->movement;
        auto traits = build_fleet_type_traits(services.stock_starting_forces->types,
            services.stock_starting_forces->bindings);
        if (!traits) return core::Result<CampaignRoot>::failure(traits.error());
        setup.fleet_control->types = std::move(traits).value();
        if (auto valid = gc::validate_setup(setup); !valid) return core::Result<CampaignRoot>::failure(valid.error());
    }
    auto next = plan.first_free_entity_id();
    const auto object_budget = std::min(services.object_budget, gc::galactic_max_objects);
    std::uint64_t object_count = setup.planets.size() + setup.routes.size();
    bool placement_budget_full{};
    std::uint64_t start_record{}; // the record being placed: starting forces, then heroes, from one (starting_creation_notices counts alike)
    // The station chain is data: a starting base fits up to the planet's own maximum station level (never below the stock 5).
    const auto base_level_fits = [&](gc::PlanetId planet, std::int64_t level) {
        if (!placement_context) return level <= 5;
        const auto row = std::find_if(placement_context->production.planets.begin(), placement_context->production.planets.end(),
            [&](const auto& r) { return r.planet == planet; });
        return row != placement_context->production.planets.end() && level <= std::max<std::int64_t>(row->maximum_space_level, 5); // stock floor, as the AI query
    };
    const auto admit_initial_base = [&](std::string_view name, gc::PlanetId planet) {
        if (!services.stock_starting_forces) return true;
        const auto* source = services.stock_starting_forces->types.find(name);
        if (!source || std::find(source->behavior.begin(), source->behavior.end(), "DUMMY_STAR_BASE") == source->behavior.end()
            || (source->base_level && *source->base_level >= 1 && base_level_fits(planet, *source->base_level))) return true;
        campaign_type_note(&load_buffer, "EAWR-LOAD-1035", *source, "Base_Level",
            std::to_string(source->base_level.value_or(0)), "unsupported initial base placement omitted",
            "unknown", core::LoadCategory::unknown_degrade, core::LoadAction::skipped_placement);
        return false;
    };
    const auto admit_placement = [&](gc::TypeId type, const StartingForcePlacement& placed,
        sim::EntityId first_free) {
        const auto additional = placed.next_id - first_free;
        if (!placement_budget_full && additional > object_budget - std::min<std::uint64_t>(object_count, object_budget)) {
            // Recount live IDs only at the boundary: merging fleets and replacing
            // bases can have retired earlier allocations. The common path is O(1).
            std::set<sim::EntityId> ids;
            for (const auto& row : setup.planets) ids.insert(row.id);
            for (const auto& row : setup.routes) ids.insert(row.id);
            for (const auto& row : setup.fleets) { ids.insert(row.id); for (const auto& member : row.members) ids.insert(member.id); }
            for (const auto& row : setup.fleet_control->detached_units) ids.insert(row.member.id);
            if (placement_context) for (const auto& row : placement_context->census.objects) ids.insert(row.id);
            object_count = ids.size();
            placement_budget_full = additional > object_budget - std::min<std::uint64_t>(object_count, object_budget);
            if (placement_budget_full) setup.first_omitted_start_record = start_record;
        }
        if (placement_budget_full) {
            setup_load_note(load_buffer, "EAWR-LOAD-1033", plan.campaign_name(), "Starting_Forces",
                "type " + std::to_string(type) + ", " + std::to_string(additional) + " objects",
                "complete placement omitted; object budget " + std::to_string(object_budget), core::LoadAction::skipped_placement);
            return false;
        }
        object_count += additional;
        return true;
    };
    // Without the stock context only fleets and detached units have an owner here: anything else would be lost.
    const auto needs_context = [](const StartingForcePlacement& placed) {
        return !placed.contents.empty() || !placed.landed.empty() || !placed.structures.empty() || !placed.originals.empty()
            || !placed.cleared_structures.empty() || placed.starbase || placed.ground_base;
    };
    // CGS-10: the identities of the space structures that a level-one base cleared again, noted before the placement is applied.
    std::set<sim::EntityId> cleared_ids;
    const auto note_cleared = [&](const StartingForcePlacement& placed, const gc::PlanetId planet) {
        cleared_ids.insert(placed.cleared_structures.begin(), placed.cleared_structures.end());
        if (!placed.clear_space_structures) return;
        for (const auto& row : placement_context->production.planets) if (row.planet == planet)
            for (const auto& object : row.objects)
                if (object.domain == gc::ProductionDomain::space && object.kind == gc::ProductionKind::structure) cleared_ids.insert(object.id);
    };
    std::map<gc::PlanetId, std::vector<StartingAllegiance>> allegiance;
    // WGS-09: complete the neutral location pass before any force pass.
    for (const auto& location : plan.locations())
        if (auto initialized = services.location(location); !initialized) return core::Result<CampaignRoot>::failure(initialized.error());
    for (const auto& location : plan.locations()) {
        if (!location.planet) continue;
        const auto planet = location.planet->id;
        for (const auto& mark : plan.initial_placements()) if (mark.planet == planet) {
            if (services.stock_starting_forces) {
                const auto at = std::find_if(placement_context->production.planets.begin(), placement_context->production.planets.end(),
                    [&](const auto& row) { return row.planet == mark.planet; });
                if (at == placement_context->production.planets.end()) return invalid<CampaignRoot>("initial-placement planet context is absent");
                auto& offer_rows = at->offers.mutable_rows();
                const auto offer = std::find_if(offer_rows.begin(), offer_rows.end(), [&](const auto& row) { return row.type == mark.type; });
                if (offer == offer_rows.end()) continue; // An over-budget offer was explicitly omitted above.
                offer->initially_placed = true;
            }
            if (services.mark_initial_placement)
                if (auto result = services.mark_initial_placement(mark); !result) return core::Result<CampaignRoot>::failure(result.error());
        }
        for (const auto& request : plan.forces()) {
            if (request.planet != planet) continue;
            ++start_record;
            auto& targets = allegiance[planet];
            auto target = std::find_if(targets.begin(), targets.end(), [&](const auto& row) { return row.player == request.owner; });
            // WGS-70's target amount is code 1.0; it is not a current political-owner assignment.
            const StartingAllegiance value{request.owner, request.target_allegiance};
            if (target == targets.end()) targets.push_back(value); else *target = value;
            if (placement_budget_full) {
                setup_load_note(load_buffer, "EAWR-LOAD-1033", plan.campaign_name(), "Starting_Forces",
                    request.original_type, "later placement omitted after object budget exhausted", core::LoadAction::skipped_placement);
                continue;
            }
            if (!admit_initial_base(request.original_type, request.planet)) continue;
            if (placement_context && placement_context->omitted_templates.contains(request.type)) {
                setup_load_note(load_buffer, "EAWR-LOAD-1034", request.original_type, "Starting_Forces",
                    "invalid composite template", "placement omitted", core::LoadAction::skipped_placement);
                continue;
            }
            const auto first_free = next;
            auto placed = services.stock_starting_forces
                ? place_starting_force(*services.stock_starting_forces, request, next, setup, *placement_context)
                : services.place(request, next, setup);
            if (!placed) return core::Result<CampaignRoot>::failure(placed.error());
            auto frontier = placement_frontier(placed.value(), next, request, setup, plan);
            if (!frontier) return core::Result<CampaignRoot>::failure(frontier.error());
            if (services.stock_starting_forces && placed.value().next_id == first_free) {
                // CGS-09: name the record the original would log as an unknown type.
                const auto* source = services.stock_starting_forces->types.find(request.original_type);
                if (source && std::none_of(source->behavior.begin(), source->behavior.end(), [](const std::string_view name) {
                        return name == "DUMMY_GROUND_BASE" || name == "DUMMY_STAR_BASE" || name == "DUMMY_GROUND_STRUCTURE"
                            || name == "DUMMY_ORBITAL_STRUCTURE" || name == "DUMMY_GROUND_COMPANY"
                            || name == "DUMMY_SPACE_FIGHTER_SQUADRON" || name == "DUMMY_STARSHIP"; }))
                    campaign_type_note(&load_buffer, "EAWR-LOAD-1038", *source, "Behavior", "no creation class",
                        "starting force not created", "unknown type, not created", core::LoadCategory::retail_accepts,
                        core::LoadAction::skipped_placement);
            }
            if (!admit_placement(request.type, placed.value(), next)) continue;
            next = frontier.value();
            setup.fleets.insert(setup.fleets.end(), placed.value().fleets.begin(), placed.value().fleets.end());
            auto& detached = setup.fleet_control->detached_units;
            detached.insert(detached.end(), placed.value().detached_units.begin(), placed.value().detached_units.end());
            if (services.stock_starting_forces) {
                if (placed.value().originals.size() != next - first_free)
                    return invalid<CampaignRoot>("stock placement requires original metadata for every allocation");
                note_cleared(placed.value(), request.planet);
                if (auto applied = apply_starting_force_placement(*services.stock_starting_forces, request,
                    placed.value(), setup, *placement_context); !applied)
                    return core::Result<CampaignRoot>::failure(applied.error());
            } else if (needs_context(placed.value()))
                return invalid<CampaignRoot>("nested placement requires its persistent owning context");
            // WGS-80: the debug-build human guard callback is empty. Retail
            // qualification of this retained-fleet behaviour remains WGS-U08.
            if (request.human && placed.value().created && services.unify_human_guard_fleets) {
                auto unified = services.unify_human_guard_fleets(planet, request.owner, setup);
                if (!unified) return core::Result<CampaignRoot>::failure(unified.error());
                // Providers may merge containers, but may not invent/discard/retype persistent
                // units, change other owners/orbits or rewind the allocator.
                std::map<sim::EntityId, std::pair<gc::FleetMember, std::pair<gc::PlayerId, gc::PlanetId>>> before, after;
                for (const auto& fleet : setup.fleets) for (const auto& member : fleet.members)
                    before.emplace(member.id, std::pair{member, std::pair{fleet.owner, fleet.orbit}});
                std::set<gc::FleetId> old_ids;
                for (const auto& fleet : setup.fleets) old_ids.insert(fleet.id);
                for (const auto& fleet : setup.fleets) if (fleet.owner != request.owner || fleet.orbit != planet) {
                    const auto unchanged = std::find_if(unified.value().begin(), unified.value().end(),
                        [&](const auto& row) { return row.id == fleet.id; });
                    if (unchanged == unified.value().end() || *unchanged != fleet)
                        return invalid<CampaignRoot>("guard unification changed an unrelated fleet");
                }
                for (const auto& fleet : unified.value()) {
                    if (!old_ids.contains(fleet.id)) return invalid<CampaignRoot>("guard unification invented a fleet identity");
                    for (const auto& member : fleet.members)
                        if (!after.emplace(member.id, std::pair{member, std::pair{fleet.owner, fleet.orbit}}).second)
                            return invalid<CampaignRoot>("guard unification duplicated a member");
                }
                if (before != after) return invalid<CampaignRoot>("guard unification changed persistent force identity/location/owner");
                setup.fleets = std::move(unified).value();
            }
            std::sort(setup.fleets.begin(), setup.fleets.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
            std::sort(detached.begin(), detached.end(), [](const auto& a, const auto& b) { return a.member.id < b.member.id; });
            if (auto valid = gc::validate_setup(setup); !valid) return core::Result<CampaignRoot>::failure(valid.error());
        }
    }
    // Separate control pass: every force on every planet exists before it begins.
    if (services.initial_political_control || services.stock_starting_forces) {
        auto control = services.initial_political_control ? services.initial_political_control(plan, setup)
            : prepare_initial_control(setup, *setup.control, &load_buffer);
        if (!control) return core::Result<CampaignRoot>::failure(control.error());
        if (!control.value().captured_types.empty() || !control.value().absent_forces.empty())
            return invalid<CampaignRoot>("initial political provider returned a conquest/death journal");
        if (control.value().state.size() != setup.planets.size())
            return invalid<CampaignRoot>("initial political provider must initialize every planet");
        for (std::size_t i = 0; i < setup.planets.size(); ++i) {
            const auto& state = control.value().state[i];
            if (!state.initialized || state.planet != setup.planets[i].id
                || state.current_player != state.target_player || state.current != state.target)
                return invalid<CampaignRoot>("initial political provider returned incomplete current/target allegiance");
            setup.planets[i].owner = state.current_player;
        }
        setup.control = std::move(control).value();
    } else for (auto& planet : setup.planets) {
        auto owner = services.political_control(planet, allegiance[planet.id], setup);
        if (!owner) return core::Result<CampaignRoot>::failure(owner.error());
        if (std::none_of(setup.players.begin(), setup.players.end(), [&](const auto& player) { return player.player_id == owner.value(); }))
            return invalid<CampaignRoot>("political-control provider returned an unknown player");
        planet.owner = owner.value();
    }
    if (auto valid = gc::validate_setup(setup); !valid) return core::Result<CampaignRoot>::failure(valid.error());
    std::vector<CampaignCreditCap> caps;
    for (const auto& player : setup.players) {
        auto cap = services.credit_cap(player, setup);
        if (!cap) return core::Result<CampaignRoot>::failure(cap.error());
        caps.push_back({player.player_id, cap.value()});
    }
    for (const auto& home : plan.homes())
        if (auto assigned = services.home(home); !assigned) return core::Result<CampaignRoot>::failure(assigned.error());
    // WGS-14: inside object assignment, after homes/caps and before the WGS-08 credit pass.
    // Keep duplicate authored records; a newly live original type guards later repeats.
    std::map<gc::PlayerId, std::set<gc::TypeId>> created_originals;
    for (const auto& hero : plan.multiplayer_heroes()) {
        ++start_record;
        if (placement_context && placement_context->omitted_templates.contains(hero.original_type_id)) continue;
        if (!admit_initial_base(hero.original_type, hero.home)) continue;
        const StartingForceRequest context{hero.home, hero.player, hero.original_type_id, hero.original_type, false, {}};
        if (services.home_has_production) {
            auto production = services.home_has_production(hero.home);
            if (!production) return core::Result<CampaignRoot>::failure(production.error());
            if (!production.value()) continue;
        }
        if (services.stock_starting_forces) {
            // WGS-14: home_has_production above qualifies authored production behavior.
            // production.planets holds every location; census retains placed original identities.
            const auto& producers = placement_context->production.planets;
            if (std::none_of(producers.begin(), producers.end(), [&](const auto& row) { return row.planet == hero.home; })) continue;
            const auto& originals = placement_context->census.objects;
            if (std::any_of(originals.begin(), originals.end(), [&](const auto& row) {
                return row.owner == hero.player && row.original_type == hero.original_type_id;
            })) continue;
            placement_context->control = *setup.control;
        } else {
            auto owned = services.owned_original_types(hero.player, setup);
            if (!owned) return core::Result<CampaignRoot>::failure(owned.error());
            if (std::find(owned.value().begin(), owned.value().end(), hero.original_type_id) != owned.value().end()) continue;
        }
        if (created_originals[hero.player].contains(hero.original_type_id)) continue;
        const auto first_free = next;
        auto placed = services.stock_starting_forces
            ? place_starting_force(*services.stock_starting_forces, context, next, setup, *placement_context)
            : services.place_hero(hero, next, setup);
        if (!placed) return core::Result<CampaignRoot>::failure(placed.error());
        auto frontier = placement_frontier(placed.value(), next, context, setup, plan);
        if (!frontier) return core::Result<CampaignRoot>::failure(frontier.error());
        if (!admit_placement(hero.original_type_id, placed.value(), next)) continue;
        next = frontier.value();
        setup.fleets.insert(setup.fleets.end(), placed.value().fleets.begin(), placed.value().fleets.end());
        auto& detached = setup.fleet_control->detached_units;
        detached.insert(detached.end(), placed.value().detached_units.begin(), placed.value().detached_units.end());
        if (services.stock_starting_forces) {
            if (placed.value().originals.size() != next - first_free)
                return invalid<CampaignRoot>("stock hero placement requires original metadata for every allocation");
            note_cleared(placed.value(), context.planet);
            if (auto applied = apply_starting_force_placement(*services.stock_starting_forces, context,
                placed.value(), setup, *placement_context); !applied)
                return core::Result<CampaignRoot>::failure(applied.error());
        } else if (needs_context(placed.value()))
            return invalid<CampaignRoot>("nested hero placement requires its persistent owning context");
        std::sort(setup.fleets.begin(), setup.fleets.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        std::sort(detached.begin(), detached.end(), [](const auto& a, const auto& b) { return a.member.id < b.member.id; });
        if (auto valid = gc::validate_setup(setup); !valid) return core::Result<CampaignRoot>::failure(valid.error());
        if (placed.value().created) created_originals[hero.player].insert(hero.original_type_id);
    }
    setup.player_economy.emplace();
    for (const auto& cap : caps) setup.player_economy->players.push_back({cap.player, {}, cap.value, 0, 0});
    // WGS-74: setting the credits is direct assignment, not cap clamping or income.
    for (std::size_t index = 0; index < plan.credits().size(); ++index)
        setup.player_economy->players[index].credits = plan.credits()[index].amount;
    for (std::size_t index = 0; index < plan.tech().size(); ++index) {
        const auto& request = plan.tech()[index];
        auto applied = services.assign_tech(request, setup);
        if (!applied) return core::Result<CampaignRoot>::failure(applied.error());
        if (!source_integer(applied.value())) return invalid<CampaignRoot>("tech provider returned a value outside the source integer");
        auto& row = setup.player_economy->players[index];
        row.current_tech = applied.value(); row.maximum_tech = request.requested_maximum;
    }
    setup.fiscal = plan.fiscal();
    if (placement_context) {
        setup.production = std::move(placement_context->production);
        setup.census = std::move(placement_context->census);
        for (auto original : placement_context->location_originals) {
            const auto planet = std::find_if(setup.planets.begin(), setup.planets.end(),
                [&](const auto& row) { return row.id == original.id; });
            if (planet == setup.planets.end() || original.planet != original.id || original.container
                || original.dead || original.delete_pending || !original.original_type)
                return invalid<CampaignRoot>("invalid planet original identity in stock placement context");
            original.owner = planet->owner;
            // CRP-01: this is the actual typed planet constructor binding.
            original.current_type = original.original_type;
            original.combat_role = sim::galactic::ActorCombatRole::ordinary;
            original.abilities = {}; // qualified planet constructor, no initialized stealth grant
            original.garrison = false; // GAG-01 ordinary constructor default.
            setup.census->objects.push_back(original);
        }
        std::sort(setup.census->objects.begin(), setup.census->objects.end(),
            [](const auto& a, const auto& b) { return a.id < b.id; });
        if (services.stock_production) {
            auto prepared = services.stock_production(plan, setup);
            if (!prepared) return core::Result<CampaignRoot>::failure(prepared.error());
            setup.production = std::move(prepared).value();
        }
        if (services.stock_access) {
            auto prepared = services.stock_access(plan, setup);
            if (!prepared) return core::Result<CampaignRoot>::failure(prepared.error());
            setup.movement->access = std::move(prepared).value();
        }
    }
    if (services.production) {
        auto prepared = services.production(plan, setup);
        if (!prepared) return core::Result<CampaignRoot>::failure(prepared.error());
        setup.production = std::move(prepared).value();
    }
    if (services.census) {
        auto prepared = services.census(plan, setup);
        if (!prepared) return core::Result<CampaignRoot>::failure(prepared.error());
        setup.census = std::move(prepared).value();
    }
    if (setup.production) {
        normalize_campaign_offers(*setup.production, load_buffer, plan.campaign_name());
        if (placement_context) close_omitted_offers(*setup.production, placement_context->omitted_templates);
    }
    if (setup.census) (void)normalize_campaign_census(*setup.census, load_buffer, plan.campaign_name());
    if (setup.fiscal) normalize_campaign_fiscal(*setup.fiscal, setup.planets.size(), load_buffer, plan.campaign_name());
    // GPC-01: the control pass above runs before the census exists, so the live actors seed the source ledger here.
    if (setup.control && setup.census) {
        setup.control->ability_sources.clear();
        for (const auto& actor : setup.census->objects) gc::update_control_actor(*setup.control, actor);
    }
    if (services.income) {
        auto prepared = services.income(plan, setup);
        if (!prepared) return core::Result<CampaignRoot>::failure(prepared.error());
        setup.income = std::move(prepared).value();
    }
    if (services.economy_corruption) {
        auto prepared = services.economy_corruption(plan, setup);
        if (!prepared) return core::Result<CampaignRoot>::failure(prepared.error());
        setup.economy_corruption = std::move(prepared).value();
    }
    if (services.ability_host) {
        auto prepared = services.ability_host(plan, setup);
        if (!prepared) return core::Result<CampaignRoot>::failure(prepared.error());
        setup.ability_host = std::move(prepared).value();
    }
    if (services.observer) {
        if (plan.human_observers().empty()) return invalid<CampaignRoot>("campaign observer requires a human roster");
        auto prepared = services.observer(plan, setup);
        if (!prepared) return core::Result<CampaignRoot>::failure(prepared.error());
        setup.observer = std::move(prepared).value();
        setup.observer->human_observers.assign(plan.human_observers().begin(), plan.human_observers().end());
        setup.observer->solo_reference_human = plan.solo_reference_human().value_or(0);
        if (plan.observer_reveal_delay()) setup.observer->reveal_delay_seconds = *plan.observer_reveal_delay();
        setup.observer->automatic_reveal_range = *setup.rules.maximum_fleet_movement_distance;
        if (plan.observer_auto_reveal()) for (auto& planet : setup.observer->planets)
            planet.automatic_reveal = *plan.observer_auto_reveal();
        std::vector<gc::ObserverHome> homes;
        for (const auto human : plan.human_observers()) {
            const auto home = std::find_if(plan.homes().begin(), plan.homes().end(), [&](const auto& row) { return row.player == human; });
            homes.push_back({human, home == plan.homes().end() ? std::nullopt : home->planet});
        }
        auto initialized = gc::initialize_campaign_observers(setup, homes);
        if (!initialized) return core::Result<CampaignRoot>::failure(initialized.error());
    }
    // #10254: a refused income source or profile is reported with its type's name, so a mod's log names the object to look at.
    const auto type_name = [&](gc::TypeId type) -> std::string {
        const auto bindings = plan.type_bindings();
        const auto at = std::find_if(bindings.begin(), bindings.end(), [&](const auto& row) { return row.id == type; });
        if (at != bindings.end()) return at->original_type;
        // A planet's type is not a binding of the plan: the planet's own census row carries it.
        if (setup.census) for (const auto& location : plan.locations())
            if (location.planet && std::any_of(setup.census->objects.begin(), setup.census->objects.end(),
                [&](const auto& row) { return row.id == location.planet->id && row.original_type == type; })) return location.original_type;
        return {};
    };
    // CGS-10: the session counts from the objects that stand. When a level-one base cleared the ones placed last, the setup records
    // where the start's identities ended. Any other missing object stays a lost one, which the check below refuses.
    if (const auto highest = gc::highest_entity_id(setup); highest + 1 < next
        && static_cast<sim::EntityId>(std::distance(cleared_ids.upper_bound(highest), cleared_ids.end())) == next - 1 - highest)
        setup.first_free_entity_id = next;
    if (auto valid = gc::validate_setup(setup, type_name); !valid) return core::Result<CampaignRoot>::failure(valid.error());
    auto game = GameSession::create(setup);
    if (!game) return core::Result<CampaignRoot>::failure(game.error());
    bind_story_identities(game.value(), plan);
    if (game.value().galaxy().next_entity_id() != next)
        return invalid<CampaignRoot>("setup provider lost its allocator frontier; an unrepresented object requires its owning subsystem");
    CampaignRoot root(std::move(plan), std::move(game).value(), std::move(caps));
    if (services.load_notes) for (const auto& note : services.load_notes()) load_collector.append(note);
    load_collector.merge(load_buffer);
    root.load_notes_ = load_collector.snapshot();
    if (services.annotate_load_notes) services.annotate_load_notes(root.load_notes_);
    return core::Result<CampaignRoot>::success(std::move(root));
}
void bind_story_identities(GameSession& game, const CampaignSetupPlan& plan) {
    std::map<gc::PlanetId, std::string> planets;
    std::map<gc::PlayerId, std::string> factions;
    for (const auto& location : plan.locations()) if (location.planet)
        planets.emplace(location.planet->id, location.original_type);
    for (const auto& binding : plan.player_bindings())
        factions.emplace(binding.player.player_id, binding.faction);
    std::map<gc::TypeId, std::string> types;
    for (const auto& binding : plan.type_bindings()) types.emplace(binding.id, binding.original_type);
    std::set<gc::TypeId> heroes; // STORY_MOVE: a named hero (the galactic type table carries no generic-hero flag: WST-U12)
    for (const auto& binding : plan.type_bindings())
        if (const auto* type = plan.original_type(binding.id); type && type->named_hero.value_or(false))
            heroes.insert(binding.id);
    // WST-34: removing a named or generic hero, or an object that is selectable in the galaxy, raises STORY_TACTICAL_DESTROY.
    std::set<gc::TypeId> destroy_noticed;
    for (const auto& binding : plan.type_bindings())
        if (const auto* type = plan.original_type(binding.id); type && units::destroy_raises_story_notice(*type))
            destroy_noticed.insert(binding.id);
    game.set_story_identities(std::move(planets), std::move(factions), std::move(types), std::move(heroes), std::move(destroy_noticed));
}
std::span<const core::LoadNote> CampaignRoot::load_notes() const {
    combined_load_notes_ = load_notes_;
    if (game_) {
        auto runtime = game_->galaxy().load_notes();
        combined_load_notes_.insert(combined_load_notes_.end(), runtime.begin(), runtime.end());
    }
    return combined_load_notes_;
}
void CampaignRoot::stop_root() noexcept {
    game_.reset(); plan_.reset(); caps_.clear(); load_notes_.clear(); combined_load_notes_.clear();
}

CampaignRoot CampaignRoot::from_restored(CampaignSetupPlan plan, GameSession game) {
    return CampaignRoot(std::move(plan), std::move(game), {});
}
} // namespace eawr::campaign
