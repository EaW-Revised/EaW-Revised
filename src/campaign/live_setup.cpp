#include "eawr/campaign/live_setup.hpp"
#include "eawr/assets/asset_name_resolver.hpp"
#include "eawr/assets/assets.hpp"
#include "eawr/core/text.hpp"
#include "eawr/diagnostics/gc_memory.hpp"
#include "eawr/campaign/planet_economy.hpp"
#include "eawr/campaign/control.hpp"
#include "eawr/campaign/setup_plan.hpp"
#include "eawr/campaign/load_setup.hpp"
#include "eawr/campaign/starting_forces.hpp"
#include "eawr/campaign/story_plots.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/sim/galactic/production.hpp"
#include "eawr/sim/galactic/movement.hpp"
#include "eawr/sim/galactic/income.hpp"
#include "eawr/sim/galactic/observer.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <unordered_map>

namespace eawr::campaign {
namespace {
namespace gc = sim::galactic;
using Fixed = sim::math::Fixed;
const auto one = Fixed::from_raw(Fixed::scale);
std::string key(std::string_view text) {
    std::string result(text);
    for (auto& c : result) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return result;
}
template<class T> core::Result<T> refuse(const std::string& message) {
    core::Diagnostic d; d.code = std::string(gc::diagnostic_codes::invalid_setup);
    d.message = "stock campaign setup: " + message;
    return core::Result<T>::failure(std::move(d));
}
std::vector<std::string> words(std::string text) {
    for (auto& c : text) if (c == ',') c = ' ';
    std::istringstream stream(text); std::vector<std::string> result;
    for (std::string word; stream >> word;) result.push_back(std::move(word));
    return result;
}
} // namespace
core::Result<StructureRequirements> resolve_structure_requirements(const std::string_view authored,
    const std::function<sim::galactic::TypeId(std::string_view)>& identity) {
    StructureRequirements result;
    // Retail (RGC-09, DatabaseMap list reader): the text splits on space, comma, tab, newline and "|"; there is no OR keyword.
    // A name is linked to
    // the one before it when a '|' lies between them; a leading, trailing or doubled '|' links nothing and never fails.
    // Positional: a null entry that leads a chain is skipped, so the entry after it leads the chain and is tested; a null
    // alternative inside a chain that a known type leads satisfies the whole chain.
    struct Token { std::string name; bool linked; };
    std::vector<Token> tokens;
    {
        const std::string text(authored);
        bool bar = false;
        for (std::size_t i = 0; i < text.size();) {
            const char c = text[i];
            if (c == '|') { bar = true; ++i; continue; }
            if (c == ' ' || c == ',' || c == '\t' || c == '\n' || c == '\r') { ++i; continue; }
            std::size_t end = i;
            while (end < text.size() && std::string_view(" ,\t\n\r|").find(text[end]) == std::string_view::npos) ++end;
            tokens.push_back({text.substr(i, end - i), bar && !tokens.empty()});
            bar = false; i = end;
        }
    }
    bool dropped_lead = false, satisfied = false;
    const auto close = [&] {
        if (!result.groups.empty() && satisfied) result.groups.pop_back();
        satisfied = false;
    };
    for (const auto& token : tokens) {
        const auto id = identity(token.name);
        if (!token.linked || dropped_lead) {
            close();
            if (!id) { result.ignored.push_back(token.name); dropped_lead = true; continue; }
            dropped_lead = false;
            result.groups.emplace_back();
        } else {
            if (!id) { result.ignored.push_back(token.name); satisfied = true; continue; }
        }
        result.groups.back().push_back(id);
    }
    close();
    return core::Result<StructureRequirements>::success(std::move(result));
}
namespace {
bool behaves(const units::GalacticType& type, std::string_view token) {
    return std::find(type.behavior.begin(), type.behavior.end(), token) != type.behavior.end();
}
bool contains(std::span<const std::string> names, std::string_view name) {
    return std::any_of(names.begin(), names.end(), [&](const auto& n) { return core::iequals(n, name); });
}
std::vector<const data::Definition*> layers(const data::Catalog& catalog, std::string_view name, data::Category category) {
    std::vector<const data::Definition*> result;
    auto resolved = catalog.resolve(name, category);
    if (resolved) for (const auto& original : resolved.value().chain)
        if (const auto* definition = catalog.find(original, category)) result.push_back(definition);
    return result;
}
core::Result<Fixed> number(const data::XmlNode* node, std::optional<Fixed> omitted = {}) {
    if (!node || data::retail::is_placeholder(node->raw_text)) {
        if (omitted) return core::Result<Fixed>::success(*omitted);
        return refuse<Fixed>("missing numeric input");
    }
    data::tag_trace::used(node);
    const auto value = data::retail::float_value(node->raw_text);
    if (!value) return refuse<Fixed>("invalid " + node->name);
    return core::Result<Fixed>::success(value->value);
}
// WGCH-70/77/210: the authored absence (seconds) of an ability's consumed hero, read alike for the siphon and the sabotage. An
// endpoint that is not authored is zero and an inverted pair is swapped. Without a time above zero nothing is authored.
bool read_ability_absence(const data::XmlNode& ability, Fixed& low, Fixed& high) {
    low = high = Fixed{};
    for (const auto& value : ability.children) {
        const auto tag = key(value.name);
        if ((tag != "MIN_RESPAWN_TIME" && tag != "MAX_RESPAWN_TIME") || data::retail::is_placeholder(value.raw_text)) continue;
        const auto parsed = number(&value);
        if (!parsed) return false;
        (tag == "MIN_RESPAWN_TIME" ? low : high) = parsed.value();
    }
    if (low > high) std::swap(low, high);
    if (high <= Fixed{}) low = high = Fixed{};
    return true;
}
struct Prepared {
    mutable core::LoadNoteBuffer load_buffer;
    mutable core::LoadNoteCollector load_collector;
    data::Catalog catalog;
    data::galactic::GalacticData data;
    StartingForceInputs starting;
    InitialCampaignRelations relations;
    CampaignPlacementContext context;
    units::GalacticEconomicTable economics;
    // key(name) -> row of `economics` (the first row of that name, as a front-to-back scan finds it); filled with economics.
    std::unordered_map<std::string, std::size_t> economics_by_name;
    const units::GalacticEconomicType* economic_for(const std::string_view name) const {
        const auto at = economics_by_name.find(key(name));
        return at == economics_by_name.end() ? nullptr : &economics.types[at->second];
    }
    std::map<std::string, gc::TypeId> identities;
    Fixed production_speed, ai_time;
    std::array<Fixed, 5> base_time;
    bool pay_as_you_go{};
    std::uint32_t human_queue_cap{}; // Max_Build_Queue (WGEP-27), resolved with the other GameConstants in prepare_live_resources
    data::XmlDocument constants, market;
    // Load-time observations, each reported once (CGS-07). They leave setup identity unchanged.
    mutable std::vector<core::Diagnostic> diagnostics;
    mutable std::set<std::string> noted;
    void note(const std::string& code, const std::string& message) const {
        if (!noted.insert(code + '|' + message).second) return;
        core::Diagnostic diagnostic;
        diagnostic.code = code;
        diagnostic.severity = core::Severity::warning;
        diagnostic.message = message;
        diagnostics.push_back(std::move(diagnostic));
    }
    // Why a name has no identity: no such object, or an object with no galactic data bound for this campaign.
    std::string unresolved(const std::string& name) const {
        return catalog.find(name, data::Category::game_object) ? "type " + name + " (no galactic data)" : "unknown type " + name;
    }
    gc::TypeId identity(std::string_view name) const {
        const auto at = identities.find(key(name)); return at == identities.end() ? 0 : at->second;
    }
};
const data::galactic::Planet* planet_source(const Prepared& p, const CampaignSetupPlan& plan, gc::PlanetId id) {
    const auto at = std::find_if(plan.locations().begin(), plan.locations().end(),
        [&](const auto& location) { return location.planet && location.planet->id == id; });
    return at == plan.locations().end() ? nullptr : p.data.planet(at->original_type);
}
const CampaignPlayerBinding* player_source(const CampaignSetupPlan& plan, gc::PlayerId id) {
    const auto at = std::find_if(plan.player_bindings().begin(), plan.player_bindings().end(),
        [&](const auto& player) { return player.player.player_id == id; });
    return at == plan.player_bindings().end() ? nullptr : &*at;
}
bool human(const gc::GalacticSetup& setup, gc::PlayerId id) {
    return std::any_of(setup.seats.begin(), setup.seats.end(),
        [&](const auto& seat) { return seat.active && seat.player == id && seat.kind == gc::SeatKind::human; });
}
// Only a single setup callback owns this memo. Cache immutable catalog chains and lookups
// on first use, so malformed input is still observed at the same offer as before.
struct OfferMemo {
    std::map<const units::GalacticType*, std::vector<const data::Definition*>> type_layers;
    std::map<std::string, std::vector<const data::Definition*>> faction_layers;
    std::map<gc::PlanetId, const data::galactic::Planet*> planets;
    std::map<gc::PlayerId, const CampaignPlayerBinding*> players;
    std::map<const FleetTypeBinding*, const units::GalacticType*> types;
    std::map<const FleetTypeBinding*, gc::ProductionOffer> admissions;
    std::map<const units::GalacticType*, units::GalacticType> adjusted_types;
    std::map<std::pair<const CampaignPlayerBinding*, std::string_view>, Fixed> corruption_factors; // the tags are literals
    std::optional<bool> tutorial;
    const units::GalacticType* type(const Prepared& p, const FleetTypeBinding& binding) {
#if defined(EAWR_TEST_LEGACY_OFFER)
        return p.starting.types.find(binding.original_type);
#else
        const auto [it, inserted] = types.try_emplace(&binding, nullptr);
        if (inserted) it->second = p.starting.types.find(binding.original_type);
        return it->second;
#endif
    }
    const std::vector<const data::Definition*>& original(const Prepared& p, const units::GalacticType& type) {
        const auto [it, inserted] = type_layers.try_emplace(&type);
        if (inserted) it->second = layers(p.catalog, type.name, data::Category::game_object);
        return it->second;
    }
    const std::vector<const data::Definition*>& faction(const Prepared& p, const std::string& name) {
        const auto [it, inserted] = faction_layers.try_emplace(name);
        if (inserted) it->second = layers(p.catalog, name, data::Category::faction);
        return it->second;
    }
    const data::galactic::Planet* planet(const Prepared& p, const CampaignSetupPlan& plan, gc::PlanetId id) {
        const auto [it, inserted] = planets.try_emplace(id, nullptr);
        if (inserted) it->second = planet_source(p, plan, id);
        return it->second;
    }
    const CampaignPlayerBinding* player(const CampaignSetupPlan& plan, gc::PlayerId id) {
        const auto [it, inserted] = players.try_emplace(id, nullptr);
        if (inserted) it->second = player_source(plan, id);
        return it->second;
    }
    const units::GalacticType& adjusted(const Prepared& p, const units::GalacticType& type) {
        const auto [it, inserted] = adjusted_types.try_emplace(&type, type);
        if (inserted) it->second.build_time_seconds = gc::production_product(
            type.build_time_seconds.value_or(Fixed{}), p.production_speed);
        return it->second;
    }
};
// #8161: a type authored for a build tab (Build_Tab_*) that production never offers is reported, never dropped silently.
// "Not offered" means one of: no cost of at least 1 (rule WGEP-158/159 price clause), neither the ground nor the space
// build-domain gate (WGEP-158..160), no production row at all, or a row that cannot be built directly (WGEP-18/20). One code
// (EAWR-LOAD-1240), one note per type.
bool built_in_space_gate(const units::GalacticType& type) {
    return type.build_cost_credits.value_or(Fixed{}).raw() >= Fixed::scale
        && (type.required_star_base_level.value_or(0) != 0
            || (behaves(type, "DUMMY_STAR_BASE") && type.base_level.value_or(0) == 1));
}
// Why a type's production row is never on a build list, or an empty reason when it is. `member`: a direct company or squadron
// member of another type. The original refuses every case but the last, which no rule we have covers.
struct RowBlock { const char* reason{}; core::LoadCategory category{core::LoadCategory::retail_accepts}; };
RowBlock row_block(const units::GalacticType& type, const gc::ProductionOffer& row, const bool member) {
    if (row.cinematic) return {"Cinematic_Object_Only keeps it off every build list (WGEP-18)"};
    if (row.direct_build_allowed) return {};
    if (behaves(type, "DUMMY_GROUND_BASE")) return {"a ground base type is never bought (WGEP-18)"};
    if (member) return {"a company or squadron member is not built on its own (WGEP-20)"};
    if (behaves(type, "TRANSPORT")) return {"a transport is not built on its own (WGEP-20)"};
    return {"its Behavior names no role that production builds (DUMMY_*)", core::LoadCategory::unknown_degrade};
}
const char* unoffered_reason(const units::GalacticType& type, const bool has_row) {
    if (type.build_cost_credits.value_or(Fixed{}).raw() < Fixed::scale) return "Build_Cost_Credits is below 1";
    if (!units::built_on_ground(type) && !built_in_space_gate(type))
        return "the build-domain gate refuses it (no nonzero Required_Ground_Base_Level / Required_Star_Base_Level, not a structure)";
    if (!has_row) return "no production row was built for it";
    return nullptr;
}
void note_unoffered_build_tab(const Prepared& p, OfferMemo& memo, const units::GalacticType& type, const RowBlock* row) {
    const char* reason = unoffered_reason(type, row != nullptr);
    auto category = core::LoadCategory::retail_accepts;
    if (!reason && row) { reason = row->reason; category = row->category; }
    if (!reason) return;
    static constexpr const char* tabs[] = {"Build_Tab_Land_Units", "Build_Tab_Space_Units", "Build_Tab_Heroes",
        "Build_Tab_Special_Structures", "Build_Tab_Outpost", "Build_Tab_Space_Station"};
    const auto& original = memo.original(p, type);
    for (const auto* tab : tabs) {
        const auto* node = data::retail::single(original, tab);
        if (!node) continue;
        data::tag_trace::used(node);
        const auto flag = data::retail::boolean(node->raw_text);
        if (!flag || !*flag) continue;
        campaign_unoffered_type_note(&p.load_buffer, p.catalog, type, *node, reason, category);
        return;
    }
}
// The part of a type's production row that no planet, owner or price changes, resolved once.
core::Result<const gc::ProductionOffer*> type_admission(const Prepared& p, const FleetTypeBinding& binding,
    const units::GalacticType& type, OfferMemo& memo) {
    const bool station = behaves(type, "DUMMY_STAR_BASE");
    auto cached = memo.admissions.find(&binding);
    if (cached == memo.admissions.end()) {
        gc::ProductionOffer admission; admission.type = binding.id;
        const bool company = behaves(type, "DUMMY_GROUND_COMPANY");
        const bool squadron = behaves(type, "DUMMY_SPACE_FIGHTER_SQUADRON");
        const bool ground_structure = behaves(type, "DUMMY_GROUND_STRUCTURE");
        const bool orbital_structure = behaves(type, "DUMMY_ORBITAL_STRUCTURE");
        const bool ground_base = behaves(type, "DUMMY_GROUND_BASE");
        const bool ordinary_ship = behaves(type, "DUMMY_STARSHIP");
        admission.domain = units::built_on_ground(type) ? gc::ProductionDomain::ground : gc::ProductionDomain::space;
        // A star base is a space product. The load fixup (WGEP-158) builds an object with the star-base role but no authored
        // base level on the ground (a mod's faction pad); there it is an ordinary ground structure.
        const bool space_station = station && admission.domain == gc::ProductionDomain::space;
        admission.kind = type.build_advances_tech_level.value_or(0) > 0 ? gc::ProductionKind::technology
            : space_station ? gc::ProductionKind::starbase : station || ground_structure || orbital_structure
            ? gc::ProductionKind::structure : gc::ProductionKind::unit;
        admission.direct_build_allowed = station || ground_structure || orbital_structure || ordinary_ship || company || squadron;
        if (ground_base) admission.direct_build_allowed = false;
        if (admission.kind == gc::ProductionKind::technology) {
            admission.direct_build_allowed = true; admission.target_tech = *type.build_advances_tech_level;
        }
        const auto& original = memo.original(p, type);
        if (const auto* node = data::retail::single(original, "Cinematic_Object_Only")) {
            data::tag_trace::used(node); const auto flag = data::retail::boolean(node->raw_text);
            if (!flag) return refuse<const gc::ProductionOffer*>("invalid cinematic flag");
            admission.cinematic = *flag;
        } // WGS-90: fresh false.
        if (const auto* node = data::retail::single(original, "Build_Can_Be_Unlocked_By_Slicer")) {
            data::tag_trace::used(node); const auto flag = data::retail::boolean(node->raw_text);
            if (!flag) return refuse<const gc::ProductionOffer*>("invalid slicer flag");
            admission.slicer_unlockable = *flag;
        }
        const auto* limit = data::retail::single(original, "Build_Max_Instances_Per_Planet");
        admission.planet_limit = limit ? data::retail::integer_constant(limit->raw_text) : -1; // LSA-06
        for (const auto& name : type.required_orbiting_units) {
            const auto id = p.identity(name);
            if (!id) {
                // CGS-07: a name that resolves to no object is a null reference; the eligibility check skips it.
                p.note("campaign_unresolved_prerequisite", type.name + ": Required_Orbiting_Units names " + p.unresolved(name)
                    + "; the entry is ignored (CGS-07)");
                continue;
            }
            admission.required_orbiting_units.push_back(id);
        }
        auto structures = resolve_structure_requirements(type.required_special_structures,
            [&](const std::string_view name) { return p.identity(name); });
        if (!structures) return core::Result<const gc::ProductionOffer*>::failure(structures.error());
        for (const auto& name : structures.value().ignored)
            p.note("campaign_unresolved_prerequisite", type.name + ": Required_Special_Structures names " + p.unresolved(name)
                + "; the null entry follows the positional eligibility rule (CGS-07, RGC-09)");
        admission.required_structures = std::move(structures.value().groups);
        cached = memo.admissions.emplace(&binding, std::move(admission)).first;
    }
    return core::Result<const gc::ProductionOffer*>::success(&cached->second);
}
#if defined(EAWR_TEST_LEGACY_OFFER)
#include "../../tests/galactic/offer_reference.inc"
#else
// The price and time factors of one offer (WGEP-29/32..34).
core::Result<ProductionPreparation> offer_quantities(const Prepared& p, const CampaignSetupPlan& plan,
    const gc::GalacticSetup& setup, const gc::PlanetProduction& location, const CampaignPlayerBinding& owner,
    const units::GalacticType& type, const gc::ProductionOffer& admission, const bool affiliated, OfferMemo& memo) {
    ProductionPreparation quantities;
    quantities.price_multiplier = quantities.time_multiplier = quantities.tech_purchase_multiplier = one;
    quantities.corruption_price_multiplier = quantities.corruption_time_multiplier = one;
    const auto corruption_factor = [&](const std::string_view tag) -> core::Result<Fixed> {
        const auto cache_key = std::pair{&owner, tag};
        if (const auto at = memo.corruption_factors.find(cache_key); at != memo.corruption_factors.end())
            return core::Result<Fixed>::success(at->second);
        const auto* node = data::retail::single(memo.faction(p, owner.faction), tag);
        auto factor = one; // WGS-94: empty fresh vector getter fallback.
        if (node) {
            data::tag_trace::used(node); const auto entries = words(node->raw_text);
            if (!entries.empty()) {
                const auto value = data::retail::float_value(entries.front());
                if (!value) return refuse<Fixed>("invalid corruption factor");
                factor = value->value;
            }
        }
        memo.corruption_factors.emplace(cache_key, factor);
        return core::Result<Fixed>::success(factor); // Fresh uncorrupted planet, WGEP-29/32.
    };
    const auto* faction_data = p.data.faction(owner.faction);
    if (!faction_data || !faction_data->benefits_from_corruption) return refuse<ProductionPreparation>("unbound corruption eligibility");
    if (!*faction_data->benefits_from_corruption && affiliated) {
        auto price = corruption_factor("Corruption_Galactic_Production_Price_Multipliers");
        auto time = corruption_factor("Corruption_Galactic_Production_Time_Multipliers");
        if (!price) return core::Result<ProductionPreparation>::failure(price.error());
        if (!time) return core::Result<ProductionPreparation>::failure(time.error());
        quantities.corruption_price_multiplier = price.value(); quantities.corruption_time_multiplier = time.value();
    }
    quantities.ai_time_multiplier = human(setup, location.target_owner) ? one : p.ai_time;
    quantities.base_tech_multiplier = one;
    const auto difference = location.space_level - type.tech_level.value_or(0) - 1;
    if (admission.domain == gc::ProductionDomain::space && location.space_level > 0 && difference >= 0)
        quantities.base_tech_multiplier = p.base_time[static_cast<std::size_t>(std::min<std::int64_t>(difference, 4))];
    quantities.factory_count = 1;
    if (type.build_time_reduced_by_multiple_factories.value_or(false)) {
        std::int64_t count{};
        for (const auto& group : admission.required_structures) for (const auto id : group)
            count += static_cast<std::int64_t>(std::count_if(location.objects.begin(), location.objects.end(),
                [&](const auto& object) { return object.type == id && object.kind == gc::ProductionKind::structure; }));
        quantities.factory_count = std::max<std::int64_t>(1, count);
    }
    if (!memo.tutorial) {
        const auto* campaign = p.data.campaign(plan.campaign_name());
        memo.tutorial = campaign && campaign->tutorial.value_or(false);
    }
    quantities.tutorial = *memo.tutorial;
    return core::Result<ProductionPreparation>::success(std::move(quantities));
}
core::Result<gc::ProductionOffer> offer(const Prepared& p, const CampaignSetupPlan& plan,
    const gc::GalacticSetup& setup, const gc::PlanetProduction& location,
    const FleetTypeBinding& binding, const units::GalacticType& type, OfferMemo& memo) {
    const auto* owner = memo.player(plan, location.target_owner);
    if (!owner) return refuse<gc::ProductionOffer>("production owner is unbound");
    const auto shared = type_admission(p, binding, type, memo);
    if (!shared) return core::Result<gc::ProductionOffer>::failure(shared.error());
    auto admission = *shared.value();
    admission.affiliated = contains(type.affiliation, owner->faction);
    const auto* source = memo.planet(p, plan, location.planet);
    if (!source) return refuse<gc::ProductionOffer>("unbound production planet");
    if (!type.required_planets.empty() && !contains(type.required_planets, source->name)) admission.direct_build_allowed = false;
    // WGEP-158..160: an authored positive cost never admits alone. Ground construction also needs a nonzero
    // required ground-base level or the ground-structure role; space construction a nonzero required
    // starbase level or the level-one starbase role. Heroes and variants follow their own resolved tags,
    // so a mod that authors a level makes them buildable. Every reader of the offer table (human list,
    // queue command, Lua production, AI producer options) sees this through the shared admission.
    const bool positive_cost = type.build_cost_credits.value_or(Fixed{}).raw() >= Fixed::scale;
    const bool built_on_ground = units::built_on_ground(type);
    const bool built_in_space = positive_cost
        && (type.required_star_base_level.value_or(0) != 0
            || (type.base_level.value_or(0) == 1 && behaves(type, "DUMMY_STAR_BASE")));
    if (!built_on_ground && !built_in_space) admission.direct_build_allowed = false;
    auto quantities = offer_quantities(p, plan, setup, location, *owner, type, admission, admission.affiliated, memo);
    if (!quantities) return core::Result<gc::ProductionOffer>::failure(quantities.error());
    // WGEP-92: consume constructor defaults without mutating original facts.
    return prepare_production_offer(memo.adjusted(p, type), std::move(admission), quantities.value(), &p.load_buffer);
}
// The unrounded price and the time of one offer, for the income table: the two values offer() gives, without building the
// offer again. The production step has already refused, reported and traced everything about the same planet and type.
core::Result<std::pair<Fixed, Fixed>> offer_price_and_seconds(const Prepared& p, const CampaignSetupPlan& plan,
    const gc::GalacticSetup& setup, const gc::PlanetProduction& location,
    const FleetTypeBinding& binding, const units::GalacticType& type, OfferMemo& memo) {
    using Basis = core::Result<std::pair<Fixed, Fixed>>;
    const auto* owner = memo.player(plan, location.target_owner);
    if (!owner) return refuse<std::pair<Fixed, Fixed>>("production owner is unbound");
    const auto shared = type_admission(p, binding, type, memo);
    if (!shared) return Basis::failure(shared.error());
    if (!memo.planet(p, plan, location.planet)) return refuse<std::pair<Fixed, Fixed>>("unbound production planet");
    const auto quantities = offer_quantities(p, plan, setup, location, *owner, type, *shared.value(),
        contains(type.affiliation, owner->faction), memo);
    if (!quantities) return Basis::failure(quantities.error());
    const auto& adjusted = memo.adjusted(p, type);
    const auto seconds = production_seconds(adjusted, quantities.value());
    if (!seconds) return refuse<std::pair<Fixed, Fixed>>("production time of " + type.name + " cannot be divided by its factories");
    return Basis::success({gc::production_product(adjusted.build_cost_credits.value_or(Fixed{}),
        *quantities.value().corruption_price_multiplier), *seconds});
}
#endif
// #12847: whether planets whose offers take equal inputs share one table. The test-only reference works every planet out by itself.
#if defined(EAWR_TEST_LEGACY_OFFER)
constexpr bool share_equal_planets = false;
#else
constexpr bool share_equal_planets = true;
#endif
// Everything that the offers of one planet take from it. A new use of the planet in offer(), offer_quantities() or
// complete_production() belongs here too: planets that are equal in all of these share their rows.
struct OfferInputs {
    gc::PlayerId owner{};                 // affiliation, corruption factors and the human's or the AI's build time
    std::int64_t space_level{};           // the starbase level against a type's tech level
    std::vector<gc::TypeId> factories;    // ascending: each structure whose type a factory count reads
    std::vector<gc::TypeId> named_by;     // ascending: the types whose Required_Planets names the planet
    std::vector<gc::TypeId> placed;       // ascending: the types with an initial placement here
    auto operator<=>(const OfferInputs&) const = default;
};
// Which structure types and which planet names the types of this campaign read. It reports nothing: what is wrong with a type is
// refused or noted when its first offer is worked out.
class OfferInputReader {
public:
    OfferInputReader(const Prepared& p, OfferMemo& memo) {
        for (const auto& binding : p.starting.bindings) {
            const auto* type = memo.type(p, binding);
            if (!type) continue;
            for (const auto& name : type->required_planets) named_by_[key(name)].insert(binding.id);
            if (!type->build_time_reduced_by_multiple_factories.value_or(false)) continue;
            const auto structures = resolve_structure_requirements(type->required_special_structures,
                [&](const std::string_view name) { return p.identity(name); });
            if (structures) for (const auto& group : structures.value().groups) counted_.insert(group.begin(), group.end());
        }
    }
    // The inputs of the price and the time alone; nothing for an unbound planet, whose offers are refused one by one.
    std::optional<OfferInputs> quantities(const Prepared& p, const CampaignSetupPlan& plan, const gc::PlanetProduction& location,
        OfferMemo& memo) const {
        if (!memo.planet(p, plan, location.planet)) return std::nullopt;
        OfferInputs result; result.owner = location.target_owner; result.space_level = location.space_level;
        for (const auto& object : location.objects)
            if (object.kind == gc::ProductionKind::structure && counted_.contains(object.type)) result.factories.push_back(object.type);
        std::sort(result.factories.begin(), result.factories.end());
        return result;
    }
    // `marked`: the planet's rows from before, of which the first of each type says whether it was initially placed.
    std::optional<OfferInputs> rows(const Prepared& p, const CampaignSetupPlan& plan, const gc::PlanetProduction& location,
        const std::vector<gc::ProductionOffer>& marked, OfferMemo& memo) const {
        auto result = quantities(p, plan, location, memo);
        if (!result) return result;
        if (const auto at = named_by_.find(key(memo.planet(p, plan, location.planet)->name)); at != named_by_.end())
            result->named_by.assign(at->second.begin(), at->second.end());
        std::set<gc::TypeId> seen;
        for (const auto& row : marked) if (seen.insert(row.type).second && row.initially_placed) result->placed.push_back(row.type);
        std::sort(result->placed.begin(), result->placed.end());
        return result;
    }
private:
    std::set<gc::TypeId> counted_;
    std::map<std::string, std::set<gc::TypeId>> named_by_;
};
core::Result<bool> fleet_skips(const Prepared& p, const gc::GalacticSetup& setup, const gc::Fleet& fleet) {
    if (!setup.movement) return refuse<bool>("missing movement contents");
    std::vector<gc::FleetMember> pending(fleet.members.rbegin(), fleet.members.rend());
    std::set<sim::EntityId> seen; bool any = false;
    while (!pending.empty()) {
        const auto member = pending.back(); pending.pop_back();
        if (!seen.insert(member.id).second) return refuse<bool>("repeated or cyclic fleet contents");
        const auto binding = std::find_if(p.starting.bindings.begin(), p.starting.bindings.end(),
            [&](const auto& b) { return b.id == member.type; });
        if (binding == p.starting.bindings.end()) return refuse<bool>("unbound live fleet member");
        const auto* type = p.starting.types.find(binding->original_type);
        const auto contents = std::find_if(setup.movement->contents.begin(), setup.movement->contents.end(),
            [&](const auto& c) { return c.container == member.id; });
        if (behaves(*type, "TRANSPORT") && (contents == setup.movement->contents.end() || contents->children.empty()))
            return core::Result<bool>::success(false);
        if (contents != setup.movement->contents.end()) {
            pending.insert(pending.end(), contents->children.rbegin(), contents->children.rend()); continue;
        }
        const auto runtime = std::find_if(p.starting.runtime_types.begin(), p.starting.runtime_types.end(),
            [&](const auto& r) { return r.type == member.type; });
        if (runtime == p.starting.runtime_types.end()) return refuse<bool>("missing initial combat skip fact");
        any = true; if (!runtime->skips_combat) return core::Result<bool>::success(false);
    }
    return core::Result<bool>::success(any);
}
core::Result<gc::ProductionSetup> complete_production(const Prepared& p, const CampaignSetupPlan& plan,
    const gc::GalacticSetup& setup, const bool share = share_equal_planets) {
    if (!setup.production || !setup.control || !setup.player_economy) return refuse<gc::ProductionSetup>("missing post-placement production state");
    auto production = *setup.production;
    production.technology_types.clear();
    // WGEP-147: use every registered original, not the reachable build graph.
    for (const auto& binding : plan.type_bindings()) {
        const auto* type = plan.original_type(binding.id);
        if (!type) return refuse<gc::ProductionSetup>("missing registered technology type");
        gc::TechnologyType row;
        row.type = binding.id; row.tech = type->tech_level.value_or(0);
        row.initially_locked = type->build_initially_locked.value_or(false);
        const auto original = layers(p.catalog, type->name, data::Category::game_object);
        if (const auto* node = data::retail::single(original, "Build_Can_Be_Unlocked_By_Slicer")) {
            data::tag_trace::used(node); const auto flag = data::retail::boolean(node->raw_text);
            if (!flag) return refuse<gc::ProductionSetup>("invalid registered slicer flag");
            row.slicer_unlockable = *flag;
        }
        const auto authored_tech = row.tech;
        row.tech = std::clamp(row.tech, static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::min()),
            static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::max()));
        if (authored_tech < 0 || row.tech != authored_tech) campaign_type_note(&p.load_buffer, "EAWR-LOAD-1001", *type,
            "Tech_Level", std::to_string(authored_tech), std::to_string(row.tech), "LSA-09: signed technology reaches availability comparison",
            core::LoadCategory::retail_accepts, core::LoadAction::accepted);
        for (const auto& owner : plan.player_bindings())
            if (contains(type->affiliation, owner.faction)) row.affiliated_players.push_back(owner.player.player_id);
        std::sort(row.affiliated_players.begin(), row.affiliated_players.end());
        production.technology_types.push_back(std::move(row));
    }
    std::sort(production.technology_types.begin(), production.technology_types.end(),
        [](const auto& a, const auto& b) { return a.type < b.type; });
    std::set<gc::TypeId> direct_members;
    for (const auto& type : p.starting.types.types) {
        for (const auto& name : type.company_units) direct_members.insert(p.identity(name));
        for (const auto& name : type.squadron_units) direct_members.insert(p.identity(name));
    }
    OfferMemo memo;
    std::map<gc::TypeId, RowBlock> rows_built; // from the type alone: Required_Planets also closes a row, but only on the other planets
    std::optional<OfferInputReader> reader; if (share) reader.emplace(p, memo);
    std::map<OfferInputs, std::size_t> tables; // the planet whose rows were worked out for these inputs
    for (std::size_t i = 0; i < production.planets.size(); ++i) {
        auto& location = production.planets[i]; const auto& control = setup.control->planets[i]; const auto& state = setup.control->state[i];
        location.target_owner = state.target_player; location.starbase_owner = control.starbase.owner;
        location.ground_occupier = state.controller; location.orbit_occupier = state.orbital_player;
        location.ground_level = control.ground_base.level; location.space_level = control.starbase.level;
        location.landed_transports = static_cast<std::int64_t>(control.landed.size());
        const auto marked = location.offers; location.offers.clear();
        if (reader) if (auto inputs = reader->rows(p, plan, location, marked, memo)) {
            const auto [at, first] = tables.try_emplace(std::move(*inputs), i);
            if (!first) { location.offers = production.planets[at->second].offers; continue; }
        }
        for (const auto& binding : p.starting.bindings) {
            const auto* type = memo.type(p, binding);
            if (!type) return refuse<gc::ProductionSetup>("missing production original type");
            if (type->build_cost_credits.value_or(Fixed{}).raw() <= 0 && !type->build_requires_initial_placement.value_or(false)) continue;
            auto built = offer(p, plan, setup, location, binding, *type, memo);
            if (!built) return core::Result<gc::ProductionSetup>::failure(built.error());
            auto value = std::move(built).value();
            const bool member = direct_members.contains(binding.id);
            if (member || behaves(*type, "TRANSPORT")) value.direct_build_allowed = false; // WGEP-20.
            const auto before = std::find_if(marked.begin(), marked.end(), [&](const auto& m) { return m.type == binding.id; });
            value.initially_placed = before != marked.end() && before->initially_placed;
            if (!rows_built.contains(binding.id)) {
                const auto own = type_admission(p, binding, *type, memo);
                if (!own) return core::Result<gc::ProductionSetup>::failure(own.error());
                auto alone = *own.value();
                if (member || behaves(*type, "TRANSPORT")) alone.direct_build_allowed = false; // WGEP-20, as above.
                rows_built.emplace(binding.id, row_block(*type, alone, member));
            }
            location.offers.push_back(std::move(value));
        }
    }
    // #8161: every type authored for a build tab that is not offered is reported once, whatever the reason (EAWR-LOAD-1240).
    if (!production.planets.empty()) for (const auto& binding : p.starting.bindings) {
        const auto* type = memo.type(p, binding);
        if (!type) continue;
        const auto row = rows_built.find(binding.id);
        note_unoffered_build_tab(p, memo, *type, row == rows_built.end() ? nullptr : &row->second);
    }
    for (auto& player : production.players) {
        const auto economy = std::find_if(setup.player_economy->players.begin(), setup.player_economy->players.end(),
            [&](const auto& e) { return e.player == player.player; });
        if (economy == setup.player_economy->players.end()) return refuse<gc::ProductionSetup>("unbound production player economy");
        auto account = *economy;
        // WGS-13: startup current was assigned before its authored maximum;
        // replay that unlock pass without reclamping the retained current.
        account.maximum_tech = std::max(account.current_tech, account.maximum_tech);
        auto assigned = gc::assign_technology(account, player, production.technology_types, account.current_tech, true);
        if (!assigned) return core::Result<gc::ProductionSetup>::failure(assigned.error());
    }
    production.fleet_blockers.emplace();
    for (const auto& fleet : setup.fleets) {
        auto skips = fleet_skips(p, setup, fleet);
        if (!skips) return core::Result<gc::ProductionSetup>::failure(skips.error());
        production.fleet_blockers->push_back({fleet.id, false, skips.value(), true}); // WGEP-24 fresh fleet declaration.
    }
    return core::Result<gc::ProductionSetup>::success(std::move(production));
}
core::Result<CampaignPlacementContext> prepare_context(const vfs::Vfs& filesystem,
    Prepared& p, const CampaignSetupPlan& plan) {
    CampaignPlacementContext context;
    std::vector<MovementPlayerBinding> players;
    for (const auto& binding : plan.player_bindings()) players.push_back({binding.player.player_id, binding.faction});
    auto movement = prepare_initial_movement_inputs(p.starting, p.data, players, &p.load_buffer);
    if (!movement) return core::Result<CampaignPlacementContext>::failure(movement.error());
    context.movement.types = movement.value().types; context.movement.players = movement.value().players;
    context.movement.mode_modifier = movement.value().base_mode_modifier;
    std::vector<RaidFactionBinding> raid_factions;
    for (const auto& binding : plan.player_bindings()) raid_factions.push_back({binding.player.faction_id, binding.faction});
    auto raid = build_raid_inputs(p.starting.types, p.data, p.starting.bindings, raid_factions, &p.load_buffer);
    if (!raid) return core::Result<CampaignPlacementContext>::failure(raid.error());
    context.movement.raid = std::move(raid).value();
    context.control.relations = p.relations.control;
    context.production.maximum_human_queue = p.human_queue_cap; // WGEP-27 / PU-14: Max_Build_Queue, see prepare_live_resources
    context.production.fleet_blockers.emplace();
    for (const auto& binding : plan.player_bindings()) {
        const auto* faction = p.data.faction(binding.faction);
        if (!faction) return refuse<CampaignPlacementContext>("missing faction " + binding.faction);
        context.control.players.push_back({binding.player.player_id, faction->is_neutral.value_or(false),
            faction->is_playable.value_or(false), binding.player.faction_id});
        context.census.players.push_back(prepare_census_player(*faction, binding.player.player_id, {}));
        if (context.census.players.back().ai_uses_cap)
            return refuse<CampaignPlacementContext>("campaign_ai_population_usability: explicit AI usability producer required");
        gc::ProductionPlayer production; production.player = binding.player.player_id;
        production.human = human(plan.galaxy(), production.player);
        production.pay_as_you_go = !production.human || p.pay_as_you_go;
        production.uses_population_cap = production.human || context.census.players.back().ai_uses_cap; // WGEP-50/69.
        context.production.players.push_back(std::move(production));
    }
    std::vector<ControlTypeBinding> control_types;
    auto identities = census_identities(p.starting.bindings);
    if (!identities) return core::Result<CampaignPlacementContext>::failure(identities.error());
    for (std::size_t i = 0; i < p.starting.bindings.size(); ++i) {
        const auto& binding = p.starting.bindings[i]; const auto* type = p.starting.types.find(binding.original_type);
        if (!type) return refuse<CampaignPlacementContext>("unbound original type");
        auto census = prepare_bound_census_type(*type, binding.id, identities.value(), &p.load_buffer);
        if (!census) return core::Result<CampaignPlacementContext>::failure(census.error());
        context.census.types.push_back(std::move(census).value());
        control_types.push_back({binding.id, binding.original_type, p.starting.runtime_types[i].skips_combat, false});
    }
    std::vector<ControlObjectBinding> control_planets, control_routes;
    gc::TypeId planet_type = plan.type_bindings().empty() ? 1 : plan.type_bindings().back().id + 1;
    for (const auto& location : plan.locations()) {
        if (!location.planet) continue;
        const auto* source = p.data.planet(location.original_type);
        if (!source) return refuse<CampaignPlacementContext>("missing planet " + location.original_type);
        const auto original = layers(p.catalog, source->name, data::Category::game_object);
        if (data::retail::single(original, "Planet_Max_Political_Control_For_Faction"))
            return refuse<CampaignPlacementContext>("campaign_planet_caps: explicit authoring needs its owning producer");
        const auto strength = number(data::retail::single(original, "Force_Strength"), Fixed{});
        if (!strength) return core::Result<CampaignPlacementContext>::failure(strength.error());
        if (strength.value().raw() != 0) {
            // CGS-16: fiscal profiles already resolve inherited planet and faction alignment.
            if (!plan.fiscal() || !plan.fiscal()->contributions)
                return refuse<CampaignPlacementContext>("missing planet control alignment profiles");
            const auto& income = *plan.fiscal()->contributions;
            const auto profile = std::find_if(income.planets.begin(), income.planets.end(),
                [&](const auto& row) { return row.planet == location.planet->id; });
            const auto* bonus = p.data.constant("MaxInfluenceTransitionAlignmentBonus");
            const auto* penalty = p.data.constant("MaxInfluenceTransitionAlignmentPenalty");
            // #10518: an omitted maximum keeps the code default of 0.
            if (profile == income.planets.end() || (bonus && !bonus->number) || (penalty && !penalty->number))
                return refuse<CampaignPlacementContext>("missing planet control alignment inputs");
            for (const auto& faction : income.factions) {
                const auto player = std::find_if(context.control.players.begin(), context.control.players.end(),
                    [&](const auto& row) { return row.player == faction.player; });
                if (player == context.control.players.end()) return refuse<CampaignPlacementContext>("unbound alignment faction");
                if (player->neutral) continue; // RGC-17: faction identity, not its alignment enum.
                const bool like = faction.alignment == profile->alignment;
                auto multiplier = prepare_control_alignment_multiplier(strength.value(), like,
                    like ? (bonus ? *bonus->number : Fixed{}) : (penalty ? *penalty->number : Fixed{}));
                if (!multiplier) return core::Result<CampaignPlacementContext>::failure(multiplier.error());
                if (multiplier.value() == one) continue;
                context.control.alignment_modifiers.push_back({location.planet->id, faction.player, multiplier.value()});
            }
        }
        gc::ControlPlanet control; control.planet = location.planet->id; control.type = planet_type;
        control.surface_accessible = source->planet_surface_accessible.value_or(true); // WGS-92 constructor.
        control.retains_residual = source->planet_retains_residual_influence.value_or(true); // WGS-92 constructor.
        control.leaning = source->political_control.value_or(Fixed{});
        if (!source->political_faction.empty()) {
            const auto leaning = std::find_if(plan.player_bindings().begin(), plan.player_bindings().end(),
                [&](const auto& b) { return key(b.faction) == key(source->political_faction); });
            if (leaning == plan.player_bindings().end()) return refuse<CampaignPlacementContext>("unbound planet political faction");
            control.leaning_player = leaning->player.player_id;
        }
        auto reward = Fixed::from_integer(source->planet_capture_bonus_reward.value_or(0)); // WGS-90 constructor.
        if (!reward) return core::Result<CampaignPlacementContext>::failure(reward.error());
        control.capture_reward = reward.value();
        // WGM-66: no production controller at the start; the control service derives it from the queues every tick.
        context.control.planets.push_back(control); control_planets.push_back({control.planet, source->name});
        gc::PlanetProduction production; production.planet = control.planet;
        production.target_owner = location.initial_owner;
        production.maximum_space_level = source->max_space_base.value_or(5); // WGS-90 constructor.
        production.ground_slots = source->special_structures_land.value_or(3); // WGS-90 constructor.
        production.space_slots = source->special_structures_space.value_or(3); // WGS-90 constructor.
        production.maximum_ground_forces = 0; // installed from the control constant below.
        production.enabled = true; production.surface_accessible = control.surface_accessible;
        context.production.planets.push_back(std::move(production));
        // WGP-191: planets have resolved object data but are intentionally
        // absent from the ordinary starting-force type table.
        std::optional<Fixed> history_power;
        if (!original.empty()) {
            auto power = number(data::retail::single(original, "AI_Combat_Power"), Fixed{});
            if (!power) return core::Result<CampaignPlacementContext>::failure(power.error());
            history_power = power.value();
        }
        auto census = prepare_census_planet(*source, planet_type, history_power, &p.load_buffer);
        if (!census) return core::Result<CampaignPlacementContext>::failure(census.error());
        context.census.types.push_back(std::move(census).value());
        context.location_originals.push_back({control.planet, planet_type, location.initial_owner, control.planet, 0, false, false, 0, 0, gc::ActorCombatRole::unavailable, {}, {}});
        if (!p.identities.emplace(key(source->name), planet_type++).second)
            return refuse<CampaignPlacementContext>("planet and ordinary original identities overlap");
        if (source->galactic_model_name.empty()) return refuse<CampaignPlacementContext>("campaign_planet_model_bounds: missing model " + source->name);
        auto geometry = assets::load_named_model(filesystem, source->galactic_model_name, "campaign planet");
        if (!geometry) {
            // CGS-23: a galactic planet model that fails to load (any load_model error) is a logged load error, not a start
            // failure. The planet keeps a zero collision radius (EAWR recovery policy; the debug build's handling of a
            // missing planet model is unverified) and the miss is listed as a load note.
            core::LoadNote note;
            note.code = geometry.error().code;
            note.classification = core::LoadCategory::unknown_degrade;
            note.file = source->file;
            note.object = source->name;
            note.tag = "Galactic_Model_Name";
            note.authored_value = source->galactic_model_name;
            note.action = core::LoadAction::default_used;
            note.effective_value = "zero collision radius";
            note.diagnostic_code = geometry.error().code;
            note.message = geometry.error().message;
            p.load_buffer.append(std::move(note));
            context.movement.planets.push_back({control.planet, Fixed{}, false});
            continue;
        }
        auto bounds = prepare_initial_movement_planet(control.planet, geometry.value(), source->scale_factor.value_or(one));
        if (!bounds) return core::Result<CampaignPlacementContext>::failure(bounds.error());
        context.movement.planets.push_back(bounds.value());
    }
    const auto* campaign = p.data.campaign(plan.campaign_name());
    if (!campaign || plan.route_names().size() != plan.galaxy().routes.size())
        return refuse<CampaignPlacementContext>("unbound campaign route authoring");
    for (std::size_t i = 0; i < plan.galaxy().routes.size(); ++i) {
        const auto& route = plan.galaxy().routes[i];
        const auto* source = p.data.trade_route(plan.route_names()[i]); // WGS-01 authored graph order.
        if (!source) return refuse<CampaignPlacementContext>("missing route control input");
        if (!source->political_control_gain)
            p.note("campaign_route_control_default", source->name + ": omitted Political_Control_Gain; using 0");
        context.control.routes.push_back({route.id, source->political_control_gain.value_or(Fixed{})});
        control_routes.push_back({route.id, source->name});
    }
    // Binding overlays authored values. Omission defaults are already resolved
    // above, so pass an immutable copy with those planet/route values installed.
    auto effective = p.data;
    for (auto& source : effective.planets) {
        source.political_control = source.political_control.value_or(Fixed{});
        source.planet_capture_bonus_reward = source.planet_capture_bonus_reward.value_or(0);
    }
    for (auto& source : effective.trade_routes)
        source.political_control_gain = source.political_control_gain.value_or(Fixed{});
    auto bound = bind_control_data(effective, p.starting.types, context.control, control_types, control_planets, control_routes, &p.load_buffer);
    if (!bound) return core::Result<CampaignPlacementContext>::failure(bound.error());
    context.control = std::move(bound).value();
    auto ground = prepare_ground_capability_types(p.starting.types, p.starting.bindings);
    if (!ground) return core::Result<CampaignPlacementContext>::failure(ground.error());
    context.control.ground_capability_types = std::move(ground).value();
    OfferMemo memo;
    std::optional<OfferInputReader> reader; if (share_equal_planets) reader.emplace(p, memo);
    std::map<OfferInputs, const gc::PlanetProduction*> tables;
    for (auto& planet : context.production.planets) {
        planet.maximum_ground_forces = context.control.max_ground_forces;
        if (reader) if (auto inputs = reader->rows(p, plan, planet, {}, memo)) {
            const auto [at, first] = tables.try_emplace(std::move(*inputs), &planet);
            if (!first) { planet.offers = at->second->offers; continue; }
        }
        for (const auto& binding : p.starting.bindings) {
            const auto* type = memo.type(p, binding);
            if (!type) return refuse<CampaignPlacementContext>("missing original offer type");
            if (!type->build_requires_initial_placement.value_or(false)) continue;
            auto prepared = offer(p, plan, plan.galaxy(), planet, binding, *type, memo);
            if (!prepared) return core::Result<CampaignPlacementContext>::failure(prepared.error());
            planet.offers.push_back(std::move(prepared).value());
        }
    }
    for (const auto& player : plan.galaxy().players) for (const auto& planet : plan.galaxy().planets)
        context.movement.access.push_back({player.player_id, planet.id, true, false}); // WGS-90 fresh restriction; conflict set after placement.
    return core::Result<CampaignPlacementContext>::success(std::move(context));
}

