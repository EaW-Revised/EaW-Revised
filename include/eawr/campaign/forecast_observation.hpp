#pragma once

#include "eawr/sim/galactic/fleet_intelligence.hpp"

#include <algorithm>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace eawr::campaign {

// Retain the immutable solver input, never a later map publication. Apply membership
// before the observer groups anonymous ships or chooses the strongest known type.
// No unobserved type or object identity is returned to the forecast card.
struct ForecastOpposition {
    std::vector<sim::galactic::ObservedFleet> cards;
    sim::galactic::TypeId station{};
    bool incomplete{};
    std::vector<std::pair<sim::galactic::TypeId, std::size_t>> buildings{}; // land: the ground structures the player may see
};
// #14131: whom the ground solver took from the enemy side. `unseen`: it also fought with something no map shows.
struct ForecastGroundForces {
    std::vector<sim::EntityId> companies, buildings;
    bool unseen{};
};

class ForecastObservation final {
public:
    ForecastObservation(std::shared_ptr<const sim::galactic::GalacticSnapshot> snapshot,
        sim::galactic::PlanetId planet, sim::galactic::PlayerId player, sim::galactic::PlayerId enemy,
        std::vector<sim::EntityId> combatants, sim::galactic::TypeId station = {})
        : snapshot_(std::move(snapshot)), planet_(planet), player_(player), enemy_(enemy),
          combatants_(combatants.size()), station_(station) {
        std::sort(combatants.begin(), combatants.end());
        for (const auto& fleet : snapshot_->fleets()) {
            if (fleet.orbit != planet_ || fleet.owner != enemy_ || fleet.motion.transit) continue;
            for (const auto& member : fleet.members)
                if (!std::binary_search(combatants.begin(), combatants.end(), member.id))
                    excluded_.push_back(member.id);
        }
        std::sort(excluded_.begin(), excluded_.end());
    }

    ForecastObservation(std::shared_ptr<const sim::galactic::GalacticSnapshot> snapshot, sim::galactic::PlanetId planet,
        sim::galactic::PlayerId player, sim::galactic::PlayerId enemy, ForecastGroundForces ground)
        : snapshot_(std::move(snapshot)), planet_(planet), player_(player), enemy_(enemy),
          combatants_(ground.companies.size() + ground.buildings.size()), station_{}, ground_(std::move(ground)) {
        std::sort(ground_->companies.begin(), ground_->companies.end());
        std::sort(ground_->buildings.begin(), ground_->buildings.end());
    }

