#include "eawr/campaign/galaxy.hpp"

#include "eawr/core/sha256.hpp"
#include "eawr/sim/galactic/graph.hpp"

#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <utility>

namespace eawr::campaign {
namespace {
std::string key(std::string text) {
    for (auto& c : text) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return text;
}
core::Result<GalaxyModel> invalid(const data::galactic::Campaign& campaign, std::string message) {
    core::Diagnostic diagnostic;
    diagnostic.code = std::string(sim::galactic::diagnostic_codes::invalid_setup);
    diagnostic.severity = core::Severity::error;
    diagnostic.logical_path = campaign.file;
    diagnostic.message = campaign.name + ": " + std::move(message);
    return core::Result<GalaxyModel>::failure(std::move(diagnostic));
}
} // namespace
core::Result<GalaxyModel> build_campaign_galaxy(const data::galactic::GalacticData& data,
    const units::GalacticTypeTable& types, const data::galactic::Campaign& campaign,
    const sim::galactic::PlayerId initial_owner, const sim::EntityId first_free) {
    const auto count = campaign.planets.size() + campaign.trade_routes.size();
    if (initial_owner == 0 || first_free == 0 || count >= std::numeric_limits<sim::EntityId>::max() - first_free)
        return invalid(campaign, "invalid initial owner or allocator frontier");
    const auto* maximum = data.constant("MaximumFleetMovementDistance");
    // #10518: an omitted constant keeps the code default of 1.
    if (maximum && !maximum->number)
        return invalid(campaign, "invalid MaximumFleetMovementDistance");
    GalaxyModel result;
    result.next_id = first_free;
    result.maximum_movement_distance = maximum ? *maximum->number
        : sim::math::Fixed::from_raw(sim::math::Fixed::scale);
    const auto warn = [&](std::string code, std::string message) {
        core::Diagnostic diagnostic;
        diagnostic.code = std::move(code);
        diagnostic.severity = core::Severity::warning;
        diagnostic.logical_path = campaign.file;
        diagnostic.message = campaign.name + ": " + std::move(message);
        result.diagnostics.push_back(std::move(diagnostic));
    };
    std::map<std::string, sim::galactic::PlanetId> ids;
    std::set<std::string> duplicate_endpoints;
    // The first planet of a name wins, as in GalacticData::planet; a scan per name is quadratic for a long list (#12702).
    std::map<std::string, const data::galactic::Planet*> authored;
    for (const auto& planet : data.planets) authored.try_emplace(key(planet.name), &planet);
    for (const auto& name : campaign.planets) {
        const auto found = authored.find(key(name));
        const auto* planet = found == authored.end() ? nullptr : found->second;
        if (data.galaxy_art_object(name) || (planet && !planet->has_planetary_behavior()))
            return invalid(campaign, "non-conquerable galaxy art object listed as a planet: " + name);
        if (!planet || !planet->galactic_position) return invalid(campaign, "missing Galactic_Position for " + name);
        const auto id = result.next_id++;
        // WGS-184: live lookup visits front-inserted objects, so the last-created exact type wins.
        if (!ids.insert_or_assign(key(planet->name), id).second)
            duplicate_endpoints.insert(key(planet->name));
        const auto& p = *planet->galactic_position;
        result.planets.push_back({id, {p.x, p.y, p.z}, initial_owner});
        result.names.push_back({id, planet->name});
    }
    std::set<std::pair<sim::galactic::PlanetId, sim::galactic::PlanetId>> linked_pairs;
    for (const auto& name : campaign.trade_routes) {
        const auto* route = data.trade_route(name);
        // CGS-06: debug build, campaign load: a route name that resolves to no route is reported and left out of the
        // campaign's routes; loading continues.
        if (!route) {
            warn("campaign_unknown_trade_route", "Trade_Routes names unknown route " + name + "; it is left out (CGS-06)");
            continue;
        }
        // WGS-182/183: no link without both live endpoint types; an endpoint that is no planet type is never live.
        if (!authored.contains(key(route->point_a)) || !authored.contains(key(route->point_b))) {
            warn("campaign_route_unknown_endpoint", "skipped route " + name + ": an endpoint is not a planet type");
            continue;
        }
        // WGS-182/183: no link without both live endpoint types. Variants do not alias
        // their parent type. Keep skipped definitions in content identity, not graph IDs.
        const auto a = ids.find(key(route->point_a)); const auto b = ids.find(key(route->point_b));
        // Diagnose ambiguity only when a route actually looks up this endpoint type.
        for (const auto& endpoint : {route->point_a, route->point_b}) {
            if (duplicate_endpoints.contains(key(endpoint)))
                warn("campaign_route_duplicate_endpoint", "route " + name
                    + " endpoint selects first live (last-created) campaign planet instance: " + endpoint);
        }
        if (a == ids.end() || b == ids.end()) {
            if (a != ids.end() || b != ids.end())
                warn("campaign_route_external_endpoint", "skipped route " + name
                    + ": endpoint outside campaign: " + (a == ids.end() ? route->point_a : route->point_b));
            continue;
        }
        // WGS-185: later authored routes cannot replace an already linked planet pair.
        const auto pair = std::minmax(a->second, b->second);
        if (!linked_pairs.emplace(pair.first, pair.second).second) {
            warn("campaign_route_duplicate_pair", "ignored later route for an already linked endpoint pair: " + name);
            continue;
        }
        auto speed = route->hs_speed_factor;
        if (!speed || speed->raw() <= 0) {
            warn("campaign_route_speed_default", "missing or invalid HS_Speed_Factor for " + name + "; using 1.0");
            speed = sim::math::Fixed::from_integer(1).value();
        }
        const auto id = result.next_id++;
        result.routes.push_back({id, a->second, b->second, *speed});
        result.names.push_back({id, route->name});
    }
    auto graph = sim::galactic::PlanetGraph::build(result.planets, result.routes, result.maximum_movement_distance);
    if (!graph) return invalid(campaign, graph.error().message);
    // ADR-017: GC original-type identity participates without changing the tactical type table.
    const auto data_identity = data::galactic::content_identity(data);
    const auto type_identity = units::galactic_content_identity(types);
    const std::string domain = "eawr-campaign-galaxy-content-v1";
    std::vector<std::uint8_t> bytes(domain.begin(), domain.end());
    bytes.insert(bytes.end(), data_identity.begin(), data_identity.end());
    bytes.insert(bytes.end(), type_identity.begin(), type_identity.end());
    result.content_identity = core::sha256(bytes);
    return core::Result<GalaxyModel>::success(std::move(result));
}
} // namespace eawr::campaign