core::Result<void> prepare_live_relations(Prepared& p, const data::galactic::GalacticData& data,
    const CampaignSetupPlan& plan) {
    if (auto seats = validate_live_campaign_seats(data, plan.player_bindings(), plan.galaxy().seats); !seats)
        return core::Result<void>::failure(seats.error());
    // Omission defaults do not hide malformed authoring on consumed providers.
    const std::set<std::string> data_inputs{"HYPERSPACE_SPEED_FACTOR", "BENEFITS_FROM_CORRUPTION",
        "MINIMUM_VISIBLE_BASE_LEVEL", "BASE_POPULATION_CAPACITY", "AI_USES_GALACTIC_POP_CAP",
        "PLANET_SURFACE_ACCESSIBLE", "PLANET_RETAINS_RESIDUAL_INFLUENCE", "POLITICAL_CONTROL",
        "PLANET_CAPTURE_BONUS_REWARD", "MAX_SPACE_BASE", "SPECIAL_STRUCTURES_LAND",
        "SPECIAL_STRUCTURES_SPACE", "SCALE_FACTOR", "POLITICAL_CONTROL_GAIN", "GALACTIC_INFLUENCE_RANGE"};
    for (const auto& issue : data.issues) if (issue.kind == data::galactic::IssueKind::bad_value
            && (data_inputs.contains(key(issue.tag)) || key(issue.tag).starts_with("ABILITIES/SYSTEM_SPY_ABILITY/"))) {
        const bool bound_player = std::any_of(plan.player_bindings().begin(), plan.player_bindings().end(),
            [&](const auto& row) { return key(row.faction) == key(issue.owner); });
        const bool bound_planet = std::any_of(plan.locations().begin(), plan.locations().end(),
            [&](const auto& row) { return row.planet && key(row.original_type) == key(issue.owner); });
        const auto* selected = data.campaign(plan.campaign_name());
        if (bound_player || bound_planet || (selected && contains(selected->trade_routes, issue.owner)))
            return refuse<void>("invalid authored " + issue.tag + " on " + issue.owner);
    }
    for (auto& faction : p.data.factions) {
        if (!faction.benefits_from_corruption && std::any_of(plan.player_bindings().begin(), plan.player_bindings().end(),
                [&](const auto& row) { return key(row.faction) == key(faction.name); }))
            p.note("campaign_omitted_faction_tag", faction.name
                + ": Benefits_From_Corruption is omitted; using the false constructor default (WGS-94)");
        faction.hyperspace_speed_factor = faction.hyperspace_speed_factor.value_or(one);
        faction.benefits_from_corruption = faction.benefits_from_corruption.value_or(false);
        faction.minimum_visible_base_level = faction.minimum_visible_base_level.value_or(0);
    }
    if (!plan.fiscal()) return refuse<void>("live root requires fiscal policy");
    if (plan.human_observers().empty())
        return refuse<void>("live root requires a human observer: no active human seat and no single-player reference human");
    auto relations = prepare_initial_campaign_relations(data, plan.player_bindings());
    if (!relations) return core::Result<void>::failure(relations.error());
    p.relations = std::move(relations).value();
    for (const auto& binding : plan.type_bindings())
        if (!p.identities.emplace(key(binding.original_type), binding.id).second)
            return refuse<void>("duplicate ordinary original identity");
    return core::Result<void>::success();
}