    [[nodiscard]] std::vector<sim::galactic::ObservedFleet> observe(
        std::span<const sim::galactic::FleetDisplayType> traits,
        const sim::galactic::UnknownUnitLookup& unknown = {}) const {
        // The live map grants current sight for each local observation. The observer
        // still checks for that row, fleet presence, count, contents and stealth.
        if (snapshot_->view_player() != player_) return {};
        const sim::galactic::FleetDisplayVisibility sight{planet_, true};
        auto observed = sim::galactic::observed_fleets(*snapshot_, player_, traits,
            std::numeric_limits<std::size_t>::max(), std::span{&sight, 1}, {}, {}, {}, excluded_, unknown);
        std::erase_if(observed.cards, [&](const auto& card) {
            return card.planet != planet_ || card.owner != enemy_;
        });
        return std::move(observed.cards);
    }
    [[nodiscard]] ForecastOpposition forecast_opposition(
        std::span<const sim::galactic::FleetDisplayType> traits,
        const sim::galactic::UnknownUnitLookup& unknown = {}) const {
        if (ground_) return ground_opposition(unknown);
        ForecastOpposition out;
        out.cards = observe(traits, unknown);
        // Membership was filtered by solved ID before grouping. An entire stealth
        // fleet can disappear here without leaving even an anonymous group.
        std::size_t disclosed{};
        for (const auto& card : out.cards)
            for (const auto& group : card.groups)
                if (group.type) disclosed += group.count;
        out.incomplete = disclosed != combatants_;
        if (station_) {
            if (snapshot_->view_player() == player_) for (const auto& row : snapshot_->observations())
                if (row.player == player_ && row.planet == planet_ && row.discovered && row.knowledge.space_level)
                    out.station = station_;
            if (!out.station) out.incomplete = true;
        }
        return out;
    }
private:
    // The rules of the focused planet (WGUI-41, GHUD-S68, GHUD-S104): the garrison by type when its contents are known, as
    // unknown companies when only their number is, and the structures when those are known. Whoever landed against the
    // garrison is on no map, and a base level alone names no building.
    [[nodiscard]] ForecastOpposition ground_opposition(const sim::galactic::UnknownUnitLookup& unknown) const {
        ForecastOpposition out;
        out.incomplete = true;
        if (snapshot_->view_player() != player_ || !snapshot_->observer() || !snapshot_->control()) return out;
        const auto of_planet = [&](const auto& rows) {
            const auto at = std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.planet == planet_; });
            return at == rows.end() ? nullptr : &*at;
        };
        const auto& observer = *snapshot_->observer();
        const auto sight = snapshot_->observations();
        const auto seen = std::find_if(sight.begin(), sight.end(),
            [&](const auto& row) { return row.player == player_ && row.planet == planet_ && row.discovered; });
        const auto* facts = of_planet(observer.planets);
        const auto* presence = of_planet(snapshot_->control()->planets);
        if (seen == sight.end() || !facts || !presence || presence->destroyed) return out;
        std::size_t disclosed{};
        const auto holds = [](const auto& ids, sim::EntityId id) { return std::binary_search(ids.begin(), ids.end(), id); };
        const auto garrison = [&](sim::galactic::PlayerId owner) {
            if (owner == facts->allegiance) return true;
            const auto host = std::find_if(observer.players.begin(), observer.players.end(),
                [&](const auto& row) { return row.player == facts->allegiance; });
            return host != observer.players.end() && std::find(host->allies.begin(), host->allies.end(), owner) != host->allies.end();
        };
        if (presence->surface_accessible && (seen->knowledge.ground_contents || seen->knowledge.ground_count)) {
            sim::galactic::ObservedFleet card;
            card.planet = planet_;
            card.owner = enemy_;
            std::vector<sim::galactic::TypeId> kinds;
            for (const auto& transport : facts->landed_transports) {
                if (transport.delete_pending || transport.owner != enemy_ || !garrison(transport.owner)
                    || !holds(ground_->companies, transport.id)) continue;
                const auto row = std::find_if(presence->landed.begin(), presence->landed.end(),
                    [&](const auto& force) { return force.id == transport.id && force.owner == transport.owner; });
                if (row == presence->landed.end()) continue;
                const auto actors = snapshot_->actor_records();
                const auto actor = std::lower_bound(actors.begin(), actors.end(), row->id,
                    [](const auto& value, auto id) { return value.id < id; });
                const auto type = actor != actors.end() && actor->id == row->id && actor->owner == row->owner
                    ? actor->original_type : row->type;
                ++card.count;
                const auto kind = static_cast<std::size_t>(std::find(kinds.begin(), kinds.end(), type) - kinds.begin());
                if (kind < kinds.size()) {
                    ++card.groups[kind].count;
                } else {
                    kinds.push_back(type);
                    auto& group = card.groups.emplace_back();
                    group.count = 1;
                    if (seen->knowledge.ground_contents) group.type = type;
                    else {
                        // Only the number of its type leaves this place.
                        group.unknown = static_cast<std::uint32_t>(kind);
                        if (unknown) group.look = unknown(type);
                    }
                }
                disclosed += seen->knowledge.ground_contents;
            }
            if (card.count) out.cards.push_back(std::move(card));
        }
        if (seen->knowledge.structures && snapshot_->production()) if (const auto* built = of_planet(snapshot_->production()->planets))
            for (const auto& object : built->objects) {
                if (object.domain != sim::galactic::ProductionDomain::ground || object.kind != sim::galactic::ProductionKind::structure
                    || object.owner != enemy_ || !holds(ground_->buildings, object.id)) continue;
                const auto at = std::find_if(out.buildings.begin(), out.buildings.end(), [&](const auto& row) { return row.first == object.type; });
                if (at == out.buildings.end()) out.buildings.emplace_back(object.type, 1);
                else ++at->second;
                ++disclosed;
            }
        // Knowing every building says nothing about troops. That none are there is knowledge of the garrison too.
        const bool troops = presence->surface_accessible && seen->knowledge.ground_contents;
        out.incomplete = ground_->unseen || !troops || disclosed != combatants_;
        return out;
    }
    std::shared_ptr<const sim::galactic::GalacticSnapshot> snapshot_;
    sim::galactic::PlanetId planet_;
    sim::galactic::PlayerId player_, enemy_;
    std::size_t combatants_;
    sim::galactic::TypeId station_;
    std::vector<sim::EntityId> excluded_;
    std::optional<ForecastGroundForces> ground_;
};

} // namespace eawr::campaign
