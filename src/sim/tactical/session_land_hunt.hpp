#pragma once

#include "session_land_formation.hpp"
#include "session_land_garrison.hpp"
#include "eawr/sim/tactical/combat.hpp"
#include "eawr/sim/tactical/snapshot.hpp"

#include <algorithm>
#include <array>
#include <utility>

namespace eawr::sim::tactical::session_detail {

// FC-49: the common Hunt phase relative to the switch, as in session_cmd_lanes.
inline bool land_hunt_due(const AbilitySlot& slot, const std::uint64_t tick) noexcept {
    return slot.active && (!slot.expires_tick || tick < slot.expires_tick) && (tick - slot.started_tick) % 30 == 0;
}

// Cheap negative check during the existing partitioned history copy. New
// activations later in this tick also request the service.
inline bool land_hunter_due(const LiveUnit& unit, const AbilityTable& abilities, const std::uint64_t tick) {
    if (!unit.abilities) return false;
    const auto& slots = unit.abilities->slots;
    for (std::size_t i = 0; i < slots.size(); ++i) {
        if (!land_hunt_due(slots[i], tick)) continue;
        const auto* profile = abilities.find(unit.state.type_id);
        if (profile && profile->abilities[i].kind == AbilityKind::hunt) return true;
    }
    return false;
}

// The same reachable-zone and one-squad placement for player moves and Hunt.
inline bool place_land_move(LandSession& land, LandPathRequest& request, bool generic_team, bool packing) {
    const std::array masks{request.mask};
    land.destination_zones.prepare(land.occupancy, masks);
    const auto& zones = *land.destination_zones.find(request.mask);
    const auto placement = land_nearest_zone_position(land.occupancy, zones, request.start, request.end);
    if (!placement) return false;
    // Keep the click intact until a pack-up completes. Resolve it against
    // the occupancy the path search will actually use.
    if (packing) return true;
    request.end = *placement;
    // LMF-03..05: a one-squad ground formation also places its box around occupied bodies.
    if (!generic_team && land.content.formation.authored) {
        const std::array single{request.entity};
        const auto plans = plan_land_group_move(land, single, *placement, {});
        if (plans && !plans->empty()) request.end = plans->front().destination;
    }
    return true;
}

// LR11-03..05: one point per idle leader. Patrol orders are derived from the
// saved switch and published world, never appended to the player journal.
inline core::Result<void> land_hunt_service(const auto& session, LandSession& land,
    std::vector<LiveUnit>& live, const PartitionExecutor& executor) {
    using math::Fixed;
    const auto& abilities = session.abilities;
    const auto tick = session.completed_tick;
    const auto squads = land.movement.squads();
    const auto members = land.movement.members();
    // Same surviving leader as land-targets. Members are in ascending object order.
    std::vector<const LandMovingMember*> leaders(squads.size());
    for (const auto& member : members) if (!leaders[member.squad]) leaders[member.squad] = &member;
    const auto& terrain = land.occupancy.terrain();
    std::optional<std::array<Fixed, 4>> bounds;
    if (const auto map = terrain.map_bounds()) {
        bounds = std::array{map->min_x, map->min_y, map->max_x, map->max_y};
    } else if (session.fog) {
        // LC-85: land starts bind the fog grid over the entire battle rectangle.
        const auto& grid = session.fog->rules();
        bounds = std::array{grid.map_left, Fixed::from_raw(grid.map_top.raw() - grid.cell_size.raw() * grid.cells_tall),
            Fixed::from_raw(grid.map_left.raw() + grid.cell_size.raw() * grid.cells_wide), grid.map_top};
    }
    if (!bounds) return core::Result<void>::success();
    const auto instances = session.current_snapshot->instances();
    const auto& players = session.setup.players;
    const auto& targets = land.combat_state.targets;
    const auto& roster = std::as_const(live);
    std::vector<std::optional<math::Vec3>> moves(squads.size());
    std::vector<std::optional<core::Diagnostic>> errors(squads.size());
    const auto scanned = executor.execute_phase("land-hunt", tick_partition_count, [&](const std::size_t partition) {
        const auto range = partition_range(partition, squads.size());
        for (auto i = range.begin; i < range.end; ++i) {
            const auto* leader = leaders[i];
            if (!leader || land.duel(leader->object) || leader->gates.animation_prevents_movement) continue;
            // LC-83: the final stop signal can be absent even after braking.
            const bool at_rest = leader->profile.walk_transition && leader->state == LandWalkState::stopping
                && leader->speed == Fixed{} && !leader->gates.stop_point && !leader->gates.stop_almost_finished;
            if (leader->state != LandWalkState::stopped && leader->state != LandWalkState::deployed && !at_rest) continue;
            const auto* holder = land_live_unit(roster, leader->object);
            if (!holder || !holder->abilities) continue;
            const auto* profile = abilities.find(holder->state.type_id);
            const auto slot = profile ? ability_slot(*profile, AbilityKind::hunt) : std::nullopt;
            if (!slot) continue;
            if (!land_hunt_due(holder->abilities->slots[*slot], tick)
                || ability_movement_disabled(*profile, *holder->abilities)) continue;
            const auto& squad = squads[i];
            if (squad.order == LandMoveOrder::following || squad.order == LandMoveOrder::recovering
                || squad.order == LandMoveOrder::yielded || land.searches.contains(squad.object)
                || land.formations.contains(squad.formation) || land.garrison_entries.contains(squad.object)
                || land_squad_jumping(land, i) || targets.at(squad.object).first != invalid_entity_id
                || (holder->combat && holder->combat->attack_target != invalid_entity_id)) continue;
            const auto owner = holder->state.owner;
            const auto player = std::find_if(players.begin(), players.end(),
                [owner](const auto& value) { return value.player_id == owner; });
            if (player == players.end()) continue;
            const auto seat = static_cast<std::size_t>(player - players.begin());
            const auto fogged = [&](math::Vec3 point) { return session.fog && !session.fog->revealed(seat, point); };
            std::vector<HuntEnemy> enemies;
            // LC-90: the same mask as combat, before the cap and any draw.
            // Fogged terrain can be explored, hidden objects supply no points.
            auto published = instances.begin();
            for (const auto& candidate : members) {
                while (published != instances.end() && published->entity_id < candidate.object) ++published;
                if (published == instances.end() || published->entity_id != candidate.object
                    || (session.fog && !(published->visible_to & (std::uint64_t{1} << seat)))) continue;
                const auto* enemy = land_live_unit(roster, candidate.object);
                if (!enemy || !players_hostile(session.snapshot_players, owner, enemy->state.owner)) continue;
                const auto* type = abilities.find(enemy->state.type_id);
                enemies.push_back({enemy->state.position, false, type && type->force_sensitive});
                if (enemies.size() == 128) break;
            }
            CombatRandom random(session.setup.seed, tick, leader->object, 0xfffe0006U); // existing WAB-54 Hunt stream
            const auto point = hunt_destination(holder->state.position, bounds, profile->hunt_reveal_range,
                profile->force_sensitive, enemies, fogged, random);
            if (point) moves[i] = point.value();
            else errors[i] = point.error();
        }
    });
    if (!scanned) return scanned;
    for (const auto& error : errors) if (error) return core::Result<void>::failure(*error);
    // The path arena and formation membership are ordered writes. Combat retains
    // ownership of target acquisition and the ordinary land opportunity deadline.
    for (std::size_t i = 0; i < squads.size(); ++i) {
        if (!moves[i]) continue;
        const auto& squad = squads[i];
        const auto id = squad.object;
        auto* root = land_live_unit(live, id);
        if (!root) continue;
        auto request = land.requests.at(id);
        request.start = squad.position;
        request.end = {moves[i]->x, moves[i]->y};
        if (!place_land_move(land, request, squad.generic_team, false)) continue;
        release_land_formation_member(land, id);
        static_cast<void>(land.movement.drop_order(i));
        static_cast<void>(land.movement.set_formation(i, 0, {}));
        land.requests.at(id) = request;
        land.searches.emplace(id, LandPathService::begin(land.occupancy, land.arena, request));
        root->state.order = Order{};
        root->state.order.kind = OrderKind::attack_move;
        root->state.order.issued_tick = tick;
        root->state.order.destination = *moves[i];
        for (const auto& member : members) if (member.squad == i) {
            if (auto* child = land_live_unit(live, member.object)) child->state.order = root->state.order;
        }
    }
    return core::Result<void>::success();
}

} // namespace eawr::sim::tactical::session_detail