core::Result<void> prepare_live_starting_forces(Prepared& p, const data::Catalog& catalog,
    const units::GalacticTypeTable& types, const CampaignSetupPlan& plan, std::span<const std::string> story_units) {
    // WGS-80's dispatcher looks up these two original names explicitly.
    // Bind the reachable startup/production graph, retaining the plan's explicit
    // original IDs. Tactical-only scene companies without strategic carriers are
    // not inputs to a GC census merely because they share an XML behavior token.
    std::set<gc::TypeId> wanted{p.identity("Galactic_Fleet"), p.identity("Galactic_Squadron")};
    for (const auto& force : plan.forces()) wanted.insert(force.type);
    for (const auto& hero : plan.multiplayer_heroes()) wanted.insert(hero.original_type_id);
    for (const auto& placement : plan.initial_placements()) wanted.insert(placement.type);
    for (const auto& binding : plan.type_bindings()) {
        const auto* type = types.find(binding.original_type);
        if (type && ((type->build_cost_credits && type->build_cost_credits->raw() > 0)
                || type->build_requires_initial_placement.value_or(false))) wanted.insert(binding.id);
    }
    // Corruption's authored prerequisite alternatives are canonical original
    // types even when their current owned count is zero. Keep the exact plan IDs.
    for (const auto& location : plan.locations()) if (location.planet) {
        const auto source = layers(catalog, location.original_type, data::Category::game_object);
        for (unsigned slot = 1; slot <= 3; ++slot) {
            const auto prefix = "Corruption_" + std::to_string(slot) + "_";
            if (const auto* node = data::retail::single(source, prefix + "Required_Unit_Type")) {
                if (!data::retail::is_placeholder(node->raw_text)) for (const auto& name : words(node->raw_text)) {
                    const auto id = p.identity(name);
                    if (!id) {
                        p.note("campaign_unresolved_prerequisite", location.original_type + ": " + prefix
                            + "Required_Unit_Type names " + p.unresolved(name) + "; it is not bound (CGS-07)");
                        continue;
                    }
                    wanted.insert(id);
                }
            }
        }
    }
    // Adds everything a set of types needs to be created: company members, squadron members, orbit prerequisites,
    // the transport, the additional creation and the special structures.
    const auto close = [&](std::set<gc::TypeId>& set) -> core::Result<void> {
        std::vector<gc::TypeId> pending(set.begin(), set.end());
        for (std::size_t i = 0; i < pending.size(); ++i) {
            const auto binding = std::lower_bound(plan.type_bindings().begin(), plan.type_bindings().end(), pending[i],
                [](const auto& b, gc::TypeId id) { return b.id < id; });
            if (binding == plan.type_bindings().end() || binding->id != pending[i]) return refuse<void>("unbound reachable original");
            const auto* type = types.find(binding->original_type);
            if (!type) return refuse<void>("missing reachable original");
            auto names = type->company_units;
            names.insert(names.end(), type->squadron_units.begin(), type->squadron_units.end());
            names.insert(names.end(), type->required_orbiting_units.begin(), type->required_orbiting_units.end());
            if (!type->company_transport.empty()) names.push_back(type->company_transport);
            if (!type->additional_creation_type.empty()) names.push_back(type->additional_creation_type);
            for (const auto& name : words(type->required_special_structures)) if (name != "|" && key(name) != "OR") names.push_back(name);
            for (const auto& name : names) {
                const auto id = p.identity(name);
                if (!id) {
                    p.note("campaign_unresolved_dependency", type->name + " depends on " + p.unresolved(name)
                        + "; it is not bound (CGS-07)");
                    continue;
                }
                if (set.insert(id).second) pending.push_back(id);
            }
        }
        return core::Result<void>::success();
    };
    if (auto closed = close(wanted); !closed) return closed;
    // CGS-08: a composite whose members cannot all be resolved is never created, so it takes no part in the census or
    // the production offers.
    for (auto at = wanted.begin(); at != wanted.end();) {
        const auto binding = std::lower_bound(plan.type_bindings().begin(), plan.type_bindings().end(), *at,
            [](const auto& b, gc::TypeId id) { return b.id < id; });
        if (binding != plan.type_bindings().end() && binding->id == *at && !campaign_type_creatable(types, binding->original_type)) {
            p.note("campaign_type_not_creatable", binding->original_type
                + " names a transport or member that resolves to no type; it is never created (CGS-08)");
            at = wanted.erase(at);
        } else ++at;
    }
    // #683: plot-created units join the creation inputs with their dependencies
    // (WST-40). Unbound rewards still decline by name when they run.
    for (const auto& name : story_units) {
        const auto id = p.identity(name);
        if (!id || wanted.contains(id)) continue;
        std::set<gc::TypeId> extra{id};
        if (!close(extra)) continue;
        wanted.insert(extra.begin(), extra.end());
    }
    // GOL-16 (RGC-177): a script's Spawn_Unit creates any loaded type, and its name may only exist at run time (a required
    // module, a joined string), so no scan of scripts can tell which. Every type the creation dispatch makes something
    // from (by its dummy behaviour, or its additional creation) is therefore a creation input, with its members,
    // transport and prerequisites. A type whose authored inputs, or those of a type it needs, are malformed stays out:
    // it must not stop a campaign that never spawns it. What stays unbound creates nothing (CGS-09).
    {
        static constexpr std::array<std::string_view, 6> creatable{"DUMMY_STARSHIP", "DUMMY_GROUND_STRUCTURE",
            "DUMMY_ORBITAL_STRUCTURE", "DUMMY_STAR_BASE", "DUMMY_GROUND_COMPANY", "DUMMY_SPACE_FIGHTER_SQUADRON"};
        std::set<std::string> malformed;
        for (const auto& issue : types.issues) if (issue.kind == data::galactic::IssueKind::bad_value) malformed.insert(key(issue.owner));
        std::map<gc::TypeId, bool> sound; // one check per type, however many composites share it
        const auto usable = [&](const gc::TypeId id) {
            const auto [at, inserted] = sound.try_emplace(id, false);
            if (!inserted) return at->second;
            const auto binding = std::lower_bound(plan.type_bindings().begin(), plan.type_bindings().end(), id,
                [](const auto& b, gc::TypeId wanted_id) { return b.id < wanted_id; });
            if (binding == plan.type_bindings().end() || binding->id != id || malformed.contains(key(binding->original_type))
                || !campaign_type_creatable(types, binding->original_type)) // a CGS-08 type is no prerequisite either
                return false;
            const auto resolved = units::resolve_initial_galactic_type(types, binding->original_type);
            if (!resolved) return false;
            const auto sale = key(resolved.value().sellable);
            at->second = sale.empty() || sale == key("SELLABLE_DEFAULT") || sale == key("SELLABLE_ALWAYS")
                || sale == key("SELLABLE_NEVER");
            return at->second;
        };
        for (const auto& binding : plan.type_bindings()) {
            const auto* type = types.find(binding.original_type);
            if (!type || wanted.contains(binding.id)) continue;
            if (type->additional_creation_type.empty()
                && std::none_of(creatable.begin(), creatable.end(), [&](const auto token) { return behaves(*type, token); })) continue;
            if (!campaign_type_creatable(types, binding.original_type)) continue;
            // A company whose transport is no transport is omitted at creation (EAWR-LOAD-1300; stock's unused Luke_Team),
            // so binding it would only add an input that creates nothing.
            if (behaves(*type, "DUMMY_GROUND_COMPANY")) {
                const auto* transport = types.find(type->company_transport);
                if (!transport || !behaves(*transport, "TRANSPORT")) continue;
            }
            std::set<gc::TypeId> extra{binding.id};
            if (!close(extra) || !std::all_of(extra.begin(), extra.end(),
                    [&](const gc::TypeId id) { return wanted.contains(id) || usable(id); })) continue;
            wanted.insert(extra.begin(), extra.end());
        }
    }
    std::vector<FleetTypeBinding> live_bindings;
    std::vector<gc::TypeId> unbound;
    const std::set<std::string> type_inputs{"BUILD_COST_CREDITS", "BUILD_TIME_SECONDS", "TECH_LEVEL",
        "REQUIRED_GROUND_BASE_LEVEL", "REQUIRED_STAR_BASE_LEVEL", "BASE_LEVEL", "POPULATION_VALUE",
        "BUILD_LIMIT_CURRENT_PER_PLAYER", "BUILD_LIMIT_LIFETIME_PER_PLAYER", "BUILD_INITIALLY_LOCKED",
        "BUILD_REQUIRES_INITIAL_PLACEMENT", "BUILD_TIME_REDUCED_BY_MULTIPLE_FACTORIES",
        "BUILD_ADVANCES_TECH_LEVEL", "HYPERSPACE", "ALWAYS_SPAWN_IN_ORBIT", "CAN_HYPERSPACE_WITHOUT_ACTIVATING_ABILITY"};
    for (const auto& issue : types.issues) if (issue.kind == data::galactic::IssueKind::bad_value
            && type_inputs.contains(key(issue.tag)) && (wanted.contains(p.identity(issue.owner))
                || key(issue.tag) == "BUILD_COST_CREDITS" || key(issue.tag) == "TECH_LEVEL"
                || key(issue.tag) == "BUILD_INITIALLY_LOCKED"))
        return refuse<void>("invalid authored " + issue.tag + " on " + issue.owner);
    for (const auto& binding : plan.type_bindings())
        if (wanted.contains(binding.id)) live_bindings.push_back(binding);
        else unbound.push_back(binding.id); // the bindings ascend by identity
    auto starting = prepare_initial_starting_force_inputs(types, live_bindings, p.relations.placement,
        p.identity("Galactic_Fleet"), p.identity("Galactic_Squadron"));
    if (!starting) return core::Result<void>::failure(starting.error());
    p.starting = std::move(starting).value();
    p.starting.creates_nothing = std::move(unbound);
    // GPC-01: original-type control abilities bind above and the canonical
    // placed actors supply their source-keyed presence at root construction.
    return core::Result<void>::success();
}

