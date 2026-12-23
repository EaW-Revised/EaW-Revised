#include "eawr/campaign/start_owners.hpp"

#include "eawr/campaign/setup_plan.hpp"
#include "eawr/campaign/starting_forces.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/sim/galactic/control.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <string_view>

namespace eawr::campaign {
namespace {
namespace gc = sim::galactic;

std::string fold(const std::string_view text) {
    std::string result(text);
    for (char& c : result)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return result;
}

// The two container types the placement dispatch looks up by name (WGS-80).
constexpr std::string_view fleet_name = "Galactic_Fleet", squadron_name = "Galactic_Squadron";

// The campaign's starting types and everything they are composed of, read like the game's own type table but for
// these names only, so no galaxy and no full table are loaded.
units::GalacticTypeTable starting_types(const data::Catalog& catalog, const data::galactic::Campaign& campaign) {
    std::vector<std::string> names{std::string(fleet_name), std::string(squadron_name)};
    std::set<std::string> seen{fold(fleet_name), fold(squadron_name)};
    const auto want = [&](const std::string& name) {
        if (!name.empty() && seen.insert(fold(name)).second) names.push_back(name);
    };
    for (const auto& record : campaign.starting_forces) want(record.type);
    for (;;) {
        auto table = units::galactic_type_table(catalog, false, names, true);
        const std::size_t known = names.size();
        for (const auto& type : table.types) {
            for (const auto& name : type.company_units) want(name);
            for (const auto& name : type.squadron_units) want(name);
            want(type.company_transport);
            want(type.additional_creation_type);
        }
        if (names.size() == known) return table;
    }
}

} // namespace

std::vector<std::string> campaign_start_owners(const data::galactic::GalacticData& data, const data::Catalog& catalog,
                                               const data::galactic::Campaign& campaign) {
    std::vector<std::string> owners(campaign.planets.size());
    const units::GalacticTypeTable types = starting_types(catalog, campaign);

    // One player per faction of the data; the player and faction identity is its position plus one.
    std::vector<CampaignPlayerBinding> players;
    std::map<std::string, gc::PlayerId> player_of;
    gc::PoliticalControlSetup control;
    for (const auto& faction : data.factions) {
        const auto id = static_cast<gc::PlayerId>(players.size() + 1);
        players.push_back({{id, id, 0}, faction.name, true});
        player_of.emplace(fold(faction.name), id);
        control.players.push_back({id, faction.is_neutral.value_or(false), faction.is_playable.value_or(false), id});
    }
    auto relations = prepare_initial_campaign_relations(data, players);
    if (!relations) return owners;
    control.relations = relations.value().control;

    std::vector<FleetTypeBinding> bindings;
    gc::TypeId fleet_type{}, squadron_type{};
    for (const auto& type : types.types) {
        // A type the game's own setup would refuse places nothing here.
        if (!units::resolve_initial_galactic_type(types, type.name)) continue;
        const auto id = static_cast<gc::TypeId>(bindings.size() + 1);
        bindings.push_back({id, type.name});
        if (fold(type.name) == fold(fleet_name)) fleet_type = id;
        if (fold(type.name) == fold(squadron_name)) squadron_type = id;
    }
    auto inputs = prepare_initial_starting_force_inputs(types, bindings, relations.value().placement, fleet_type, squadron_type);
    if (!inputs) return owners;
    auto creation = prepare_nested_creation(inputs.value());
    if (!creation) return owners;
    std::set<gc::TypeId> omitted;
    omit_unusable_templates(creation.value(), omitted);
    std::map<std::string, gc::TypeId> identity;
    for (const auto& binding : bindings) identity.emplace(fold(binding.original_type), binding.id);
    for (std::size_t i = 0; i < bindings.size(); ++i)
        control.types.push_back({bindings[i].id, 0, inputs.value().runtime_types[i].skips_combat});

    const auto* limit = data.constant("Max_Ground_Forces_On_Planet");
    const auto surface = limit && limit->number ? limit->number->trunc_to_integer() : 1;
    control.max_ground_forces = static_cast<std::uint32_t>(std::clamp<std::int64_t>(surface, 1, 1024));

    CampaignPlacementContext context;
    context.production.nested_creation = std::move(creation).value();
    std::map<std::string, std::vector<const data::galactic::PlacedType*>> records;
    for (const auto& record : campaign.starting_forces) records[fold(record.location)].push_back(&record);
    // The setup's own order: planet by planet, the records as authored (WGS-70), placed, applied and controlled by the
    // same code. Nothing on one planet depends on another, so each gets a setup of its own.
    gc::GalacticSetup setup;
    sim::EntityId next = 1;
    for (std::size_t i = 0; i < campaign.planets.size(); ++i) {
        const auto id = static_cast<gc::PlanetId>(i + 1);
        const auto* source = data.planet(campaign.planets[i]);
        gc::ControlPlanet planet; planet.planet = id;
        gc::PlanetProduction production; production.planet = id;
        if (source != nullptr) {
            planet.surface_accessible = source->planet_surface_accessible.value_or(true);
            planet.retains_residual = source->planet_retains_residual_influence.value_or(true);
            planet.leaning = source->political_control.value_or(sim::math::Fixed{});
            const auto leaning = player_of.find(fold(source->political_faction));
            if (leaning != player_of.end()) planet.leaning_player = leaning->second;
            production.maximum_space_level = source->max_space_base.value_or(5);
        }
        setup.control = control;
        setup.control->planets = {planet};
        setup.movement.emplace();
        setup.fleets.clear();
        context.control = *setup.control;
        context.movement = *setup.movement;
        context.census.objects.clear();
        context.production.planets = {std::move(production)};
        const auto at = records.find(fold(campaign.planets[i]));
        if (at != records.end()) for (const auto* record : at->second) {
            const auto owner = player_of.find(fold(record->faction));
            const auto type = identity.find(fold(record->type));
            const auto* unit = types.find(record->type);
            if (owner == player_of.end() || type == identity.end() || unit == nullptr || omitted.contains(type->second)
                || !campaign_behavior_creates(unit->behavior) || !campaign_type_creatable(types, record->type)) continue;
            const StartingForceRequest request{id, owner->second, type->second, record->type, false, {}};
            const auto placed = place_starting_force(inputs.value(), request, next, setup, context);
            if (!placed || !apply_starting_force_placement(inputs.value(), request, placed.value(), setup, context)) continue;
            next = placed.value().next_id;
            setup.fleets.insert(setup.fleets.end(), placed.value().fleets.begin(), placed.value().fleets.end());
        }
        gc::PlanetControl previous; previous.planet = id;
        const auto step = gc::calculate_planet_control(*setup.control, setup.control->planets.front(), previous,
            setup.fleets, &*setup.movement, {}, 0);
        if (!step) continue;
        const auto player = step.value().state.current_player;
        if (player == 0 || player > data.factions.size()) continue;
        const auto& faction = data.factions[player - 1];
        if (!faction.is_neutral.value_or(false)) owners[i] = faction.name;
    }
    return owners;
}

} // namespace eawr::campaign
