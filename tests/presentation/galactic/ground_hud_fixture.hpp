#pragma once
#include "fleet_hud_fixture.hpp"
#include "hud_clock_fixture.hpp"

namespace eawr::viewer::galactic {
inline bool ground_fixture(std::string_view name) { return name.starts_with("ground-"); }
inline void configure_ground_fixture(sim::galactic::GalacticSetup& setup,
    sim::galactic::PlayerId local, std::string_view name,
    std::vector<sim::galactic::FleetDisplayType>& traits,
    std::vector<sim::galactic::FleetDisplayVisibility>& visibility,
    std::map<sim::galactic::TypeId,std::string>& names) {
    namespace g = sim::galactic;
    // GHUD-S68: the structure-row fixtures also carry a production table with the planet's built land
    // structures. The production helper resets the fleet and observer tables, so it runs first.
    const bool structures = name.starts_with("ground-structures");
    const bool sale_units = name == "ground-unit-sale";
    if (structures || sale_units || name == "ground-representative" || name == "ground-tray") configure_synthetic_hud_production(setup,local);
    configure_fleet_hud_fixture(setup,local,"fleet-drag",traits,visibility,names);
    const auto enemy = local == 1 ? 2U : 1U;
    const bool representative = name == "ground-representative";
    // The hidden-structures variant is the opponent's planet: a local owner always knows its structures.
    // "ground-unseen" is an opponent planet whose ground force size is not known to the local player (UNKNOWN line).
    const bool unseen = name == "ground-unseen";
    // "ground-invasion": the opponent's planet held by its landed companies, fully observed, under the local fleet
    // 601: a drop on its ground is an invasion (WGM-39/42). "ground-invasion-base": the same planet held only by its
    // ground base, its ground force unknown to the local player (no ground cards drawn).
    const bool invasion_base = name == "ground-invasion-base";
    // "ground-unknown": the opponent's planet with three companies of two types, only their number known (GHUD-S104).
    const bool unknown = name == "ground-unknown";
    const auto owner = (name == "ground-count" || representative || unknown) || name == "ground-foreign" || name == "ground-structures-hidden"
        || unseen || name.starts_with("ground-invasion") ? enemy : local;
    std::erase_if(setup.fleets, [local](const auto& row) { return row.owner != local; });
    // "ground-no-lander": the same accessible surface, but no fleet type carries ground forces, so nothing can land (GPD-29).
    setup.fleet_control->types[0].transport = name != "ground-no-lander";
    if (name == "ground-launch-move" || name == "ground-tray" || name == "ground-transfer" || name == "ground-slot-return"
        || name == "ground-launch-lit") {
        setup.planets[1].position = setup.planets[0].position;
        setup.planets[1].position.x = sim::math::Fixed::from_raw(setup.planets[0].position.x.raw()
            + 4 * sim::math::Fixed::scale);
        setup.planets[1].position.z = sim::math::Fixed::from_raw(setup.planets[0].position.z.raw()
            + 10 * sim::math::Fixed::scale);
        // Explicit synthetic empty transport payloads, including the already orbiting companies.
        for (auto& type : setup.movement->types) if (type.type == 1000) type.transport = true;
        for (const auto id : {7001ULL, 7002ULL, 7004ULL, 8001ULL, 8002ULL, 8003ULL})
            setup.movement->contents.push_back({id, {}});
        if (name == "ground-transfer") setup.movement->contents.push_back({8004, {}});
    }
    names[1000] = "Stormtrooper_Team";
    setup.control.emplace(); auto& control = *setup.control;
    control.change_seconds = sim::math::Fixed::from_raw(60 * sim::math::Fixed::scale);
    control.max_ground_forces = 10; // Explicit synthetic provider constant.
    for (const auto& player : setup.players) {
        control.players.push_back({player.player_id,player.player_id == setup.players.back().player_id,
            player.player_id != setup.players.back().player_id,player.faction_id});
        for (const auto& other : setup.players)
            control.relations.push_back({player.player_id,other.player_id,player.player_id == other.player_id});
    }
    for (const auto& type : setup.fleet_control->types) control.types.push_back({type.type,0,false,true});
    for (auto& planet : setup.planets) {
        g::ControlPlanet p; p.planet = planet.id; p.type = planet.id;
        p.surface_accessible = name != "ground-inaccessible";
        if (planet.id == 101) { planet.owner = owner; p.landed = {{8001,1000,owner},{8002,1000,owner},{8003,1000,owner}}; }
        if (name == "ground-transfer" && planet.id == 102) { planet.owner = owner; p.landed = {{8004,1000,owner}}; }
        control.planets.push_back(p);
    }
    for (const auto& route : setup.routes) control.routes.push_back({route.id,{}});
    if (name == "ground-noncombat") {
        // GGS-11: explicit synthetic transport with a noncombat passenger, as in the captured hero teams.
        // Combat power and stay-in-transport flags must not block linking to this allied surface.
        control.ground_capability_types = {{1000, {}, true, false}, {1001, {}, false, true},
            {1002, {}, false, false}, {1003, {}, false, false}};
        control.planets[0].ground_base = {local, 1};
        for (auto& type : setup.movement->types) if (type.type == 1000) type.transport = true;
        sim::EntityId passenger = 9001;
        for (const auto id : {7001ULL, 7002ULL, 7004ULL, 8001ULL, 8002ULL, 8003ULL})
            setup.movement->contents.push_back({id, {{passenger++, 1001}}});
    }
    for (auto& player : setup.observer->players)
        if (name == "ground-foreign" && player.player == local) player.allies.push_back(enemy);
    for (auto& planet : setup.observer->planets) if (planet.planet == 101) {
        planet.allegiance = planet.target_owner = planet.ground_owner = planet.space_owner = owner;
        planet.current_owner = planet.current_controller = owner;
        planet.landed_transports = {{8001,owner,false,false},{8002,owner,false,false},{8003,owner,true,false}};
    }
    if (unknown) {
        for (auto& planet : control.planets) if (planet.planet == 101) planet.landed[1].type = 1002;
        for (auto& planet : setup.observer->planets) if (planet.planet == 101) planet.landed_transports[2].delete_pending = false;
    }
    if (invasion_base) {
        for (auto& planet : control.planets) if (planet.planet == 101) { planet.landed.clear(); planet.ground_base = {owner, 1}; }
        for (auto& planet : setup.observer->planets) if (planet.planet == 101) planet.landed_transports.clear();
    }
    if (name == "ground-transfer") for (auto& planet : setup.observer->planets) if (planet.planet == 102) {
        planet.allegiance = planet.target_owner = planet.ground_owner = planet.space_owner = owner;
        planet.current_owner = planet.current_controller = owner;
        planet.landed_transports = {{8004,owner,false,false}};
    }
    if (name == "ground-launch-lit") {
        // GFDH-04: ground-launch-move plus an allied surface with no stack of its own, so a held stack has one to light.
        for (auto& planet : setup.planets) if (planet.id == 102) planet.owner = local;
        for (auto& planet : control.planets) if (planet.planet == 102) planet.ground_base = {local, 1};
        for (auto& planet : setup.observer->planets) if (planet.planet == 102) {
            planet.allegiance = planet.target_owner = planet.ground_owner = planet.space_owner = local;
            planet.current_owner = planet.current_controller = local;
        }
    }
    if (name == "ground-slot-return") {
        // Two launchable companies, an empty return surface, and a space-only
        // control in the neighbouring orbit position.
        // Keep the empty landing/transfer surfaces allied independently of the
        // troops: political control otherwise has no base or residual controller.
        for (auto& planet : control.planets) if (planet.planet == 101 || planet.planet == 106)
            planet.ground_base = {local, 1};
        for (auto& planet : control.planets) if (planet.planet == 101) planet.landed.pop_back();
        for (auto& planet : setup.observer->planets) if (planet.planet == 101) planet.landed_transports.pop_back();
        for (auto& fleet : setup.fleets) if (fleet.id == 602) fleet.members = {{7004, 1001}};
        std::erase_if(setup.movement->contents,
            [](const auto& row) { return row.container == 7004 || row.container == 8003; });
    }
    if (structures) {
        // Five land positions, three built: two of the planet owner's, one owned by the other side.
        // Types 1004 and 1005 are structure types of the census (population 0).
        const auto whole = [](std::int64_t value) { return sim::math::Fixed::from_raw(value * sim::math::Fixed::scale); };
        setup.census->types.push_back({1005, whole(0), 0});
        names[1004] = "E_Ground_Barracks"; names[1005] = "E_Ground_Turbolaser_Tower";
        for (auto& row : setup.production->planets) if (row.planet == 101) {
            auto tower = row.offers.back(); tower.type = 1005; tower.sellable = false;
            row.offers.push_back(tower); // Explicit synthetic never-sale provider for the owned tower.
            row.ground_slots = 5;
            row.target_owner = row.starbase_owner = row.ground_occupier = owner;
            const auto structure = [&](sim::EntityId id, g::TypeId type, g::PlayerId who) {
                g::ProductionObject object;
                object.id = id; object.type = type; object.owner = who;
                object.domain = g::ProductionDomain::ground; object.kind = g::ProductionKind::structure;
                return object;
            };
            row.objects = {structure(9101, 1004, owner), structure(9102, 1005, owner), structure(9103, 1004, owner == local ? enemy : local)};
        }
    }
    if (sale_units) {
        const auto whole = [](std::int64_t value) { return sim::math::Fixed::from_raw(value * sim::math::Fixed::scale); };
        for (auto& type : setup.census->types) type.authored_price = whole(101);
        setup.census->types[4].named_hero = true; // synthetic 1003 (hero cell)
        for (const auto& row : control.planets) for (const auto& unit : row.landed)
            setup.census->objects.push_back({unit.id, unit.type, unit.owner, row.planet, row.planet,
                false, false, unit.type, 0, g::ActorCombatRole::transport, {}, {}, whole(151)});
        for (const auto& fleet : setup.fleets) for (const auto& member : fleet.members)
            setup.census->objects.push_back({member.id, member.type, fleet.owner, fleet.orbit, fleet.id,
                false, false, member.type, 0, g::ActorCombatRole::ordinary, {}, {}, whole(151)});
        std::sort(setup.census->objects.begin(), setup.census->objects.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        for (auto& row : setup.production->planets) row.ground_occupier = row.target_owner;
    }
    if (representative) {
        // GGS-09: populated enemy payload, with only size permission. The named
        // hero's portrait may represent the stack; its identity is never a cell.
        names[1001] = "AT_AT_Walker";
        names[1003] = "Darth_Vader";
        setup.census->objects = {
            {8001, 1000, owner, 101, 101, false, false, 1000, 0, g::ActorCombatRole::transport},
            {8002, 1000, owner, 101, 101, false, false, 1000, 0, g::ActorCombatRole::transport},
            {8101, 1001, owner, 101, 8001, false, false, 1001, 0, g::ActorCombatRole::ordinary},
            {8201, 1003, owner, 101, 8002, false, false, 1003, 0, g::ActorCombatRole::ordinary}};
        // A census publication also enables combat-skip queries for every
        // live orbit/surface identity; the fixture must qualify those actors.
        setup.census->objects.push_back({8003, 1000, owner, 101, 101, false, true, 1000,
            0, g::ActorCombatRole::transport});
        for (const auto& fleet : setup.fleets) for (const auto& member : fleet.members)
            setup.census->objects.push_back({member.id, member.type, fleet.owner, fleet.orbit, fleet.id,
                false, false, member.type, 0, member.type == 1000
                    ? g::ActorCombatRole::transport : g::ActorCombatRole::ordinary});
        std::sort(setup.census->objects.begin(), setup.census->objects.end(),
            [](const auto& a, const auto& b) { return a.id < b.id; });
        if (!setup.movement) setup.movement.emplace();
        for (auto& type : setup.movement->types) if (type.type == 1000) type.transport = true;
        for (const auto& fleet : setup.fleets) for (const auto& member : fleet.members)
            if (member.type == 1000) setup.movement->contents.push_back({member.id, {}});
        setup.movement->contents.push_back({8001, {{8101, 1001}}});
        setup.movement->contents.push_back({8002, {{8201, 1003}}});
        setup.movement->contents.push_back({8003, {}});
        std::sort(setup.movement->contents.begin(), setup.movement->contents.end(),
            [](const auto& a, const auto& b) { return a.container < b.container; });
    }
    const auto mask = (unseen || invasion_base ? 0U : g::bit(g::Intelligence::ground_count)) | g::bit(g::Intelligence::ownership)
        | g::bit(g::Intelligence::fleet_presence) | g::bit(g::Intelligence::fleet_count)
        | ((name == "ground-count" || representative || unknown || unseen || invasion_base) ? 0U : g::bit(g::Intelligence::ground_contents))
        | (structures && name != "ground-structures-hidden" ? g::bit(g::Intelligence::structures) : 0U);
    for (auto& player : setup.observer->players) player.default_intelligence = mask;
    for (auto& row : setup.observer->records) row.mask = mask;
}
// The pending battle choice over a galaxy whose planet 101 belongs to the local player and has a surface to reach: only
// such a planet opens its detail view (planet_detail_access). "battle-choice" itself has no owner and no surface.
inline constexpr std::string_view battle_choice_surface = "battle-choice-surface";
inline void configure_battle_choice_surface(sim::galactic::GalacticSetup& setup, sim::galactic::PlayerId local,
    std::vector<sim::galactic::FleetDisplayType>& traits,
    std::vector<sim::galactic::FleetDisplayVisibility>& visibility,
    std::map<sim::galactic::TypeId,std::string>& names) {
    configure_ground_fixture(setup, local, "ground-contents", traits, visibility, names);
}
} // namespace eawr::viewer::galactic