core::Result<void> prepare_live_resources(Prepared& p, const vfs::Vfs& filesystem,
    const data::Catalog& catalog, const CampaignSetupPlan& plan, std::string_view difficulty) {
    auto constants = data::load_document(filesystem, "data/xml/gameconstants.xml");
    if (!constants) return core::Result<void>::failure(constants.error());
    const auto constant = [&](std::string_view name) -> const data::XmlNode* {
        const auto at = std::find_if(constants.value().root.children.begin(), constants.value().root.children.end(),
            [&](const auto& node) { return key(node.name) == key(name); });
        return at == constants.value().root.children.end() ? nullptr : &*at;
    };
    // #10518: an omitted constant keeps the code default: speed and tech factors 1, pay as you go on.
    const auto unit = Fixed::from_integer(1).value();
    auto speed = number(constant("Production_Speed_Factor"), unit);
    if (!speed) return refuse<void>("invalid production speed factor");
    p.production_speed = speed.value();
    for (std::size_t i = 0; i < p.base_time.size(); ++i) {
        auto factor = number(constant("Production_Speed_Mod_Base_Vs_Tech_" + std::to_string(i)), unit);
        if (!factor) return refuse<void>("invalid base-versus-tech time factor");
        p.base_time[i] = factor.value();
    }
    const auto* pay = constant("Pay_As_You_Go");
    bool pay_flag = true;
    // AU-80..82: an empty or TBD constant keeps the default; any other text is a boolean.
    if (pay) { data::tag_trace::used(pay); pay_flag = data::retail::boolean(pay->raw_text).value_or(pay_flag); }
    p.pay_as_you_go = pay_flag;
    {
        // WGEP-27 / PU-14: the human queue cap is the authored Max_Build_Queue of the effective GameConstants (any mod layer);
        // stock omits the tag, and an omitted tag keeps the code default. The galactic data table does not list this tag (it
        // would then report an authored-only constant missing for stock), so it is read from the document here.
        const auto* queue = constant("Max_Build_Queue");
        if (queue) data::tag_trace::used(queue);
        auto cap = galactic_human_queue_cap(queue ? std::optional<std::string_view>(queue->raw_text) : std::nullopt);
        if (!cap) return core::Result<void>::failure(cap.error());
        p.human_queue_cap = cap.value();
    }
    auto adjustments = data::load_document(filesystem, "data/xml/difficultyadjustments.xml");
    std::optional<Fixed> ai_time;
    if (adjustments) for (const auto& adjustment : adjustments.value().root.children) {
        const auto name = std::find_if(adjustment.attributes.begin(), adjustment.attributes.end(),
            [](const auto& attribute) { return key(attribute.name) == "NAME"; });
        if (name == adjustment.attributes.end() || key(name->value) != key(difficulty)) continue;
        for (const auto& node : adjustment.children) if (key(node.name) == "GALACTIC_BUILD_TIME_MULTIPLIER") {
            if (data::retail::is_placeholder(node.raw_text)) continue; // ML-24: an empty copy changes nothing
            auto value = number(&node);
            if (value) { ai_time = value.value(); continue; }
            ai_time = Fixed::from_raw(Fixed::scale);
            campaign_load_note(&p.load_buffer, "EAWR-LOAD-1022", &node, difficulty, "Galactic_Build_Time_Multiplier", "1");
        }
    }
    // A missing file, difficulty or tag is noted and takes the neutral factor one, as Credit_Multiplier does.
    if (!ai_time) {
        ai_time = Fixed::from_raw(Fixed::scale);
        campaign_load_note(&p.load_buffer, "EAWR-LOAD-1022", nullptr, difficulty, "Galactic_Build_Time_Multiplier", "1");
    }
    p.ai_time = *ai_time;
    auto context = prepare_context(filesystem, p, plan);
    if (!context) return core::Result<void>::failure(context.error());
    p.context = std::move(context).value();
    p.economics = units::galactic_economic_table(catalog);
    p.economics_by_name.clear();
    p.economics_by_name.reserve(p.economics.types.size());
    for (std::size_t row = 0; row < p.economics.types.size(); ++row) p.economics_by_name.try_emplace(key(p.economics.types[row].name), row);
    p.constants = std::move(constants).value();
    auto market = data::load_document(filesystem, "data/xml/blackmarketitems.xml");
    if (!market) return core::Result<void>::failure(market.error());
    p.market = std::move(market).value();
    return core::Result<void>::success();
}

// The numbers a save stores for abilities, with their names; ascending (type name, kind, number).
std::vector<NumberedAbility> numbered_abilities(const Prepared& p) {
    std::vector<NumberedAbility> rows;
    for (const auto& binding : p.starting.bindings) {
        const auto* type = p.starting.types.find(binding.original_type);
        std::uint64_t position{};
        if (type) for (const auto& ability : type->control_abilities)
            if (control_ability_admitted(ability)) rows.push_back({binding.original_type, NumberedAbilityKind::control, position++, ability.name});
    }
    for (const auto& type : p.economics.types) {
        for (std::size_t i = 0; i < type.mining_blocks.size(); ++i)
            rows.push_back({type.name, NumberedAbilityKind::income, i, type.mining_blocks[i].name});
        for (std::size_t i = 0; i < type.system_spies.size(); ++i)
            rows.push_back({type.name, NumberedAbilityKind::spy, i + 1, type.system_spies[i].name});
    }
    std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
        return std::tie(a.type, a.kind, a.number) < std::tie(b.type, b.kind, b.number);
    });
    return rows;
}

void install_live_placement_services(CampaignSetupServices& services,
    const std::shared_ptr<const Prepared>& owned, const CampaignSetupPlan& plan) {
    services.stock_starting_forces = std::make_shared<const StartingForceInputs>(owned->starting);
    services.placement_context = [owned](const auto&) { return core::Result<CampaignPlacementContext>::success(owned->context); };
    services.location = [](const CampaignLocation&) {
        // RGC-80/81: unresolved locations retain their authored slot, create nothing and do not stop setup.
        // The load note is collected before services are published; planet/force passes skip null slots.
        return core::Result<void>::success();
    };
    services.credit_cap = [owned, per_planet = plan.fiscal()->credit_cap_per_planet](const gc::GalacticPlayer& player, const gc::GalacticSetup& setup) {
        const auto count = static_cast<std::int64_t>(std::count_if(setup.planets.begin(), setup.planets.end(),
            [&](const auto& planet) { return planet.owner == player.player_id; }));
        Fixed cap; const auto planets = Fixed::from_integer(count);
        if (!planets || !sim::math::try_multiply(planets.value(), per_planet, cap)) {
            cap = Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
            setup_load_note(owned->load_buffer, "EAWR-LOAD-1021", std::to_string(player.player_id),
                "Credit_Cap_Per_Planet", std::to_string(per_planet.raw()), std::to_string(cap.raw()));
        }
        return core::Result<Fixed>::success(cap);
    };
    // Root retains home records; setup does not publish presentation/Lua pointers.
    services.home = [](const CampaignHome&) { return core::Result<void>::success(); };
    std::set<gc::PlanetId> producing_homes; // WGS-14
    for (const auto& home : plan.homes())
        if (home.planet && home_has_production(plan, owned->data, *home.planet)) producing_homes.insert(*home.planet);
    services.home_has_production = [homes = std::move(producing_homes)](gc::PlanetId home) {
        return core::Result<bool>::success(homes.contains(home));
    };
    services.assign_tech = [](const CampaignTech& tech, const gc::GalacticSetup&) {
        return core::Result<std::int64_t>::success(std::clamp<std::int64_t>(tech.requested_current, 0, 5)); // WGS-13/73 prior fresh max.
    };
    services.stock_production = [owned](const auto& input, const auto& setup) { return complete_production(*owned, input, setup); };
}

void install_live_conflict_services(CampaignSetupServices& services,
    const std::shared_ptr<const Prepared>& owned) {
    services.stock_access = [owned](const CampaignSetupPlan&, const gc::GalacticSetup& setup) {
        using Rows = std::vector<gc::MovementAccess>; Rows result;
        if (!setup.control) return refuse<Rows>("missing complete conflict presence");
        const auto enemy = [&](gc::PlayerId a, gc::PlayerId b) {
            return std::any_of(owned->relations.placement.begin(), owned->relations.placement.end(),
                [&](const auto& r) { return r.player == a && r.other == b && r.enemy; });
        };
        for (const auto& player : setup.players) for (const auto& planet : setup.control->planets) {
            bool conflict = planet.starbase.level != 0 && enemy(player.player_id, planet.starbase.owner);
            for (const auto& fleet : setup.fleets) if (fleet.orbit == planet.planet && enemy(player.player_id, fleet.owner)) {
                auto skips = fleet_skips(*owned, setup, fleet);
                if (!skips) return core::Result<Rows>::failure(skips.error());
                conflict = conflict || !skips.value();
            }
            result.push_back({player.player_id, planet.planet, true, conflict});
        }
        return core::Result<Rows>::success(std::move(result));
    };
}

void install_live_ability_services(CampaignSetupServices& services,
    const std::shared_ptr<const Prepared>& owned) {
    services.economy_corruption = [owned](const CampaignSetupPlan& input, const gc::GalacticSetup& setup) {
        return prepare_corruption_economy(owned->constants, owned->market, owned->catalog, input, setup, &owned->load_buffer);
    };
    services.ability_host = [owned](const CampaignSetupPlan& input, const gc::GalacticSetup& setup) {
        gc::GalacticAbilitySetup result;
        const auto at = std::find_if(owned->constants.root.children.begin(), owned->constants.root.children.end(),
            [](const auto& n) { return key(n.name) == "DEFAULT_HERO_RESPAWN_TIME"; });
        // #10518: an omitted constant keeps the code default of 10 s (WGC-02).
        auto seconds = number(at == owned->constants.root.children.end() ? nullptr : &*at, Fixed::from_integer(10).value());
        if (!seconds) return refuse<gc::GalacticAbilitySetup>("invalid default hero absence"); // CGS-12: any authored sign
        result.default_hero_absence = seconds.value();
        const auto routing = std::find_if(owned->constants.root.children.begin(), owned->constants.root.children.end(),
            [](const auto& n) { return key(n.name) == "ACTIVATED_CORRUPT_PLANET_ABILITY_NAMES"; });
        if (routing != owned->constants.root.children.end()) {
            data::tag_trace::used(&*routing);
            for (const auto& name : words(routing->raw_text)) result.activated_corruption_abilities.push_back(key(name));
        }
        for (const auto& node : owned->constants.root.children) if (key(node.name) == "ACTIVATED_SYSTEM_SPY_ABILITY_NAMES") {
            data::tag_trace::used(&node);
            for (const auto& name : words(node.raw_text)) result.activated_spy_abilities.push_back(key(name));
        }
        for (const auto& node : owned->constants.root.children) if (key(node.name) == "ACTIVATED_REMOVE_CORRUPTION_ABILITY_NAMES") {
            data::tag_trace::used(&node);
            for (const auto& name : words(node.raw_text)) result.activated_removal_abilities.push_back(key(name));
        }
        // WGCH-39: the activated credit-siphon names route the ability; no name is hard-coded here.
        for (const auto& node : owned->constants.root.children) if (key(node.name) == "ACTIVATED_SIPHON_CREDITS_ABILITY_NAMES") {
            data::tag_trace::used(&node);
            for (const auto& name : words(node.raw_text)) result.activated_siphon_abilities.push_back(key(name));
        }
        // WGCH-109/110/139: authored hack constants. An unresolved required type never matches (no fallback).
        const auto constant = [&](std::string_view name) -> const data::XmlNode* {
            const auto found = std::find_if(owned->constants.root.children.begin(), owned->constants.root.children.end(),
                [&](const auto& n) { return key(n.name) == name; });
            return found == owned->constants.root.children.end() ? nullptr : &*found;
        };
        if (const auto* node = constant("ACTIVATED_HACK_SUPER_WEAPON_ABILITY_NAMES")) {
            data::tag_trace::used(node);
            for (const auto& name : words(node->raw_text)) result.activated_hack_abilities.push_back(key(name));
        }
        if (const auto* node = constant("ACTIVATED_DESTROY_PLANET_ABILITY_NAMES")) {
            data::tag_trace::used(node);
            for (const auto& name : words(node->raw_text)) result.activated_destruction_abilities.push_back(key(name));
        }
        if (const auto* node = constant("ACTIVATED_SABOTAGE_ABILITY_NAMES")) {
            data::tag_trace::used(node);
            for (const auto& name : words(node->raw_text)) result.activated_sabotage_abilities.push_back(key(name));
        }
        if (const auto* node = constant("ACTIVATED_NEUTRALIZE_HERO_ABILITY_NAMES")) {
            data::tag_trace::used(node);
            for (const auto& name : words(node->raw_text)) result.activated_neutralize_abilities.push_back(key(name));
        }
        // WGCH-27/28/97 and WGCH-20..22/52: authored per-type sabotage prices and neutralization cost/permissions.
        // An omitted permission flag is unverified and stays false (the least visible choice).
        std::set<gc::TypeId> neutralization_types;
#if !defined(EAWR_TEST_LEGACY_OFFER)
        std::map<std::string, std::vector<const data::Definition*>> originals;
        const auto original_for = [&](const std::string& name) -> const std::vector<const data::Definition*>& {
            const auto [it, inserted] = originals.try_emplace(name);
            if (inserted) it->second = layers(owned->catalog, name, data::Category::game_object);
            return it->second;
        };
#endif
        for (const auto& binding : input.type_bindings()) {
            if (const auto* type = input.original_type(binding.id); type && type->generic_hero.value_or(false))
                result.generic_hero_types.push_back(binding.id);
#if defined(EAWR_TEST_LEGACY_OFFER)
            const auto original = layers(owned->catalog, binding.original_type, data::Category::game_object);
#else
            const auto& original = original_for(binding.original_type);
#endif
            // WGCH-39/103: a special structure of this type keeps generic heroes from siphoning at its planet.
            if (const auto* node = data::retail::single(original, "Prevents_Minor_Credit_Siphons")) {
                data::tag_trace::used(node);
                if (data::retail::boolean(node->raw_text).value_or(false)) result.siphon_preventing_types.push_back(binding.id);
            }
            auto sabotage_cost = number(data::retail::single(original, "Sabotage_Cost_Credits"), Fixed{});
            // WGCH-97: the loader keeps any authored signed cost; a cost below one is simply not a sabotage target (legacy #8529).
            if (!sabotage_cost) return refuse<gc::GalacticAbilitySetup>("invalid sabotage cost");
            if (sabotage_cost.value().raw() > 0) result.sabotage_costs.push_back({binding.id, sabotage_cost.value()});
            const auto* cost_node = data::retail::single(original, "Neutralization_Cost");
            const auto parsed_cost = cost_node ? data::retail::float_value(cost_node->raw_text) : std::nullopt;
            if (parsed_cost) data::tag_trace::used(cost_node);
            const auto cost = parsed_cost ? parsed_cost->value : Fixed{};
            if (parsed_cost && !parsed_cost->exact) {
                campaign_load_note(&owned->load_buffer, "EAWR-LOAD-1233", cost_node, binding.original_type,
                    "Neutralization_Cost", std::to_string(cost.raw()) + "/" + std::to_string(Fixed::scale),
                    "retail float parse", core::LoadCategory::retail_accepts, core::LoadAction::accepted);
            }
            else if (cost.raw() < 0)
                campaign_load_note(&owned->load_buffer, "EAWR-LOAD-1233", cost_node, binding.original_type,
                    "Neutralization_Cost", cost_node->raw_text, "negative cost retained",
                    core::LoadCategory::retail_accepts, core::LoadAction::accepted);
            if (cost.raw() == 0) continue; // no target on the map; a siphon bearer's permissions follow with its profile below
            gc::NeutralizationTarget row; row.type = binding.id; row.cost = cost;
            row.major_allowed = row.minor_allowed = false;
            for (const auto& [name, flag] : {std::pair{"Can_Be_Neutralized_By_Major_Heroes", &row.major_allowed},
                std::pair{"Can_Be_Neutralized_By_Minor_Heroes", &row.minor_allowed}})
                if (const auto* node = data::retail::single(original, name)) {
                    data::tag_trace::used(node); const auto value = data::retail::boolean(node->raw_text);
                    if (!value) return refuse<gc::GalacticAbilitySetup>("invalid neutralization permission");
                    *flag = *value;
                }
            neutralization_types.insert(binding.id);
            result.neutralization_targets.push_back(row);
        }
        const auto by_type = [](const auto& a, const auto& b) { return a.type < b.type; };
        std::sort(result.sabotage_costs.begin(), result.sabotage_costs.end(), by_type);
        std::sort(result.neutralization_targets.begin(), result.neutralization_targets.end(), by_type);
        for (auto* list : {&result.generic_hero_types, &result.siphon_preventing_types}) {
            std::sort(list->begin(), list->end());
            list->erase(std::unique(list->begin(), list->end()), list->end());
        }
        const auto same_type = [](const auto& a, const auto& b) { return a.type == b.type; };
        result.sabotage_costs.erase(std::unique(result.sabotage_costs.begin(), result.sabotage_costs.end(), same_type), result.sabotage_costs.end());
        result.neutralization_targets.erase(std::unique(result.neutralization_targets.begin(), result.neutralization_targets.end(), same_type), result.neutralization_targets.end());
        if (const auto* node = constant("HACK_SUPER_WEAPON_REQUIRED_TYPE")) {
            data::tag_trace::used(node);
            const auto names = words(node->raw_text);
            if (!names.empty() && !data::retail::is_placeholder(node->raw_text)) result.hack_required_type = owned->identity(names.front());
        }
        if (const auto* node = constant("HACK_SUPER_WEAPON_COST")) {
            data::tag_trace::used(node);
            auto cost = number(node, Fixed{});
            if (!cost || cost.value().raw() < 0) return refuse<gc::GalacticAbilitySetup>("invalid hack cost");
            result.hack_cost = cost.value();
        }
        for (const auto& binding : input.type_bindings()) {
            if (!setup.census || std::none_of(setup.census->types.begin(), setup.census->types.end(),
                [&](const auto& row) { return row.type == binding.id; })) continue;
#if defined(EAWR_TEST_LEGACY_OFFER)
            const auto original = layers(owned->catalog, binding.original_type, data::Category::game_object);
#else
            const auto& original = original_for(binding.original_type);
#endif
            bool market = false; std::optional<bool> market_enabled{true}; // WGCH-170/WGS-88 common enabled default
            const data::XmlNode* slicer = nullptr;
            const data::XmlNode* market_ability = nullptr;
            std::vector<const data::XmlNode*> corruptors, removers, hackers, destroyers, saboteurs, neutralizers, siphoners;
            for (const auto* block : data::retail::list(original, "Abilities", data::retail::ListRule::replace_in_variant))
                for (const auto& ability : block->children) {
                    if (key(ability.name) == "SLICER_ABILITY") slicer = &ability;
                    // The stock corruption action is the Corruption_Ability block (the old Corrupt_Planet_Ability one is commented out
                    // in the stock XML but still authored by mods); the activated-name list routes either by its Name (WGCH-01).
                    if (key(ability.name) == "CORRUPT_PLANET_ABILITY" || key(ability.name) == "CORRUPTION_ABILITY") corruptors.push_back(&ability);
                    if (key(ability.name) == "REMOVE_CORRUPTION_ABILITY") removers.push_back(&ability);
                    if (key(ability.name) == "HACK_SUPER_WEAPON_ABILITY") hackers.push_back(&ability);
                    if (key(ability.name) == "PLANET_DESTRUCTION_ABILITY") destroyers.push_back(&ability);
                    if (key(ability.name) == "GALACTIC_SABOTAGE_ABILITY") saboteurs.push_back(&ability);
                    if (key(ability.name) == "NEUTRALIZE_HERO_ABILITY") neutralizers.push_back(&ability);
                    if (key(ability.name) == "SIPHON_CREDITS_ABILITY") siphoners.push_back(&ability);
                    if (key(ability.name) != "BLACK_MARKET_ABILITY") continue;
                    market = true; market_ability = &ability;
                    for (const auto& value : ability.children) if (key(value.name) == "INITIALLY_ENABLED") {
                        data::tag_trace::used(&value); market_enabled = data::retail::boolean(value.raw_text);
                    }
                }
            const data::XmlNode* corruptor = nullptr; std::string corruption_name;
            for (const auto& name : result.activated_corruption_abilities) {
                for (const auto* ability : corruptors) for (const auto& attr : ability->attributes)
                    if (key(attr.name) == "NAME" && key(attr.value) == name) { corruptor = ability; corruption_name = name; break; }
                if (corruptor) break;
            }
            const data::XmlNode* remover = nullptr; std::string removal_name;
            // The activated-name list gates the preview, not generic ground deployment.
            if (!removers.empty()) {
                remover = removers.front();
                for (const auto& attr : remover->attributes) if (key(attr.name) == "NAME") removal_name = key(attr.value);
            }
            for (const auto& name : result.activated_removal_abilities) {
                const data::XmlNode* listed = nullptr;
                for (const auto* ability : removers) for (const auto& attr : ability->attributes)
                    if (key(attr.name) == "NAME" && key(attr.value) == name) { listed = ability; break; }
                if (listed) { remover = listed; removal_name = name; break; }
            }
            // One profile per kind. Keep menu priority, but retain the first named ability for computer
            // landings when none of this type's abilities appear in the menu list.
            const auto landing_ability = [](const auto& abilities, const auto& names) -> std::pair<const data::XmlNode*, std::string> {
                for (const auto& name : names) {
                    const data::XmlNode* listed = nullptr;
                    for (const auto* ability : abilities) for (const auto& attr : ability->attributes)
                        if (key(attr.name) == "NAME" && key(attr.value) == name) { listed = ability; break; }
                    if (listed) return {listed, name};
                }
                for (const auto* ability : abilities) for (const auto& attr : ability->attributes)
                    if (key(attr.name) == "NAME" && !attr.value.empty()) return {ability, key(attr.value)};
                return {};
            };
            const auto [hacker, hack_name] = landing_ability(hackers, result.activated_hack_abilities);
            const data::XmlNode* destroyer = nullptr; std::string destroy_name;
            for (const auto& name : result.activated_destruction_abilities) {
                for (const auto* ability : destroyers) for (const auto& attr : ability->attributes)
                    if (key(attr.name) == "NAME" && key(attr.value) == name) { destroyer = ability; destroy_name = name; break; }
                if (destroyer) break;
            }
            const auto [saboteur, sabotage_name] = landing_ability(saboteurs, result.activated_sabotage_abilities);
            const data::XmlNode* neutralizer = nullptr; std::string neutralize_name;
            for (const auto& name : result.activated_neutralize_abilities) {
                for (const auto* ability : neutralizers) for (const auto& attr : ability->attributes)
                    if (key(attr.name) == "NAME" && key(attr.value) == name) { neutralizer = ability; neutralize_name = name; break; }
                if (neutralizer) break;
            }
            const data::XmlNode* siphoner = nullptr; std::string siphon_name;
            for (const auto& name : result.activated_siphon_abilities) {
                for (const auto* ability : siphoners) for (const auto& attr : ability->attributes)
                    if (key(attr.name) == "NAME" && key(attr.value) == name) { siphoner = ability; siphon_name = name; break; }
                if (siphoner) break;
            }
            // WGCH-20/52: an active siphon is a target without a cost too, so its source type keeps its permissions with the cost 0.
            // An omitted or empty flag stays false.
            if (siphoner) {
                auto& targets = result.neutralization_targets;
                const auto at = std::lower_bound(targets.begin(), targets.end(), binding.id, [](const auto& row, auto id) { return row.type < id; });
                if (at == targets.end() || at->type != binding.id) {
                    const auto permitted = [&](const char* name) {
                        const auto* node = data::retail::single(original, name);
                        if (node) data::tag_trace::used(node);
                        return node && data::retail::boolean(node->raw_text).value_or(false);
                    };
                    targets.insert(at, gc::NeutralizationTarget{binding.id, Fixed{},
                        permitted("Can_Be_Neutralized_By_Major_Heroes"), permitted("Can_Be_Neutralized_By_Minor_Heroes")});
                }
            }
            const auto* original_metadata = input.original_type(binding.id);
            const auto* original_type = owned->starting.types.find(binding.original_type);
            const auto* spy_metadata = original_type ? owned->economic_for(original_type->name) : nullptr;
            const data::galactic::SystemSpyDefinition* spy = nullptr;
            if (spy_metadata) for (const auto& candidate : spy_metadata->system_spies)
                if (key(candidate.activation_style) == "GROUND_ACTIVATED") {
                    if (!spy) spy = &candidate;
                    if (std::find(result.activated_spy_abilities.begin(), result.activated_spy_abilities.end(), key(candidate.name))
                        != result.activated_spy_abilities.end()) { spy = &candidate; break; }
                }
            std::vector<gc::AutoSpyProfile> automatic; // WGUI-19/101: initially enabled Galactic_Automatic records, authored order
            if (spy_metadata) for (std::size_t i = 0; i < spy_metadata->system_spies.size(); ++i) {
                const auto& candidate = spy_metadata->system_spies[i];
                if (key(candidate.activation_style) != "GALACTIC_AUTOMATIC" || !candidate.initially_enabled) continue;
                const auto validated = gc::validated_spy({gc::SpyStyle::galactic_automatic, candidate.duration, candidate.mask});
                automatic.push_back({spy_metadata->name, static_cast<std::uint64_t>(i) + 1, validated.duration,
                    candidate.influence_range, validated.mask});
            }
            // A neutralization victim needs its hero respawn facts even without any activated ability of its own.
            const bool victim = neutralization_types.contains(binding.id);
            if (!market && !slicer && !corruptor && !remover && !hacker && !destroyer && !saboteur && !neutralizer && !siphoner && !spy && !victim && automatic.empty()
                && !(original_metadata && original_metadata->named_hero.value_or(false))) continue;
            gc::GalacticAbilityProfile profile; profile.type = binding.id; profile.has_market = market;
            for (const auto& [ability, kind] : {
                std::pair{market_ability, gc::AbilityKind::black_market}, std::pair{slicer, gc::AbilityKind::technology_theft},
                std::pair{corruptor, gc::AbilityKind::corruption}, std::pair{remover, gc::AbilityKind::remove_corruption},
                std::pair{hacker, gc::AbilityKind::superweapon_hack},
                std::pair{destroyer, gc::AbilityKind::planet_destruction}, std::pair{saboteur, gc::AbilityKind::structure_sabotage},
                std::pair{neutralizer, gc::AbilityKind::hero_neutralization}, std::pair{siphoner, gc::AbilityKind::credit_siphon}}) {
                if (!ability) continue;
                // WGCH-187: theft is always ground-activated: an omitted style keeps its class default and any other
                // authored style is forced back. Neutralization shares that default and an authored style stands, so it
                // is listed unless the data names another style (#6120; the host never prepares it for an AI seat).
                // The black-market class stays unlisted until its AI landing behaviour is settled (named seam, see the walk).
                const bool theft = kind == gc::AbilityKind::technology_theft;
                bool ground = theft || kind == gc::AbilityKind::hero_neutralization;
                for (const auto& value : ability->children) if (key(value.name) == "ACTIVATION_STYLE") {
                    data::tag_trace::used(&value);
                    const auto style = words(value.raw_text);
                    ground = theft || (style.size() == 1 && key(style.front()) == "GROUND_ACTIVATED");
                }
                if (ground) profile.ground_activated.push_back(kind);
            }
            if (spy) {
                const auto validated = gc::validated_spy({gc::SpyStyle::ground_activated, spy->duration, spy->mask});
                profile.spy = gc::SpyAbilityProfile{key(spy->name), spy_metadata->name,
                    static_cast<std::uint64_t>(spy - spy_metadata->system_spies.data()) + 1, validated.duration,
                    validated.mask, spy->initially_enabled, spy->causes_despawn,
                    (original_metadata && original_metadata->named_hero.value_or(false)) || key(spy_metadata->object_class) == "GENERICHEROUNIT"};
                profile.ground_activated.push_back(gc::AbilityKind::system_spy);
            }
            profile.auto_spies = std::move(automatic);
            profile.lifecycle_only = !market && !slicer && !corruptor && !remover && !hacker && !destroyer && !saboteur && !neutralizer && !siphoner && !spy;
            if (siphoner) {
                data::tag_trace::used_attribute(*siphoner, "Name");
                auto& siphon = profile.siphon.emplace(); siphon.name = siphon_name; siphon.text_identity = binding.original_type;
                siphon.hero = (original_metadata && original_metadata->named_hero.value_or(false))
                    || (original_type && key(original_type->object_class) == "GENERICHEROUNIT");
                for (const auto& value : siphoner->children) {
                    const auto tag = key(value.name);
                    if (data::retail::is_placeholder(value.raw_text)) continue;
                    if (tag == "INITIALLY_ENABLED" || tag == "CAUSES_DESPAWN") {
                        data::tag_trace::used(&value); const auto flag = data::retail::boolean(value.raw_text);
                        if (!flag) return refuse<gc::GalacticAbilitySetup>("invalid siphon ability flag");
                        if (tag == "INITIALLY_ENABLED") siphon.initially_enabled = *flag;
                        else siphon.causes_despawn = *flag;
                    } else if (tag == "MIN_SIPHON_PERCENTAGE" || tag == "MAX_SIPHON_PERCENTAGE" || tag == "SIPHON_DURATION_IN_CYCLES") {
                        data::tag_trace::used(&value); const auto parsed = number(&value);
                        if (!parsed) return refuse<gc::GalacticAbilitySetup>("invalid siphon ability number");
                        if (tag == "SIPHON_DURATION_IN_CYCLES") {
                            const auto cycles = parsed.value().trunc_to_integer();
                            if (cycles < 0 || cycles > std::numeric_limits<std::uint32_t>::max()) return refuse<gc::GalacticAbilitySetup>("invalid siphon duration");
                            siphon.cycles = static_cast<std::uint32_t>(cycles);
                        } else (tag == "MIN_SIPHON_PERCENTAGE" ? siphon.minimum : siphon.maximum) = parsed.value();
                    } else if (tag == "ACTIVATION_STYLE") data::tag_trace::used(&value); // the style routes the group above; the viewer reads SFXEvent_Activate when it plays it
                }
                if (siphon.minimum > siphon.maximum) return refuse<gc::GalacticAbilitySetup>("siphon percentage range is inverted");
                if (!read_ability_absence(*siphoner, siphon.respawn_minimum, siphon.respawn_maximum))
                    return refuse<gc::GalacticAbilitySetup>("invalid siphon respawn time");
            }
            if (remover) {
                data::tag_trace::used_attribute(*remover, "Name");
                auto& removal = profile.removal.emplace(); removal.name = removal_name;
                removal.text_identity = binding.original_type;
                removal.hero = (original_metadata && original_metadata->named_hero.value_or(false))
                    || (original_type && key(original_type->object_class) == "GENERICHEROUNIT");
                bool automatic_style = false;
                for (const auto& value : remover->children) {
                    const auto tag = key(value.name);
                    if (data::retail::is_placeholder(value.raw_text)) continue;
                    if (tag == "ACTIVATION_STYLE") {
                        const auto tokens = words(value.raw_text);
                        const auto style = tokens.size() == 1 ? key(tokens.front()) : std::string{};
                        for (const auto style_name : {"GLOBAL_AUTOMATIC", "COMBAT_AUTOMATIC", "GALACTIC_AUTOMATIC",
                                "SPACE_AUTOMATIC", "GROUND_AUTOMATIC", "SKIRMISH_AUTOMATIC"})
                            if (style == style_name) automatic_style = true;
                    } else if (tag == "INITIALLY_ENABLED" || tag == "CAUSES_DESPAWN") {
                        data::tag_trace::used(&value); const auto flag = data::retail::boolean(value.raw_text);
                        if (!flag) return refuse<gc::GalacticAbilitySetup>("invalid removal ability flag");
                        if (tag == "INITIALLY_ENABLED") removal.initially_enabled = *flag;
                        else removal.causes_despawn = *flag;
                    } else if (tag == "CORRUPTION_REMOVAL_COST_MULTIPLIER" || tag == "CORRUPTION_REMOVAL_TIME_IN_SECS") {
                        const auto parsed = number(&value);
                        if (!parsed) return refuse<gc::GalacticAbilitySetup>("invalid removal ability number");
                        if (tag == "CORRUPTION_REMOVAL_COST_MULTIPLIER")
                            removal.cost_multiplier = parsed.value() < Fixed{} ? Fixed::from_integer(1).value() : parsed.value();
                        else removal.seconds = parsed.value() <= Fixed{} ? Fixed::from_integer(10).value() : parsed.value();
                    } else if (tag == "SFXEVENT_ACTIVATE") {
                        data::tag_trace::used(&value); const auto names = words(value.raw_text);
                        if (names.size() == 1) removal.activation_sfx = names.front();
                    }
                }
                if (automatic_style) removal.causes_despawn = false;
            }
            if (saboteur) {
                profile.sabotage = gc::SabotageAbilityProfile{sabotage_name, true, Fixed::from_integer(2).value()}; // WGCH-28: stock factor two
                for (const auto& value : saboteur->children) {
                    if (key(value.name) == "INITIALLY_ENABLED") {
                        data::tag_trace::used(&value); const auto flag = data::retail::boolean(value.raw_text);
                        if (!flag) return refuse<gc::GalacticAbilitySetup>("invalid sabotage enabled flag");
                        profile.sabotage->initially_enabled = *flag;
                    }
                    if (key(value.name) == "SABOTAGE_COST_INCREASE_FACTOR") {
                        auto factor = number(&value);
                        if (!factor || factor.value().raw() < 0) return refuse<gc::GalacticAbilitySetup>("invalid sabotage cost factor");
                        profile.sabotage->cost_factor = factor.value();
                    }
                    if (key(value.name) == "CAUSES_DESPAWN") data::tag_trace::used(&value); // WGCH-77: validation forces yes, whatever it says
                }
                if (!read_ability_absence(*saboteur, profile.sabotage->respawn_minimum, profile.sabotage->respawn_maximum))
                    return refuse<gc::GalacticAbilitySetup>("invalid sabotage respawn time");
            }
            if (neutralizer) {
                profile.neutralize = gc::NeutralizeAbilityProfile{}; auto& n = *profile.neutralize; n.name = neutralize_name;
                const auto range = [&](const data::XmlNode& value, Fixed& low, Fixed& high) {
                    data::tag_trace::used(&value); const auto parts = words(value.raw_text);
                    if (parts.size() != 2) return true; // WGCH-21: an unusable range selects the default time
                    auto a = Fixed::from_decimal(parts[0]), b = Fixed::from_decimal(parts[1]);
                    if (!a || !b) return false;
                    low = a.value(); high = b.value(); return true;
                };
                const auto curve = [&](const data::XmlNode& value, std::vector<gc::AbilityCurvePoint>& points) {
                    data::tag_trace::used(&value); auto parsed = gc::parse_income_curve(value.raw_text, true);
                    if (!parsed) return false;
                    const auto& curve_points = parsed.value();
                    bool duplicate = false, different = false;
                    for (std::size_t i = 1; i < curve_points.size(); ++i) {
                        if (curve_points[i - 1].x != curve_points[i].x) continue;
                        duplicate = true;
                        different |= curve_points[i - 1].y != curve_points[i].y;
                    }
                    if (duplicate) campaign_load_note(&owned->load_buffer, "EAWR-LOAD-1238", &value,
                        binding.original_type, value.name, "stable authored-order ties",
                        different ? "tie order unverified, capture needed" : "accepts identical points",
                        different ? core::LoadCategory::unknown_degrade : core::LoadCategory::retail_accepts,
                        core::LoadAction::accepted);
                    points = std::move(parsed).value(); return true;
                };
                const auto flag = [&](const data::XmlNode& value, bool& target) {
                    data::tag_trace::used(&value); const auto parsed = data::retail::boolean(value.raw_text);
                    if (!parsed) return false;
                    target = *parsed; return true;
                };
                n.can_minor = n.can_major = false; // unverified omitted default: the least visible choice
                for (const auto& value : neutralizer->children) {
                    const auto tag = key(value.name); bool ok = true;
                    if (tag == "COST_MOD_BY_BASE_LEVEL") ok = curve(value, n.base_curve);
                    else if (tag == "COST_MOD_BY_PREVIOUS_NEUTRALIZATIONS") ok = curve(value, n.history_curve);
                    else if (tag == "COST_MOD_BY_PLANETARY_CORRUPTION_LEVEL") ok = curve(value, n.corruption_curve);
                    else if (tag == "GENERAL_MINOR_HERO_COST_MOD" || tag == "GENERAL_MAJOR_HERO_COST_MOD") {
                        auto modifier = number(&value);
                        ok = static_cast<bool>(modifier);
                        if (ok) (tag == "GENERAL_MINOR_HERO_COST_MOD" ? n.minor_modifier : n.major_modifier) = modifier.value();
                    }
                    else if (tag == "OWNER_RESPAWN_TIME_IN_SECS") ok = range(value, n.actor_absence_min, n.actor_absence_max);
                    else if (tag == "TARGET_RESPAWN_TIME_IN_SECS") ok = range(value, n.target_absence_min, n.target_absence_max);
                    else if (tag == "CAN_NEUTRALIZE_MINOR_HEROES") ok = flag(value, n.can_minor);
                    else if (tag == "CAN_NEUTRALIZE_MAJOR_HEROES") ok = flag(value, n.can_major);
                    else if (tag == "INITIALLY_ENABLED") ok = flag(value, n.initially_enabled);
                    if (!ok) {
                        core::Diagnostic error; error.code = std::string(gc::diagnostic_codes::invalid_setup);
                        error.message = "stock campaign setup: invalid neutralization ability " + value.name + " for " + binding.original_type;
                        error.logical_path = value.source.logical_path; error.line = value.source.line;
                        error.column = value.source.column; error.source_id = value.source.source_id;
                        return core::Result<gc::GalacticAbilitySetup>::failure(std::move(error));
                    }
                }
            }
            if (destroyer) {
                profile.destruction = gc::DestructionAbilityProfile{destroy_name, true}; // WGCH-170: common constructor default
                for (const auto& value : destroyer->children) if (key(value.name) == "INITIALLY_ENABLED") {
                    data::tag_trace::used(&value); const auto flag = data::retail::boolean(value.raw_text);
                    if (!flag) return refuse<gc::GalacticAbilitySetup>("invalid destruction enabled flag");
                    profile.destruction->initially_enabled = *flag;
                }
            }
            if (hacker) {
                profile.hack = gc::HackAbilityProfile{hack_name, true}; // WGCH-170: common constructor default
                for (const auto& value : hacker->children) if (key(value.name) == "INITIALLY_ENABLED") {
                    data::tag_trace::used(&value); const auto flag = data::retail::boolean(value.raw_text);
                    if (!flag) return refuse<gc::GalacticAbilitySetup>("invalid hack enabled flag");
                    profile.hack->initially_enabled = *flag;
                }
            }
            if (corruptor) {
                profile.corruption = gc::CorruptionAbilityProfile{corruption_name, true};
                for (const auto& value : corruptor->children) if (key(value.name) == "INITIALLY_ENABLED") {
                    data::tag_trace::used(&value); const auto flag = data::retail::boolean(value.raw_text);
                    if (!flag) return refuse<gc::GalacticAbilitySetup>("invalid corruption enabled flag");
                    profile.corruption->initially_enabled = *flag;
                }
            }
            if (market) {
                if (!market_enabled) return refuse<gc::GalacticAbilitySetup>("missing black-market enabled fact");
                auto buyer = prepare_black_market_buyer(owned->catalog, binding.original_type, 0, 0, false, &owned->load_buffer);
                if (!buyer) return core::Result<gc::GalacticAbilitySetup>::failure(buyer.error());
                profile.market = std::move(buyer).value(); profile.initially_enabled = *market_enabled;
            }
            if (slicer) {
                auto& theft = profile.theft.emplace();
                const auto child = [&](std::string_view name) -> const data::XmlNode* {
                    const data::XmlNode* result_node = nullptr;
                    for (const auto& value : slicer->children) if (key(value.name) == key(name)) result_node = &value;
                    return result_node;
                };
                const auto load_curve = [&](std::string_view name, std::vector<gc::AbilityCurvePoint>& points) {
                    const auto* node = child(name);
                    if (!node) return true; // WGCH-169: empty authored evaluator returns zero
                    data::tag_trace::used(node); auto parsed = gc::parse_income_curve(node->raw_text);
                    if (!parsed) return false;
                    points = std::move(parsed).value(); return true;
                };
                if (!load_curve("Cost_Multiplier_By_Planet_Tech_Availability", theft.availability)
                    || !load_curve("Chance_Modifier_By_Base_Level", theft.ground)
                    || !load_curve("Chance_Modifier_By_Planet_Difficulty", theft.difficulty))
                    return refuse<gc::GalacticAbilitySetup>("missing or invalid theft curve");
                theft.space = theft.ground;
                auto price = number(child("Cost_Affinity_Modifier"), Fixed{}), chance = number(child("Chance_Affinity_Modifier"), Fixed{}); // WGCH-170
                if (!price || !chance) return refuse<gc::GalacticAbilitySetup>("missing theft affinity modifiers");
                theft.affinity_price = price.value(); theft.affinity_chance = chance.value();
                const auto* enabled = child("Initially_Enabled");
                theft.initially_enabled = true; // WGCH-170/WGS-88: shared constructor default
                if (enabled) {
                    data::tag_trace::used(enabled); const auto flag = data::retail::boolean(enabled->raw_text);
                    if (!flag) return refuse<gc::GalacticAbilitySetup>("invalid theft enabled flag");
                    theft.initially_enabled = *flag;
                }
                auto absence = read_slicer_respawn_lists(*slicer, binding.original_type, &owned->load_buffer); // LSA-28
                theft.absence_min = std::move(absence.low); theft.absence_max = std::move(absence.high);
            }
            const auto* type = input.original_type(binding.id);
            if (!type) return refuse<gc::GalacticAbilitySetup>("unbound ability original type");
            profile.named = type->named_hero.value_or(false);
            if (const auto* value = data::retail::single(original, "Respawn_Whole_Team_When_Killed")) {
                data::tag_trace::used(value); const auto flag = data::retail::boolean(value->raw_text);
                if (!flag) return refuse<gc::GalacticAbilitySetup>("invalid whole-team respawn flag");
                profile.respawn_whole_team = *flag;
            }
            if (const auto* value = data::retail::single(original, "Respawn_Tied_To_Structure")) {
                data::tag_trace::used(value); auto name = words(value->raw_text);
                if (!name.empty() && !data::retail::is_placeholder(value->raw_text)) {
                    profile.respawn_structure = owned->identity(name.front());
                    if (!profile.respawn_structure) campaign_load_note(&owned->load_buffer, "EAWR-LOAD-1231", value,
                        binding.original_type, "Respawn_Tied_To_Structure", "no structure dependency");
                }
            }
            result.profiles.push_back(std::move(profile));
        }
        std::sort(result.profiles.begin(), result.profiles.end(), [](const auto& a, const auto& b) { return a.type < b.type; });
        const bool has_theft = std::any_of(result.profiles.begin(), result.profiles.end(), [](const auto& p) { return p.theft.has_value(); });
        const bool has_neutralize = std::any_of(result.profiles.begin(), result.profiles.end(), [](const auto& p) { return p.neutralize.has_value(); });
        if (has_theft) {
            if (!setup.production) return refuse<gc::GalacticAbilitySetup>("theft requires registered production types");
            // WGCH-54: preserve the active XML registry order independently of
            // the caller's arbitrary numeric identity order.
            for (const auto& definition : owned->catalog.definitions()) {
                if (definition.category != data::Category::game_object || !definition.active || !definition.namespace_winner) continue;
                const auto type_id = owned->identity(definition.id);
                if (!type_id) continue;
                const auto registered = std::lower_bound(setup.production->technology_types.begin(), setup.production->technology_types.end(), type_id,
                    [](const auto& t, auto id) { return t.type < id; });
                if (registered == setup.production->technology_types.end() || registered->type != type_id || !registered->slicer_unlockable) continue;
                const auto original = layers(owned->catalog, definition.id, data::Category::game_object);
                const auto* cost_node = data::retail::single(original, "Slice_Cost_Credits");
                // A slicer-unlockable type with no authored slice cost has no theft price: it stays out of the theft list
                // (unverified; the stock data has some, e.g. an Underworld star base, which only matters once a unit with the
                // slicer ability is bound, as the campaign plots' droids are, #683).
                if (!cost_node || data::retail::is_placeholder(cost_node->raw_text)) continue;
                auto cost = number(cost_node);
                const auto* type = input.original_type(type_id);
                if (!cost || !type) return refuse<gc::GalacticAbilitySetup>(std::string("missing registered slice ") + (cost ? "type " : "cost ") + definition.id);
                const bool ground = units::built_on_ground(*type);
                result.technologies.push_back({type_id, cost.value(), !ground});
            }
        }
        const bool has_siphon = std::any_of(result.profiles.begin(), result.profiles.end(), [](const auto& p) { return p.siphon.has_value(); });
        const bool has_sabotage = std::any_of(result.profiles.begin(), result.profiles.end(), [](const auto& p) { return p.sabotage.has_value(); });
        if (has_theft || has_neutralize || has_siphon || has_sabotage) {
            // The planet table also carries the auto-capture flag that neutralization, siphon and sabotage read (WGCH-25/31/39).
            for (const auto& planet : setup.planets) {
                const auto* source = planet_source(*owned, input, planet.id);
                if (!source) return refuse<gc::GalacticAbilitySetup>("missing theft planet");
                const auto original = layers(owned->catalog, source->name, data::Category::game_object);
                // CGS-11: an omitted rating keeps the zero of a freshly constructed planet type (unverified, reported).
                const auto* availability_node = data::retail::single(original, "Planet_Tech_Availability_Rating");
                const auto* difficulty_node = data::retail::single(original, "Planet_Slice_Difficulty_Rating");
                auto availability = availability_node ? number(availability_node) : core::Result<Fixed>::success(Fixed{});
                auto difficulty = difficulty_node ? number(difficulty_node) : core::Result<Fixed>::success(Fixed{});
                if (!availability || !difficulty) return refuse<gc::GalacticAbilitySetup>("missing theft planet ratings");
                gc::TheftPlanet row; row.planet = planet.id; row.availability = availability.value(); row.difficulty = difficulty.value();
                if (const auto* node = data::retail::single(original, "Planet_Auto_Capture_Minor_Heroes")) {
                    data::tag_trace::used(node); const auto flag = data::retail::boolean(node->raw_text);
                    if (!flag) { return refuse<gc::GalacticAbilitySetup>("invalid auto-capture flag"); }
                    row.auto_capture_minor = *flag;
                }
                for (const auto* node : data::retail::list(original, "Planet_Slice_Affinity_Types", data::retail::ListRule::replace_in_variant)) {
                    data::tag_trace::used(node);
                    if (!data::retail::is_placeholder(node->raw_text)) for (const auto& name : words(node->raw_text)) {
                        const auto id = owned->identity(name);
                        if (!id) { owned->note("campaign_unresolved_prerequisite", source->name + ": Planet_Slice_Affinity_Types names "
                            + owned->unresolved(name) + "; it is left out (CGS-07)"); continue; }
                        row.affinity_types.push_back(id);
                    }
                }
                std::sort(row.affinity_types.begin(), row.affinity_types.end());
                row.affinity_types.erase(std::unique(row.affinity_types.begin(), row.affinity_types.end()), row.affinity_types.end());
                result.theft_planets.push_back(std::move(row));
            }
        }
        // WGCH-143/176: the ruined base income is the authored destroyed value; an omitted value retains the
        // ordinary base (unverified constructor default, least visible) and is never invented here.
        for (const auto& planet : setup.planets) {
            const auto* source = planet_source(*owned, input, planet.id);
            if (!source || !source->planet_destroyed_credit_value) continue;
            if (source->planet_destroyed_credit_value->raw() < 0) {
                const auto destroyed_originals = layers(owned->catalog, source->name, data::Category::game_object);
                campaign_load_note(&owned->load_buffer, "EAWR-LOAD-1232", data::retail::single(destroyed_originals, "Planet_Destroyed_Credit_Value"),
                    source->name, "Planet_Destroyed_Credit_Value", "ordinary income", "WGCH-176: invalid value unknown; retain ordinary income");
                continue;
            }
            result.ruined_income.push_back({planet.id, *source->planet_destroyed_credit_value});
        }
        auto corruption = prepare_corruption_host(owned->catalog, input, setup, result,
            [owned](std::string_view name) { return owned->identity(name); }, &owned->load_buffer);
        if (!corruption) return core::Result<gc::GalacticAbilitySetup>::failure(corruption.error());
        return core::Result<gc::GalacticAbilitySetup>::success(std::move(result));
    };
}

// The unrounded price and the time of every production row. Planets that agree in the inputs of both and list the same types
// (#12847) differ in the planet alone, so the rows of the first are copied for the others.
core::Result<std::vector<gc::IncomeSetup::OfferBasis>> income_offers(const Prepared& p, const CampaignSetupPlan& plan,
    const gc::GalacticSetup& setup, const bool share = share_equal_planets) {
    using Rows = std::vector<gc::IncomeSetup::OfferBasis>;
    Rows result;
    OfferMemo memo;
#if !defined(EAWR_TEST_LEGACY_OFFER)
    std::map<gc::TypeId, const FleetTypeBinding*> offer_bindings;
    for (const auto& binding : p.starting.bindings) offer_bindings.try_emplace(binding.id, &binding);
#endif
    std::size_t total{};
    for (const auto& planet : setup.production->planets) total += planet.offers.size();
    result.reserve(total);
    std::optional<OfferInputReader> reader; if (share) reader.emplace(p, memo);
    struct Table { const gc::PlanetProduction* planet{}; std::size_t first_row{}; };
    std::map<OfferInputs, Table> tables;
    for (const auto& planet : setup.production->planets) {
        if (reader) if (auto inputs = reader->quantities(p, plan, planet, memo)) {
            const auto [at, first] = tables.try_emplace(std::move(*inputs), Table{&planet, result.size()});
            const auto& same = *at->second.planet;
            if (!first && (planet.offers.shares_storage_with(same.offers) || std::equal(planet.offers.begin(), planet.offers.end(),
                    same.offers.begin(), same.offers.end(), [](const auto& a, const auto& b) { return a.type == b.type; }))) {
                for (std::size_t i = 0; i < planet.offers.size(); ++i) {
                    auto row = result[at->second.first_row + i];
                    row.planet = planet.planet; result.push_back(row);
                }
                continue;
            }
        }
        for (const auto& value : planet.offers) {
#if defined(EAWR_TEST_LEGACY_OFFER)
            const auto found = std::find_if(p.starting.bindings.begin(), p.starting.bindings.end(),
                [&](const auto& binding) { return binding.id == value.type; });
            if (found == p.starting.bindings.end()) return refuse<Rows>("unbound income offer");
            const auto* binding = &*found;
#else
            const auto found = offer_bindings.find(value.type);
            if (found == offer_bindings.end()) return refuse<Rows>("unbound income offer");
            const auto* binding = found->second;
#endif
            const auto* type = memo.type(p, *binding);
#if defined(EAWR_TEST_LEGACY_OFFER)
            Fixed price;
            auto basis = offer(p, plan, setup, planet, *binding, *type, memo, &price);
            if (!basis) return core::Result<Rows>::failure(basis.error());
            result.push_back({planet.planet, value.type, price, basis.value().seconds});
#else
            const auto basis = offer_price_and_seconds(p, plan, setup, planet, *binding, *type, memo);
            if (!basis) return core::Result<Rows>::failure(basis.error());
            result.push_back({planet.planet, value.type, basis.value().first, basis.value().second});
#endif
        }
    }
    return core::Result<Rows>::success(std::move(result));
}

void install_live_income_service(CampaignSetupServices& services,
    const std::shared_ptr<const Prepared>& owned) {
    services.income = [owned](const CampaignSetupPlan& input, const gc::GalacticSetup& setup) {
        gc::IncomeSetup result;
        if (!setup.census || !setup.production || !setup.movement)
            return refuse<gc::IncomeSetup>("income requires original owned census, movement contents and production");
        std::vector<EconomicTypeBinding> bindings;
        for (const auto& [name, id] : owned->identities) bindings.push_back({name, id});
        // CGS-21: selection reads original types, including those with no
        // startup creation or purchase. The creation table is only a subset.
        std::vector<const units::GalacticType*> targets;
        targets.reserve(input.type_bindings().size());
        for (const auto& binding : input.type_bindings())
            if (const auto* original = input.original_type(binding.id)) targets.push_back(original);
        // One lookup of the bindings and one category selection per reduction ability, shared by every player's call below.
        EconomicTargetContext economic_targets(std::move(targets), bindings);
        std::map<gc::TypeId, const units::GalacticEconomicType*> profiles;
        for (const auto& type : owned->economics.types) {
            const auto id = owned->identity(type.name);
            // WGEP-163: a halt-only profile is retained for the writer but is not a fiscal source.
            const bool income_source = type.mining || type.gambling || !type.reductions.empty() || !type.technology_prices.empty();
            if (!id || (!income_source && !type.credit_halt.value_or(false))) continue;
            // WGEP-73/74: a nonplanet source selects targets using its own live
            // owner. Compile each campaign player's selection, including players
            // with no starting source, rather than freezing the first owner's list.
            const bool planet_source = key(type.object_class) == "PLANET";
            note_credit_halt(owned->economics, type.name, &owned->load_buffer);
            for (const auto& ability : type.reductions) for (const auto& name : ability.included_types)
                if (!economic_targets.target(name)) owned->note("campaign_unresolved_economic_target", type.name
                    + ": Applicable_Unit_Types names " + owned->unresolved(name) + "; it is left out (CGS-21)");
            auto economic = prepare_economic_type(type, id, {}, economic_targets);
            if (!economic) return core::Result<gc::IncomeSetup>::failure(economic.error());
            if (!planet_source) {
                economic.value().reductions.clear();
                for (const auto& player : input.player_bindings()) {
                    auto selected = prepare_economic_type(type, id, player.faction, economic_targets, player.player.player_id);
                    if (!selected) return core::Result<gc::IncomeSetup>::failure(selected.error());
                    auto& rows = economic.value().reductions;
                    rows.insert(rows.end(), selected.value().reductions.begin(), selected.value().reductions.end());
                }
                auto& rows = economic.value().reductions;
                std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
                    const auto key = [](const auto& row) { return std::tuple{row.type, row.price, row.category, row.galaxy_wide, row.source_owner}; };
                    return key(a) < key(b);
                });
            }
            if (income_source) profiles.emplace(id, &type);
            result.types.push_back(std::move(economic).value());
        }
        std::sort(result.types.mutable_rows().begin(), result.types.mutable_rows().end(), [](const auto& a, const auto& b) { return a.type < b.type; });
        for (const auto& planet : setup.planets) {
            const auto* source = planet_source(*owned, input, planet.id);
            if (!source) return refuse<gc::IncomeSetup>("missing income planet source");
            const auto* economic = owned->economic_for(source->name);
            if (!economic) return refuse<gc::IncomeSetup>("missing economic planet metadata");
            auto prepared_planet = prepare_economic_planet(*economic, planet.id, false, false);
            if (!prepared_planet) return core::Result<gc::IncomeSetup>::failure(prepared_planet.error());
            result.planets.push_back(prepared_planet.value());
        }
        for (const auto& object : setup.census->objects) if (profiles.contains(object.current_type))
            result.sources.push_back({object.id, object.current_type, object.planet, object.owner, object.id == object.planet, true});
        auto offers = income_offers(*owned, input, setup);
        if (!offers) return core::Result<gc::IncomeSetup>::failure(offers.error());
        result.offers = std::move(offers).value();
        return core::Result<gc::IncomeSetup>::success(std::move(result));
    };
}

void install_live_observer_service(CampaignSetupServices& services,
    const std::shared_ptr<const Prepared>& owned) {
    services.observer = [owned](const CampaignSetupPlan& input, const gc::GalacticSetup& setup) {
        gc::ObserverSetup result;
        for (const auto* name : {"Good_Side_Name", "Evil_Side_Name", "Corrupt_Side_Name"}) {
            const auto* configured = owned->data.constant(name);
            if (!configured) continue;
            for (const auto& binding : input.player_bindings())
                if (key(binding.faction) == key(configured->text)) result.history_players.push_back(binding.player.player_id);
        }
        if (!setup.control) return refuse<gc::ObserverSetup>("observer requires complete control presence");
        for (const auto& binding : input.player_bindings()) {
            const auto* faction = owned->data.faction(binding.faction);
            if (!faction) return refuse<gc::ObserverSetup>("missing observer faction");
            gc::ObserverPlayer player; player.player = binding.player.player_id;
            player.ai = !human(setup, player.player);
            for (const auto& relation : owned->relations.control) if (relation.player == player.player && relation.allied)
                player.allies.push_back(relation.other);
            result.players.push_back(prepare_observer_player(*faction, std::move(player)));
        }
        for (std::size_t i = 0; i < setup.control->planets.size(); ++i) {
            const auto& presence = setup.control->planets[i]; const auto& state = setup.control->state[i];
            const auto* source = planet_source(*owned, input, presence.planet);
            if (!source) return refuse<gc::ObserverSetup>("missing observer planet");
            gc::ObserverPlanet planet; planet.planet = presence.planet;
            planet.allegiance = state.current_player; planet.target_owner = state.target_player;
            planet.current_owner = state.current_player; planet.current_controller = state.controller;
            planet.space_owner = presence.starbase.owner; planet.ground_owner = presence.ground_base.owner;
            planet.space_level = presence.starbase.level; planet.ground_level = presence.ground_base.level;
            planet.political_control = state.current;
            for (const auto& transport : presence.landed) planet.landed_transports.push_back({transport.id, transport.owner, false, false});
            result.planets.push_back(prepare_observer_planet(*source, std::move(planet)));
            for (std::size_t ability = 0; ability < source->system_spies.size(); ++ability) {
                const auto& spy = source->system_spies[ability];
                const auto style = key(spy.activation_style) == "GALACTIC_AUTOMATIC" ? gc::SpyStyle::galactic_automatic
                    : key(spy.activation_style) == "GROUND_ACTIVATED" ? gc::SpyStyle::ground_activated : gc::SpyStyle::disabled;
                result.planet_spies.push_back({presence.planet, ability + 1, source->name, spy.mask,
                    spy.duration, spy.influence_range, style, spy.initially_enabled, spy.causes_despawn});
            }
        }
        for (std::size_t i = 0; i < owned->starting.bindings.size(); ++i) {
            const auto& binding = owned->starting.bindings[i]; const auto* type = owned->starting.types.find(binding.original_type);
            const bool stealth = owned->starting.runtime_types[i].skips_combat;
            const auto original = layers(owned->catalog, type->name, data::Category::game_object);
            bool generic = false; // WGUI-18 fresh generic-hero flag.
            if (const auto* node = data::retail::single(original, "Is_Generic_Hero")) {
                data::tag_trace::used(node); const auto value = data::retail::boolean(node->raw_text);
                if (!value) return refuse<gc::ObserverSetup>("invalid generic-hero flag");
                generic = *value;
            }
            result.types.push_back({binding.id, stealth, stealth && (generic || type->named_hero.value_or(false)), contains(type->category_mask, "Super")});
        }
        return core::Result<gc::ObserverSetup>::success(std::move(result));
    };
}
} // namespace
core::Result<void> validate_live_campaign_seats(const data::galactic::GalacticData& data,
    std::span<const CampaignPlayerBinding> players, std::span<const gc::Seat> seats) {
    for (const auto& seat : seats) if (seat.active && seat.kind == gc::SeatKind::human) {
        const auto binding = std::find_if(players.begin(), players.end(),
            [&](const auto& row) { return row.player.player_id == seat.player; });
        const auto* faction = binding == players.end() ? nullptr : data.faction(binding->faction);
        if (!faction || !faction->is_playable.value_or(false))
            return refuse<void>("active human seat requires a playable faction");
    }
    return core::Result<void>::success();
}
core::Result<CampaignSetupServices> prepare_live_campaign_services(const vfs::Vfs& filesystem,
    const data::Catalog& catalog, const data::galactic::GalacticData& data,
    const units::GalacticTypeTable& types, const CampaignSetupPlan& plan, std::string_view difficulty) {
    auto prepared = std::make_shared<Prepared>(); auto& p = *prepared;
    p.catalog = catalog; p.data = data;
    if (auto relations = prepare_live_relations(p, data, plan); !relations)
        return core::Result<CampaignSetupServices>::failure(relations.error());
    auto plots = load_story_plots(filesystem, data, plan);
    if (!plots) return core::Result<CampaignSetupServices>::failure(plots.error());
    const auto story_units = story_unit_names(plots.value());
    if (auto starting = prepare_live_starting_forces(p, catalog, types, plan, story_units); !starting)
        return core::Result<CampaignSetupServices>::failure(starting.error());
    if (auto resources = prepare_live_resources(p, filesystem, catalog, plan, difficulty); !resources)
        return core::Result<CampaignSetupServices>::failure(resources.error());
    for (const auto& location : plan.locations())
        if (!catalog.find(location.original_type, data::Category::game_object))
            p.note("campaign_unresolved_location", "Locations names unknown type " + location.original_type
                + "; the entry creates nothing and its placement is skipped (RGC-80/81)");
    for (const auto& location : plan.locations()) if (location.planet) {
        const auto original = layers(catalog, location.original_type, data::Category::game_object);
        for (const auto* tag : {"Planet_Black_Market_Modifier", "Planet_Tech_Availability_Rating", "Planet_Slice_Difficulty_Rating"})
            if (!data::retail::single(original, tag))
                p.note("campaign_omitted_planet_tag", location.original_type + ": " + tag
                    + " is omitted; zero is assumed, unverified (CGS-11)");
    }
    const std::shared_ptr<const Prepared> owned = prepared;
    CampaignSetupServices services;
    services.load_diagnostics = owned->diagnostics;
    services.numbered_abilities = numbered_abilities(*owned);
    services.annotate_load_notes = [owned, campaign = std::string(plan.campaign_name())](std::span<core::LoadNote> notes) {
        for (auto& note : notes) if (note.code >= "EAWR-LOAD-1000" && note.code <= "EAWR-LOAD-1199") {
            if (note.object == "GameConstants") {
                const auto& root = owned->constants.root;
                const auto found = std::find_if(root.children.begin(), root.children.end(), [&](const auto& node) {
                    return core::iequals(node.name, note.tag);
                });
                const auto& source = found == root.children.end() ? root.source : found->source;
                note.layer.mod_id = source.layer_id; note.file = source.logical_path; note.line = source.line;
                if (found != root.children.end()) note.authored_value = found->raw_text;
                continue;
            }
            auto originals = layers(owned->catalog, note.object, data::Category::game_object);
            if (originals.empty()) originals = layers(owned->catalog, note.object, data::Category::faction);
            if (originals.empty()) originals = layers(owned->catalog, campaign, data::Category::campaign);
            if (const auto* node = data::retail::single(originals, note.tag)) {
                note.layer.mod_id = node->source.layer_id;
                note.file = node->source.logical_path; note.line = node->source.line;
                note.authored_value = node->raw_text;
            } else if (!originals.empty() && note.file.empty()) {
                const auto& source = originals.front()->root.source;
                note.layer.mod_id = source.layer_id; note.file = source.logical_path; note.line = source.line;
            }
        }
    };
    services.load_notes = [owned, annotate = services.annotate_load_notes] {
        owned->load_collector.merge(owned->load_buffer);
        auto notes = owned->load_collector.snapshot(); annotate(notes); return notes;
    };
    if (diagnostics::GcMemory::enabled()) services.memory_inventory = [weak = std::weak_ptr<const Prepared>(owned)](diagnostics::GcMemory& memory) {
        if (const auto value = weak.lock()) {
            memory.row("gc.providers.catalog", value->catalog.definitions());
            memory.row("gc.providers.galactic_data", value->data);
            memory.row("gc.providers.economics", value->economics.types);
        }
    };
    install_live_placement_services(services, owned, plan);
    install_live_conflict_services(services, owned);
    install_live_ability_services(services, owned);
    install_live_income_service(services, owned);
    install_live_observer_service(services, owned);
    return core::Result<CampaignSetupServices>::success(std::move(services));
}
} // namespace eawr::campaign
