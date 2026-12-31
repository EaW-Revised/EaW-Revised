#include "../support/result.hpp"
#include "eawr/vfs/vfs.hpp"
#include "../support/env.hpp"
#include "../support/temp_dir.hpp"
#include "galactic_support.hpp"
#include "ability_fixture.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/campaign/conflict_policy.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/campaign/tactical_return_live.hpp"
#include "eawr/campaign/space_entry.hpp"
#include "eawr/campaign/auto_resolve_outcome.hpp"
#include "eawr/campaign/auto_resolve_live.hpp"
#include "eawr/assets/map.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/tactical/admission.hpp"
#include "eawr/sim/tactical/motion.hpp"
#include "eawr/sim/galactic/victory.hpp"
#include "eawr/sim/galactic/control.hpp"
#include "../../src/campaign/battle_return_internal.hpp"
#include "../../src/campaign/campaign_battle_globals.hpp"
#include "../../src/campaign/galactic_ai_lane_inbox.hpp"
#include "eawr/script/foc/galactic_ai_state.hpp"
#include "eawr/script/foc/tactical_ai.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {
namespace gc = eawr::sim::galactic;
namespace tactical = eawr::sim::tactical;
namespace campaign = eawr::campaign;
using galactic_test::expect;
using eawr::sim::math::Fixed;
Fixed f(const std::int64_t n) { return Fixed::from_integer(n).value(); }
template<class T> T checked(eawr::core::Result<T> result) {
    return eawr::testing::take(std::move(result));
}
void okay(eawr::core::Result<void> result) {
    eawr::testing::must(std::move(result));
}

gc::GalacticSetup galaxy() {
    gc::GalacticSetup s; s.seed = 71;
    s.players = {{1, 1, 0}, {2, 2, 0}};
    s.seats = {{{1}, 1, gc::SeatKind::human, 0, true, 1}, {{2}, 2, gc::SeatKind::ai, 1, true, 0}};
    s.planets = {{1, {}, 2}, {2, {f(12), {}, {}}, 1}};
    s.routes = {{4, 1, 2, f(1)}};
    s.fleets = {{10, 1, 1, {{20, 1}, {21, 3}, {22, 1}, {24, 2}, {25, 3}}},
        {11, 1, 2, {{30, 1}}}, {12, 2, 1, {{40, 1}}}};
    s.rules.maximum_fleet_movement_distance = f(12);
    s.fleet_control.emplace(); s.fleet_control->types = {{1, false, true, false}, {2, false, true, true}, {3, false, false, false}};
    s.movement.emplace(); auto& m = *s.movement; m.mode_modifier = f(1);
    m.types = {{1, f(2), f(100), 0, true, false, false, false}, {2, {}, f(50), 0, false, true, false, false},
        {3, {}, f(10), 0, false, false, false, false}};
    m.players = {{1, f(1), f(3), false}, {2, f(1), f(3), false}};
    m.planets = {{1, f(1), false}, {2, f(1), false}};
    m.contents = {{24, {{23, 3}}}};
    for (const auto& p : s.players) for (const auto& q : s.planets) m.access.push_back({p.player_id, q.id, true, false});
    return s;
}
campaign::ConflictRecord conflict(const gc::GalacticSetup& setup) {
    campaign::ConflictRecord c; auto world = checked(gc::GalacticSession::create(setup));
    c.id = world.next_entity_id(); c.planet = 1; c.invader = 1; c.defender = 2;
    c.forces = {{20, 1, 1, 10}, {21, 3, 1, 10}, {22, 1, 1, 10, campaign::ForceRole::reinforcement},
        {23, 3, 1, 10, campaign::ForceRole::rider}, {24, 2, 1, 10, campaign::ForceRole::retained},
        {25, 3, 1, 10}, {40, 1, 2, 12}};
    c.forces[1].hero = true; c.forces[3].carrier = 20;
    c.station = c.id + 1; c.station_level = 1;
    c.forces.push_back({c.station, 3, 1, 0, campaign::ForceRole::escort, true});
    c.seats = {{{1}, 1}, {{2}, 2}};
    c.tactical.players = {{1, 1, 1, 1}, {2, 2, 2, 1}};
    c.tactical.first_free_entity_id = c.id + 2;
    for (const auto& row : c.forces) {
        if (row.role == campaign::ForceRole::retained || row.role == campaign::ForceRole::rider || row.role == campaign::ForceRole::reinforcement) continue;
        tactical::UnitState unit; unit.entity_id = row.id; unit.type_id = row.type; unit.owner = row.owner;
        c.tactical.units.push_back(unit);
    }
    tactical::CarriedObject cargo; cargo.entity_id = 23; cargo.type_id = 3;
    expect(tactical::contain_object(c.tactical.units.front(), cargo, false), "cargo attaches to persistent flagship");
    return c;
}
tactical::TacticalContent content(const campaign::ConflictRecord&) {
    tactical::TacticalContent c;
    c.motion.rules.arc_degrees = f(30); c.motion.rules.expansion_distance = f(10);
    c.motion.profiles.push_back({1, f(1), f(1), f(1), f(1), f(1)});
    for (const auto type : {1ULL, 3ULL}) { tactical::DurabilityProfile p; p.type_id = type; p.max_hull = f(100); c.durability.profiles.push_back(p); }
    tactical::AbilityProfile ability; ability.kind = tactical::AbilityKind::turbo;
    c.abilities.profiles.push_back({1, {ability}});
    c.victory.condition = tactical::VictoryCondition::all_enemy_units_destroyed;
    c.victory.relevant_types = {1, 3};
    c.victory.starbase_types = {3}; c.victory.contenders = {1, 2}; c.victory.controlled_players = {1, 2};
    tactical::RetreatConfig retreat; retreat.rules.campaign = true; retreat.rules.players = {{1, 2, true}, {2, 2, true}};
    retreat.actors = {{20, 1, true, true, true, true}, {40, 2, true, true, true, true}};
    retreat.actors[0].persistent = true; retreat.actors[1].persistent = true;
    retreat.prevention = {{40, 0, {1}}}; c.retreat = std::move(retreat);
    return c;
}
eawr::core::Result<tactical::TacticalContent> resolve_content(const campaign::ConflictRecord& c) {
    return eawr::core::Result<tactical::TacticalContent>::success(content(c));
}
gc::TacticalLayerCommand envelope(const campaign::ConflictRecord& c, tactical::PlayerCommand command) {
    tactical::TacticalReplay replay; replay.setup.players = c.tactical.players;
    replay.final_tick_count = 1; replay.commands.push_back(std::move(command));
    const auto bytes = checked(tactical::write_replay(replay));
    const auto header = static_cast<std::size_t>(bytes[10]) | (static_cast<std::size_t>(bytes[11]) << 8U);
    const auto start = header + replay.setup.players.size() * 24 + 4;
    return {c.id, bytes[start + 20], {bytes.begin() + static_cast<std::ptrdiff_t>(start), bytes.end()}};
}
void hero(campaign::GameSession& game) {
    game.set_hero_defeat_resolver([](const auto& c, const auto& force, const auto& result, const auto&) {
        gc::HeroDefeat d; d.id = force.id; d.type = d.respawn_type = force.type; d.owner = force.owner;
        d.killer = result.final_blow_player; d.planet = c.planet; d.named = true; d.default_seconds = f(1);
        return eawr::core::Result<std::optional<gc::HeroDefeat>>::success(d);
    });
}
void purchased_station_upgrade_return() {
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        auto world = checked(gc::GalacticSession::create(galaxy()));
        auto c = conflict(galaxy()); c.tactical.campaign.emplace();
        campaign::TacticalReturnPlan plan;
        plan.result.upgrades.push_back({1234, c.station, 1});
        campaign::TacticalReturnState state;
        eawr::platform::ThreadWorkerAdapter executor(workers);
        okay(campaign::apply_tactical_return(world, c, plan, state, executor));
        expect(state.upgrades.size() == 1 && state.upgrades[0].upgrade.holder == c.station,
            "purchased station upgrade stays distinct from a planet entitlement");
        const auto restored = checked(campaign::decode_tactical_return_state(campaign::encode_tactical_return_state(state)));
        expect(restored.upgrades.size() == 1 && restored.upgrades[0].upgrade.holder == c.station,
            "purchased station upgrade identity survives save and reload");
        plan.result.upgrades.clear();
        okay(campaign::apply_tactical_return(world, c, plan, state, executor));
        expect(state.upgrades.empty(), "an empty tactical return clears the previous upgrade list");
    }
}
void retreat_destination_ties() {
    for (const bool surface : {false, true}) for (unsigned tier = 0; tier < 4; ++tier) {
        std::optional<std::string> reference;
        for (const auto workers : eawr::platform::determinism_worker_counts()) for (const bool reverse : {false, true}) {
            auto setup = galaxy(); setup.players.push_back({3, 3, 0});
            setup.planets = {{1, {}, 2}, {2, {f(-3), f(4), {}}, tier == 2 ? 3U : 2U},
                {3, {{}, {}, f(-5)}, tier == 2 ? 3U : 2U}};
            setup.movement->planets.push_back({3, f(1), false});
            for (const auto& player : setup.players) for (const auto& planet : setup.planets)
                if (player.player_id == 3 || planet.id == 3) setup.movement->access.push_back({player.player_id, planet.id, true, false});
            setup.movement->players.push_back({3, f(1), f(3), false});
            std::erase_if(setup.fleets, [](const auto& fleet) { return fleet.id == 11; });
            if (tier == 0) {
                setup.fleets.push_back({11, 1, 2, {{30, 1}}});
                setup.fleets.push_back({13, 1, 3, {{31, 1}}});
            }
            std::sort(setup.fleets.begin(), setup.fleets.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
            std::sort(setup.movement->access.begin(), setup.movement->access.end(), [](const auto& a, const auto& b) {
                return std::pair{a.player, a.planet} < std::pair{b.player, b.planet};
            });
            setup.control.emplace(); auto& control = *setup.control;
            control.change_seconds = f(1); control.max_ground_forces = 10;
            control.routes = {{4, f(1)}};
            control.players = {{1, false, true, 1}, {2, false, true, 2}, {3, true, false, 3}};
            for (const auto& a : control.players) for (const auto& b : control.players)
                control.relations.push_back({a.player, b.player, a.player == b.player});
            control.types = {{1, 0, false, false}, {2, 0, false, true}, {3, 0, false, false}};
            for (const auto& planet : setup.planets) {
                gc::ControlPlanet row; row.planet = planet.id; row.type = 100 + planet.id; row.surface_accessible = true;
                if (planet.id != 1 && tier == 1) row.ground_base = {1, 1};
                control.planets.push_back(row);
            }
            // Source qualifies too, at zero distance, and must still be excluded from an orbital retreat. A surface retreat may stay
            // (surface_retreat_may_stay), so there nothing of the player's holds the source.
            if (!surface) control.planets[0].ground_base = {1, 1};
            if (surface) {
                for (auto& fleet : setup.fleets) if (fleet.orbit == 1) fleet.owner = 2;
                setup.movement->types[1].hyperspace_speed = f(2);
                setup.movement->types[1].hyperspace_eligible = true;
                setup.movement->types[1].squadron = false;
                setup.movement->types[1].transport = true;
                setup.movement->contents.push_back({50, {}});
                control.planets[0].landed = {{50, 2, 1}};
            }
            auto world = checked(gc::GalacticSession::create(setup));
            if (reverse) world.scramble_storage_for_testing();
            for (unsigned restore = 0; restore < 3; ++restore) {
                expect(checked(campaign::retreat_destination(*world.snapshot(), 1, 1, surface)) == 3,
                    "WGM-211/212 every tier keeps the last-created equal-distance planet, including after restore");
                okay(world.load_checkpoint_state(checked(world.save_checkpoint_state())));
            }
            eawr::platform::ThreadWorkerAdapter executor(workers);
            campaign::ConflictRecord conflict; conflict.planet = 1;
            conflict.layer = surface ? campaign::BattleLayer::land : campaign::BattleLayer::space;
            campaign::TacticalReturnPlan plan; plan.result.retreat_player = 1;
            if (!surface) plan.retreat_fleets = {10};
            campaign::TacticalReturnState state;
            okay(campaign::apply_tactical_return(world, conflict, plan, state, executor));
            const auto snapshot = world.snapshot(); const auto fleets = snapshot->fleets();
            const auto departed = std::find_if(fleets.begin(), fleets.end(), [&](const auto& fleet) {
                return surface ? std::any_of(fleet.members.begin(), fleet.members.end(), [](const auto& member) { return member.id == 50; }) : fleet.id == 10;
            });
            expect(departed != fleets.end() && departed->motion.transit && departed->motion.transit->path.back() == 3,
                "WGM-212 tactical return actually departs to the selected tie winner");
            if (reference) expect(*reference == world.state_sha256(), "retreat ties equal on 1/2/4/8 workers and scrambled storage");
            else reference = world.state_sha256();
        }
    }
    // Unequal squared distances that round to the same Fixed length must not tie.
    auto setup = galaxy(); setup.planets.push_back({3, {f(12), Fixed::from_raw(1), {}}, 1});
    setup.movement->planets.push_back({3, f(1), false});
    for (const auto& player : setup.players) setup.movement->access.push_back({player.player_id, 3, true, false});
    std::sort(setup.movement->access.begin(), setup.movement->access.end(), [](const auto& a, const auto& b) {
        return std::pair{a.player, a.planet} < std::pair{b.player, b.planet};
    });
    auto world = checked(gc::GalacticSession::create(setup));
    expect(checked(eawr::sim::math::length(setup.planets[1].position))
        == checked(eawr::sim::math::length(setup.planets[2].position)),
        "rounded tie fixture has identical Q24 lengths for (12,0,0) and (12,one-raw-quantum,0)");
    expect(eawr::sim::math::compare_squared_lengths(setup.planets[1].position, setup.planets[2].position) < 0,
        "squared raw distances are (12*scale)^2 and (12*scale)^2+1 respectively");
    expect(checked(campaign::retreat_destination(*world.snapshot(), 1, 2, false)) == 2,
        "WGM-211 a genuinely closer candidate replaces the newer rounded-length tie");
    expect(eawr::sim::math::compare_squared_lengths({f(3), f(4), {}}, {{}, {}, f(-5)}) == 0,
        "equal 3D magnitudes compare equal");
    const auto low = Fixed::from_raw(std::numeric_limits<std::int64_t>::min());
    const auto high = Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
    expect(eawr::sim::math::compare_squared_lengths({low, low, low}, {high, high, high}) > 0,
        "squared distance comparison retains full signed-raw range without overflow");
}
void retreat_orbital_occupation() {
    // WGM-27/63: a retained departure planet is not current orbital occupation.
    for (const bool surface : {false, true}) for (unsigned presence = 0; presence < 10; ++presence) {
        std::optional<std::string> reference;
        for (const auto workers : eawr::platform::determinism_worker_counts()) {
            auto setup = galaxy();
            setup.players.push_back({3, 3, 0});
            setup.movement->players.push_back({3, f(1), f(3), false});
            setup.planets.push_back({3, {f(12), f(6), {}}, 2});
            setup.movement->planets.push_back({3, f(1), false});
            for (const auto& player : setup.players) for (const auto& planet : setup.planets)
                if (player.player_id == 3 || planet.id == 3)
                    setup.movement->access.push_back({player.player_id, planet.id, true, false});
            std::sort(setup.movement->access.begin(), setup.movement->access.end(), [](const auto& a, const auto& b) {
                return std::pair{a.player, a.planet} < std::pair{b.player, b.planet};
            });
            // Planet 2 is the closer fallback; only genuine own occupation at 3 outranks it. The orbit of the source would count for a
            // surface retreat (#7983), so somebody else holds it there.
            if (surface) setup.fleets[0].owner = 2;
            setup.fleets[1].orbit = 3;
            if (presence == 2) setup.fleets[1].owner = 2;
            if (presence == 4 || presence == 7 || presence == 8 || presence == 9) {
                setup.fleets.push_back({13, 2, 3, {{31, 3}}});
                // Tick-zero insertion assigns orbit order; reverse the owners to
                // exercise an earlier ordinary enemy without injecting runtime state.
                if (presence == 8) {
                    setup.fleets[1].owner = 2;
                    setup.fleets.back().owner = 1;
                }
            }
            if (presence == 6) std::erase_if(setup.fleets, [](const auto& row) { return row.id == 11; });
            setup.control.emplace(); auto& control = *setup.control;
            control.change_seconds = f(1); control.max_ground_forces = 10;
            control.routes = {{4, f(1)}};
            control.players = {{1, false, true, 1}, {2, false, true, 2}, {3, true, false, 3}};
            for (const auto& a : control.players) for (const auto& b : control.players)
                control.relations.push_back({a.player, b.player, a.player == b.player});
            control.types = {{1, 0, false, false}, {2, 0, false, true}, {3, 0, false, false}};
            if (presence >= 3 && presence <= 5) control.types[0].stealth = true;
            if (presence == 7) control.types[2].stealth = true;
            for (const auto& planet : setup.planets) {
                gc::ControlPlanet row; row.planet = planet.id; row.type = 100 + planet.id; row.surface_accessible = true;
                row.ground_base = {2, 1};
                if (planet.id == 2 && presence != 6) row.ground_base = {1, 1};
                // Owner-save shape: a friendly spy does not override a hostile starbase.
                if (planet.id == 3 && (presence == 3 || presence == 6)) row.starbase = {presence == 3 ? 2U : 1U, 1};
                control.planets.push_back(row);
            }
            auto world = checked(gc::GalacticSession::create(setup));
            if (presence == 1) {
                const auto moved = checked(world.admit_native_fleet(1, gc::MoveFleet{11, {3, 2}, {}}));
                expect(moved.admitted, "own fleet departs the enemy-held candidate planet");
                const auto fleets = world.snapshot()->fleets();
                const auto departed = std::find_if(fleets.begin(), fleets.end(), [](const auto& row) { return row.id == 11; });
                expect(departed != fleets.end() && departed->orbit == 0 && departed->motion.transit,
                    "WGM-27 native departure unlinks the source orbit");
                auto retained = std::vector<gc::Fleet>(fleets.begin(), fleets.end());
                const auto stale = std::find_if(retained.begin(), retained.end(), [](const auto& row) { return row.id == 11; });
                expect(stale != retained.end(), "departing fleet remains available for the stale-source query");
                if (stale != retained.end()) stale->orbit = 3;
                expect(checked(gc::orbital_occupation(&control, 3, retained, &*setup.movement)) == 0,
                    "a synthetic retained source cannot make an in-transit fleet occupy orbit");
            }
            const gc::PlanetId expected = presence == 0 || presence == 5 || presence == 6 || presence == 7 || presence == 9 ? 3 : 2;
            world.scramble_storage_for_testing();
            for (unsigned restore = 0; restore < 3; ++restore) {
                expect(checked(campaign::retreat_destination(*world.snapshot(), 1, 1, surface)) == expected,
                    "WGM-C01 retreat occupation respects starbase, ordinary fleet order and stealth fallback, excluding transit");
                const auto saved = checked(world.save_checkpoint_state());
                auto restored = checked(gc::GalacticSession::from_replay(world.record()));
                okay(restored.load_checkpoint_state(saved));
                world = std::move(restored);
            }
            if (!surface) {
                eawr::platform::ThreadWorkerAdapter executor(workers);
                campaign::ConflictRecord c; c.planet = 1;
                campaign::TacticalReturnPlan plan; plan.result.retreat_player = 1; plan.retreat_fleets = {10};
                campaign::TacticalReturnState state;
                okay(campaign::apply_tactical_return(world, c, plan, state, executor));
                const auto fleets = world.snapshot()->fleets();
                const auto returned = std::find_if(fleets.begin(), fleets.end(), [](const auto& row) { return row.id == 10; });
                expect(returned != fleets.end() && returned->motion.transit && returned->motion.transit->path.back() == expected,
                    "tactical retreat departs to the eligible candidate rather than the stale transit source");
            }
            if (reference) expect(*reference == world.state_sha256(), "retreat occupation matches on 1/2/4/8 workers");
            else reference = world.state_sha256();
        }
    }
    // Runtime combat skipping can differ from the static type's stealth flag.
    gc::PoliticalControlSetup control; control.types = {{1, 0, false, false}};
    std::vector<gc::Fleet> fleets = {{11, 1, 3, {{30, 1}}}, {13, 2, 3, {{31, 1}}}};
    fleets[0].motion.orbit_entry = 10; fleets[1].motion.orbit_entry = 20;
    std::vector<gc::CensusObject> actors;
    for (const auto& fleet : fleets) {
        gc::CensusObject actor; actor.id = fleet.members.front().id; actor.owner = fleet.owner;
        actor.original_type = actor.current_type = 1; actor.combat_role = gc::ActorCombatRole::ordinary;
        actor.abilities.present = true; actor.abilities.combat_skip = fleet.owner == 1;
        actors.push_back(actor);
    }
    expect(checked(gc::orbital_occupation(&control, 3, fleets, nullptr, actors)) == 2,
        "WGM-C03 live combat skip lets the ordinary enemy fleet take precedence over an earlier friendly spy");
    actors.front().abilities.combat_skip = false;
    expect(checked(gc::orbital_occupation(&control, 3, fleets, nullptr, actors)) == 1,
        "disabling live combat skip restores the first ordinary fleet as orbital occupant");
}
void retreat_reported_geometry() {
    // Refs #7979: battle planet 1, the planet the fleet came from (2) and a planet more than twice as far (3).
    // Cases: the origin holds nothing of the player, an orbiting fleet, a fleet still in transit, landed troops only.
    for (unsigned origin = 0; origin < 4; ++origin) {
        std::optional<std::string> reference;
        for (const auto workers : eawr::platform::determinism_worker_counts()) {
            auto setup = galaxy();
            setup.players.push_back({3, 3, 0});
            setup.movement->players.push_back({3, f(1), f(3), false});
            setup.planets = {{1, {}, 2}, {2, {f(50), f(33), {}}, 1}, {3, {f(5), f(132), {}}, 1}};
            setup.routes = {{4, 1, 2, f(1)}, {5, 2, 3, f(1)}};
            setup.rules.maximum_fleet_movement_distance = f(200);
            setup.movement->planets.push_back({3, f(1), false});
            for (const auto& player : setup.players) for (const auto& planet : setup.planets)
                if (player.player_id == 3 || planet.id == 3)
                    setup.movement->access.push_back({player.player_id, planet.id, true, false});
            std::sort(setup.movement->access.begin(), setup.movement->access.end(), [](const auto& a, const auto& b) {
                return std::pair{a.player, a.planet} < std::pair{b.player, b.planet};
            });
            setup.fleets[1].orbit = origin == 1 ? 2U : 3U;
            setup.control.emplace(); auto& control = *setup.control;
            control.change_seconds = f(1); control.max_ground_forces = 10;
            control.routes = {{4, f(1)}, {5, f(1)}};
            control.players = {{1, false, true, 1}, {2, false, true, 2}, {3, true, false, 3}};
            for (const auto& a : control.players) for (const auto& b : control.players)
                control.relations.push_back({a.player, b.player, a.player == b.player});
            control.types = {{1, 0, false, false}, {2, 0, false, true}, {3, 0, false, false}};
            for (const auto& planet : setup.planets) {
                gc::ControlPlanet row; row.planet = planet.id; row.type = 100 + planet.id; row.surface_accessible = true;
                if (planet.id == 3) row.ground_base = {1, 1};
                control.planets.push_back(row);
            }
            if (origin == 3) {
                setup.movement->types[1].transport = true;
                setup.movement->types[1].squadron = false;
                setup.movement->contents.push_back({50, {}});
                control.planets[1].landed = {{50, 2, 1}};
            }
            auto world = checked(gc::GalacticSession::create(setup));
            if (origin == 2) {
                expect(checked(world.admit_native_fleet(1, gc::MoveFleet{11, {3, 2}, {}})).admitted,
                    "own fleet is on its way to the origin planet");
            }
            const gc::PlanetId expected = origin == 1 ? 2 : 3;
            expect(checked(campaign::retreat_destination(*world.snapshot(), 1, 1, false)) == expected,
                "WGM-61 only an orbit or base on record keeps the retreat at the nearer origin planet");
            eawr::platform::ThreadWorkerAdapter executor(workers);
            campaign::ConflictRecord c; c.planet = 1;
            campaign::TacticalReturnPlan plan; plan.result.retreat_player = 1; plan.retreat_fleets = {10};
            campaign::TacticalReturnState state;
            okay(campaign::apply_tactical_return(world, c, plan, state, executor));
            const auto fleets = world.snapshot()->fleets();
            const auto returned = std::find_if(fleets.begin(), fleets.end(), [](const auto& row) { return row.id == 10; });
            expect(returned != fleets.end() && returned->motion.transit && returned->motion.transit->path.back() == expected,
                "the retreating fleet departs for the selected planet");
            if (reference) expect(*reference == world.state_sha256(), "reported retreat case matches on 1/2/4/8 workers");
            else reference = world.state_sha256();
        }
    }
}
void gift_keeps_campaign_return() {
    for (const auto humans : {2U, 3U, 4U}) {
        std::optional<campaign::BattleResult> reference_result;
        std::string reference_galaxy;
        for (const auto workers : eawr::platform::determinism_worker_counts()) for (const bool gifting : {false, true}) {
            auto setup = galaxy();
            setup.player_economy = gc::PlayerEconomySetup{{{1, f(100), f(1000), 0, 0}, {2, f(100), f(1000), 0, 0}}};
            for (std::uint32_t seat = 3; seat <= humans + 1; ++seat)
                setup.seats.push_back({{seat}, 1, gc::SeatKind::human, 0, true, 1});
            setup.seat_control.emplace(); setup.seat_control->teams = {{1, {1}, false}};
            setup.seat_control->controllers = {{1, gc::FactionControl::human, gc::FactionControl::ai, {}, {}},
                {2, gc::FactionControl::ai, gc::FactionControl::ai, {}, {}}};
            auto c = conflict(setup);
            for (std::uint32_t seat = 3; seat <= humans + 1; ++seat) c.seats.push_back({{seat}, 1});
            c.tactical.campaign.emplace(); c.tactical.controllers.emplace();
            c.tactical.campaign->reserves = {{22, 1, 1, false, 0, {}}};
            for (const auto owner : {1U, 2U}) {
                tactical::EconomyPlayer account; account.player = owner; account.credit_cap = f(1000);
                account.credits = f(100); account.population_cap = 20;
                c.tactical.campaign->players.push_back(account);
            }
            for (const auto& seat : setup.seats)
                c.tactical.controllers->seats.push_back({seat.seat_id, seat.player, seat.kind, seat.active});
            c.tactical.controllers->factions = {{1, tactical::FactionController::humans}, {2, tactical::FactionController::ai}};
            auto binding = content(c); binding.economy.campaign = true;
            binding.economy.players = c.tactical.campaign->players;
            binding.economy.campaign_population = {{1, 1}, {3, 0}};
            binding.retreat->prevention.clear(); binding.retreat->attrition_factor = {};
            tactical::RetreatActor reserve_actor{22, 1, true, true, true, true}; reserve_actor.persistent = true;
            binding.retreat->actors.push_back(reserve_actor);
            auto game = checked(campaign::GameSession::create(setup));
            okay(game.stage_battle(c, binding, campaign::ScriptRequirement::none));
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            (void)checked(game.step(executor));
            expect(game.battle() && game.battle()->controller_policy(), "GC return fixture explicitly enables co-op policy");
            if (!game.battle() || !game.battle()->controller_policy()) continue;
            const auto before = game.battle()->units();
            const auto source = std::find_if(before.begin(), before.end(), [](const auto& row) {
                return row.owner == 1 && row.control == tactical::UnitControl::mobile;
            });
            expect(source != before.end(), "GC return fixture supplies a giftable persistent root");
            if (source == before.end()) continue;
            const auto recipient = source->controller_seat.value == 1 ? 3U : 1U;
            const auto issue = [&](const eawr::sim::SeatId sender, const std::uint64_t sequence,
                                   std::vector<eawr::sim::EntityId> units, tactical::CommandPayload payload) {
                tactical::PlayerCommand command{{0, 1, sequence}, std::move(units), std::move(payload), sender, tactical::CommandOrigin::seat};
                const auto body = checked(tactical::encode_command_body(command, game.battle()->initial_setup()));
                okay(game.submit({{game.completed_tick(), sender, sequence},
                    gc::TacticalLayerCommand{c.id, tactical::command_body_opcode(command), body}}));
            };
            issue({1}, 1, {}, tactical::ReinforcePayload{1, {}, 22});
            (void)checked(game.step(executor));
            const auto arrivals = game.battle()->units();
            expect(std::any_of(arrivals.begin(), arrivals.end(), [](const auto& unit) {
                return unit.entity_id == 22 && unit.owner == 1 && unit.controller_seat.value == 1;
            }), "P7 return fixture deploys the persistent reserve for its caller");
            if (gifting) {
                issue(source->controller_seat, 2, {source->entity_id}, tactical::GiftPayload{{recipient}});
                issue({1}, 3, {22}, tactical::GiftPayload{{3}});
            }
            (void)checked(game.step(executor));
            if (gifting) {
                const auto after = game.battle()->units();
                const auto gifted = std::find_if(after.begin(), after.end(), [&](const auto& row) { return row.entity_id == source->entity_id; });
                expect(gifted != after.end() && gifted->owner == source->owner && gifted->controller_seat.value == recipient,
                    "gift changes temporary control while retaining the campaign faction owner");
            }
            okay(game.submit({{game.completed_tick(), {1}, 4}, gc::SeatLeave{}}));
            (void)checked(game.step(executor));
            issue({3}, 5, {}, tactical::RetreatPayload{tactical::RetreatAction::start});
            std::optional<campaign::BattleResult> result;
            for (unsigned frame = 0; frame < 600 && game.battle(); ++frame) {
                const auto tick = checked(game.step(executor));
                if (tick.result) result = tick.result;
            }
            expect(result && !game.battle(), "gifted persistent units return through the ordinary campaign retreat path");
            if (!result) continue;
            expect(std::any_of(result->forces.begin(), result->forces.end(), [](const auto& force) {
                return force.id == 22 && force.disposition == campaign::ForceDisposition::retreated;
            }), "P7 called-in reserve survives gift/departure and retreats for its original faction");
            const auto returned = game.galaxy().snapshot();
            const auto fleets = returned->fleets();
            expect(std::all_of(result->forces.begin(), result->forces.end(), [&](const auto& force) {
                const auto sent = std::find_if(c.forces.begin(), c.forces.end(), [&](const auto& row) { return row.id == force.id; });
                return force.disposition != campaign::ForceDisposition::retreated
                    || (sent != c.forces.end() && sent->role == campaign::ForceRole::rider) // cargo is in its carrier, not in the fleet
                    || std::any_of(fleets.begin(), fleets.end(), [&](const auto& fleet) {
                        return std::any_of(fleet.members.begin(), fleet.members.end(), [&](const auto& member) { return member.id == force.id; });
                    });
            }), "TL-22: a retreat is no script departure: every ship that retreated is still in the galaxy");
            if (!reference_result) { reference_result = result; reference_galaxy = game.galaxy().state_sha256(); }
            expect(result == reference_result && game.galaxy().state_sha256() == reference_galaxy,
                "gifting leaves faction battle result, credits, population, losses and returned fleets unchanged on 1/2/4/8 workers");
        }
    }
}

// L-55 (#8532): a space battle of a real GameSession continues the campaign's GlobalValue registry. The link is the production
// CampaignBattleGlobals over the real story-owned store (its checked commit, quotas and saved block); the battle publishes its
// registry through the link the session hands every child, as the tactical AI host does, and the campaign registry is read back
// after the child ends by a return and by a retreat. The store rides the session's native state exactly as the runtime's async-lane
// component carries it, so a real GameSession checkpoint taken right after the return is loaded back and compared (registry,
// state hash, recapture). A write-back that commits nothing, commits late, or commits for a refused battle fails here.
std::string text_in(const eawr::campaign::GalacticStoryGlobals& store, const std::string& key) {
    const auto found = store.values().find(key);
    if (found == store.values().end()) return "<absent>";
    const auto* text = std::get_if<std::string>(&found->second);
    return text ? *text : "<not text>";
}
// The story-owned store (its checked commit and quotas) as the campaign-side registry a battle continues.
struct StoryStoreAdapter final : eawr::campaign::CampaignGlobalStore {
    explicit StoryStoreAdapter(std::shared_ptr<eawr::campaign::GalacticStoryGlobals> store) : store_(std::move(store)) {}
    const Registry* values() const override { return &store_->values(); }
    void commit(eawr::script::authoritative::ServiceReport& report) override { if (on_commit) on_commit(); store_->commit(report); }
    void notes(std::vector<eawr::core::LoadNote>&) override {}
    std::shared_ptr<eawr::campaign::GalacticStoryGlobals> store_;
    std::function<void()> on_commit; // observes the barrier the write-back commits at
};
// The campaign registry as a native-state component of the session checkpoint (the runtime keeps it in its async-lane component).
class RegistryState final : public eawr::script::foc::galactic_ai::StateContributor {
public:
    using NativeState = eawr::script::foc::galactic_ai::NativeState;
    explicit RegistryState(std::shared_ptr<eawr::campaign::GalacticStoryGlobals> store) : store_(std::move(store)) {}
    eawr::core::Result<NativeState> capture() const override {
        // A component is never empty: the first byte says whether the registry is live (an unrestored one encodes nothing).
        NativeState state; std::vector<std::uint8_t> bytes{static_cast<std::uint8_t>(store_->active() ? 1 : 0)}; store_->encode(bytes);
        state.components.emplace("story_globals", std::move(bytes));
        return eawr::core::Result<NativeState>::success(std::move(state));
    }
    eawr::core::Result<void> restore(const NativeState& state) override {
        const auto found = state.components.find("story_globals");
        if (found == state.components.end()) return fail("registry component missing");
        if (found->second.empty()) return fail("registry component is empty");
        const auto body = std::span<const std::uint8_t>(found->second).subspan(1);
        if (found->second.front() == 0) return body.empty() ? eawr::core::Result<void>::success() : fail("registry component framing");
        const auto used = store_->restore_prefix(body);
        if (!used || used.value() != body.size()) return fail("registry component does not decode");
        return eawr::core::Result<void>::success();
    }
    eawr::core::Result<std::string> state_hash() const override {
        auto state = capture();
        if (!state) return eawr::core::Result<std::string>::failure(state.error());
        return eawr::script::foc::galactic_ai::native_state_hash(state.value());
    }
private:
    static eawr::core::Result<void> fail(std::string message) {
        eawr::core::Diagnostic error; error.code = "EAWR-TEST-REGISTRY"; error.message = std::move(message);
        return eawr::core::Result<void>::failure(std::move(error));
    }
    std::shared_ptr<eawr::campaign::GalacticStoryGlobals> store_;
};
// no_publish: the battle publishes nothing. refused: it publishes, then the layer refuses the result before the campaign applies it.
enum class Route { victory, retreat, no_publish, refused };
// The two-human space battle the registry cases share.
struct GlobalsBattle {
    gc::GalacticSetup setup;
    campaign::ConflictRecord conflict;
    tactical::TacticalContent content;
};
GlobalsBattle globals_battle() {
    auto setup = galaxy();
    setup.player_economy = gc::PlayerEconomySetup{{{1, f(100), f(1000), 0, 0}, {2, f(100), f(1000), 0, 0}}};
    setup.seats.push_back({{3}, 1, gc::SeatKind::human, 0, true, 1});
    setup.seat_control.emplace(); setup.seat_control->teams = {{1, {1}, false}};
    setup.seat_control->controllers = {{1, gc::FactionControl::human, gc::FactionControl::ai, {}, {}},
        {2, gc::FactionControl::ai, gc::FactionControl::ai, {}, {}}};
    auto c = conflict(setup);
    c.seats.push_back({{3}, 1});
    c.tactical.campaign.emplace(); c.tactical.controllers.emplace();
    c.tactical.campaign->reserves = {{22, 1, 1, false, 0, {}}};
    for (const auto owner : {1U, 2U}) {
        tactical::EconomyPlayer account; account.player = owner; account.credit_cap = f(1000);
        account.credits = f(100); account.population_cap = 20;
        c.tactical.campaign->players.push_back(account);
    }
    for (const auto& seat : setup.seats)
        c.tactical.controllers->seats.push_back({seat.seat_id, seat.player, seat.kind, seat.active});
    c.tactical.controllers->factions = {{1, tactical::FactionController::humans}, {2, tactical::FactionController::ai}};
    auto binding = content(c); binding.economy.campaign = true;
    binding.economy.players = c.tactical.campaign->players;
    binding.economy.campaign_population = {{1, 1}, {3, 0}};
    binding.retreat->prevention.clear(); binding.retreat->attrition_factor = {};
    tactical::RetreatActor reserve_actor{22, 1, true, true, true, true}; reserve_actor.persistent = true;
    binding.retreat->actors.push_back(reserve_actor);
    return {std::move(setup), std::move(c), std::move(binding)};
}
// #13067: a player who rejoins during a battle restores the running child before the campaign owner installs its link
// (the checkpoint loads the owner state first, the AI services after). The restored battle's registry must still reach
// the campaign at the battle end, exactly as on a peer that never left.
void restored_battle_campaign_globals() {
    using Store = eawr::campaign::GalacticStoryGlobals;
    using Link = eawr::campaign::CampaignBattleGlobals;
    using eawr::script::authoritative::Value;
    const auto [setup, c, binding] = globals_battle();
    const eawr::platform::ThreadWorkerAdapter executor(1);
    // Every copy resolves the battle's own content, as it was staged.
    const auto resolve = [&binding](const auto&) { return eawr::core::Result<tactical::TacticalContent>::success(binding); };
    // The layer as the space entry wires it: the link is read when the child's scripts are prepared, and the host
    // publishes its registry once the child is bound, fresh or restored (tactical_ai.cpp).
    const auto install_layer = [&resolve](campaign::GameSession& game) {
        const auto held = std::make_shared<std::shared_ptr<eawr::script::foc::CampaignGlobals>>();
        campaign::GameSession::ConflictLayerServices layer;
        layer.script_requirement = campaign::ScriptRequirement::none;
        layer.content = resolve;
        layer.scripts = [held, link = game.child_globals()](const auto&) {
            *held = link();
            return eawr::script::authoritative::ScriptScheduler::create({}, {});
        };
        layer.configure = [held](auto&) {
            if (*held) (*held)->publish({{"FROM_BATTLE", Value::text("yes")}});
            return eawr::core::Result<void>::success();
        };
        return game.install_conflict_layer(campaign::BattleLayer::space, std::move(layer));
    };
    const auto install_campaign = [](campaign::GameSession& game, const std::shared_ptr<Store>& store) {
        const auto link = std::make_shared<Link>(std::make_shared<StoryStoreAdapter>(store));
        game.set_child_globals({link, [link] { return link->write_back(); }});
        return game.set_galactic_ai_services({std::make_shared<RegistryState>(store), {}});
    };
    const auto store = std::make_shared<Store>();
    store->activate({{"Galactic_Map", std::string("SYN")}});
    auto game = checked(campaign::GameSession::create(setup));
    okay(install_layer(game));
    okay(install_campaign(game, store));
    okay(game.stage_battle(c, binding, campaign::ScriptRequirement::none));
    for (int tick = 0; tick < 3; ++tick) (void)checked(game.step(executor));
    expect(game.battle() != nullptr, "#13067: the child battle runs");
    if (!game.battle()) return;

    const auto identities = eawr::checkpoint::game_identities(setup);
    const auto saved = checked(eawr::checkpoint::save_game_checkpoint(game, identities));
    const auto restored_store = std::make_shared<Store>();
    eawr::checkpoint::GameLoadOptions options; options.script_requirement = campaign::ScriptRequirement::none;
    options.content = resolve;
    options.configure_session = install_layer;
    options.configure_native_ai = [&](auto& restored) { return install_campaign(restored, restored_store); };
    auto loaded = checked(eawr::checkpoint::load_game_checkpoint(saved, identities, options, executor));

    const gc::GameCommand kill{{game.completed_tick(), {2}, 1}, envelope(c, {{0, 2, 1}, {40}, tactical::DamagePayload{f(1000)}})};
    okay(game.submit(kill));
    okay(loaded.session.submit(kill));
    bool returned = false;
    for (unsigned frame = 0; frame < 700 && game.battle(); ++frame) {
        const auto expected = checked(game.step(executor));
        const auto actual = checked(loaded.session.step(executor));
        returned = expected.result.has_value();
        expect(actual.state_hash.get() == expected.state_hash.get(),
            "#13067: the restored copy stays identical through tick " + std::to_string(game.completed_tick()));
        if (actual.state_hash.get() != expected.state_hash.get()) return;
    }
    expect(returned && !loaded.session.battle(), "#13067: both copies return to the galaxy");
    expect(restored_store->values() == store->values() && text_in(*restored_store, "FROM_BATTLE") == "yes",
        "#13067: the restored battle's registry reaches the campaign");
}
void campaign_globals_round_trip() {
    using Store = eawr::campaign::GalacticStoryGlobals;
    using Link = eawr::campaign::CampaignBattleGlobals;
    using eawr::script::authoritative::Value;
    for (const auto route : {Route::victory, Route::retreat, Route::no_publish, Route::refused}) for (const bool quota : {false, true}) {
        const std::string label = std::string(route == Route::victory ? "return" : route == Route::retreat ? "retreat"
            : route == Route::no_publish ? "battle that publishes nothing" : "published battle whose result the layer refuses")
            + (quota ? " at the row quota: " : ": ");
        auto [setup, c, binding] = globals_battle();

        // The campaign registry: the quota run holds a store at the row quota whose battle deletes the LAST key and sets one
        // that sorts first; the plain run sets, changes and deletes a few rows.
        auto store = std::make_shared<Store>();
        Store::Values start;
        if (quota) {
            for (std::size_t i = 0; i + 2 < eawr::script::foc::galactic_ai::native_state_max_rows; ++i) start.emplace("K" + std::to_string(1000000 + i), std::string("v"));
            start.emplace("Zdelete", std::string("old"));
        } else { start.emplace("STALE", std::string("old")); start.emplace("COUNT", Store::Scalar(std::in_place_type<bool>, true)); }
        start.emplace("Galactic_Map", std::string("SYN"));
        store->activate(start);
        const auto adapter = std::make_shared<StoryStoreAdapter>(store);
        const auto link = std::make_shared<Link>(adapter);
        auto game = checked(campaign::GameSession::create(setup));
        game.set_child_globals({link, [link] { return link->write_back(); }});
        // Observations of the barrier: the campaign registry is committed once, before the layer's result application, and
        // before the galaxy has taken the return (apply_tactical_return moves it).
        unsigned commits = 0, decorated = 0, applied = 0, commits_at_apply = 0;
        std::string galaxy_at_commit, galaxy_at_apply;
        adapter->on_commit = [&] { ++commits; galaxy_at_commit = game.galaxy().state_sha256(); };
        campaign::GameSession::ConflictLayerServices layer;
        layer.script_requirement = campaign::ScriptRequirement::none;
        layer.content = [](const auto& record) { return resolve_content(record); };
        layer.decorate = [&](const auto&, const auto&, auto&) {
            ++decorated;
            if (route != Route::refused) return eawr::core::Result<void>::success();
            eawr::core::Diagnostic refusal; refusal.code = "EAWR-TEST-REFUSED"; refusal.message = "the layer refuses the battle result";
            return eawr::core::Result<void>::failure(std::move(refusal));
        };
        layer.apply = [&](auto&, const auto&, const auto&) {
            ++applied; commits_at_apply = commits; galaxy_at_apply = game.galaxy().state_sha256();
            return eawr::core::Result<void>::success();
        };
        okay(game.install_conflict_layer(campaign::BattleLayer::space, std::move(layer)));
        const auto contributor = std::make_shared<RegistryState>(store);
        okay(game.set_galactic_ai_services({contributor, {}}));
        okay(game.stage_battle(c, binding, campaign::ScriptRequirement::none));
        const eawr::platform::ThreadWorkerAdapter executor(1);
        (void)checked(game.step(executor));
        expect(game.battle() != nullptr, label + "the child battle runs");
        if (!game.battle()) continue;
        // The battle starts from the campaign's registry and publishes its own.
        const auto handed = game.child_globals()();
        expect(handed == link, label + "the session hands its children the campaign link");
        auto seeded = handed->seed();
        expect(seeded.size() == start.size(), label + "the battle seeds from the whole campaign registry");
        auto expected = start;
        if (quota) {
            seeded.erase("Zdelete"); seeded.emplace("A_NEW", Value::text("added"));
            expected.erase("Zdelete"); expected.emplace("A_NEW", std::string("added"));
        } else {
            seeded.erase("STALE"); seeded["COUNT"] = Value{false}; seeded.emplace("NEW", Value::text("fresh"));
            expected.erase("STALE"); expected.insert_or_assign("COUNT", Store::Scalar(std::in_place_type<bool>, false)); expected.emplace("NEW", std::string("fresh"));
        }
        if (route == Route::no_publish || route == Route::refused) expected = start;
        if (route != Route::no_publish) handed->publish(seeded);
        // End the child: a victory by destroying the defender, or the attacker's retreat.
        std::optional<campaign::BattleResult> result;
        if (route == Route::victory)
            okay(game.submit({{game.completed_tick(), {2}, 1}, envelope(c, {{0, 2, 1}, {40}, tactical::DamagePayload{f(1000)}})})); // the AI seat: engine-only orders
        else {
            okay(game.submit({{game.completed_tick(), {1}, 1}, gc::SeatLeave{}}));
            (void)checked(game.step(executor));
            tactical::PlayerCommand retreat{{0, 1, 2}, {}, tactical::RetreatPayload{tactical::RetreatAction::start}, {3}, tactical::CommandOrigin::seat};
            const auto body = checked(tactical::encode_command_body(retreat, game.battle()->initial_setup()));
            okay(game.submit({{game.completed_tick(), {3}, 2}, gc::TacticalLayerCommand{c.id, tactical::command_body_opcode(retreat), body}}));
        }
        bool refused = false;
        for (unsigned frame = 0; frame < 700 && game.battle() && !refused; ++frame) {
            auto stepped = game.step(executor);
            if (!stepped && route == Route::refused) { refused = true; break; }
            const auto tick = checked(std::move(stepped));
            if (tick.result) result = tick.result;
        }
        if (route == Route::refused) {
            // Published, then refused at the result: the return never happened, so nothing was written back.
            expect(refused && decorated == 1 && applied == 0, label + "the layer refused the result before the campaign applied it");
            expect(commits == 0 && store->values() == start, label + "a refused battle writes nothing back");
            continue;
        }
        expect(result && !game.battle(), label + "the battle ended and the session is back in the galaxy");
        if (!result) continue;
        if (route == Route::retreat) expect(result->retreat_player != 0, label + "the battle ended by a retreat");
        expect(store->values() == expected, label + "the campaign registry after the return holds the battle's sets, changes and deletes");
        if (route != Route::no_publish) {
            expect(text_in(*store, quota ? "A_NEW" : "NEW") != "<absent>", label + "the battle's new key reached the campaign");
            expect(store->values().contains(quota ? "Zdelete" : "STALE") == false, label + "the battle's delete reached the campaign");
        }
        expect(text_in(*store, "Galactic_Map") == "SYN", label + "the campaign's own key survives");
        // The write-back is one commit at the child-ending barrier, before the layer applies the result and before the galaxy
        // takes the return: a write-back moved after apply_tactical_return commits too late for both observations.
        expect(decorated == 1 && applied == 1, label + "the result was decorated and applied once");
        if (route == Route::no_publish) expect(commits == 0, label + "nothing published, nothing committed");
        else expect(commits == 1 && commits_at_apply == 1 && galaxy_at_commit != galaxy_at_apply,
            label + "the campaign registry is committed before the return is applied to the galaxy");
        // A real GameSession checkpoint right after the return, loaded back: the registry (a native-state component of the
        // checkpoint) and the session state hash survive it, and recapturing the restored session gives the same bytes.
        const auto identities = eawr::checkpoint::game_identities(setup);
        const auto saved = checked(eawr::checkpoint::save_game_checkpoint(game, identities));
        const auto restored_store = std::make_shared<Store>();
        eawr::checkpoint::GameLoadOptions options; options.script_requirement = campaign::ScriptRequirement::none;
        options.content = [](const auto& record) { return resolve_content(record); };
        std::shared_ptr<RegistryState> restored_state;
        options.configure_native_ai = [&](auto& restored_game) {
            restored_state = std::make_shared<RegistryState>(restored_store);
            return restored_game.set_galactic_ai_services({restored_state, {}});
        };
        auto loaded = checked(eawr::checkpoint::load_game_checkpoint(saved, identities, options, executor));
        expect(restored_state && restored_store->active() && restored_store->values() == expected,
            label + "the campaign registry survives a session checkpoint taken right after the return");
        expect(loaded.session.state_sha256() == game.state_sha256(), label + "the restored session has the saved state hash");
        expect(checked(eawr::checkpoint::save_game_checkpoint(loaded.session, identities)) == saved,
            label + "recapturing the restored session gives the same checkpoint");
        // Nothing is written back twice: a second write-back with no battle in between changes nothing.
        expect(static_cast<bool>(link->write_back()) && store->values() == expected, label + "a second write-back commits nothing");
    }
}
void pure_policy() {
    tactical::RetreatRules rules; rules.campaign = true; rules.players = {{1, 2, true}, {2, 2, true}};
    tactical::RetreatState state;
    std::vector<tactical::RetreatActor> actors = {{20, 1, true, true, true, true}, {21, 1, true, true, true, true}};
    for (auto& actor : actors) actor.persistent = true;
    expect(tactical::request_retreat(rules, state, 1, tactical::RetreatAction::start, 0, {true}, actors) == tactical::RetreatRefusal::prevention,
        "active prevention blocks a request");
    expect(tactical::request_retreat(rules, state, 1, tactical::RetreatAction::start, 0, {}, actors) == tactical::RetreatRefusal::none, "countdown starts");
    {
        // the in-battle retreat has no unit requirement (WR-43): a player with no mobile unit (only a station, or an actor that
        // cannot leave) still starts the countdown; its roster is empty and the escape gives up the station (WR-52).
        tactical::RetreatState bare; auto stuck = actors; for (auto& actor : stuck) actor.hyperspace = false;
        expect(tactical::request_retreat(rules, bare, 1, tactical::RetreatAction::start, 0, {}, stuck) == tactical::RetreatRefusal::none
            && bare.phase == tactical::RetreatPhase::countdown && bare.actors.empty(), "a retreat with no mobile unit starts with an empty roster");
        tactical::RetreatState none_at_all;
        expect(tactical::request_retreat(rules, none_at_all, 1, tactical::RetreatAction::start, 0, {}, {}) == tactical::RetreatRefusal::none
            && none_at_all.actors.empty(), "a retreat with no actor at all starts too");
    }
    {
        // WR-91/WR-92: the faction retreat factors. Player 1 retreats; 2 is its enemy, 3 an ally of either side, 4 has no row.
        const auto one = eawr::sim::math::Fixed::from_raw(eawr::sim::math::Fixed::scale);
        tactical::RetreatConfig config;
        config.faction_mods = {{1, f(3), f(4)}, {2, f(3), f(4)}, {3, f(2), f(2)}};
        expect(state.phase == tactical::RetreatPhase::countdown && state.speed_replan, "WR-91: starting a retreat asks for a speed replan");
        const auto pursue = [&](const tactical::RetreatState& at, const tactical::PlayerId owner, const bool roster, const bool neutral) {
            return tactical::retreat_pursue_factor(config, at, owner, roster, neutral);
        };
        expect(pursue(tactical::RetreatState{}, 2, false, false) == one, "WR-91: no retreat underway, no pursuit factor");
        expect(pursue(state, 2, false, false) == f(3), "WR-91: the enemy fleet flies at its own faction's pursuit factor during the countdown");
        expect(pursue(state, 3, false, false) == f(2), "WR-91: every other owner (an ally included) gets its own faction's factor");
        expect(pursue(state, 1, false, false) == one, "WR-91: the retreating player's own ships get none");
        expect(pursue(state, 2, true, false) == one, "WR-91: a roster object gets none");
        expect(pursue(state, 2, false, true) == one, "WR-91: the neutral player gets none");
        expect(pursue(state, 4, false, false) == one, "WR-92: a player without a faction row reads 1.0");
        auto escaping = state; escaping.phase = tactical::RetreatPhase::escaping;
        expect(pursue(escaping, 2, false, false) == f(3), "WR-91: the factor lasts through the escape and the station wait");
        auto escaped = state; escaped.phase = tactical::RetreatPhase::escaped;
        expect(pursue(escaped, 2, false, false) == one, "WR-91: it ends with the sequence");
        const auto damaged = [&](const tactical::RetreatState& at, const tactical::PlayerId owner, const bool roster) {
            return tactical::retreat_damaged_factor(config, at, owner, roster);
        };
        expect(damaged(state, 1, true) == f(4), "WR-92: a roster ship takes its faction's damage factor during the countdown");
        expect(damaged(state, 3, true) == f(2), "WR-92: the factor is the damaged ship's own faction's");
        expect(damaged(state, 1, false) == one && damaged(state, 2, false) == one, "WR-92: only roster objects take it");
        expect(damaged(escaping, 1, true) == one, "WR-92: after the countdown the roster is immune, so no damage factor");
        expect(damaged(tactical::RetreatState{}, 1, true) == one, "WR-92: none without a retreat");
        // Ending the countdown (cancel) is also a speed change.
        auto cancelled = state;
        expect(tactical::request_retreat(rules, cancelled, 1, tactical::RetreatAction::cancel, 1, {}, actors) == tactical::RetreatRefusal::none
            && cancelled.phase == tactical::RetreatPhase::idle && cancelled.speed_replan,
            "WR-91: a cancelled retreat leaves one pending speed replan");
        expect(checked(tactical::decode_retreat_state(tactical::encode_retreat_state(cancelled))) == cancelled,
            "WR-91: the pending replan survives the state codec, idle or not");
        expect(checked(tactical::decode_retreat_state(tactical::encode_retreat_state(state))) == state,
            "WR-91: the pending replan survives the state codec during the countdown");
        auto plain = state; plain.speed_replan = false;
        expect(tactical::encode_retreat_state(plain).size() == tactical::encode_retreat_state(state).size(),
            "WR-91: the flag adds no bytes to the state");
    }
    {
        // WGM-64/WGM-79 (GCMP-24): the refusal is the standalone tactical multiplayer test, not the galactic game's
        // multiplayer flag. The campaign never sets it, so a battle in a multiplayer GC retreats and respawns as in solo.
        auto standalone = rules; standalone.multiplayer_tactical = true;
        tactical::RetreatState fresh;
        expect(tactical::request_retreat(standalone, fresh, 1, tactical::RetreatAction::start, 0, {}, actors) == tactical::RetreatRefusal::wrong_mode,
            "standalone multiplayer tactical refuses retreat");
        expect(tactical::request_retreat(rules, fresh, 1, tactical::RetreatAction::start, 0, {}, actors) == tactical::RetreatRefusal::none,
            "campaign battle retreat is admitted whatever the galactic multiplayer flag");
        std::vector<gc::HeroReturnRecord> records; gc::HeroDefeat defeat; defeat.id = 21; defeat.type = defeat.respawn_type = 3;
        defeat.owner = 1; defeat.planet = 2; defeat.named = true; defeat.default_seconds = f(1);
        const auto board = galaxy().planets;
        defeat.multiplayer_tactical = true;
        expect(!checked(gc::schedule_hero_return(records, defeat, 5, board)).scheduled && records.empty(), "standalone multiplayer tactical refuses respawn");
        defeat.multiplayer_tactical = false;
        expect(checked(gc::schedule_hero_return(records, defeat, 5, board)).scheduled, "campaign battle respawn is admitted whatever the galactic multiplayer flag");
    }
    actors[1].engines_disabled = true;
    tactical::service_retreat(rules, state, 2, {}, actors);
    expect(state.actors == std::vector<eawr::sim::EntityId>{20}, "expiry prunes currently disabled engines");
    auto absent = state;
    expect(tactical::service_retreat_flight(absent, false, 0).completed, "WR-50 absent initialization completes at engine frame zero");
    auto stopped = state; stopped.playback_reported = true;
    expect(!tactical::service_retreat_flight(stopped, true, 0).completed,
        "frame-zero shortcut cannot apply after playback has ever existed");
    expect(!tactical::service_retreat_flight(stopped, true, 89).completed,
        "stopped playback cannot bypass the frame-90 flight guard");
    expect(!tactical::service_retreat_flight(stopped, true, 90).completed,
        "enabled stopped playback cannot shorten the engine duration");
    expect(tactical::service_retreat_flight(stopped, true, 150).completed, "enabled escape completes on engine duration");
    state.playback_reported = true;
    state.cinematic_duration = 15 * tactical::logical_frames_per_second;
    expect(!tactical::service_retreat_flight(state, true, 89).completed, "cinematic 89 is incomplete");
    expect(!tactical::service_retreat_flight(state, true, 90).completed && state.station_wait, "90 enters station wait");
    const auto attempt = tactical::service_retreat_flight(state, true, 181);
    expect(attempt.destroy_stations && !attempt.completed, "station attempt invocation remains incomplete");
    expect(!tactical::service_retreat_flight(state, true, 181).destroy_stations, "station attempt is once only");
    state.playback_playing = false;
    expect(!tactical::service_retreat_flight(state, true, 181).completed, "playback stop cannot shorten a station cinematic");
    expect(tactical::service_retreat_flight(state, true, 450).completed, "station cinematic ends at engine duration");
    expect(checked(tactical::decode_retreat_state(tactical::encode_retreat_state(state))) == state, "retreat state codec roundtrip");
    std::uint64_t draws{};
    const auto attrition = checked(tactical::retreat_attrition(actors, 1, {}, {}, [&]() { ++draws; return 0U; }));
    expect(draws == 2 && attrition.draws == 2 && attrition.destroyed.empty(), "zero attrition still consumes every eligible draw");
    const auto dead = checked(tactical::retreat_attrition(actors, 1, f(1), {}, []() { return 0U; }));
    expect(dead.destroyed == std::vector<eawr::sim::EntityId>({21, 20}), "attrition preserves reverse source order");
    std::vector<gc::HeroReturnRecord> heroes; gc::HeroDefeat d; d.id = 21; d.type = d.respawn_type = 3; d.owner = 1; d.planet = 2; d.named = true; d.default_seconds = f(1);
    const auto planets = galaxy().planets;
    expect(checked(gc::schedule_hero_return(heroes, d, 5, planets)).scheduled
        && heroes.front().start_frame == 5 && heroes.front().deadline == 35, "hero schedule retains actual start and rounded logical deadline");
    const auto encoded = gc::encode_hero_returns(heroes);
    expect(encoded.size() == 64 && checked(gc::decode_hero_returns(encoded)) == heroes,
        "version two hero schedule roundtrip retains nonzero start");
    auto malformed = encoded; malformed[0] = 1;
    expect(!gc::decode_hero_returns(malformed), "old hero schedule version is rejected");
    malformed = encoded; malformed[56] = 36;
    expect(!gc::decode_hero_returns(malformed), "schedule start after deadline is rejected");
    malformed = encoded; malformed.pop_back();
    expect(!gc::decode_hero_returns(malformed), "truncated schedule is rejected");
    auto foreign = heroes.front(); foreign.owner = 2; foreign.defeated = 22;
    const std::array records{heroes.front(), foreign};
    expect(gc::local_hero_returns(records, 1) == std::vector<gc::HeroReturnView>{{3, 1, 2, 5, 35}}
        && gc::local_hero_returns(records, 0).empty(), "local schedule view excludes foreign and absent observers");
    campaign::TacticalReturnState pending; pending.heroes = heroes;
    auto owner = checked(campaign::GameSession::create(galaxy()));
    okay(owner.restore_return_state(campaign::encode_tactical_return_state(pending)));
    expect(owner.return_state().heroes == heroes, "restoring an absent hero preserves its actual scheduling interval");
    expect(!checked(gc::schedule_hero_return(heroes, d, 6, planets)).scheduled, "duplicate named hero does not reschedule");
    okay(gc::service_hero_returns(heroes, 35, true, planets, {})); expect(heroes.size() == 1, "paused hero tail does not consume due records");
    okay(gc::service_hero_returns(heroes, 35, false, planets, [](const auto&, const auto) { return eawr::core::Result<bool>::success(true); }));
    expect(heroes.empty(), "qualified placement consumes the due record once");
}
void hero_fallback() {
    const gc::HeroReturnRecord record{21, 3, 0, 1, 2, 10, 1};
    // First owned is farthest; tie candidates are deliberately in reverse ID order.
    std::vector<gc::Planet> planets{{10, {}, 2}, {1, {f(20), {}, {}}, 1},
        {3, {f(2), {}, {}}, 1}, {2, {f(-2), {}, {}}, 1}};
    std::vector<gc::HeroReturnRecord> rows{record};
    std::vector<gc::PlanetId> attempts;
    const gc::HeroPlacement reject = [&](const auto& row, const auto planet) {
        expect(row.owner == 1 && row.killer == 2, "placement retains recorded owner and attribution");
        attempts.push_back(planet); return eawr::core::Result<bool>::success(false);
    };
    okay(gc::service_hero_returns(rows, 0, false, planets, reject));
    okay(gc::service_hero_returns(rows, 1, true, planets, reject));
    expect(attempts.empty() && rows.size() == 1, "deadline and pause gate the candidate scan");
    okay(gc::service_hero_returns(rows, 1, false, planets, reject));
    expect(attempts == std::vector<gc::PlanetId>({2, 3, 1}) && rows == std::vector{record},
        "all owned candidates use proximity, lowest-ID ties, and all-failure retains deadline");
    attempts.clear();
    const gc::HeroPlacement accept_second = [&](const auto&, const auto planet) {
        attempts.push_back(planet); return eawr::core::Result<bool>::success(planet == 3);
    };
    okay(gc::service_hero_returns(rows, 2, false, planets, accept_second));
    expect(attempts == std::vector<gc::PlanetId>({2, 3}) && rows.empty(), "nearest refusal tries the next candidate");
    rows = {record}; planets.front().owner = 1; attempts.clear();
    okay(gc::service_hero_returns(rows, 1, false, planets, [&](const auto&, const auto planet) {
        attempts.push_back(planet); return eawr::core::Result<bool>::success(true);
    }));
    expect(attempts == std::vector<gc::PlanetId>({10}) && rows.empty(), "valid recorded planet is nearest");
    for (auto& planet : planets) planet.owner = 2;
    rows = {record}; attempts.clear();
    okay(gc::service_hero_returns(rows, 1, false, planets, reject));
    expect(rows.empty() && attempts.empty(), "no owned candidate removes the record without placement");

    planets[1].owner = planets[2].owner = planets[3].owner = 1;
    auto structured = record; structured.structure = 7;
    gc::HeroStructureState census{2, 1, {1, 3}};
    const gc::HeroStructureResolver structures = [&](const auto& row) {
        expect(row.structure == 7 && row.type == 3 && row.owner == 1, "census resolves recorded owner and selected types");
        return eawr::core::Result<gc::HeroStructureState>::success(census);
    };
    rows = {structured};
    okay(gc::service_hero_returns(rows, 1, false, planets, reject));
    expect(rows.size() == 1 && attempts.empty(), "missing structure census retains due record");
    okay(gc::service_hero_returns(rows, 1, false, planets, reject, structures));
    expect(attempts == std::vector<gc::PlanetId>({3}) && rows.size() == 1,
        "structure-backed refusal retains and never tries the farther site");
    census.owned_instances = 2; attempts.clear();
    okay(gc::service_hero_returns(rows, 2, false, planets, reject, structures));
    expect(rows.empty() && attempts.empty(), "live hero count revalidation cancels satisfied backing capacity");
    rows = {structured}; census.owned_instances = 1; census.planets = {10};
    okay(gc::service_hero_returns(rows, 2, false, planets, reject, structures));
    expect(rows.empty() && attempts.empty(), "no currently owned backing site cancels record");
    rows = {structured}; census.planets = {1, 3};
    okay(gc::service_hero_returns(rows, 2, false, planets, accept_second, structures));
    expect(rows.empty() && attempts == std::vector<gc::PlanetId>({3}), "nearest backing site success consumes once");

    std::vector<std::string> reference;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto setup = galaxy(); setup.planets = planets; setup.routes.clear(); setup.fleets.clear();
        std::sort(setup.planets.begin(), setup.planets.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        setup.movement.reset(); setup.fleet_control.reset();
        auto game = checked(campaign::GameSession::create(setup));
        campaign::TacticalReturnState pending; pending.heroes = {record}; pending.heroes.front().deadline = 0;
        okay(game.restore_return_state(campaign::encode_tactical_return_state(pending)));
        auto restored = checked(campaign::GameSession::create(setup));
        okay(restored.restore_return_state(checked(game.save_return_state())));
        std::vector<gc::PlanetId> live_attempts, restored_attempts;
        bool accept = false;
        const auto bind = [&](auto& owner, auto& trace) {
            owner.set_hero_placement([&trace, &accept](const auto&, const auto planet) {
                trace.push_back(planet); return eawr::core::Result<bool>::success(accept && planet == 3);
            });
        };
        bind(game, live_attempts); bind(restored, restored_attempts);
        std::vector<std::string> hashes, hero_lines;
        for (unsigned i = 0; i < 3; ++i) {
            accept = i != 0;
            game.scramble_storage_for_testing(); restored.scramble_storage_for_testing();
            const auto live_step = checked(game.step(executor));
            const auto hash = live_step.state_hash.get();
            for (const auto& line : live_step.diagnostics) if (line.code == "EAWR-HERO-0001") hero_lines.push_back(line.message);
            hashes.push_back(hash);
            expect(checked(restored.step(executor)).state_hash.get() == hash
                && restored.return_state() == game.return_state(), "restored pending hero tail matches uninterrupted parent");
            if (i == 0) {
                expect(game.return_state().heroes == pending.heroes, "failed parent placement retains due record");
                okay(restored.restore_return_state(checked(game.save_return_state())));
            }
        }
        expect(live_attempts == std::vector<gc::PlanetId>({2, 3, 1, 2, 3})
            && restored_attempts == live_attempts && game.return_state().heroes.empty(), "restored fallback retries once and never duplicates success");
        // #10031: the return leaves exactly one trace line, naming the planet that took the hero.
        expect(hero_lines.size() == 1 && hero_lines.front().find("returned at planet 3") != std::string::npos,
            "the due return is traced once with its planet");
        if (reference.empty()) reference = hashes;
        else expect(reference == hashes, "hero fallback parent hashes match on 1/2/4/8 workers");
    }
}
void cinematic_authority() {
    std::vector<std::string> reference;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        // Human absent/stopped/stuck, default AI (enabled since #4444), explicit disabled human, explicit enabled AI.
        for (const bool station : {false, true}) for (unsigned mode = 0; mode < 6; ++mode) {
            const bool ai = mode == 3 || mode == 5;
            const bool enabled = mode != 4;
            const auto c = conflict(galaxy()); auto setup = c.tactical; auto binding = content(c);
            std::erase_if(setup.units, [&](const auto& unit) {
                return unit.entity_id != 20 && unit.entity_id != 40 && unit.entity_id != c.station;
            });
            if (mode == 4 || mode == 5) setup.cinematic_seats = {{1, enabled}};
            binding.retreat->prevention.clear();
            if (!station) binding.victory.starbase_types.clear();
            binding.economy.players = {{1, {}, 10, ai}, {2, {}, 10, true}};
            auto session = checked(tactical::TacticalSession::create(setup, binding));
            const auto resolved_setup = session.record().setup;
            expect(resolved_setup.cinematic_seats == std::vector<tactical::CinematicSeat>({{1, enabled}, {2, true}}),
                "every omitted seat resolves enabled (an AI seat too, #4444) and explicit settings are preserved");
            std::uint64_t sequence{};
            const auto report = [&](const bool playing) {
                tactical::PlayerCommand command{{session.completed_tick(), 1, ++sequence}, {}, tactical::RetreatCinematicPayload{playing, 0}};
                if (!ai) {
                    const tactical::SeatBinding seat{{1}, 1, true, false};
                    command = checked(tactical::admit_human_command(seat,
                        {{session.completed_tick(), {1}, sequence}, 1, {}, command.payload})).command;
                }
                okay(session.submit(command));
            };
            okay(session.submit({{0, 1, ++sequence}, {}, tactical::RetreatPayload{tactical::RetreatAction::start}}));
            do { hashes.push_back(checked(session.step(executor)).state_hash.get()); }
            while (session.retreat_state().phase == tactical::RetreatPhase::countdown);
            expect(session.retreat_state().cinematic_frame == 0
                && session.retreat_state().cinematic_duration == (station ? 450U : 150U),
                "FC-R02 initializes the engine clock and station-dependent duration");
            expect(session.retreat_state().phase == (enabled ? tactical::RetreatPhase::escaping : tactical::RetreatPhase::escaped),
                "only the explicitly disabled seat completes at initialization k0, without any report");
            if (!enabled) {
                // A's AI wire layout remains valid even though no producer is required for k0 completion.
                report(false);
                hashes.push_back(checked(session.step(executor)).state_hash.get());
                expect(session.retreat_state().cinematic_frame == 0 && !session.retreat_state().station_destroyed,
                    "an AI no-playback report cannot start another clock or station destruction");
                const auto log = session.record();
                const auto parsed = checked(tactical::parse_replay(checked(tactical::write_replay(log))));
                expect(parsed.setup.cinematic_seats == resolved_setup.cinematic_seats, "disabled seat setup replay roundtrip");
                auto restored = checked(tactical::TacticalSession::from_replay(parsed, binding));
                okay(restored.load_checkpoint_state(checked(session.save_checkpoint_state())));
                expect(restored.record().setup.cinematic_seats == resolved_setup.cinematic_seats
                    && restored.state_sha256() == session.state_sha256(), "disabled seat checkpoint roundtrip");
                continue;
            }
            for (const auto frame : {1U, 90U, 181U}) {
                const tactical::RetreatCinematicPayload forged{true, frame};
                expect(!tactical::human_wire_payload(forged), "human wire refuses every nonzero reserved frame");
                expect(!session.submit({{session.completed_tick(), 1, sequence + 1}, {}, forged}),
                    "native intake refuses a client cinematic clock jump");
                const tactical::SeatBinding seat{{1}, 1, true, false};
                expect(!tactical::admit_human_command(seat,
                    {{session.completed_tick(), {1}, sequence + 1}, 1, {}, forged}), "LAN human seat refuses a forged clock");
            }
            tactical::TacticalReplay forged_log; forged_log.setup = resolved_setup; forged_log.final_tick_count = 1;
            forged_log.commands = {{{0, 1, 1}, {}, tactical::RetreatCinematicPayload{true, 181}}};
            expect(!tactical::write_replay(forged_log), "replay encoding refuses a nonzero reserved clock");
            forged_log.commands.front().payload = tactical::RetreatCinematicPayload{true, 0};
            auto forged_bytes = checked(tactical::write_replay(forged_log));
            forged_bytes[forged_bytes.size() - 12] = 181;
            const auto parsed_forgery = tactical::parse_replay(forged_bytes);
            expect(!parsed_forgery && parsed_forgery.error().message.find("frame is reserved") != std::string::npos,
                "replay parsing refuses a nonzero reserved clock");
            report(false);
            hashes.push_back(checked(session.step(executor)).state_hash.get());
            expect(session.retreat_state().phase == tactical::RetreatPhase::escaping
                && session.retreat_state().cinematic_frame == 1 && !session.retreat_state().playback_reported,
                "enabled human false/zero during initial escaping cannot complete in that tick");
            if (mode != 0) {
                report(true); report(true); report(true);
                hashes.push_back(checked(session.step(executor)).state_hash.get());
                expect(session.retreat_state().cinematic_frame == 2 && session.retreat_state().playback_reported
                    && !session.retreat_state().station_destroyed, "running reports cannot advance time or jump to 181");
            }
            while (session.retreat_state().cinematic_frame < 90)
                hashes.push_back(checked(session.step(executor)).state_hash.get());
            if (mode == 1) report(false); // stopped after k90 must still wait for start + duration.
            if (mode == 0) report(false); // playback was never reported: engine timer remains the fallback.
            hashes.push_back(checked(session.step(executor)).state_hash.get());
            expect(session.retreat_state().phase == tactical::RetreatPhase::escaping
                && session.retreat_state().cinematic_frame == 91, "enabled false/zero after k90 cannot complete early");
            const auto saved = checked(session.save_checkpoint_state());
            const auto saved_log = checked(tactical::parse_replay(checked(tactical::write_replay(session.record()))));
            expect(saved_log.setup.cinematic_seats == resolved_setup.cinematic_seats, "enabled seat setup replay roundtrip");
            const auto saved_tick = session.completed_tick();
            std::vector<std::string> continuation;
            std::size_t station_destructions{};
            while (session.retreat_state().phase == tactical::RetreatPhase::escaping && session.completed_tick() < 500) {
                session.scramble_storage_for_testing();
                const auto stepped = checked(session.step(executor));
                const auto hash = stepped.state_hash.get();
                hashes.push_back(hash); continuation.push_back(hash);
                const auto& state = session.retreat_state();
                expect(state.cinematic_duration == (station ? 450U : 150U),
                    "FSC-R03 duration remains fixed after countdown-to-escaping initialization");
                const auto station_events = std::count_if(stepped.snapshot->events().begin(), stepped.snapshot->events().end(),
                    [&](const auto& event) { return event.kind == tactical::EventKind::unit_destroyed && event.unit == c.station; });
                station_destructions += static_cast<std::size_t>(station_events);
                if (state.cinematic_frame < state.cinematic_duration)
                    expect(state.phase == tactical::RetreatPhase::escaping, "enabled absence/stop/stuck playback cannot shorten the timer");
                if (station && state.cinematic_frame == 180) expect(!state.station_destroyed, "station destruction waits for engine frame 181");
                if (station && state.cinematic_frame == 181) expect(state.station_destroyed && state.phase == tactical::RetreatPhase::escaping
                    && station_events == 1 && std::none_of(stepped.snapshot->instances().begin(), stepped.snapshot->instances().end(),
                        [&](const auto& instance) { return instance.entity_id == c.station; }),
                    "engine 181 station destruction stays incomplete regardless of playback reports");
                if (station && state.cinematic_frame == 182) expect(state.phase == tactical::RetreatPhase::escaping
                    && state.cinematic_duration == 450 && station_events == 0,
                    "FSC-R03 destroyed station at k181 cannot shorten the escape or be destroyed again at k182");
            }
            expect(session.retreat_state().phase == tactical::RetreatPhase::escaped
                && session.retreat_state().cinematic_frame == (station ? 450U : 150U),
                "enabled cinematic completes exactly at start plus duration");
            if (station) expect(station_destructions == 1, "FSC-R03 station destruction is emitted exactly once through k450");
            auto restored = checked(tactical::TacticalSession::from_replay(saved_log, binding));
            okay(restored.load_checkpoint_state(saved));
            expect(restored.record().setup.cinematic_seats == resolved_setup.cinematic_seats,
                "checkpoint retains enabled seat setting");
            const auto full_log = session.record();
            for (const auto& command : full_log.commands) if (command.key.tick >= saved_tick) okay(restored.submit(command));
            for (const auto& hash : continuation) {
                restored.scramble_storage_for_testing();
                expect(checked(restored.step(executor)).state_hash.get() == hash, "engine clock and seat setting resume deterministically");
            }
        }
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "seat authority and no-playback completion hashes match at 1/2/4/8");
    }
}
// RP-09 / FS-R06: the station's authored retreat explosion is a projectile created at the station boundary
// (k181), once, by the station itself; a type without it creates none.
// WR-90 (#8368): at the retreat click each roster ship stops and turns in place (speed 0, no translation) toward the
// stored heading; the turn lasts angle / turn rate x the class slowdown, a ship at rest faces it exactly afterwards.
void countdown_turn() {
    std::vector<std::string> reference;
    const auto yaw_of = [](const tactical::TacticalSession& session, const std::uint64_t id) {
        for (const auto& unit : session.units())
            if (unit.entity_id == id) return checked(tactical::yaw_degrees(unit.rotation));
        expect(false, "unit exists");
        return Fixed{};
    };
    const auto close_to = [](const Fixed value, const Fixed expected) {
        const auto delta = value.raw() - expected.raw();
        return (delta < 0 ? -delta : delta) < Fixed::scale / 10;
    };
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        const auto c = conflict(galaxy()); auto setup = c.tactical; auto binding = content(c);
        std::erase_if(setup.units, [&](const auto& unit) { return unit.entity_id != 20 && unit.entity_id != 40; });
        tactical::UnitState corvette; corvette.entity_id = 26; corvette.type_id = 4; corvette.owner = 1;
        corvette.position = {f(2000), {}, {}};
        // A craft-class roster member (type 3 has no ship locomotor row): craft only turn when already at rest, and
        // their flight stays with the squadron, so this one keeps its heading.
        tactical::UnitState craft; craft.entity_id = 25; craft.type_id = 3; craft.owner = 1;
        craft.position = {f(-2000), {}, {}};
        setup.units.push_back(corvette); setup.units.push_back(craft);
        std::sort(setup.units.begin(), setup.units.end(), [](const auto& a, const auto& b) { return a.entity_id < b.entity_id; });
        for (auto& unit : setup.units) if (unit.entity_id == 40) unit.position = {f(-5000), {}, {}};
        setup.campaign.emplace();
        for (const tactical::PlayerId player : {1U, 2U}) {
            tactical::EconomyPlayer account; account.player = player; account.population_cap = 10;
            account.credit_cap = f(1000); account.ai = player == 2;
            setup.campaign->players.push_back(account);
        }
        setup.campaign->retreat_heading = f(90);
        // WGT-128: the AI side's difficulty scales ride in the record (Hard: health 0.75, shields 0.5, damage 1.8).
        setup.campaign->difficulty = {{2, Fixed::from_raw(Fixed::scale * 3 / 4), Fixed::from_raw(Fixed::scale / 2),
            Fixed::from_raw(Fixed::scale * 9 / 5)}};
        // WST-41: a story ability lock rides in the record and unlocks the type's authored-off ability.
        tactical::UnitAbilityProfile powers; powers.type_id = 4; powers.income_defaults.emplace("Test_Power", false);
        binding.abilities.profiles.push_back(powers);
        setup.campaign->ability_locks = {{1, 4, "TEST_POWER", false}};
        auto stray = setup;
        stray.campaign->difficulty.front().player = 9;
        expect(!tactical::validate_setup(stray), "WGT-128: a difficulty scale must name a scene player");
        binding.economy.campaign = true; binding.economy.players = setup.campaign->players;
        // A capital: 1 degree per frame, slowdown 3 (270 frames for 90 degrees); a corvette: 3 per frame, slowdown 1 (30).
        binding.motion.profiles = {{1, f(1), f(1), f(1), f(1), f(3)}, {4, f(1), f(1), f(1), f(3), f(1)}};
        tactical::DurabilityProfile durable; durable.type_id = 4; durable.max_hull = f(100);
        binding.durability.profiles.push_back(durable);
        binding.retreat->prevention.clear();
        binding.retreat->rules.players = {{1, 400, true}, {2, 400, true}};
        binding.retreat->actors.push_back({26, 1, true, true, true, true});
        binding.retreat->actors.back().persistent = true;
        binding.retreat->actors.push_back({25, 1, true, true, true, true});
        binding.retreat->actors.back().persistent = true;
        auto session = checked(tactical::TacticalSession::create(setup, binding));
        const auto before = session.units();
        okay(session.submit({{0, 1, 1}, {}, tactical::RetreatPayload{tactical::RetreatAction::start}}));
        const auto step = [&] { hashes.push_back(checked(session.step(executor)).state_hash.get()); };
        while (session.completed_tick() < 40) step();
        expect(session.retreat_state().phase == tactical::RetreatPhase::countdown, "the countdown is running");
        expect(close_to(yaw_of(session, 26), f(90)), "the corvette has finished its 30 frame turn and faces the heading");
        const auto capital_yaw = yaw_of(session, 20);
        expect(capital_yaw.raw() > Fixed::scale && capital_yaw < f(40), "the capital is part way through its slow turn");
        while (session.completed_tick() < 120) step();
        expect(yaw_of(session, 20) > capital_yaw && yaw_of(session, 20) < f(60), "the capital keeps turning");
        while (session.completed_tick() < 300) step();
        expect(close_to(yaw_of(session, 20), f(90)), "the capital faces the heading after about 270 frames (angle / rate x slowdown)");
        expect(session.retreat_state().phase == tactical::RetreatPhase::countdown, "the turn ended inside the countdown");
        expect(close_to(yaw_of(session, 25), Fixed{}), "a craft-class roster member without a ship locomotor keeps its heading");
        for (const auto& unit : session.units())
            for (const auto& original : before)
                if (unit.entity_id == original.entity_id && unit.owner == 1)
                    expect(unit.position == original.position, "a turning roster ship does not translate");
        // The turn plan and heading survive a checkpoint restore and a replay round trip.
        const auto parsed = checked(tactical::parse_replay(checked(tactical::write_replay(session.record()))));
        expect(parsed.setup.campaign && parsed.setup.campaign->retreat_heading == f(90), "the heading survives the replay encoding");
        expect(parsed.setup.campaign && parsed.setup.campaign->difficulty == setup.campaign->difficulty,
            "WGT-128: the difficulty scales survive the replay encoding");
        expect(parsed.setup.campaign && parsed.setup.campaign->ability_locks == setup.campaign->ability_locks,
            "WST-41: the ability locks survive the replay encoding");
        auto unlocked = setup; unlocked.campaign->ability_locks.clear();
        expect(checked(tactical::TacticalSession::create(unlocked, binding)).state_sha256()
            != checked(tactical::TacticalSession::create(setup, binding)).state_sha256(), "WST-41: the battle applies the lock");
        auto blocked = setup; blocked.campaign->retreat_blocked = {1};
        const auto blocked_replay = checked(tactical::TacticalSession::create(blocked, binding)).record();
        expect(checked(tactical::parse_replay(checked(tactical::write_replay(blocked_replay)))).setup.campaign->retreat_blocked
            == blocked.campaign->retreat_blocked, "WST-43: the retreat blocks survive the replay encoding");
        for (const bool dark : {false, true}) {
            auto switched = setup; switched.campaign->reinforcement_blocked = {1}; switched.campaign->fog_off = dark;
            auto child = checked(tactical::TacticalSession::create(switched, binding));
            expect(child.story_world().reinforcement_blocked == std::vector<tactical::PlayerId>{1} && child.story_world().fog_off == dark,
                "WST-42/43: a battle starts with the switches its campaign's story left");
            expect(checked(tactical::parse_replay(checked(tactical::write_replay(child.record())))).setup.campaign == switched.campaign,
                "WST-42/43: the reinforcement blocks and the fog switch survive the replay encoding");
        }
        auto held = checked(tactical::TacticalSession::create(blocked, binding));
        okay(held.submit({{0, 1, 1}, {}, tactical::RetreatPayload{tactical::RetreatAction::start}}));
        static_cast<void>(checked(held.step(executor)));
        expect(held.retreat_state().phase == tactical::RetreatPhase::idle, "WST-43: a blocked player's retreat does not start");
        // WST-41: the battle plot's own lock acts from the tick it is issued, and the recording replays it.
        auto story_setup = unlocked; story_setup.story = tactical::StoryBattleSetup{};
        auto plain = checked(tactical::TacticalSession::create(story_setup, binding));
        auto locked = checked(tactical::TacticalSession::create(story_setup, binding));
        okay(locked.submit({{0, 1, 1}, {}, tactical::ScriptStoryPayload{tactical::StoryCommand::ability_lock, 1, false, 4, "TEST_POWER"}}));
        const auto plain_hash = checked(plain.step(executor)).state_hash.get();
        const auto locked_hash = checked(locked.step(executor)).state_hash.get();
        expect(locked_hash != plain_hash, "WST-41: a battle plot's unlock changes the running battle");
        auto again = checked(tactical::TacticalSession::from_replay(
            checked(tactical::parse_replay(checked(tactical::write_replay(locked.record())))), binding));
        expect(checked(again.step(executor)).state_hash.get() == locked_hash, "WST-41: the replay applies it on the same tick");
        auto restored = checked(tactical::TacticalSession::from_replay(parsed, binding));
        okay(restored.load_checkpoint_state(checked(session.save_checkpoint_state())));
        expect(restored.state_sha256() == session.state_sha256(), "checkpoint restore keeps the turn state");
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "the countdown turn is identical for every worker count");
    }
}
// WR-90: craft of a rostered squadron turn only when at rest at the click; a craft still in flight ignores the heading.
// Each craft ends either on the heading (it was at rest) or on its old facing (it was moving), never part way, and the
// result is identical for every worker count.
void countdown_turn_craft() {
    std::vector<std::string> reference;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        const auto c = conflict(galaxy()); auto setup = c.tactical; auto binding = content(c);
        std::erase_if(setup.units, [&](const auto& unit) { return unit.entity_id != 20 && unit.entity_id != 40; });
        for (const auto& [id, type] : {std::pair<std::uint64_t, std::uint64_t>{21, 3}, {50, 4}, {51, 4}}) {
            tactical::UnitState unit; unit.entity_id = id; unit.type_id = type; unit.owner = 1;
            unit.position = {f(-2000), f(static_cast<std::int64_t>(id) * 10), {}};
            setup.units.push_back(unit);
        }
        std::sort(setup.units.begin(), setup.units.end(), [](const auto& a, const auto& b) { return a.entity_id < b.entity_id; });
        for (auto& unit : setup.units) if (unit.entity_id == 40) unit.position = {f(-5000), {}, {}};
        setup.squadrons = {{21, {50, 51}}};
        setup.first_free_entity_id = 1000; // the craft IDs sit above the fixture's allocator start
        setup.campaign.emplace();
        for (const tactical::PlayerId player : {1U, 2U}) {
            tactical::EconomyPlayer account; account.player = player; account.population_cap = 10;
            account.credit_cap = f(1000); account.ai = player == 2;
            setup.campaign->players.push_back(account);
        }
        setup.campaign->retreat_heading = f(90);
        binding.economy.campaign = true; binding.economy.players = setup.campaign->players;
        tactical::CraftProfile craft; craft.type_id = 4; craft.max_speed = f(10); craft.min_speed = f(1);
        craft.rate_of_turn = craft.lift = craft.thrust = craft.roll_rate = f(1);
        binding.motion.squadrons.craft = {craft};
        tactical::SquadronProfile team; team.type_id = 3; team.members = {4, 4}; team.offsets = {{}, {}};
        binding.motion.squadrons.squadrons = {team};
        std::erase_if(binding.durability.profiles, [](const auto& p) { return p.type_id == 3; });
        tactical::DurabilityProfile health; health.type_id = 4; health.max_hull = f(100);
        binding.durability.profiles.push_back(health);
        binding.retreat->prevention.clear();
        binding.retreat->rules.players = {{1, 400, true}, {2, 400, true}};
        binding.retreat->actors.push_back({21, 1, true, true, true, true});
        binding.retreat->actors.back().persistent = true;
        auto session = checked(tactical::TacticalSession::create(setup, binding));
        okay(session.submit({{0, 1, 1}, {}, tactical::RetreatPayload{tactical::RetreatAction::start}}));
        while (session.completed_tick() < 200) hashes.push_back(checked(session.step(executor)).state_hash.get());
        expect(session.retreat_state().phase == tactical::RetreatPhase::countdown, "the countdown is running");
        for (const auto& unit : session.units()) {
            if (unit.type_id != 4) continue;
            const auto yaw = checked(tactical::yaw_degrees(unit.rotation));
            const auto at = [&](const std::int64_t degrees) {
                const auto delta = yaw.raw() - f(degrees).raw();
                return (delta < 0 ? -delta : delta) < Fixed::scale / 10;
            };
            expect(at(90) || at(0), "a squadron craft ends on the heading (at rest) or keeps its facing (moving), never part way");
        }
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "the craft countdown turn is identical for every worker count");
    }
}
void station_explosion() {
    std::vector<std::string> reference;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (const bool authored : {false, true}) {
            const auto c = conflict(galaxy()); auto setup = c.tactical; auto binding = content(c);
            std::erase_if(setup.units, [&](const auto& unit) {
                return unit.entity_id != 20 && unit.entity_id != 40 && unit.entity_id != c.station;
            });
            setup.cinematic_seats = {{1, true}};
            if (authored) {
                tactical::CombatProfile profile; profile.type_id = 3;
                tactical::ShotProfile shot; shot.speed = f(1); shot.blast.damage = f(1200); shot.blast.radius = f(1200);
                shot.blast.dropoff = true; profile.retreat_explosion = shot;
                binding.combat.profiles.push_back(profile);
            }
            binding.economy.players = {{1, {}, 10, true}, {2, {}, 10, true}};
            auto session = checked(tactical::TacticalSession::create(setup, binding));
            std::uint64_t sequence{};
            okay(session.submit({{0, 1, ++sequence}, {}, tactical::RetreatPayload{tactical::RetreatAction::start}}));
            std::set<std::uint64_t> created;
            for (unsigned guard = 0; guard < 700 && session.retreat_state().phase != tactical::RetreatPhase::escaped; ++guard) {
                const auto stepped = checked(session.step(executor));
                hashes.push_back(stepped.state_hash.get());
                for (const auto& projectile : stepped.snapshot->projectiles()) {
                    if (projectile.weapon != tactical::retreat_explosion_slot_flag || !created.insert(projectile.id).second) continue;
                    expect(projectile.shooter == c.station && projectile.owner == 1 && session.retreat_state().station_destroyed
                        && session.retreat_state().cinematic_frame == 181, "RP-09 the station creates its explosion at k181");
                }
            }
            expect(created.size() == (authored ? 1U : 0U), "RP-09 the explosion is created once, and only for a type that authors one");
        }
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "RP-09 explosion hashes match at 1/2/4/8 workers");
    }
}
// WR-91/WR-92: a session battle with the faction retreat factors. Player 1 retreats (its fleet is the roster, factor 4 damage); player 2's
// ship flies at 3x while the retreat is underway and goes back to its own speed when the countdown is cancelled.
void faction_factors() {
    std::vector<std::string> reference;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        Fixed loss[2]{}, travelled[2]{}, after_cancel[2]{};
        for (const bool mods : {false, true}) {
            const auto c = conflict(galaxy()); auto setup = c.tactical; auto binding = content(c);
            std::erase_if(setup.units, [](const auto& unit) { return unit.entity_id != 20 && unit.entity_id != 40; });
            for (auto& unit : setup.units) unit.position = {f(unit.entity_id == 40 ? -5000 : 0), {}, {}};
            binding.retreat->prevention.clear();
            binding.retreat->rules.players = {{1, 400, true}, {2, 400, true}};
            if (mods) binding.retreat->faction_mods = {{1, f(1), f(4)}, {2, f(3), f(1)}};
            auto session = checked(tactical::TacticalSession::create(setup, binding));
            const auto step = [&](const std::uint64_t until) {
                while (session.completed_tick() < until) hashes.push_back(checked(session.step(executor)).state_hash.get());
            };
            const auto x_of = [&](const std::uint64_t id) {
                for (const auto& unit : session.units()) if (unit.entity_id == id) return unit.position.x;
                return Fixed{};
            };
            okay(session.submit({{0, 2, 1}, {40}, tactical::MovePayload{{f(5000), {}, {}}}}));
            okay(session.submit({{1, 1, 1}, {}, tactical::RetreatPayload{tactical::RetreatAction::start}}));
            step(10);
            expect(session.retreat_state().phase == tactical::RetreatPhase::countdown, "WR-91 the countdown is running");
            const auto start = x_of(40);
            okay(session.submit({{session.completed_tick(), 2, 2}, {20}, tactical::DamagePayload{f(10)}}));
            step(12);
            const auto health = session.durability_state(20);
            expect(health.has_value(), "WR-92 the roster ship is alive");
            loss[mods] = health ? Fixed::from_raw(f(100).raw() - health->hull.raw()) : Fixed{};
            step(120);
            travelled[mods] = Fixed::from_raw(x_of(40).raw() - start.raw());
            okay(session.submit({{session.completed_tick(), 1, 2}, {}, tactical::RetreatPayload{tactical::RetreatAction::cancel}}));
            step(130);
            const auto cancelled = x_of(40);
            step(230);
            after_cancel[mods] = Fixed::from_raw(x_of(40).raw() - cancelled.raw());
            expect(session.retreat_state().phase == tactical::RetreatPhase::idle, "WR-91 the cancel ended the retreat");
        }
        expect(loss[0] == f(10) && loss[1] == f(40), "WR-92 a roster ship takes 4x damage during the countdown from its faction's factor");
        expect(travelled[0].raw() > 0 && travelled[1].raw() > travelled[0].raw() * 2,
            "WR-91 the other player's ship flies about 3x as fast while the retreat is underway");
        expect(after_cancel[0].raw() > 0 && after_cancel[1].raw() - after_cancel[0].raw() < f(5).raw() && after_cancel[0].raw() - after_cancel[1].raw() < f(5).raw(),
            "WR-91 the ship is back at its own speed after the retreat is cancelled (replanned, not left on its fast plan)");
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "WR-91/WR-92 hashes match at 1/2/4/8 workers");
    }
}
void parent_return(const bool nonadjacent = false) {
    auto setup = galaxy();
    if (nonadjacent) {
        setup.routes.clear();
        setup.rules.maximum_fleet_movement_distance = f(1);
        auto ordinary = checked(gc::GalacticSession::create(setup));
        const auto move = checked(ordinary.admit_native_fleet(1, gc::MoveFleet{10, {1, 2}, {}}));
        expect(!move.admitted && move.reason == gc::GalacticRejectReason::invalid_path,
            "ordinary movement still rejects nonadjacent endpoints");
        const std::array<gc::FleetId, 1> retreating{10};
        okay(ordinary.apply_retreat_return(1, 1, 1, false, retreating));
        const auto fleets = ordinary.snapshot()->fleets();
        const auto fleet = std::find_if(fleets.begin(), fleets.end(), [](const auto& row) { return row.id == 10; });
        expect(fleet != fleets.end() && fleet->orbit == 1 && !fleet->motion.transit,
            "WGM-99 source/source retreat keeps the fleet in orbit");
    }
    gc::VictoryContext context;
    context.players = {{1, "First", false, true, true, false}, {2, "Second", false, true, false, true}};
    context.players[0].leader_company = context.players[0].leader_unit_type = 3;
    context.players[0].leader_unit = "Hero";
    context.planets = {{1, 101, 2, 2, 2}, {2, 102, 1, 1, 1}};
    for (const auto& p : context.players) for (const auto& q : context.players)
        context.relations.push_back({p.player, q.player, p.player == q.player});
    gc::VictoryAuthoring authored; authored.human = authored.ai = {gc::VictoryKind::kill_leader};
    setup.victory = gc::install_victory(authored, context, 1);
    const auto c = conflict(setup);
    std::vector<std::string> reference;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = checked(campaign::GameSession::create(setup)); hero(game); okay(game.stage_battle(c, content(c), eawr::campaign::ScriptRequirement::none));
        std::vector<std::string> hashes; hashes.push_back(checked(game.step(executor)).state_hash.get());
        std::uint64_t seq1{}, seq2{};
        const auto issue = [&](const std::uint32_t player, tactical::CommandPayload payload, std::vector<eawr::sim::EntityId> units = {}) {
            auto& sequence = player == 1 ? seq1 : seq2;
            okay(game.submit({{game.completed_tick(), {player}, ++sequence}, envelope(c, {{0, player, 1}, std::move(units), std::move(payload)})}));
        };
        std::optional<campaign::BattleResult> result;
        std::optional<std::vector<std::uint8_t>> child_save;
        std::optional<tactical::TacticalReplay> child_log;
        std::uint64_t saved_child_tick{};
        for (unsigned tick = 1; tick <= 461; ++tick) {
            if (tick == 1) { issue(2, tactical::AbilityPayload{tactical::AbilityKind::turbo, tactical::AbilityAction::activate}, {40}); issue(2, tactical::DamagePayload{f(1000)}, {21}); }
            if (tick == 2 || tick == 4 || tick == 6) issue(1, tactical::RetreatPayload{tactical::RetreatAction::start});
            if (tick == 3) { issue(1, tactical::RetreatPayload{tactical::RetreatAction::auto_resolve}); issue(2, tactical::AbilityPayload{tactical::AbilityKind::turbo, tactical::AbilityAction::deactivate}, {40}); }
            if (tick == 5) issue(1, tactical::RetreatPayload{tactical::RetreatAction::cancel});
            if (tick == 9) issue(1, tactical::RetreatCinematicPayload{true, 0});
            if (tick == 190) issue(1, tactical::RetreatCinematicPayload{false, 0});
            game.scramble_storage_for_testing(); const auto stepped = checked(game.step(executor)); hashes.push_back(stepped.state_hash.get());
            if (tick == 1) expect(game.battle()->retreat_views().front().refusal == tactical::RetreatRefusal::prevention, "live active source contributes prevention");
            if (tick == 2) expect(game.battle()->retreat_state().phase == tactical::RetreatPhase::idle, "prevented native request is refused");
            if (tick == 3) {
                expect(!game.battle()->retreat_views().front().auto_resolve_allowed && std::any_of(stepped.diagnostics.begin(), stepped.diagnostics.end(),
                    [](const auto& row) { return row.message.find("interleaved") != std::string::npos; }), "mid-battle solve refuses unavailable native death service");
                const auto live = game.battle()->units();
                const auto gathered = checked(campaign::collect_midbattle_objects(c, live, [&]() {
                    return eawr::core::Result<std::vector<campaign::ConflictForce>>::success({c.forces[2]});
                }));
                expect(std::none_of(gathered.begin(), gathered.end(), [](const auto& row) { return row.unit.entity_id == 21; })
                    && std::any_of(gathered.begin(), gathered.end(), [](const auto& row) { return row.unit.entity_id == 22 && row.reserve; }),
                    "mid-battle inputs omit the real casualty and retain the current unspent reserve");
            }
            if (tick == 5) expect(game.battle()->retreat_state().phase == tactical::RetreatPhase::idle, "native cancellation releases the roster");
            if (tick == 7) { child_save = checked(game.battle()->save_checkpoint_state()); child_log = game.battle_record(); saved_child_tick = game.battle()->completed_tick(); }
            if (stepped.result) {
                expect(!result, "return publishes once"); result = stepped.result;
                if (nonadjacent) std::cout << "nonadjacent retreat workers=" << workers
                    << " request_tick=6 completed_tick=" << game.completed_tick()
                    << " retreat_player=" << result->retreat_player.value_or(0) << '\n';
            }
        }
        expect(result && result->winner == 2 && result->retreat_player == 1U, "retreat produces enemy victory and actual retreat result");
        for (const auto id : {20ULL, 22ULL, 23ULL, 24ULL}) {
            const auto survivor = std::find_if(result->forces.begin(), result->forces.end(), [&](const auto& row) { return row.id == id; });
            expect(survivor != result->forces.end() && survivor->disposition == campaign::ForceDisposition::retreated,
                "deployed carrier, unspent reserve, rider and retained transport survive the return");
        }
        expect(game.return_state().heroes.size() == 1 && game.return_state().heroes.front().killer == 2, "real casualty schedules an attributed hero record");
        expect(game.galaxy().victory()->pending && game.galaxy().victory()->pending->player == 2
            && game.galaxy().victory()->pending->kind == gc::VictoryKind::kill_leader,
            "WGCH-76 live tactical hero return supplies the exact company/final-blow winner to the parent monitor");
        expect(game.mode() == campaign::SessionMode::galaxy && game.galaxy().clock().pause_depth == 0, "return releases the child and owned pause");
        const auto snapshot = game.galaxy().snapshot();
        const auto departing = std::find_if(snapshot->fleets().begin(), snapshot->fleets().end(), [](const auto& row) { return row.id == 10; });
        expect(departing != snapshot->fleets().end() && departing->motion.transit, "retreat uses ordinary movement rather than teleport");
        if (nonadjacent) {
            const bool in_transit = departing != snapshot->fleets().end() && departing->motion.transit.has_value();
            std::cout << "nonadjacent retreat destination=2 transit=" << in_transit << '\n';
            expect(in_transit && departing->orbit == 0
                && departing->motion.transit->path == std::vector<gc::PlanetId>({1, 2}),
                "WGM-198 retreat uses the selected direct hop beyond ordinary graph range");
            expect(std::none_of(snapshot->events().begin(), snapshot->events().end(), [](const auto& event) {
                return event.subject == 10 && event.kind == gc::GalacticEventKind::movement_canceled;
            }), "selected retreat departure does not emit movement-canceled");
        }
        expect(game.latest_tactical_result() && game.latest_tactical_context(), "latest summary retains its original type context");
        const auto returned = checked(game.save_return_state());
        expect(checked(campaign::decode_tactical_return_state(returned)) == game.return_state(), "authoritative return codec roundtrip");
        auto replayed = checked(campaign::GameSession::from_recording(game.recording(), resolve_content, {}, eawr::campaign::ScriptRequirement::none)); hero(replayed);
        std::vector<std::string> replay_hashes;
        while (replayed.completed_tick() < game.completed_tick()) { replayed.scramble_storage_for_testing(); replay_hashes.push_back(checked(replayed.step(executor)).state_hash.get()); }
        expect(replay_hashes == hashes, "full parent recording reproduces the return and hero scheduling");
        const auto log = *game.battle_record();
        auto restored = checked(tactical::TacticalSession::from_replay(*child_log, content(c))); okay(restored.load_checkpoint_state(*child_save));
        for (const auto& command : log.commands) if (command.key.tick >= saved_child_tick) okay(restored.submit(command));
        auto continuous = checked(tactical::TacticalSession::from_replay(log, content(c)));
        while (continuous.completed_tick() < saved_child_tick) checked(continuous.step(executor));
        while (restored.completed_tick() < log.final_tick_count) {
            restored.scramble_storage_for_testing(); expect(checked(restored.step(executor)).state_hash.get() == checked(continuous.step(executor)).state_hash.get(), "countdown checkpoint continuation matches");
        }
        expect(child_log && !game.battle(), "completed child recording remains available");
        if (reference.empty()) reference = hashes; else expect(hashes == reference, "1/2/4/8 scrambled parent hashes match");
    }
}
// #10002: a won space battle must take the defeated enemy hero out of the galaxy (fleet, member, actor) and start his respawn.
void hero_victory_return() {
    const auto setup = galaxy(); auto c = conflict(setup); c.forces[6].hero = true; // the defender's lone ship (40, fleet 12) is a hero
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = checked(campaign::GameSession::create(setup)); hero(game);
        okay(game.stage_battle(c, content(c), eawr::campaign::ScriptRequirement::none));
        checked(game.step(executor));
        std::uint64_t sequence{};
        std::optional<campaign::BattleResult> result;
        for (unsigned tick = 1; tick <= 600 && !result; ++tick) {
            if (tick == 1) okay(game.submit({{game.completed_tick(), {1}, ++sequence},
                envelope(c, {{0, 1, 1}, {40}, tactical::DamagePayload{f(1000)}})}));
            const auto stepped = checked(game.step(executor));
            if (stepped.result) result = stepped.result;
        }
        expect(result && result->winner == 1, "the invader wins by destroying the defender's only ship");
        const auto lost = result ? std::find_if(result->forces.begin(), result->forces.end(), [](const auto& row) { return row.id == 40; }) : std::vector<campaign::ForceResult>::iterator{};
        expect(result && lost != result->forces.end() && lost->disposition == campaign::ForceDisposition::destroyed && lost->hero_defeated,
            "the killed hero is a destroyed, hero-defeated force");
        const auto snapshot = game.galaxy().snapshot();
        const auto fleets = snapshot->fleets();
        expect(std::none_of(fleets.begin(), fleets.end(), [](const auto& fleet) {
            return fleet.id == 12 || std::any_of(fleet.members.begin(), fleet.members.end(), [](const auto& member) { return member.id == 40; });
        }), "the defeated enemy hero and his emptied fleet are gone from the galaxy after the return");
        expect(std::none_of(snapshot->actor_records().begin(), snapshot->actor_records().end(), [](const auto& row) { return row.id == 40; }),
            "the defeated enemy hero has no actor record after the return");
        expect(game.return_state().heroes.size() == 1 && game.return_state().heroes.front().owner == 2
            && game.return_state().heroes.front().killer == 1, "the defeated hero's respawn is scheduled for his owner with the killer");
    }
}
// #10002 / WGM-61: after a won space battle every live fleet of the loser leaves the planet with it, also a fleet of combat-skipping
// stealth units (a spy hero, a probe droid) that never entered the battle. A fleet with no hyperspace-eligible member (an orbital
// structure stand-in) has no departure speed and stays (nonwinner_space_return).
void stealth_loser_fleet_retreats() {
    auto setup = galaxy(); setup.fleets.push_back({13, 2, 1, {{41, 5}}});
    setup.fleet_control->types.push_back({5, false, true, false});
    setup.movement->types.push_back({5, f(2), f(100), 0, true, false, false, true}); // hyperspace-eligible and combat-skipping
    auto c = conflict(setup); c.forces[6].hero = true; // the loser's hero ship (40, fleet 12) dies; fleet 13 never entered the battle
    std::optional<std::string> reference;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = checked(campaign::GameSession::create(setup)); hero(game);
        okay(game.stage_battle(c, content(c), eawr::campaign::ScriptRequirement::none));
        checked(game.step(executor));
        std::uint64_t sequence{};
        std::optional<campaign::BattleResult> result;
        for (unsigned tick = 1; tick <= 600 && !result; ++tick) {
            if (tick == 1) okay(game.submit({{game.completed_tick(), {1}, ++sequence}, envelope(c, {{0, 1, 1}, {40}, tactical::DamagePayload{f(1000)}})}));
            const auto stepped = checked(game.step(executor));
            if (stepped.result) result = stepped.result;
        }
        expect(result && result->winner == 1, "the invader wins");
        const auto snapshot = game.galaxy().snapshot();
        const auto fleets = snapshot->fleets();
        const auto left = std::find_if(fleets.begin(), fleets.end(), [](const auto& fleet) { return fleet.id == 13; });
        expect(left != fleets.end() && left->motion.transit.has_value() && left->orbit == 0,
            "WGM-61 the loser's stealth fleet that skipped the battle leaves the planet with the nonwinner's retreat");
        expect(std::none_of(fleets.begin(), fleets.end(), [](const auto& fleet) { return fleet.id == 12; }), "the dead hero's fleet is gone");
        expect(game.return_state().heroes.size() == 1 && game.return_state().heroes.front().owner == 2, "the dead hero's respawn is scheduled");
        const auto hash = game.galaxy().state_sha256();
        if (!reference) reference = hash; else expect(hash == *reference, "stealth loser retreat agrees on 1/2/4/8 workers");
    }
}
// #8766: a despawned container takes the contents it holds with it, and a despawned copy of a destroyed parent stays a loss.
void despawned_family_return() {
    auto setup = galaxy(); setup.movement->contents = {{24, {{26, 3}}}};
    auto c = conflict(setup);
    c.forces.push_back({80, 3, 2, 90, campaign::ForceRole::orbital});
    c.forces.push_back({81, 3, 2, 90, campaign::ForceRole::orbital});
    campaign::BattleResult result; result.conflict = c.id; result.winner = 1;
    for (const auto& force : c.forces) {
        const auto disposition = force.id == 24 || force.id == 81 ? campaign::ForceDisposition::despawned
            : force.id == 80 ? campaign::ForceDisposition::destroyed : campaign::ForceDisposition::survived;
        result.forces.push_back({force.id, disposition});
    }
    auto world = checked(gc::GalacticSession::create(setup));
    const auto plan = checked(campaign::plan_tactical_return(c, result, *world.snapshot()));
    expect(plan.destroyed == std::vector<eawr::sim::EntityId>{90}, "a destroyed parent stays a loss beside its despawned copy");
    expect(plan.despawned == std::vector<eawr::sim::EntityId>{24, 26}, "a despawned container takes its contents, and only those");
    okay(world.apply_battle_despawns(plan.despawned));
    for (const auto& contents : world.snapshot()->movement()->contents)
        expect(contents.container != 24, "no contents row is left behind for the despawned container");
}
// #10002 / RGC-95: the retail debug build refuses a NEGATIVE respawn time (its object-creation schedule asserts on a negative time and
// schedules nothing): the Remake chain sets Default_Hero_Respawn_Time -1 and respawns its heroes by story timers, so a killed hero
// must not come back at once at the nearest owned planet (the battle planet). A zero default still gives a due record.
void hero_respawn_negative_default() {
    for (const bool negative : {true, false}) {
        const auto setup = galaxy(); auto c = conflict(setup); c.forces[6].hero = true;
        eawr::platform::ThreadWorkerAdapter executor(1);
        auto game = checked(campaign::GameSession::create(setup));
        game.set_hero_defeat_resolver([negative](const auto& cf, const auto& force, const auto& result, const auto&) {
            gc::HeroDefeat d; d.id = force.id; d.type = d.respawn_type = force.type; d.owner = force.owner;
            d.killer = result.final_blow_player; d.planet = cf.planet; d.named = true; d.default_seconds = negative ? f(-1) : f(0);
            return eawr::core::Result<std::optional<gc::HeroDefeat>>::success(d);
        });
        std::vector<gc::PlanetId> asked;
        game.set_hero_placement([&](const gc::HeroReturnRecord&, const gc::PlanetId planet) {
            asked.push_back(planet);
            return eawr::core::Result<bool>::success(true);
        });
        okay(game.stage_battle(c, content(c), eawr::campaign::ScriptRequirement::none));
        checked(game.step(executor));
        std::uint64_t sequence{};
        bool won = false;
        unsigned after = 0;
        for (unsigned tick = 1; tick <= 700 && after < 40; ++tick) {
            if (tick == 1) okay(game.submit({{game.completed_tick(), {1}, ++sequence}, envelope(c, {{0, 1, 1}, {40}, tactical::DamagePayload{f(1000)}})}));
            const auto stepped = checked(game.step(executor));
            if (stepped.result) won = true;
            if (won) ++after;
        }
        expect(won, "the invader wins");
        if (negative) expect(game.return_state().heroes.empty() && asked.empty(),
            "a negative default respawn time schedules and places no hero (retail refuses it)");
        else expect(game.return_state().heroes.empty() && !asked.empty() && asked.front() == 1,
            "a zero default respawn time places the hero at the nearest owned planet, the battle planet, at the next service");
    }
}
// WST-34 (legacy #10174): the two galactic destroy events of a hero ship killed in a played space battle, and of landed
// forces lost in a land battle, through both land return routes.
std::vector<gc::story::SubPlotDef> destroy_plots(const std::string& type) {
    const auto event = [&](const char* name, const char* kind) {
        gc::story::EventDef row; row.name = name; row.type = kind; row.params[0] = {type}; row.perpetual = true;
        row.reward_type = "CREDITS"; row.reward_params[0] = {"1"};
        return row;
    };
    gc::story::SubPlotDef plot; plot.name = "S.xml"; plot.owner = 1;
    plot.events = {event("REMOVED", "STORY_TACTICAL_DESTROY"), event("LOST", "STORY_DESTROY")};
    return {plot};
}
void hero_space_battle_story() {
    const auto setup = galaxy(); auto c = conflict(setup); c.forces[6].hero = true; // the defender's lone ship (40, fleet 12)
    std::optional<std::string> reference;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = checked(campaign::GameSession::create(setup)); hero(game);
        game.set_story_identities({}, {}, {{1, "Hero_Ship"}}, {1}, {1});
        okay(game.install_story({}, {{1, "p.xml"}}, destroy_plots("Hero_Ship")));
        okay(game.stage_battle(c, content(c), eawr::campaign::ScriptRequirement::none));
        std::uint64_t sequence{};
        std::vector<std::string> fired;
        const auto note = [&](const campaign::GameTick& tick) {
            for (const auto& row : tick.story_triggers) fired.push_back(row.event);
        };
        note(checked(game.step(executor)));
        bool won = false;
        unsigned after = 0;
        for (unsigned tick = 1; tick <= 700 && after < 20; ++tick) {
            if (tick == 1) okay(game.submit({{game.completed_tick(), {1}, ++sequence}, envelope(c, {{0, 1, 1}, {40}, tactical::DamagePayload{f(1000)}})}));
            const auto stepped = checked(game.step(executor));
            note(stepped);
            if (stepped.result) won = true;
            if (won) ++after;
        }
        std::sort(fired.begin(), fired.end());
        expect(won && fired == std::vector<std::string>{"LOST", "REMOVED"},
            "a hero ship killed in a space battle fires the destroy and the tactical-destroy event once each");
        const auto hash = game.state_sha256();
        if (!reference) reference = hash; else expect(hash == *reference, "the space battle story agrees on 1/2/4/8 workers");
    }
}
// Player 1's company 30 (type 3, live transport type 2) with its hero unit 33 inside, landed at planet 1 or, with a second unit 34, in
// orbit with fleet 10; the landed transports 31 and 32 and the ships 20 and 40 are no companies.
gc::GalacticSetup company_galaxy(const bool orbit) {
    auto setup = galaxy();
    setup.fleets = {{10, 1, 1, {{20, 1}}}, {12, 2, 1, {{40, 1}}}};
    if (orbit) setup.fleets[0].members.push_back({30, 2});
    setup.fleet_control->types[1] = {2, true, true, false};
    setup.players.push_back({3, 3, 0});
    setup.movement->players.push_back({3, f(1), f(1), false});
    for (const auto& planet : setup.planets) setup.movement->access.push_back({3, planet.id, true, false});
    setup.movement->contents = {{30, {{33, 1}}}, {31, {}}, {32, {}}}; // a hero aboard the first force
    if (orbit) setup.movement->contents[0].children.push_back({34, 1}); // and a second unit
    setup.movement->types[1].hyperspace_speed = f(2);
    setup.movement->types[1].hyperspace_eligible = true;
    setup.movement->types[1].squadron = false;
    setup.movement->types[1].transport = true;
    setup.control.emplace(); auto& control = *setup.control;
    control.change_seconds = f(7); control.max_ground_forces = 10;
    control.players = {{1, false, true, 1}, {2, false, true, 2}, {3, true, false, 3}};
    for (const auto& a : control.players) for (const auto& b : control.players)
        control.relations.push_back({a.player, b.player, a.player == b.player});
    control.types = {{1, 0, false, false}, {2, 0, false, true}};
    for (const auto& planet : setup.planets) {
        gc::ControlPlanet row; row.planet = planet.id; row.type = 100 + planet.id; row.surface_accessible = true;
        row.ground_base = {planet.owner, 1}; control.planets.push_back(row);
    }
    control.routes = {{4, f(1)}};
    control.planets[0].landed = {{30, 2, 1}, {31, 2, 1}, {32, 2, 2}};
    if (orbit) control.planets[0].landed.erase(control.planets[0].landed.begin());
    // A campaign's census holds every actor; the landed forces are known to the loss commit through it.
    setup.rules.fiscal_cycle_frames = 1000;
    setup.player_economy.emplace(); setup.fiscal.emplace(); setup.fiscal->credit_cap_per_planet = f(1000);
    setup.census.emplace(); setup.census->types = {{1, f(1), 0}, {2, f(1), 0}, {3, f(1), 0}, {4, f(1), 0}};
    auto& company = setup.census->types[2]; company.members = {1, 2}; company.company = true; company.transport = 2;
    setup.production.emplace(); setup.production->maximum_human_queue = 5;
    for (const auto& player : setup.players) {
        setup.player_economy->players.push_back({player.player_id, f(100), f(1000), 0, 5});
        setup.fiscal->players.push_back({player.player_id, true, f(1)});
        setup.census->players.push_back({player.player_id, 100, true, {}});
        gc::ProductionPlayer row; row.player = player.player_id; row.human = player.player_id == 1;
        row.pay_as_you_go = !row.human; row.uses_population_cap = row.human; row.population_capacity = f(100);
        setup.production->players.push_back(row);
    }
    for (const auto& planet : setup.planets) {
        setup.fiscal->planets.push_back({planet.id, f(1)});
        gc::PlanetProduction row; row.planet = planet.id; row.target_owner = planet.owner; row.enabled = true;
        row.surface_accessible = true; row.maximum_space_level = 5; row.ground_slots = 3; row.space_slots = 3;
        row.maximum_ground_forces = control.max_ground_forces;
        setup.production->planets.push_back(row);
    }
    const auto actor = [&](eawr::sim::EntityId id, gc::TypeId type, gc::PlayerId owner, eawr::sim::EntityId container) {
        gc::CensusObject row; row.id = id; row.original_type = row.current_type = type;
        row.owner = owner; row.planet = 1; row.container = container;
        row.combat_role = type == 2 ? gc::ActorCombatRole::transport : gc::ActorCombatRole::ordinary;
        setup.census->objects.push_back(row);
    };
    actor(20, 1, 1, 10); actor(30, 2, 1, orbit ? 10 : 0); actor(31, 2, 1, 0); actor(32, 2, 2, 0); actor(33, 1, 1, 30);
    if (orbit) actor(34, 1, 1, 30);
    actor(40, 1, 2, 12);
    for (auto& row : setup.census->objects) if (row.id == 30) row.original_type = 3; // the company, on its live transport
    return setup;
}
void retreating_companies() {
    auto setup = company_galaxy(false);
    auto& nested = setup.production->nested_creation.emplace();
    nested.fleet_type = 4;
    for (const auto& type : setup.census->types) {
        gc::NestedCreationType row;
        row.type = type.type;
        row.combat_role = gc::ActorCombatRole::ordinary;
        nested.types.push_back(row);
    }
    nested.types[1].role = gc::NestedCreationRole::transport;
    nested.types[1].combat_role = gc::ActorCombatRole::transport;
    nested.types[2].role = gc::NestedCreationRole::company;
    nested.types[2].transport = 2;
    nested.types[2].members = {1, 1, 1, 1};
    nested.types[3].combat_role = gc::ActorCombatRole::fleet;
    for (const auto& a : setup.players) for (const auto& b : setup.players)
        nested.relations.push_back({a.player_id, b.player_id, false});
    auto& actors = setup.census->objects;
    std::erase_if(actors, [](const auto& row) { return row.id == 33; });
    for (auto& row : actors) if (row.id == 31) row.original_type = 3;
    // The higher transport ID comes first. The survivor must follow surface order.
    setup.control->planets.front().landed = {{31, 2, 1}, {30, 2, 1}, {32, 2, 2}};
    setup.movement->contents[0].children.clear();
    for (eawr::sim::EntityId id = 50; id < 58; ++id) {
        gc::CensusObject actor;
        actor.id = id; actor.owner = 1; actor.original_type = actor.current_type = 1;
        actor.planet = 1; actor.container = id < 54 ? 30 : 31;
        actor.combat_role = gc::ActorCombatRole::ordinary;
        actors.push_back(actor);
        setup.movement->contents[id < 54 ? 0 : 1].children.push_back({id, 1});
    }
    auto world = checked(gc::GalacticSession::create(setup));
    campaign::ConflictRecord c;
    c.id = world.next_entity_id(); c.planet = 1; c.invader = 1; c.defender = 2; c.layer = campaign::BattleLayer::land;
    c.forces = {{20, 1, 1, 10}, {40, 1, 2, 12}};
    c.seats = {{{1}, 1}, {{2}, 2}}; c.tactical.players = {{1, 1, 1, 1}, {2, 2, 2, 1}};
    c.tactical.first_free_entity_id = c.id + 1;
    for (const auto& actor : actors) if (actor.current_type == 1) {
        tactical::UnitState unit;
        unit.entity_id = actor.id; unit.type_id = 1; unit.owner = actor.owner;
        c.tactical.units.push_back(unit);
    }
    auto live = c.tactical.units;
    std::erase_if(live, [](const auto& unit) { return unit.entity_id == 53 || unit.entity_id >= 56; });
    const auto rows = campaign::land_company_strengths(c, *world.snapshot(), live, {});
    expect(rows.size() == 2 && rows[0].transport == 31 && rows[0].living.size() == 2 && rows[1].living.size() == 3,
        "the land return counts 2/4 then 3/4 in surface order");
    if (rows.size() != 2) return;
    campaign::BattleResult result;
    result.conflict = c.id; result.winner = 2; result.retreat_player = 1; result.forces = {{20}, {40}};
    const auto plan = [&](const auto& companies, Fixed threshold = Fixed::from_raw(Fixed::scale / 2)) {
        return checked(campaign::plan_tactical_return(c, result, *world.snapshot(), false, companies, threshold));
    };
    auto raid = c; raid.raid = true;
    const auto withdrawal = checked(campaign::plan_tactical_return(raid, result, *world.snapshot(), false, rows));
    expect(withdrawal.result.retreat_player == raid.invader && withdrawal.arrivals.size() == 2
        && withdrawal.regroup_losses == std::vector<eawr::sim::EntityId>{30, 52}
        && withdrawal.destroyed == std::vector<eawr::sim::EntityId>{53, 56, 57},
        "a losing raid regroups before withdrawal");
    {
        auto orbit = setup;
        auto& surface = orbit.control->planets.front().landed;
        std::erase_if(surface, [](const auto& force) { return force.id == 30; });
        orbit.fleets.front().members.push_back({30, 2});
        for (auto& actor : orbit.census->objects) if (actor.id == 30) actor.container = 10;
        auto staged = checked(gc::GalacticSession::create(orbit));
        auto landing = c;
        landing.forces.push_back({30, 2, 1, 10, campaign::ForceRole::reinforcement});
        std::erase_if(landing.tactical.units, [](const auto& unit) { return unit.entity_id >= 50 && unit.entity_id < 54; });
        expect(campaign::land_company_strengths(landing, *staged.snapshot(), landing.tactical.units, {}).size() == 1,
            "an unused reserve stays in orbit");
        const auto called = campaign::land_company_strengths(landing, *staged.snapshot(), live, {{53, 2}});
        expect(called.size() == 2 && called.back().living.size() == 3 && called.back().fallen.size() == 1,
            "a reserve that came down counts its surviving and fallen passengers");
        landing.forces.back().role = campaign::ForceRole::deployed;
        expect(campaign::land_company_strengths(landing, *staged.snapshot(), landing.tactical.units, {}).size() == 2,
            "the first invading transport joins the garrison before the conquest commits");
    }
    {
        auto automatic = setup;
        automatic.control->planets.front().landed[1].owner = 2;
        for (auto& actor : automatic.census->objects) if (actor.id == 30 || actor.container == 30) actor.owner = 2;
        auto returned = checked(gc::GalacticSession::create(automatic));
        campaign::AutoResolveOutcomeApplication outcome;
        outcome.land = true; outcome.planet = 1; outcome.planet_type = "Place";
        outcome.invader = 1; outcome.defender = 2; outcome.result = result;
        outcome.destroyed = {53, 56, 57};
        campaign::AutoResolveOutcomeServices services;
        services.control = campaign::apply_auto_resolve_control_return;
        services.retreat = [](auto& galaxy, const auto& a) {
            return galaxy.apply_retreat_return(*a.result.retreat_player, a.planet, 2, true, {}, a.destroyed);
        };
        okay(campaign::apply_auto_resolve_outcome(returned, outcome, services));
        const auto snapshot = returned.snapshot();
        const auto& cargo = snapshot->movement()->contents;
        expect(std::any_of(cargo.begin(), cargo.end(), [](const auto& row) {
            return row.container == 30 && row.children.size() == 4 && row.children.back().id > 57;
        }) && std::any_of(cargo.begin(), cargo.end(), [](const auto& row) {
            return row.container == 31 && row.children.size() == 2;
        }), "auto-resolve refills the defender after losses and leaves the evacuated company damaged");
    }
    auto separate = rows;
    separate[1].company = 5;
    const auto different = plan(separate);
    expect(different.regroup_losses.empty() && different.arrivals.size() == 3
        && std::all_of(different.arrivals.begin(), different.arrivals.end(), [](const auto& row) { return !row.passenger; }),
        "different company types sharing a transport and member type get separate replacements");
    separate = rows;
    separate[1].owner = 2;
    const auto half = plan(separate);
    expect(half.arrivals.size() == 3 && half.regroup_losses.empty()
        && std::none_of(half.arrivals.begin(), half.arrivals.end(), [](const auto& row) { return row.passenger; }),
        "both owners refill independently at or above half strength");
    expect(plan(separate, Fixed::from_raw(Fixed::scale / 2 + 1)).regroup_losses.size() == 3,
        "one fixed-point step below a mod threshold loses the transport and both survivors");
    {
        auto after = c.tactical.units;
        std::erase_if(after, [](const auto& unit) { return unit.entity_id >= 54; });
        const auto wiped = plan(campaign::land_company_strengths(c, *world.snapshot(), after,
            {{54, 2}, {55, 3}, {56, 3}, {57, 3}}));
        auto returned = checked(gc::GalacticSession::create(setup));
        campaign::TacticalReturnState state;
        eawr::platform::ThreadWorkerAdapter executor(1);
        okay(campaign::apply_tactical_return(returned, c, wiped, state, executor));
        expect(returned.score_ledger().deaths == decltype(gc::CampaignScoreLedger::deaths){{{1, 3, 3}, 1}},
            "WGP-177: a wiped company scores once for the player who killed three of its four soldiers");
    }
    for (const bool emptied : {false, true}) {
        auto after = live;
        if (emptied) std::erase_if(after, [](const auto& unit) { return unit.entity_id == 52; });
        auto battle = c;
        battle.forces = {{30, 2, 1, 1}, {31, 2, 1, 1}};
        auto outcome = result;
        outcome.forces = {{30}, {31}};
        auto returned = checked(gc::GalacticSession::create(setup));
        const auto regrouped = checked(campaign::plan_tactical_return(battle, outcome, *returned.snapshot(), false,
            campaign::land_company_strengths(battle, *returned.snapshot(), after, {})));
        using Ids = std::vector<eawr::sim::EntityId>;
        expect(regrouped.regroup_losses == (emptied ? Ids{30} : Ids{30, 52})
            && regrouped.result.forces.front().disposition == campaign::ForceDisposition::despawned
            && regrouped.result.casualties.empty(), "neither an emptied donor nor a discarded remainder is a casualty");
        Ids story;
        returned.set_loss_story_handler([&](const gc::GalacticSession::LossStoryNotice& lost) {
            story.push_back(lost.actor);
            return eawr::core::Result<void>::success();
        });
        campaign::TacticalReturnState state;
        eawr::platform::ThreadWorkerAdapter executor(1);
        okay(campaign::apply_tactical_return(returned, battle, regrouped, state, executor));
        expect(returned.score_ledger().deaths.empty() && story == regrouped.destroyed,
            "regrouping adds no scoring death or story loss to the battle losses");
        const auto remaining = returned.snapshot()->actor_records();
        expect(std::none_of(remaining.begin(), remaining.end(), [](const auto& actor) {
            return actor.id == 30 || actor.id == 52 || actor.container == 30;
        }), "the donor and any discarded passenger leave the galaxy");
    }
    separate = rows;
    separate[1].living.push_back({53, 1}); separate[1].fallen.clear();
    expect(plan(separate).arrivals.size() == 2 && !plan(separate).arrivals.front().passenger,
        "an undamaged company never donates");
    tactical::CompanyReturnRules ignored;
    ignored.excluded = {3};
    const auto skipped = plan(campaign::land_company_strengths(c, *world.snapshot(), live, {}, ignored));
    expect(skipped.arrivals.empty() && skipped.regroup_losses.empty() && skipped.destroyed.size() == 3,
        "excluded companies keep just their survivors");
    auto mixed = setup;
    auto& templates = mixed.production->nested_creation->types;
    templates[2].members = {1, 5, 1, 5};
    auto second = templates.front(); second.type = 5; templates.push_back(second);
    mixed.census->types[2].members.push_back(5);
    mixed.census->types.push_back({5, f(1), 0});
    auto movement = mixed.movement->types.front(); movement.type = 5; mixed.movement->types.push_back(movement);
    for (auto& transport : mixed.movement->contents) for (auto& passenger : transport.children)
        if (passenger.id % 2) passenger.type = 5;
    for (auto& actor : mixed.census->objects) if (actor.id >= 50 && actor.id % 2) actor.current_type = actor.original_type = 5;
    auto mixed_world = checked(gc::GalacticSession::create(mixed));
    auto mixed_battle = c;
    for (auto& unit : mixed_battle.tactical.units) if (unit.entity_id >= 50 && unit.entity_id % 2) unit.type_id = 5;
    auto survivors = mixed_battle.tactical.units;
    std::erase_if(survivors, [](const auto& unit) {
        return unit.entity_id >= 50 && unit.entity_id != 51 && unit.entity_id != 54 && unit.entity_id != 56;
    });
    tactical::CompanyReturnRules tagged;
    tagged.support_types.emplace(3, 5);
    for (const bool with_support : {false, true}) {
        auto after = mixed_battle.tactical.units;
        std::erase_if(after, [&](const auto& unit) {
            return unit.entity_id >= 50 && unit.entity_id != 50 && !(with_support && unit.type_id == 5);
        });
        const auto strengths = campaign::land_company_strengths(mixed_battle, *mixed_world.snapshot(), after, {}, tagged);
        const auto restored = plan(strengths);
        expect(restored.arrivals.size() == 3 && restored.arrivals[0].type == 1
            && restored.arrivals[1].type == 5 && restored.arrivals[2].type == 5
            && std::all_of(restored.arrivals.begin(), restored.arrivals.end(), [](const auto& row) {
                return row.transport == 30 && !row.passenger;
            }), "one of two primary units refills with or without surviving support");
        if (with_support) expect(restored.regroup_losses == std::vector<eawr::sim::EntityId>{31, 51, 53, 55, 57},
            "old support disappears silently and support alone cannot save a company");
        const auto strict = plan(strengths, Fixed::from_raw(3 * Fixed::scale / 4));
        expect(strict.arrivals.empty() && std::binary_search(strict.regroup_losses.begin(), strict.regroup_losses.end(), 30),
            "the mod threshold applies to primary units alone");
    }
    {
        auto after = mixed_battle.tactical.units;
        std::erase_if(after, [](const auto& unit) { return unit.entity_id == 52 || unit.entity_id == 56; });
        auto strengths = campaign::land_company_strengths(mixed_battle, *mixed_world.snapshot(), after, {}, tagged);
        const auto together = plan(strengths);
        expect(together.arrivals.size() == 3 && together.arrivals.front().transport == 30
            && together.arrivals.front().passenger == 54, "the last tagged company takes the first one's primary unit");
        strengths.front().owner = 2;
        const auto apart = plan(strengths);
        expect(apart.arrivals.size() == 6 && std::none_of(apart.arrivals.begin(), apart.arrivals.end(),
            [](const auto& row) { return row.passenger; }), "opposing tagged companies refill without exchanging passengers");
    }
    const auto combined = checked(campaign::plan_tactical_return(mixed_battle, result, *mixed_world.snapshot(), false,
        campaign::land_company_strengths(mixed_battle, *mixed_world.snapshot(), survivors, {})));
    const auto replacement = mixed_world.next_entity_id();
    campaign::TacticalReturnState mixed_state;
    eawr::platform::ThreadWorkerAdapter mixed_executor(1);
    okay(campaign::apply_tactical_return(mixed_world, mixed_battle, combined, mixed_state, mixed_executor));
    const auto& contents = mixed_world.snapshot()->movement()->contents;
    expect(std::any_of(contents.begin(), contents.end(), [&](const auto& row) {
        return row.container == 31 && row.children == std::vector<gc::FleetMember>{{54, 1}, {56, 1}, {51, 5}, {replacement, 5}};
    }), "a homogeneous multi-type company keeps the donor's type and refills the missing authored type");
    auto hero = c;
    hero.forces.push_back({54, 1, 1, 1, campaign::ForceRole::rider, false, true});
    const auto protected_rows = campaign::land_company_strengths(hero, *world.snapshot(), live, {});
    expect(protected_rows.front().members.empty() && plan(protected_rows).arrivals.size() == 1,
        "a hero aboard keeps that transport out of the donor and recipient lists");

    // Exercise the campaign barrier with a synthetic land provider and persistent tactical passenger IDs.
    const auto binding = [&](const campaign::ConflictRecord& record) {
        auto bound = content(record);
        if (std::any_of(record.tactical.units.begin(), record.tactical.units.end(), [](const auto& unit) { return unit.type_id == 5; })) {
            bound.motion.companies = tagged;
            auto profile = bound.durability.profiles.front(); profile.type_id = 5;
            bound.durability.profiles.push_back(profile);
        }
        for (const auto& unit : record.tactical.units) if (unit.entity_id >= 50) {
            tactical::RetreatActor actor{unit.entity_id, 1, true, true, true, true};
            actor.persistent = true;
            bound.retreat->actors.push_back(actor);
        }
        return eawr::core::Result<tactical::TacticalContent>::success(std::move(bound));
    };
    const auto install = [&](campaign::GameSession& game) {
        campaign::GameSession::ConflictLayerServices layer;
        layer.script_requirement = campaign::ScriptRequirement::none;
        layer.content = binding;
        return game.install_conflict_layer(campaign::BattleLayer::land, std::move(layer));
    };
    struct ReturnCase { bool winner, defender, support; };
    for (const auto [winner, defender, support] : std::array<ReturnCase, 5>{{
            {false, false, false}, {false, true, false}, {true, false, false}, {true, true, false}, {true, false, true}}}) {
        if (support) c = mixed_battle;
        c.invader = defender ? 2 : 1; c.defender = defender ? 1 : 2;
        std::optional<std::string> reference;
        for (const auto workers : eawr::platform::determinism_worker_counts()) {
            eawr::platform::ThreadWorkerAdapter executor(workers);
            auto game = checked(campaign::GameSession::create(support ? mixed : setup));
            okay(install(game));
            okay(game.stage_battle(c, checked(binding(c)), campaign::ScriptRequirement::none));
            checked(game.step(executor));
            okay(game.submit({{game.completed_tick(), {2}, 1}, envelope(c, {{0, 2, 1}, {support ? 52U : 53U, 56, 57}, tactical::DamagePayload{f(1000)}})}));
            checked(game.step(executor));
            if (winner) okay(game.submit({{game.completed_tick(), {1}, 1}, envelope(c, {{0, 1, 1}, {40}, tactical::DamagePayload{f(1000)}})}));
            else okay(game.submit({{game.completed_tick(), {1}, 1}, envelope(c, {{0, 1, 1}, {}, tactical::RetreatPayload{tactical::RetreatAction::start}})}));
            for (unsigned tick = 0; tick < 600 && game.battle(); ++tick) {
                if (!winner && tick == 4) okay(game.submit({{game.completed_tick(), {1}, 2},
                    envelope(c, {{0, 1, 1}, {}, tactical::RetreatCinematicPayload{false, 0}})}));
                checked(game.step(executor));
            }
            const auto snapshot = game.galaxy().snapshot();
            const auto& cargo = snapshot->movement()->contents;
            const auto kept = support ? 30U : 31U;
            const auto carrier = std::find_if(cargo.begin(), cargo.end(), [&](const auto& row) { return row.container == kept; });
            expect(!game.battle() && carrier != cargo.end() && carrier->children.size() == 4
                && std::none_of(cargo.begin(), cargo.end(), [&](const auto& row) { return row.container == (support ? 31U : 30U); }),
                "the recipient leaves full and the donor is gone");
            if (carrier != cargo.end() && carrier->children.size() == 4) {
                const auto& units = carrier->children;
                if (support) expect(units[0].id == 50 && units[1].id == 54 && units[2].type == 5 && units[3].type == 5
                    && units[2].id > 57 && units[3].id > units[2].id, "each primary unit gets fresh support");
                else expect(units == std::vector<gc::FleetMember>{{54, 1}, {55, 1}, {50, 1}, {51, 1}},
                    "the first company keeps its passengers and receives two in donor order");
            }
            expect(std::count_if(snapshot->actor_records().begin(), snapshot->actor_records().end(),
                [&](const auto& row) { return row.container == kept; }) == 4, "all four actors belong to the surviving transport");
            const auto hash = game.state_sha256();
            if (!reference) reference = hash; else expect(hash == *reference, "regrouping agrees on 1/2/4/8 workers");
            auto restored = checked(gc::GalacticSession::from_replay(game.galaxy().record()));
            okay(restored.load_checkpoint_state(checked(game.galaxy().save_checkpoint_state())));
            expect(restored.state_sha256() == game.galaxy().state_sha256(), "the post-return save retains the new roster");
            auto replay = checked(campaign::GameSession::from_recording(game.recording(), binding, {},
                campaign::ScriptRequirement::none, install));
            while (replay.completed_tick() < game.completed_tick()) checked(replay.step(executor));
            expect(replay.state_sha256() == hash, "the recorded battle reconstructs the regrouped companies");
        }
    }
}
using ScoringNotice = gc::GalacticSession::ScoringNotice;
struct ScoredDeath {
    eawr::sim::EntityId object{}; gc::TypeId type{}; gc::PlayerId killer{};
    friend bool operator==(const ScoredDeath&, const ScoredDeath&) = default;
};
std::vector<ScoredDeath> deaths_told(const std::vector<ScoringNotice>& heard) {
    std::vector<ScoredDeath> out;
    for (const auto& row : heard) if (row.kind == ScoringNotice::Kind::object_destroyed) out.push_back({row.object, row.type, row.killer});
    return out;
}
// #12096 / WGP-104: a lost company is one death, the company's, however it is lost; its units are none of their own. The script's
// call and the score ledger agree.
void company_loss_scoring() {
    using Ledger = decltype(gc::CampaignScoreLedger::deaths);
    const auto run = [](gc::GalacticSetup setup, const auto& act, const std::vector<ScoredDeath>& expected, const Ledger& ledger, const std::string& what) {
        auto world = checked(gc::GalacticSession::create(std::move(setup)));
        std::vector<ScoringNotice> heard;
        world.set_scoring_notice_handler([&heard](const ScoringNotice& notice) { heard.push_back(notice); });
        act(world);
        expect(deaths_told(heard) == expected, what + ": the script hears each death once, a company as the company");
        expect(world.score_ledger().deaths == ledger, what + ": the score ledger counts the same deaths");
    };
    eawr::platform::ThreadWorkerAdapter executor(4);
    run(company_galaxy(true), [&](gc::GalacticSession& world) {
        campaign::ConflictRecord c; c.id = 90; c.planet = 1; c.invader = 1; c.defender = 2; c.layer = campaign::BattleLayer::space;
        c.forces = {{20, 1, 1, 10}, {30, 2, 1, 10}, {40, 1, 2, 12}};
        campaign::BattleResult result; result.conflict = c.id; result.winner = 1;
        result.forces = {{20, campaign::ForceDisposition::survived}, {30, campaign::ForceDisposition::destroyed, 2},
            {40, campaign::ForceDisposition::destroyed, 1}};
        const auto plan = checked(campaign::plan_tactical_return(c, result, *world.snapshot()));
        gc::ControlBattleReturn returned; returned.planet = 1; returned.invader = 1; returned.defender = 2; returned.winner = 1;
        returned.station_killer = 1; returned.destroyed = {30, 40};
        okay(world.apply_control_battle(returned)); // the order of a played battle: control, then the losses
        campaign::TacticalReturnState state;
        okay(campaign::apply_tactical_return(world, c, plan, state, executor));
    }, {{30, 3, 2}, {40, 1, 1}}, {{{1, 2, 3}, 1}, {{2, 1, 1}, 1}}, "a company lost in orbit");
    // An ability's consumption names the hero as the victim of the final blow and removes the transport and the others with it.
    run(company_galaxy(true), [](gc::GalacticSession& world) {
        const std::array<eawr::sim::EntityId, 3> lost{30, 33, 34};
        const std::array killers{gc::BattleKiller{33, 2}};
        okay(world.apply_battle_losses(lost, killers));
    }, {{30, 3, 2}}, {{{1, 2, 3}, 1}}, "a company lost to an ability");
    run(company_galaxy(true), [&](gc::GalacticSession& world) { okay(world.destroy_script_object(30, executor)); },
        {{30, 3, 3}}, {{{1, 0, 3}, 1}}, "a company killed by a script");
    // A script that kills the units one by one: the company dies with the last one, when its transport is empty.
    auto nested_setup = company_galaxy(true);
    auto& nested = nested_setup.production->nested_creation.emplace(); nested.fleet_type = 4; nested.types.resize(4);
    for (std::size_t i = 0; i < nested.types.size(); ++i) {
        nested.types[i].type = i + 1; nested.types[i].combat_role = gc::ActorCombatRole::ordinary;
    }
    nested.types[1].role = gc::NestedCreationRole::transport; nested.types[1].combat_role = gc::ActorCombatRole::transport;
    nested.types[2].role = gc::NestedCreationRole::company; nested.types[2].transport = 2; nested.types[2].members = {1};
    nested.types[3].combat_role = gc::ActorCombatRole::fleet;
    for (const auto& a : nested_setup.players) for (const auto& b : nested_setup.players) nested.relations.push_back({a.player_id, b.player_id, false});
    run(std::move(nested_setup), [&](gc::GalacticSession& world) {
        okay(world.destroy_script_object(33, executor));
        expect(world.score_ledger().deaths.empty(), "a unit's death is none while its company lives");
        okay(world.destroy_script_object(34, executor));
        const auto actors = world.snapshot()->actor_records();
        expect(std::none_of(actors.begin(), actors.end(), [](const auto& row) { return row.id == 30; }), "the empty transport is gone");
    }, {{30, 3, 3}}, {{{1, 0, 3}, 1}}, "a company whose units a script kills");
    // A hero aboard an ordinary ship is a death beside the ship; a fighter inside a squadron is not.
    for (const bool squadron : {false, true}) {
        auto carried = company_galaxy(true);
        gc::CensusObject aboard; aboard.id = 35; aboard.original_type = aboard.current_type = 1; aboard.owner = 1; aboard.planet = 1;
        aboard.container = 20; aboard.combat_role = gc::ActorCombatRole::ordinary;
        auto& objects = carried.census->objects;
        if (squadron) for (auto& row : objects) if (row.id == 20) row.combat_role = gc::ActorCombatRole::squadron;
        objects.insert(std::find_if(objects.begin(), objects.end(), [](const auto& row) { return row.id > 35; }), aboard);
        run(std::move(carried), [](gc::GalacticSession& world) {
            const std::array<eawr::sim::EntityId, 2> lost{20, 35};
            const std::array killers{gc::BattleKiller{20, 2}, gc::BattleKiller{35, 2}};
            okay(world.apply_battle_losses(lost, killers));
        }, squadron ? std::vector<ScoredDeath>{{20, 1, 2}} : std::vector<ScoredDeath>{{20, 1, 2}, {35, 1, 2}},
            {{{1, 2, 1}, squadron ? 1U : 2U}}, squadron ? "a squadron with its fighter" : "a flagship with a hero aboard");
    }
}
// #12096 / WGM-56 / WGP-104: a hero who fights in space aboard the flagship or his own ship leaves his company's transport out of the
// battle. When the company's last unit dies there, the company is the one death told, with its units' final blow, and the empty
// transport goes with it; while one of them lives, nothing is told and the transport stays.
void rider_company_loss_scoring() {
    enum class Case { flagship, survivor, own_ship };
    using Ids = std::vector<eawr::sim::EntityId>;
    const auto holds = [](const gc::GalacticSnapshot& world, const eawr::sim::EntityId id) {
        const auto rows = world.actor_records();
        const auto fleets = world.fleets();
        const bool sails = std::any_of(fleets.begin(), fleets.end(), [&](const auto& fleet) {
            return std::any_of(fleet.members.begin(), fleet.members.end(), [&](const auto& member) { return member.id == id; });
        });
        return sails || std::any_of(rows.begin(), rows.end(), [&](const auto& row) { return row.id == id; });
    };
    for (const auto which : {Case::flagship, Case::survivor, Case::own_ship}) {
        std::optional<std::string> reference;
        for (const auto workers : eawr::platform::determinism_worker_counts()) {
            eawr::platform::ThreadWorkerAdapter executor(workers);
            auto setup = company_galaxy(true);
            if (which == Case::own_ship) { // a third unit, so that one player has most of the final blows
                setup.movement->contents[0].children.push_back({35, 1});
                auto& objects = setup.census->objects;
                gc::CensusObject third = *std::find_if(objects.begin(), objects.end(), [](const auto& row) { return row.id == 34; });
                third.id = 35;
                objects.insert(std::find_if(objects.begin(), objects.end(), [](const auto& row) { return row.id > 35; }), third);
            }
            auto world = checked(gc::GalacticSession::create(setup));
            std::vector<ScoringNotice> heard;
            world.set_scoring_notice_handler([&heard](const ScoringNotice& notice) { heard.push_back(notice); });
            Ids story;
            world.set_loss_story_handler([&story](const gc::GalacticSession::LossStoryNotice& lost) {
                story.push_back(lost.actor);
                return eawr::core::Result<void>::success();
            });
            constexpr auto lost = campaign::ForceDisposition::destroyed, lives = campaign::ForceDisposition::survived;
            campaign::ConflictRecord c; c.id = 90; c.planet = 1; c.invader = 1; c.defender = 2; c.layer = campaign::BattleLayer::space;
            campaign::BattleResult result; result.conflict = c.id; result.winner = which == Case::flagship ? 2 : 1;
            const auto force = [&](const campaign::ConflictForce& row, const eawr::sim::EntityId carrier,
                const campaign::ForceDisposition end, const gc::PlayerId blow) {
                c.forces.push_back(row); c.forces.back().carrier = carrier;
                campaign::ForceResult out; out.id = row.id; out.disposition = end; out.final_blow_player = blow;
                result.forces.push_back(out);
            };
            const eawr::sim::EntityId carrier = which == Case::own_ship ? 91 : 20; // the own ship is the battle's, not the galaxy's
            const auto rider = campaign::ForceRole::rider;
            if (which == Case::own_ship) force({20, 1, 1, 10}, 0, lives, 0); else force({20, 1, 1, 10}, 0, lost, 2);
            force({30, 2, 1, 10, campaign::ForceRole::retained}, 0, lives, 0);
            force({33, 1, 1, 10, rider}, carrier, lost, which == Case::own_ship ? 3 : 2);
            if (which == Case::survivor) force({34, 1, 1, 10, campaign::ForceRole::retained}, 30, lives, 0); // he stayed in the transport
            else force({34, 1, 1, 10, rider}, carrier, lost, 2);
            if (which == Case::own_ship) force({35, 1, 1, 10, rider}, carrier, lost, 2);
            if (which == Case::flagship) force({40, 1, 2, 12}, 0, lives, 0); else force({40, 1, 2, 12}, 0, lost, 1);

            const auto before = world.snapshot();
            const auto plan = checked(campaign::plan_tactical_return(c, result, *before));
            gc::ControlBattleReturn returned; returned.planet = 1; returned.invader = 1; returned.defender = 2;
            returned.winner = result.winner; returned.station_killer = 1; returned.destroyed = plan.destroyed;
            okay(world.apply_control_battle(returned)); // the order of a played battle: control, then the losses
            campaign::TacticalReturnState state;
            okay(campaign::apply_tactical_return(world, c, plan, state, executor));

            const auto after = world.snapshot();
            const std::string what = which == Case::flagship ? "a company lost with the flagship: "
                : which == Case::survivor ? "a company with one unit left: " : "a company lost with its own ship: ";
            const auto expected = which == Case::flagship ? std::vector<ScoredDeath>{{20, 1, 2}, {30, 3, 2}}
                : which == Case::survivor ? std::vector<ScoredDeath>{{20, 1, 2}, {40, 1, 1}} : std::vector<ScoredDeath>{{30, 3, 2}, {40, 1, 1}};
            expect(deaths_told(heard) == expected, what + "the script hears the company once, and only when its last unit is dead");
            decltype(gc::CampaignScoreLedger::deaths) ledger;
            for (const auto& row : expected) ++ledger[{row.object == 40 ? 2U : 1U, row.killer, row.type}];
            expect(world.score_ledger().deaths == ledger, what + "the score ledger counts the same deaths");
            expect(holds(*after, 30) == (which == Case::survivor), what + "an empty transport leaves with its last unit, an occupied one stays");
            expect(holds(*after, 34) == (which == Case::survivor) && holds(*after, 20) == (which == Case::own_ship), what + "nobody else leaves");
            const auto told = which == Case::flagship ? Ids{20, 33, 34} : which == Case::survivor ? Ids{20, 33, 40} : Ids{33, 34, 35, 40};
            expect(story == told, what + "the story hears the units, never the empty transport");
            if (which == Case::flagship) {
                expect(!campaign::holds_live_fleet(*before, 1, 1, plan.destroyed, {}) && !plan.result.retreat_player && plan.retreat_fleets.empty(),
                    what + "a fleet with only the empty transport left cannot retreat");
                const auto fleets = after->fleets();
                expect(std::none_of(fleets.begin(), fleets.end(), [](const auto& fleet) { return fleet.id == 10; }), what + "the empty fleet is gone");
            }
            const auto hash = world.state_sha256();
            if (!reference) reference = hash; else expect(hash == *reference, what + "1/2/4/8 workers agree");
        }
    }
}
// The same loss in a played battle: the flagship is shot with a hero company aboard, whose transport never entered the scene.
void rider_company_played_battle() {
    const auto setup = company_galaxy(true);
    campaign::ConflictRecord c; c.id = checked(gc::GalacticSession::create(setup)).next_entity_id();
    c.planet = 1; c.invader = 1; c.defender = 2; c.layer = campaign::BattleLayer::space;
    c.forces = {{20, 1, 1, 10}, {30, 2, 1, 10, campaign::ForceRole::retained}, {33, 1, 1, 10, campaign::ForceRole::rider},
        {34, 1, 1, 10, campaign::ForceRole::rider}, {40, 1, 2, 12}};
    c.forces[2].carrier = c.forces[3].carrier = 20;
    c.forces[2].hero = true;
    c.seats = {{{1}, 1}, {{2}, 2}}; c.tactical.players = {{1, 1, 1, 1}, {2, 2, 2, 1}}; c.tactical.first_free_entity_id = c.id + 1;
    for (const auto& row : c.forces) if (row.role == campaign::ForceRole::deployed) {
        tactical::UnitState unit; unit.entity_id = row.id; unit.type_id = row.type; unit.owner = row.owner; c.tactical.units.push_back(unit);
    }
    for (const eawr::sim::EntityId id : {eawr::sim::EntityId{33}, eawr::sim::EntityId{34}}) {
        tactical::CarriedObject cargo; cargo.entity_id = id; cargo.type_id = 1;
        expect(tactical::contain_object(c.tactical.units.front(), cargo, false), "the company boards the flagship");
    }
    std::optional<std::string> reference;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = checked(campaign::GameSession::create(setup)); hero(game);
        okay(game.stage_battle(c, content(c), eawr::campaign::ScriptRequirement::none));
        checked(game.step(executor));
        std::optional<campaign::BattleResult> result;
        for (unsigned tick = 1; tick <= 600 && !result; ++tick) {
            if (tick == 1) okay(game.submit({{game.completed_tick(), {2}, 1}, envelope(c, {{0, 2, 1}, {20}, tactical::DamagePayload{f(1000)}})}));
            const auto stepped = checked(game.step(executor));
            if (stepped.result) result = stepped.result;
        }
        expect(result && result->winner == 2 && !result->retreat_player, "the defender wins and the beaten side has nothing left that could retreat");
        expect(game.galaxy().score_ledger().deaths == decltype(gc::CampaignScoreLedger::deaths){{{1, 2, 1}, 1}, {{1, 2, 3}, 1}},
            "a played battle counts the flagship and the company aboard it, each once, for the winner");
        const auto snapshot = game.galaxy().snapshot();
        const auto actors = snapshot->actor_records();
        expect(std::none_of(actors.begin(), actors.end(), [](const auto& row) { return row.id == 30 || row.container == 30; }),
            "the company's empty transport is gone after a played battle");
        expect(game.return_state().heroes.size() == 1 && game.return_state().heroes.front().killer == 2, "the hero's return is still scheduled");
        const auto hash = game.state_sha256();
        if (!reference) reference = hash; else expect(hash == *reference, "the played company loss agrees on 1/2/4/8 workers");
    }
}
// #12362 / WGM-56 / WGCH-69: a battle script removes (Object.Despawn) a company's units that fight away from their transport. The
// emptied transport leaves the galaxy as after a loss. The original stops scoring the company with its first unit a script removes,
// so neither the scoring script nor the score ledger hears of it, also when its other units were shot; the story hears the shot
// units only. While somebody is still aboard, the transport stays.
void removed_company_return() {
    enum class Case { removed, mixed, survivor, fleet };
    for (const auto which : {Case::removed, Case::mixed, Case::survivor, Case::fleet}) for (const bool control_first : {true, false}) {
        std::optional<std::string> reference;
        for (const auto workers : eawr::platform::determinism_worker_counts()) {
            eawr::platform::ThreadWorkerAdapter executor(workers);
            auto world = checked(gc::GalacticSession::create(company_galaxy(true)));
            std::vector<ScoringNotice> heard;
            world.set_scoring_notice_handler([&heard](const ScoringNotice& notice) { heard.push_back(notice); });
            std::vector<eawr::sim::EntityId> story;
            world.set_loss_story_handler([&story](const gc::GalacticSession::LossStoryNotice& lost) {
                story.push_back(lost.actor);
                return eawr::core::Result<void>::success();
            });
            constexpr auto lost = campaign::ForceDisposition::destroyed, lives = campaign::ForceDisposition::survived,
                gone = campaign::ForceDisposition::despawned;
            const bool beaten = which == Case::fleet; // the flagship is shot and the script removes the company: nothing of fleet 10 is left
            campaign::ConflictRecord c; c.id = 90; c.planet = 1; c.invader = 1; c.defender = 2; c.layer = campaign::BattleLayer::space;
            campaign::BattleResult result; result.conflict = c.id; result.winner = beaten ? 2 : 1;
            const auto force = [&](const campaign::ConflictForce& row, const campaign::ForceDisposition end, const gc::PlayerId blow) {
                c.forces.push_back(row);
                campaign::ForceResult out; out.id = row.id; out.disposition = end; out.final_blow_player = blow;
                result.forces.push_back(out);
            };
            force({20, 1, 1, 10}, beaten ? lost : lives, beaten ? 2 : 0);
            force({30, 2, 1, 10, campaign::ForceRole::retained}, lives, 0);
            force({33, 1, 1, 10}, which == Case::mixed ? lost : gone, which == Case::mixed ? 2 : 0);
            if (which == Case::survivor) force({34, 1, 1, 10, campaign::ForceRole::retained}, lives, 0); // he stayed in the transport
            else force({34, 1, 1, 10}, gone, 0);
            force({40, 1, 2, 12}, beaten ? lives : lost, beaten ? 0 : 1);

            const std::string what = std::string(which == Case::removed ? "a removed company" : which == Case::mixed ? "a company half shot, half removed"
                : which == Case::survivor ? "a company with one unit left" : "a removed company of a beaten fleet")
                + (control_first ? ", as a played battle returns it: " : ", without a control return: ");
            const auto before = world.snapshot();
            const auto plan = checked(campaign::plan_tactical_return(c, result, *before));
            if (beaten) expect(!campaign::holds_live_fleet(*before, 1, 1, plan.destroyed, plan.despawned) && !plan.result.retreat_player
                && plan.retreat_fleets.empty(), what + "a fleet with only the empty transport left cannot retreat");
            if (control_first) { // a played battle hands the shot and the removed forces to the control commit first
                gc::ControlBattleReturn returned; returned.planet = 1; returned.invader = 1; returned.defender = 2;
                returned.winner = result.winner; returned.station_killer = 1;
                std::set_union(plan.destroyed.begin(), plan.destroyed.end(), plan.despawned.begin(), plan.despawned.end(),
                    std::back_inserter(returned.destroyed));
                okay(world.apply_control_battle(returned));
            }
            campaign::TacticalReturnState state;
            okay(campaign::apply_tactical_return(world, c, plan, state, executor));

            const auto after = world.snapshot();
            const auto rows = after->actor_records();
            const auto fleets = after->fleets();
            const auto holds = [&](const eawr::sim::EntityId id) {
                return std::any_of(rows.begin(), rows.end(), [&](const auto& row) { return row.id == id; })
                    || std::any_of(fleets.begin(), fleets.end(), [&](const auto& fleet) {
                        return std::any_of(fleet.members.begin(), fleet.members.end(), [&](const auto& member) { return member.id == id; });
                    });
            };
            const bool stays = which == Case::survivor;
            expect(holds(30) == stays && holds(34) == stays && !holds(33),
                what + "an empty transport leaves with its last unit, an occupied one stays");
            expect(holds(20) != beaten && holds(40) == beaten, what + "nobody else leaves");
            if (beaten) expect(std::none_of(fleets.begin(), fleets.end(), [](const auto& fleet) { return fleet.id == 10; }), what + "the empty fleet is gone");
            const auto expected = beaten ? std::vector<ScoredDeath>{{20, 1, 2}} : std::vector<ScoredDeath>{{40, 1, 1}};
            expect(deaths_told(heard) == expected, what + "the scoring script does not hear of the company");
            decltype(gc::CampaignScoreLedger::deaths) ledger;
            for (const auto& row : expected) ++ledger[{row.object == 40 ? 2U : 1U, row.killer, row.type}];
            expect(world.score_ledger().deaths == ledger, what + "the score ledger does not count the company");
            const auto told = beaten ? std::vector<eawr::sim::EntityId>{20} : which == Case::mixed ? std::vector<eawr::sim::EntityId>{33, 40}
                : std::vector<eawr::sim::EntityId>{40};
            expect(story == told, what + "the story hears the shot units, never a removed one or the transport");
            const auto hash = world.state_sha256();
            if (!reference) reference = hash; else expect(hash == *reference, what + "1/2/4/8 workers agree");
        }
    }
}
// The same in a played battle: the script's order removes one of the company's two units, the other is shot or removed too.
void removed_company_played_battle() {
    const auto setup = company_galaxy(true);
    campaign::ConflictRecord c; c.id = checked(gc::GalacticSession::create(setup)).next_entity_id();
    c.planet = 1; c.invader = 1; c.defender = 2; c.layer = campaign::BattleLayer::space;
    c.forces = {{20, 1, 1, 10}, {30, 2, 1, 10, campaign::ForceRole::retained}, {33, 1, 1, 10}, {34, 1, 1, 10}, {40, 1, 2, 12}};
    c.seats = {{{1}, 1}, {{2}, 2}}; c.tactical.players = {{1, 1, 1, 1}, {2, 2, 2, 1}}; c.tactical.first_free_entity_id = c.id + 1;
    for (const auto& row : c.forces) if (row.role == campaign::ForceRole::deployed) {
        tactical::UnitState unit; unit.entity_id = row.id; unit.type_id = row.type; unit.owner = row.owner; c.tactical.units.push_back(unit);
    }
    enum class Case { removed, shot, hero, whole_team };
    for (const auto which : {Case::removed, Case::shot, Case::hero, Case::whole_team}) {
        const bool shot = which != Case::removed;
        const bool named = which == Case::hero || which == Case::whole_team;
        c.forces[2].hero = named;
        std::optional<std::string> reference;
        for (const auto workers : eawr::platform::determinism_worker_counts()) {
            eawr::platform::ThreadWorkerAdapter executor(workers);
            auto game = checked(campaign::GameSession::create(setup));
            if (named) game.set_hero_defeat_resolver([which](const auto& conflict, const auto& force, const auto& loss, const auto&) {
                gc::HeroDefeat d; d.id = force.id; d.type = force.type; d.owner = force.owner; d.named = true;
                d.planet = conflict.planet; d.killer = loss.final_blow_player; d.default_seconds = f(1);
                d.parent = gc::HeroParent::transport; d.respawn_type = 3; // company_galaxy stores the original company on transport 30.
                d.companions = {{33}, {34}}; d.respawn_whole_team = which == Case::whole_team;
                return eawr::core::Result<std::optional<gc::HeroDefeat>>::success(d);
            });
            okay(game.stage_battle(c, content(c), eawr::campaign::ScriptRequirement::none));
            checked(game.step(executor));
            const auto kill = [&](const eawr::sim::EntityId id) { return envelope(c, {{0, 1, 1}, {id}, tactical::DamagePayload{f(1000)}}); };
            const auto remove = [&](const eawr::sim::EntityId id) { return envelope(c, {{0, 1, 1}, {id}, tactical::ScriptDespawnPayload{}}); };
            const auto now = game.completed_tick();
            okay(game.submit({{now, {1}, 1}, shot ? kill(33) : remove(33)}));
            okay(game.submit({{now + 1, {1}, 2}, remove(34)}));
            okay(game.submit({{now + 3, {1}, 3}, kill(40)}));
            std::optional<campaign::BattleResult> result;
            for (unsigned tick = 1; tick <= 600 && !result; ++tick) {
                const auto stepped = checked(game.step(executor));
                if (stepped.result) result = stepped.result;
            }
            const std::string what = which == Case::hero ? "hero shot and companion removed: "
                : which == Case::whole_team ? "whole-team hero shot and companion removed: "
                : shot ? "a played battle, one unit shot and one removed: " : "a played battle, both units removed: ";
            expect(result && result->winner == 1, what + "the invader wins");
            const auto snapshot = game.galaxy().snapshot();
            const auto actors = snapshot->actor_records();
            expect(std::none_of(actors.begin(), actors.end(), [](const auto& row) { return row.id == 30 || row.container == 30; }),
                what + "the company's empty transport is gone");
            expect(std::any_of(actors.begin(), actors.end(), [](const auto& row) { return row.id == 20; }), what + "the flagship stays");
            expect(game.galaxy().score_ledger().deaths == decltype(gc::CampaignScoreLedger::deaths){{{2, 1, 1}, 1}},
                what + "only the defender's ship is a scoring death");
            const auto hash = game.state_sha256();
            if (named) {
                const auto& returns = game.return_state().heroes;
                expect(returns.size() == 1 && returns.front().defeated == 33 && returns.front().type == 3
                    && returns.front().owner == 1, what + "the shot hero returns once as the company");
                const auto identities = eawr::checkpoint::game_identities(setup);
                const auto saved = checked(eawr::checkpoint::save_game_checkpoint(game, identities));
                eawr::checkpoint::GameLoadOptions options; options.script_requirement = campaign::ScriptRequirement::none;
                options.content = resolve_content;
                auto loaded = checked(eawr::checkpoint::load_game_checkpoint(saved, identities, options, executor));
                expect(loaded.session.state_sha256() == hash && loaded.session.return_state().heroes == returns,
                    what + "the restored state and pending return match");
                expect(checked(eawr::checkpoint::save_game_checkpoint(loaded.session, identities)) == saved,
                    what + "the rebuilt save is byte-identical");
            }
            if (!reference) reference = hash; else expect(hash == *reference, what + "1/2/4/8 workers agree");
        }
    }
}
void land_loss_story_notices() {
    for (const bool automatic : {false, true}) {
        const auto setup = company_galaxy(false);

        campaign::ConflictRecord c; c.id = 90; c.planet = 1; c.invader = 1; c.defender = 2;
        c.layer = campaign::BattleLayer::land;
        c.forces = {{30, 2, 1, 1}, {31, 2, 1, 1}};
        campaign::BattleResult result; result.conflict = c.id; result.winner = 2;
        result.forces = {{30, campaign::ForceDisposition::destroyed, 2}, {31, campaign::ForceDisposition::destroyed, 2}};
        eawr::platform::ThreadWorkerAdapter executor(4);
        auto world = checked(gc::GalacticSession::create(setup));
        std::vector<ScoringNotice> heard;
        world.set_scoring_notice_handler([&heard](const ScoringNotice& notice) { heard.push_back(notice); });
        std::vector<std::pair<eawr::sim::EntityId, gc::TypeId>> told;
        world.set_loss_story_handler([&](const gc::GalacticSession::LossStoryNotice& lost) {
            expect(lost.owner == 1 && lost.planet == 1 && lost.original_type == (lost.actor == 33 ? 1U : lost.actor == 30 ? 3U : 2U),
                "the notice names the lost object and its planet");
            told.emplace_back(lost.actor, lost.type);
            return eawr::core::Result<void>::success();
        });
        gc::ControlBattleReturn returned; returned.planet = c.planet; returned.invader = c.invader;
        returned.defender = c.defender; returned.winner = result.winner; returned.land = true; returned.destroyed = {30, 31};
        if (automatic) {
            campaign::AutoResolveRoster roster; roster.planet.id = 1; roster.planet.landed = {30, 31, 32};
            roster.orbit_fleets = {10, 12};
            for (const auto& fleet : setup.fleets) roster.fleets.push_back({fleet, {}, true, false});
            for (const auto& force : c.forces) {
                campaign::AutoResolveObject row; row.id = force.id; row.owner = force.owner;
                row.original_type = row.current_type = "ModTransport"; row.kind = campaign::AutoResolveObjectKind::transport;
                roster.objects.push_back(row);
            }
            campaign::AutoResolveObject aboard; aboard.id = 33; aboard.owner = 1;
            aboard.original_type = aboard.current_type = "ModHero";
            roster.objects.push_back(aboard);
            campaign::AutoResolveRoundOutcome outcome; outcome.winner = 2;
            campaign::AutoResolveAllocation death; death.owner = 1; death.killed = true; death.final_blow_player = 2;
            for (const eawr::sim::EntityId id : {eawr::sim::EntityId{30}, eawr::sim::EntityId{31}}) { death.id = id; outcome.allocations.push_back(death); }
            campaign::AutoResolveOutcomeInputs inputs; inputs.planet_type = "ModWorld";
            inputs.lethal_closure = [](const auto& loss) {
                std::vector<eawr::sim::EntityId> dead{loss.id};
                if (loss.id == 30) dead.push_back(33);
                return eawr::core::Result<std::vector<eawr::sim::EntityId>>::success(std::move(dead));
            };
            inputs.post_delivery_record = [](const auto&) { return eawr::core::Result<std::vector<campaign::AutoResolveRecordEntry>>::success({}); };
            const auto plan = checked(campaign::plan_auto_resolve_outcome(c, roster, outcome, inputs));
            campaign::AutoResolveOutcomeServices services;
            services.control = [&](auto& galaxy_session, const auto&) { return galaxy_session.apply_control_battle(returned); };
            okay(campaign::apply_auto_resolve_outcome(world, plan, services));
        } else {
            const auto plan = checked(campaign::plan_tactical_return(c, result, *world.snapshot()));
            okay(world.apply_control_battle(returned));
            campaign::TacticalReturnState state;
            okay(campaign::apply_tactical_return(world, c, plan, state, executor));
        }
        expect(told == std::vector<std::pair<eawr::sim::EntityId, gc::TypeId>>{{30, 2}, {31, 2}, {33, 1}},
            std::string("both landed forces and the hero aboard reach the story, ") + (automatic ? "auto-resolved" : "played"));
        expect(deaths_told(heard) == std::vector<ScoredDeath>{{30, 3, 2}, {31, 2, 2}},
            std::string("#12096: a landed company is one scored death, the company's, ") + (automatic ? "auto-resolved" : "played"));
    }
}
void selected_recording() {
    const auto setup = galaxy(); auto c = conflict(setup); auto unresolved = c; unresolved.tactical.units.clear();
    auto game = checked(campaign::GameSession::create(setup));
    game.set_conflict_service([](const auto&, const auto&, auto) { return eawr::core::Result<std::optional<campaign::RecordedAdmission>>::success({}); }, resolve_content, {}, eawr::campaign::ScriptRequirement::none);
    unsigned resolutions{};
    game.set_entry_resolver([&](const auto&, const auto&, auto) { ++resolutions; return eawr::core::Result<campaign::ResolvedConflictEntry>::success({c, content(c)}); });
    okay(game.queue_conflict(unresolved, {campaign::ConflictRoute::pending_tactical}));
    eawr::sim::InlineExecutor executor; std::vector<std::string> hashes;
    hashes.push_back(checked(game.step(executor)).state_hash.get());
    hashes.push_back(checked(game.step(executor)).state_hash.get());
    okay(game.submit({{game.completed_tick(), {1}, 1}, gc::BattleChoice{c.id, true}}));
    hashes.push_back(checked(game.step(executor)).state_hash.get());
    expect(game.battle() && resolutions == 1, "selected battle resolves placement once");
    const auto child_frame = game.battle()->completed_tick();
    okay(game.submit({{game.completed_tick(), {1}, 2}, gc::SaveRequest{0}}));
    hashes.push_back(checked(game.step(executor)).state_hash.get());
    expect(game.battle()->completed_tick() == child_frame, "recorded save-only barrier preserves child frame");
    auto replay = checked(campaign::GameSession::from_recording(game.recording(), [&](const auto& record) {
        expect(!record.tactical.units.empty(), "recording reuses the selected resolved record");
        return eawr::core::Result<tactical::TacticalContent>::success(content(record));
    }, {}, eawr::campaign::ScriptRequirement::none));
    std::vector<std::string> again;
    while (replay.completed_tick() < game.completed_tick()) again.push_back(checked(replay.step(executor)).state_hash.get());
    expect(again == hashes, "admission/choice/save barrier parent replay hashes agree");
}
// #9636: a force frozen at admission that left the galaxy while the battle prompt was open (a script despawn, a sale) is
// dropped before the battle is built, so Begin enters the battle with the rest; identical on 1/2/4/8 workers.
void vanished_force_begin() {
    const auto admitted = galaxy(); auto c = conflict(admitted);
    auto setup = admitted;
    std::erase_if(setup.fleets[0].members, [](const auto& member) { return member.id == 25; });
    auto unresolved = c; unresolved.tactical.units.clear();
    auto kept = c;
    std::erase_if(kept.forces, [](const auto& force) { return force.id == 25; });
    std::erase_if(kept.tactical.units, [](const auto& unit) { return unit.entity_id == 25; });
    std::optional<std::vector<std::string>> reference; std::optional<std::string> final_hash;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = checked(campaign::GameSession::create(setup));
        game.set_conflict_service([](const auto&, const auto&, auto) { return eawr::core::Result<std::optional<campaign::RecordedAdmission>>::success({}); }, resolve_content, {}, eawr::campaign::ScriptRequirement::none);
        std::vector<eawr::sim::EntityId> offered;
        game.set_entry_resolver([&](const auto& record, const auto&, auto) {
            for (const auto& force : record.forces) offered.push_back(force.id);
            return eawr::core::Result<campaign::ResolvedConflictEntry>::success({kept, content(kept)});
        });
        okay(game.queue_conflict(unresolved, {campaign::ConflictRoute::pending_tactical}));
        std::vector<std::string> hashes;
        hashes.push_back(checked(game.step(executor)).state_hash.get());
        hashes.push_back(checked(game.step(executor)).state_hash.get());
        okay(game.submit({{game.completed_tick(), {1}, 1}, gc::BattleChoice{c.id, true}}));
        hashes.push_back(checked(game.step(executor)).state_hash.get());
        expect(game.battle() != nullptr, "Begin enters the battle although an admitted force left the galaxy");
        expect(offered.size() == c.forces.size() - 1 && std::find(offered.begin(), offered.end(), 25) == offered.end(),
            "the entry builder is offered the admitted forces without the one that left the galaxy");
        if (!reference) { reference = hashes; final_hash = game.state_sha256(); }
        else expect(*reference == hashes && *final_hash == game.state_sha256(), "vanished-force Begin equal on 1/2/4/8 workers");
    }
}
// #9636 follow-up (WAR-18): a battle needs two sides that each field a combatant. When Begin finds that one side has none left in
// the live set, initiation fails and the conflict returns to
// arbitration over the live set: the admission service runs again for the layer, fed the invader's live fleet at the planet. A
// replacement or arriving force keeps the conflict alive with its live record; nothing hostile left ends it without a result.
// No outcome is ever decided here, and a fleet that only moved away is absent, not despawned. Equal on 1/2/4/8 workers.
struct SideCase { campaign::ConflictRecord conflict; gc::GalacticSetup setup; };
SideCase full_side_case(const bool land) {
    SideCase out;
    if (!land) {
        const auto admitted = galaxy(); out.conflict = conflict(admitted); out.setup = admitted;
        return out;
    }
    auto setup = galaxy();
    setup.fleets = {{10, 1, 1, {{20, 1}}}, {12, 2, 1, {{40, 1}}}};
    setup.fleet_control->types[1] = {2, true, true, false};
    setup.players.push_back({3, 3, 0});
    setup.movement->players.push_back({3, f(1), f(1), false});
    for (const auto& planet : setup.planets) setup.movement->access.push_back({3, planet.id, true, false});
    setup.movement->contents = {{30, {}}, {31, {}}}; // every landed unit has its own (empty) contents row
    setup.movement->types[1].hyperspace_speed = f(2);
    setup.movement->types[1].hyperspace_eligible = true;
    setup.movement->types[1].squadron = false;
    setup.movement->types[1].transport = true;
    setup.control.emplace(); auto& control = *setup.control;
    control.change_seconds = f(7); control.max_ground_forces = 10;
    control.players = {{1, false, true, 1}, {2, false, true, 2}, {3, true, false, 3}};
    for (const auto& a : control.players) for (const auto& b : control.players)
        control.relations.push_back({a.player, b.player, a.player == b.player});
    control.types = {{1, 0, false, false}, {2, 0, false, true}};
    for (const auto& planet : setup.planets) {
        gc::ControlPlanet row; row.planet = planet.id; row.type = 100 + planet.id; row.surface_accessible = true;
        row.ground_base = {planet.owner, 1}; control.planets.push_back(row);
    }
    control.routes = {{4, f(1)}};
    control.planets[0].landed = {{30, 2, 1}, {31, 2, 2}};
    out.conflict = conflict(setup);
    out.conflict.layer = campaign::BattleLayer::land; out.conflict.station = 0; out.conflict.station_level = 0;
    out.conflict.forces = {{30, 2, 1, 1}, {31, 2, 2, 1}};
    out.conflict.tactical.units.clear();
    out.setup = std::move(setup);
    return out;
}
// #12524: admission sees only the fleet that still owns the landing at the end of the tick.
void same_tick_landing() {
    auto [base, setup] = full_side_case(true);
    setup.fleets = {{10, 1, 1, {{20, 1}, {21, 1}}}, {11, 1, 1, {{22, 1}}}};
    setup.fleet_control->types[0].transport = true;
    setup.movement->contents.clear();
    setup.control->types[0].ground_capable = true;
    setup.control->planets[0].landed.clear();
    const gc::CommandPayload land = gc::LandFleet{10, 1}, drop = gc::LandUnits{1, {20}};
    for (const auto& orders : {std::array<gc::CommandPayload, 2>{land, gc::MoveFleet{10, {1, 2}, {}}},
            std::array<gc::CommandPayload, 2>{land, gc::MergeFleets{10, 11}}, std::array{drop, drop}}) {
        const bool repeat = std::holds_alternative<gc::LandUnits>(orders[0]);
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            eawr::platform::ThreadWorkerAdapter pool(workers);
            const auto run = [&](campaign::GameSession& game) {
                unsigned calls{};
                campaign::GameSession::ConflictLayerServices layer;
                layer.script_requirement = campaign::ScriptRequirement::none;
                layer.content = [](const auto& record) {
                    auto binding = content(record); binding.retreat.reset();
                    return eawr::core::Result<tactical::TacticalContent>::success(std::move(binding));
                };
                layer.admission = [&](const auto& snapshot, const auto& event, auto first_free) {
                    ++calls;
                    using Result = eawr::core::Result<std::optional<campaign::RecordedAdmission>>;
                    const auto gathered = campaign::collect_conflict_presence(snapshot, event,
                        [](const gc::FleetMember& member, gc::PlayerId owner, eawr::sim::EntityId parent) {
                            campaign::AdmissionForce row; row.force = {member.id, member.type, owner, parent};
                            row.transport = row.ground_capable = true;
                            return eawr::core::Result<campaign::AdmissionForce>::success(row);
                        }, [](const auto&) { return eawr::core::Result<campaign::OuterFleetFacts>::success({}); });
                    if (!gathered) {
                        expect(false, gathered.error().message);
                        return Result::success({});
                    }
                    const auto& presence = gathered.value();
                    expect(campaign::admits_land_conflict(presence) && presence.invading.size() == 1
                        && presence.invading.front().force.id == 20, "only the selected transport invades");
                    // The ground base supplies one battle-only defender.
                    auto record = base; record.id = first_free; record.tactical.first_free_entity_id = first_free + 2;
                    record.forces = {presence.invading.at(0).force,
                        {first_free + 1, 1, record.defender, 0, campaign::ForceRole::escort, true}};
                    for (const auto& force : record.forces) {
                        tactical::UnitState unit; unit.entity_id = force.id; unit.type_id = force.type; unit.owner = force.owner;
                        record.tactical.units.push_back(unit);
                    }
                    return Result::success(campaign::RecordedAdmission{0, std::move(record), {campaign::ConflictRoute::tactical}});
                };
                okay(game.install_conflict_layer(campaign::BattleLayer::land, std::move(layer)));
                std::vector<std::string> hashes{checked(game.step(pool)).state_hash.get()};
                const auto events = game.galaxy().snapshot()->events();
                expect(std::count_if(events.begin(), events.end(), [](const auto& event) {
                    return event.kind == gc::GalacticEventKind::command_executed;
                }) == 2, "both orders execute in the same tick");
                hashes.push_back(checked(game.step(pool)).state_hash.get());
                expect(calls == (repeat ? 1U : 0U) && bool(game.pending_conflict()) == repeat,
                    "only the second drop queues a battle, exactly once");
                // An unprompted tactical battle starts on the step after the conflict pause.
                hashes.push_back(checked(game.step(pool)).state_hash.get());
                const auto battle = game.battle_record();
                expect(bool(battle) == repeat, "only the repeated drop starts a battle");
                if (battle) expect(battle->setup.units.size() == 2 && battle->setup.units.front().entity_id == 20,
                    "the dropped transport enters the battle with the surface defender");
                return hashes;
            };
            auto game = checked(campaign::GameSession::create(setup));
            okay(game.submit({{0, {1}, 1}, orders[0]}));
            okay(game.submit({{0, {1}, 2}, orders[1]}));
            const auto hashes = run(game);
            auto replay = checked(campaign::GameSession::from_replay(checked(gc::parse_replay(checked(gc::write_replay(game.record()))))));
            expect(run(replay) == hashes, "same-tick landing replay matches each live tick");
            if (workers == 1) reference = hashes;
            else expect(hashes == reference, "same-tick landings agree on 1/2/4/8 workers");
        }
    }
}
struct SideRun {
    std::size_t entered{}, settled{}, admission_calls{};
    gc::GalacticEventKind event_kind{}; eawr::sim::EntityId event_subject{}, first_free{};
    bool battle{}, pending{}; std::vector<eawr::sim::EntityId> pending_forces;
    // #9636 follow-up round 3: the forces Begin offers to the entry builder (what it stages) and the live forces Auto fights.
    std::vector<eawr::sim::EntityId> staged_forces, auto_participants;
    std::vector<std::string> hashes; std::string final_hash;
    std::map<eawr::sim::EntityId, eawr::sim::EntityId> orbits; // fleet -> orbit after Begin
    bool operator==(const SideRun& other) const {
        return entered == other.entered && settled == other.settled && admission_calls == other.admission_calls
            && pending == other.pending && pending_forces == other.pending_forces && hashes == other.hashes && final_hash == other.final_hash
            && staged_forces == other.staged_forces && auto_participants == other.auto_participants;
    }
};
// A contents row of an object that left the galaxy leaves with it (an orphaned row is refused).
void drop_orphan_contents(gc::GalacticSetup& setup) {
    std::set<eawr::sim::EntityId> present;
    for (const auto& fleet : setup.fleets) for (const auto& member : fleet.members) present.insert(member.id);
    if (setup.control) for (const auto& planet : setup.control->planets) for (const auto& unit : planet.landed) present.insert(unit.id);
    if (setup.movement) std::erase_if(setup.movement->contents, [&](const auto& row) { return !present.contains(row.container); });
}
// The live set a battle at the conflict planet is fought with, ascending: the two sides' orbit fleet members (space) or landed
// units (land). This is what the resolver's gather finds and what Begin must stage.
std::vector<campaign::ConflictForce> live_forces(const campaign::ConflictRecord& conflict, const gc::GalacticSnapshot& snapshot, const bool land) {
    std::vector<campaign::ConflictForce> out;
    const auto party = [&](const auto owner) { return owner == conflict.invader || owner == conflict.defender; };
    if (land) {
        if (const auto* control = snapshot.control()) for (const auto& surface : control->planets) if (surface.planet == conflict.planet)
            for (const auto& unit : surface.landed) if (party(unit.owner)) out.push_back({unit.id, unit.type, unit.owner, conflict.planet});
    } else {
        for (const auto& fleet : snapshot.fleets()) if (fleet.orbit == conflict.planet && party(fleet.owner))
            for (const auto& member : fleet.members) out.push_back({member.id, member.type, fleet.owner, fleet.id});
    }
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    return out;
}
std::vector<eawr::sim::EntityId> live_participants(const campaign::ConflictRecord& conflict, const gc::GalacticSnapshot& snapshot, const bool land) {
    std::vector<eawr::sim::EntityId> out;
    for (const auto& force : live_forces(conflict, snapshot, land)) out.push_back(force.id);
    return out;
}
SideRun run_side(const gc::GalacticSetup& setup, const campaign::ConflictRecord& admitted, const bool land,
    const std::optional<campaign::ConflictRecord>& rearbitrated, const std::size_t workers,
    const bool fight = true) {
    SideRun out; eawr::platform::ThreadWorkerAdapter executor(workers);
    auto game = checked(campaign::GameSession::create(setup));
    const auto content_service = [&](const auto& record) { ++out.entered; return resolve_content(record); };
    // The entry builder is the seam Begin stages through: the forces it is offered are the forces the battle is built from.
    const auto entry_service = [&](const campaign::ConflictRecord& record, const auto&, auto) {
        ++out.entered;
        out.staged_forces.clear();
        for (const auto& force : record.forces) out.staged_forces.push_back(force.id);
        return eawr::core::Result<campaign::ResolvedConflictEntry>::success({record, content(record)});
    };
    const auto admission = [&](const auto&, const auto& event, auto first_free) {
        ++out.admission_calls; out.event_kind = event.kind; out.event_subject = event.subject; out.first_free = first_free;
        std::optional<campaign::RecordedAdmission> candidate;
        if (rearbitrated) {
            auto record = *rearbitrated; record.id = first_free;
            candidate = campaign::RecordedAdmission{0, std::move(record), {campaign::ConflictRoute::pending_tactical}};
        }
        return eawr::core::Result<std::optional<campaign::RecordedAdmission>>::success(std::move(candidate));
    };
    if (land) {
        campaign::GameSession::ConflictLayerServices layer;
        layer.script_requirement = campaign::ScriptRequirement::none; layer.content = content_service; layer.admission = admission;
        layer.entry = entry_service;
        okay(game.install_conflict_layer(campaign::BattleLayer::land, std::move(layer)));
    } else {
        game.set_conflict_service(admission, content_service, {}, eawr::campaign::ScriptRequirement::none);
        game.set_entry_resolver(entry_service);
    }
    const auto contested = [land](const auto& conflict, const auto& snapshot) {
        const auto side_present = [&](const auto side) {
            if (land) {
                const auto* control = snapshot.control();
                if (!control) return false;
                for (const auto& surface : control->planets) if (surface.planet == conflict.planet)
                    for (const auto& unit : surface.landed) if (unit.owner == side) return true;
                return false;
            }
            for (const auto& fleet : snapshot.fleets())
                if (fleet.orbit == conflict.planet && fleet.owner == side && !fleet.members.empty()) return true;
            return false;
        };
        return side_present(conflict.invader) && side_present(conflict.defender);
    };
    game.set_conflict_viability([&](const auto& conflict, const auto& snapshot, const auto&) {
        campaign::GameSession::ConflictLiveCheck check;
        check.contested = contested(conflict, snapshot);
        if (check.contested) check.forces = live_forces(conflict, snapshot, land); // the same live set Auto fights
        return eawr::core::Result<campaign::GameSession::ConflictLiveCheck>::success(std::move(check));
    });
    game.set_auto_resolver([&](const auto& conflict, const auto& snapshot, const auto&, const auto&) {
        if (contested(conflict, snapshot)) { ++out.settled; out.auto_participants = live_participants(conflict, snapshot, land); }
        return eawr::core::Result<std::optional<campaign::AutoResolveOutcomeApplication>>::success({});
    });
    auto record = admitted; record.tactical.units.clear();
    okay(game.queue_conflict(record, {campaign::ConflictRoute::pending_tactical}));
    out.hashes.push_back(checked(game.step(executor)).state_hash.get());
    out.hashes.push_back(checked(game.step(executor)).state_hash.get());
    okay(game.submit({{game.completed_tick(), {1}, 1}, gc::BattleChoice{admitted.id, fight}}));
    out.hashes.push_back(checked(game.step(executor)).state_hash.get());
    out.battle = game.battle() != nullptr;
    if (const auto* pending = game.pending_conflict()) {
        out.pending = true;
        for (const auto& force : pending->forces) out.pending_forces.push_back(force.id);
    }
    for (const auto& fleet : game.galaxy().snapshot()->fleets()) out.orbits.emplace(fleet.id, fleet.orbit);
    out.final_hash = game.state_sha256();
    return out;
}
void expect_equal_on_workers(const SideCase& base, const bool land, const std::optional<campaign::ConflictRecord>& rearbitrated,
    const std::function<void(const SideRun&)>& check, const char* label) {
    std::optional<SideRun> reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto run = run_side(base.setup, base.conflict, land, rearbitrated, workers);
        check(run);
        if (!reference) reference = std::move(run);
        else expect(*reference == run, label);
    }
}
void vanished_side_begin() {
    for (const bool land : {false, true}) {
        const auto full = full_side_case(land);
        const auto invader_fleet = 10U;
        const auto in_land = [&](const char* what) { return std::string(what) + (land ? " (land)" : " (space)"); };
        // (1) the defender's whole side left the galaxy: no replacement. Arbitration runs again over the live set, finds no two
        // hostile sides and ends the conflict. The resolver never starts, no battle is built and no outcome is applied.
        {
            SideCase gone = full;
            if (land) std::erase_if(gone.setup.control->planets[0].landed, [](const auto& unit) { return unit.owner == 2; });
            else std::erase_if(gone.setup.fleets, [](const auto& fleet) { return fleet.id == 12; });
            drop_orphan_contents(gone.setup);
            expect_equal_on_workers(gone, land, std::nullopt, [&](const SideRun& run) {
                expect(!run.battle && run.entered == 0, in_land("Begin never builds a battle when a whole side is gone"));
                expect(run.settled == 0, in_land("the resolver is not started: a failed initiation decides no outcome (WAR-18)"));
                expect(run.admission_calls == 1 && run.first_free == full.conflict.id && run.event_subject == invader_fleet
                    && run.event_kind == (land ? gc::GalacticEventKind::land_conflict_requested : gc::GalacticEventKind::movement_conflict),
                    in_land("the conflict returns to arbitration: the layer's admission runs again over the live invader fleet"));
                expect(!run.pending, in_land("arbitration finds no two hostile sides and the conflict ends"));
                expect(run.orbits.contains(invader_fleet), in_land("the remaining side is untouched"));
            }, "side-gone Begin (no replacement) equal on 1/2/4/8 workers");
        }
        // (2) both sides gone: nothing to arbitrate over, the conflict ends (no invader fleet to stand in for the arrival).
        {
            SideCase gone = full;
            if (land) {
                std::erase_if(gone.setup.control->planets[0].landed, [](const auto&) { return true; });
                std::erase_if(gone.setup.fleets, [](const auto& fleet) { return fleet.id == 10; });
            } else std::erase_if(gone.setup.fleets, [](const auto& fleet) { return fleet.id == 10 || fleet.id == 12; });
            drop_orphan_contents(gone.setup);
            expect_equal_on_workers(gone, land, std::nullopt, [&](const SideRun& run) {
                expect(!run.battle && run.entered == 0 && run.settled == 0 && run.admission_calls == 0 && !run.pending,
                    in_land("both sides gone: the conflict ends without a battle, an outcome or an admission run"));
            }, "both-sides-gone Begin equal on 1/2/4/8 workers");
        }
        // (3) A replacement keeps the defender alive in the live resolver gather. Both choices must proceed.
        {
            SideCase replaced = full;
            if (land) {
                std::erase_if(replaced.setup.control->planets[0].landed, [](const auto& unit) { return unit.owner == 2; });
                replaced.setup.control->planets[0].landed.push_back({32, 2, 2});
                replaced.setup.movement->contents.push_back({32, {}});
            } else {
                std::erase_if(replaced.setup.fleets, [](const auto& fleet) { return fleet.id == 12; });
                replaced.setup.fleets.push_back({13, 2, 1, {{39, 1}}});
            }
            drop_orphan_contents(replaced.setup);
            std::optional<SideRun> begin_reference, auto_reference;
            for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
                auto begin = run_side(replaced.setup, replaced.conflict, land, std::nullopt, workers, true);
                auto automatic = run_side(replaced.setup, replaced.conflict, land, std::nullopt, workers, false);
                // This fixture has no tactical units, so observe the entry builder rather than child lifetime.
                expect(begin.entered == 1 && begin.admission_calls == 0,
                    in_land("Begin accepts the live replacement"));
                expect(automatic.settled == 1 && automatic.admission_calls == 0,
                    in_land("Auto accepts the same live replacement"));
                // The battle Begin builds fights the same live set Auto does: the replacement is staged, the departed force is not.
                const eawr::sim::EntityId replacement = land ? 32 : 39, departed = land ? 31 : 40;
                const auto staged = [&](const eawr::sim::EntityId id) {
                    return std::find(begin.staged_forces.begin(), begin.staged_forces.end(), id) != begin.staged_forces.end();
                };
                expect(staged(replacement), in_land("Begin stages the live replacement force in the battle roster"));
                expect(!staged(departed), in_land("Begin does not stage the force that left"));
                const auto fought = [&](const eawr::sim::EntityId id) {
                    return std::find(automatic.auto_participants.begin(), automatic.auto_participants.end(), id) != automatic.auto_participants.end();
                };
                expect(fought(replacement) && !fought(departed), in_land("Auto fights the live replacement force"));
                // Begin == Auto: every force Auto fights is staged, and nothing is staged that Auto would not fight (the station and
                // the cargo a carrier holds are not fleet members of their own).
                expect(std::all_of(automatic.auto_participants.begin(), automatic.auto_participants.end(), staged),
                    in_land("Begin stages every force Auto fights"));
                expect(std::all_of(begin.staged_forces.begin(), begin.staged_forces.end(), [&](const eawr::sim::EntityId id) {
                    return fought(id) || (!land && id == replaced.conflict.station) || (!land && id == 23);
                }), in_land("Begin stages no force Auto would not fight"));
                if (!begin_reference) { begin_reference = begin; auto_reference = automatic; }
                else {
                    expect(*begin_reference == begin, "replacement Begin equal on 1/2/4/8 workers");
                    expect(*auto_reference == automatic, "replacement Auto equal on 1/2/4/8 workers");
                }
            }
        }
        // (4) the admitted defender fleet is alive but moved out of orbit during the prompt: absent from this conflict, not
        // despawned. It stays in the galaxy where it went.
        if (!land) {
            SideCase away = full;
            for (auto& fleet : away.setup.fleets) if (fleet.id == 12) fleet.orbit = 2;
            expect_equal_on_workers(away, false, std::nullopt, [&](const SideRun& run) {
                expect(!run.battle && run.entered == 0 && run.settled == 0 && !run.pending,
                    "a defender fleet that moved away leaves no side to fight: the conflict ends (space)");
                const auto fleet = run.orbits.find(12);
                expect(fleet != run.orbits.end() && fleet->second == 2, "the fleet that moved away is still alive where it went, not despawned (space)");
            }, "moved-away Begin equal on 1/2/4/8 workers");
        }
    }
}
void squadron_return(const campaign::StockTacticalReturnServices* stock = nullptr,
    const gc::TypeId squadron_type = 3, const gc::TypeId ship_type = 1) {
    auto setup = galaxy();
    setup.fleets = {{10, 1, 1, {{20, ship_type}, {21, squadron_type}}}, {12, 2, 1, {{40, ship_type}}}};
    setup.fleet_control->types = {{ship_type, false, true, false}, {squadron_type, false, true, false}, {4, false, true, false}};
    std::sort(setup.fleet_control->types.begin(), setup.fleet_control->types.end(), [](const auto& a, const auto& b) { return a.type < b.type; });
    setup.movement->types = {{ship_type, f(2), f(100), 0, true, false, false, false},
        {squadron_type, f(2), f(10), 0, true, true, false, false}, {4, f(2), {}, 0, true, false, false, false}};
    std::sort(setup.movement->types.begin(), setup.movement->types.end(), [](const auto& a, const auto& b) { return a.type < b.type; });
    setup.movement->contents = {{21, {{50, 4}, {51, 4}}}};
    campaign::ConflictRecord c; c.id = checked(gc::GalacticSession::create(setup)).next_entity_id();
    c.planet = 1; c.invader = 1; c.defender = 2; c.seats = {{{1}, 1}, {{2}, 2}};
    c.forces = {{20, ship_type, 1, 10}, {21, squadron_type, 1, 10}, {40, ship_type, 2, 12}};
    c.forces[0].tactical_type = c.forces[2].tactical_type = 1; c.forces[1].tactical_type = 3;
    c.tactical.players = {{1, 1, 1, 1}, {2, 2, 2, 1}};
    c.tactical.first_free_entity_id = 103;
    c.tactical.cinematic_seats = {{1, false}, {2, false}};
    for (const auto& [id, type, owner] : {std::tuple{20ULL, 1ULL, 1U}, {21ULL, 3ULL, 1U},
        {40ULL, 1ULL, 2U}, {50ULL, 4ULL, 1U}, {51ULL, 4ULL, 1U},
        {100ULL, 3ULL, 1U}, {101ULL, 4ULL, 1U}, {102ULL, 4ULL, 1U}}) {
        tactical::UnitState unit; unit.entity_id = id; unit.type_id = type; unit.owner = owner;
        c.tactical.units.push_back(unit);
    }
    c.tactical.squadrons = {{21, {50, 51}}, {100, {101, 102}}};
    auto binding = content(c); binding.retreat->prevention.clear();
    binding.retreat->actors.push_back({21, 1, true, true, true, true});
    binding.retreat->actors.back().persistent = true;
    tactical::CraftProfile craft; craft.type_id = 4; craft.max_speed = f(10); craft.min_speed = f(1);
    craft.rate_of_turn = craft.lift = craft.thrust = craft.roll_rate = f(1);
    binding.motion.squadrons.craft = {craft};
    tactical::SquadronProfile team; team.type_id = 3; team.members = {4, 4}; team.offsets = {{}, {}};
    binding.motion.squadrons.squadrons = {team};
    std::erase_if(binding.durability.profiles, [](const auto& p) { return p.type_id == 3; });
    tactical::DurabilityProfile health; health.type_id = 4; health.max_hull = f(100); binding.durability.profiles.push_back(health);
    if (stock) {
        okay(stock->bind(c, binding));
        const auto actor = std::find_if(binding.retreat->actors.begin(), binding.retreat->actors.end(), [](const auto& a) { return a.id == 21; });
        expect(actor != binding.retreat->actors.end() && actor->hyperspace,
            "WR-85 installed X-wing metadata reaches the live retreat binder");
    }
    binding.retreat->rules.lockout_frames = 0;
    for (auto& player : binding.retreat->rules.players) player.countdown_frames = 2;
    binding.retreat->attrition_factor = {};
    std::vector<std::string> reference;
    for (const auto count : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter executor(count);
        auto trapped_binding = binding;
        for (auto& actor : trapped_binding.retreat->actors) if (actor.id == 21) actor.hyperspace = false;
        auto trapped = checked(tactical::TacticalSession::create(c.tactical, trapped_binding));
        okay(trapped.submit({{0, 1, 1}, {}, tactical::RetreatPayload{tactical::RetreatAction::start}}));
        while (!trapped.outcome() && trapped.completed_tick() < 10) checked(trapped.step(executor));
        const auto trapped_live = trapped.units();
        expect(std::none_of(trapped_live.begin(), trapped_live.end(), [](const auto& u) {
            return u.entity_id == 21 || u.entity_id == 50 || u.entity_id == 51;
        }) && std::any_of(trapped_live.begin(), trapped_live.end(), [](const auto& u) { return u.entity_id == 20; }),
            "a nonescaping squadron loses its craft while the same fleet's eligible frigate escapes");
        auto session = checked(tactical::TacticalSession::create(c.tactical, binding));
        okay(session.submit({{0, 1, 1}, {}, tactical::RetreatPayload{tactical::RetreatAction::start}}));
        while (!session.outcome() && session.completed_tick() < 10) checked(session.step(executor));
        const auto live = session.units();
        expect(session.retreat_state().phase == tactical::RetreatPhase::escaped
            && std::count_if(live.begin(), live.end(), [](const auto& u) { return u.entity_id == 50 || u.entity_id == 51; }) == 2,
            "WR-85 completion preserves every live craft of an escaped bought squadron");
        expect(std::none_of(live.begin(), live.end(), [](const auto& u) { return u.entity_id >= 100; }),
            "temporary carrier fighters do not become persistent retreat survivors");
        auto game = checked(campaign::GameSession::create(setup)); okay(game.stage_battle(c, binding, eawr::campaign::ScriptRequirement::none));
        checked(game.step(executor));
        okay(game.submit({{game.completed_tick(), {1}, 1}, envelope(c, {{0, 1, 1}, {}, tactical::RetreatPayload{tactical::RetreatAction::start}})}));
        std::optional<campaign::BattleResult> returned;
        std::vector<std::string> hashes;
        for (unsigned step = 0; game.mode() == campaign::SessionMode::battle && step < 10; ++step) {
            const auto tick = checked(game.step(executor)); hashes.push_back(tick.state_hash.get());
            if (tick.result) returned = tick.result;
        }
        expect(returned && returned->forces[1].id == 21 && returned->forces[1].disposition == campaign::ForceDisposition::retreated,
            "bought squadron retains its galactic identity through tactical return");
        for (unsigned step = 0; step < 400; ++step) {
            const auto snap = game.galaxy().snapshot();
            const auto fleet = std::find_if(snap->fleets().begin(), snap->fleets().end(), [](const auto& row) { return row.id == 10; });
            if (fleet == snap->fleets().end() || !fleet->motion.transit) break;
            checked(game.step(executor));
        }
        const auto snap = game.galaxy().snapshot();
        const auto fleet = std::find_if(snap->fleets().begin(), snap->fleets().end(), [](const auto& row) { return row.id == 10; });
        expect(fleet != snap->fleets().end() && fleet->orbit == 2 && !fleet->motion.transit
            && std::any_of(fleet->members.begin(), fleet->members.end(), [](const auto& m) { return m.id == 21; }),
            "frigate and bought squadron arrive together with the original squadron id");
        const auto contents = std::find_if(snap->movement()->contents.begin(), snap->movement()->contents.end(), [](const auto& row) { return row.container == 21; });
        expect(contents != snap->movement()->contents.end() && contents->children == setup.movement->contents.front().children,
            "retreat preserves the bought squadron craft roster");
        if (reference.empty()) reference = hashes; else expect(hashes == reference, "squadron retreat is equal on 1/2/4/8 workers");
    }
}
void deployed_reserve() {
    auto c = conflict(galaxy()); c.tactical.first_free_entity_id = 51;
    c.tactical.campaign.emplace();
    auto& campaign_setup = *c.tactical.campaign;
    campaign_setup.players = {{1, {}, 20}, {2, {}, 20}};
    for (auto& player : campaign_setup.players) player.credit_cap = f(100);
    tactical::CarriedObject passenger; passenger.entity_id = 50; passenger.type_id = 3;
    passenger.parent = 22; passenger.named_hero = true;
    campaign_setup.reserves = {{22, 1, 1, false, 0, {passenger}}};
    auto binding = content(c); binding.economy.campaign = true;
    binding.economy.players = campaign_setup.players;
    binding.economy.campaign_population = {{1, 1}, {3, 0}};
    binding.retreat->prevention.clear(); binding.retreat->attrition_factor = f(1);
    tactical::RetreatActor actor{22, 1, true, true, true, true}; actor.persistent = true;
    binding.retreat->actors.push_back(actor);
    eawr::sim::InlineExecutor executor;
    auto controlled = galaxy(); controlled.seat_control.emplace();
    controlled.seat_control->teams = {{1, {1}, false}};
    controlled.seat_control->controllers = {{1, gc::FactionControl::human, gc::FactionControl::ai, {}, {}}, {2, gc::FactionControl::ai, gc::FactionControl::ai, {}, {}}};
    auto game = checked(campaign::GameSession::create(controlled)); okay(game.stage_battle(c, binding, eawr::campaign::ScriptRequirement::none));
    std::vector<std::string> parent_hashes{checked(game.step(executor)).state_hash.get()};
    expect(!game.submit({{game.completed_tick(), {1}, 1}, envelope(c, {{0, 1, 1}, {},
        tactical::ReinforcePayload{1, {f(-500), {}, {}}, 21}})}), "human campaign envelope refuses an unknown reserve token");
    okay(game.submit({{game.completed_tick(), {1}, 1}, envelope(c, {{0, 1, 1}, {},
        tactical::ReinforcePayload{1, {f(-500), {}, {}}, 22}})}));
    // Queue while the manifest/pool still authorize this token; the earlier order consumes it first.
    okay(game.submit({{game.completed_tick() + 1, {1}, 2}, envelope(c, {{0, 1, 1}, {},
        tactical::ReinforcePayload{1, {f(-500), {}, {}}, 22}})}));
    parent_hashes.push_back(checked(game.step(executor)).state_hash.get());
    const auto parent_deployed = game.battle()->units();
    expect(std::any_of(parent_deployed.begin(), parent_deployed.end(), [](const auto& unit) { return unit.entity_id == 22; }),
        "human campaign envelope admits and executes a trusted available reserve");
    const auto credits_after_deployment = game.battle()->ledgers().front().credits;
    const auto reserve_refused = checked(game.step(executor)); parent_hashes.push_back(reserve_refused.state_hash.get());
    expect(std::any_of(reserve_refused.diagnostics.begin(), reserve_refused.diagnostics.end(), [](const auto& diagnostic) {
        return diagnostic.message.find("human battle seat cannot issue engine-only orders") != std::string::npos;
    }), "queued human reserve order is rechecked against the consumed pool token at execution");
    const auto after_queued_order = game.battle()->units();
    expect(std::count_if(after_queued_order.begin(), after_queued_order.end(), [](const auto& unit) { return unit.entity_id == 22; }) == 1
        && game.battle()->ledgers().front().credits == credits_after_deployment,
        "refused queued reserve order neither duplicates the persistent actor nor spends credits");
    expect(!game.submit({{game.completed_tick(), {1}, 3}, envelope(c, {{0, 1, 1}, {},
        tactical::ReinforcePayload{1, {f(-500), {}, {}}, 22}})}), "human campaign envelope refuses a consumed reserve token");
    auto replayed = checked(campaign::GameSession::from_recording(game.recording(), [&](const auto&) {
        return eawr::core::Result<tactical::TacticalContent>::success(binding);
    }, {}, eawr::campaign::ScriptRequirement::none));
    for (const auto& hash : parent_hashes) expect(checked(replayed.step(executor)).state_hash.get() == hash,
        "trusted reserve admission reproduces from the parent recording");
    auto session = checked(tactical::TacticalSession::create(c.tactical, binding));
    okay(session.submit({{0, 1, 1}, {}, tactical::ReinforcePayload{1, {f(-500), {}, {}}, 22}}));
    checked(session.step(executor));
    const auto deployed = session.units();
    expect(std::any_of(deployed.begin(), deployed.end(), [](const auto& unit) { return unit.entity_id == 22; }),
        "campaign reserve deploys with its persistent root identity");
    okay(session.submit({{1, 1, 2}, {}, tactical::RetreatPayload{tactical::RetreatAction::start}}));
    checked(session.step(executor)); checked(session.step(executor)); checked(session.step(executor));
    expect(session.retreat_state().phase == tactical::RetreatPhase::escaping
        && std::find(session.retreat_state().actors.begin(), session.retreat_state().actors.end(), 22ULL) != session.retreat_state().actors.end(),
        "a reserve deployed after setup joins the retreat flight");
    okay(session.submit({{session.completed_tick(), 1, 3}, {}, tactical::RetreatCinematicPayload{false, 0}}));
    while (session.retreat_state().phase == tactical::RetreatPhase::escaping && session.completed_tick() < 500) checked(session.step(executor));
    expect(session.retreat_state().phase == tactical::RetreatPhase::escaped, "AI-compatible no-playback report completes on engine time");
    const auto survivors = session.units();
    expect(std::any_of(survivors.begin(), survivors.end(), [](const auto& unit) { return unit.entity_id == 22; }),
        "the deployed reserve escapes and its current named passenger protects it from attrition");
}
void land_return_keeps_orbit() {
    for (const bool automatic : {false, true}) for (const bool raid : {false, true})
        for (const bool no_survivors : {false, true}) {
        auto setup = galaxy();
        setup.fleets = {{10, 1, 1, {{20, 1}}}, {12, 2, 1, {{40, 1}}}};
        setup.fleet_control->types[1] = {2, true, true, false};
        setup.players.push_back({3, 3, 0});
        setup.movement->players.push_back({3, f(1), f(1), false});
        for (const auto& planet : setup.planets) setup.movement->access.push_back({3, planet.id, true, false});
        setup.movement->contents = {{30, {}}, {31, {}}, {32, {}}};
        setup.movement->types[1].hyperspace_speed = f(2);
        setup.movement->types[1].hyperspace_eligible = true;
        setup.movement->types[1].squadron = false;
        setup.movement->types[1].transport = true;
        setup.control.emplace(); auto& control = *setup.control;
        control.change_seconds = f(7); control.max_ground_forces = 10;
        control.players = {{1, false, true, 1}, {2, false, true, 2}, {3, true, false, 3}};
        for (const auto& a : control.players) for (const auto& b : control.players)
            control.relations.push_back({a.player, b.player, a.player == b.player});
        control.types = {{1, 0, false, false}, {2, 0, false, true}};
        for (const auto& planet : setup.planets) {
            gc::ControlPlanet row; row.planet = planet.id; row.type = 100 + planet.id; row.surface_accessible = true;
            row.ground_base = {planet.owner, 1}; control.planets.push_back(row);
        }
        control.routes = {{4, f(1)}};
        control.planets[0].landed = {{30, 2, 1}, {31, 2, 1}, {32, 2, 2}};
        campaign::ConflictRecord c; c.id = 90; c.planet = 1; c.invader = 1; c.defender = 2;
        c.layer = campaign::BattleLayer::land; c.raid = raid;
        c.forces = {{30, 2, 1, 1}, {31, 2, 1, 1}};
        campaign::BattleResult result; result.conflict = c.id; result.winner = 2; result.retreat_player = 1;
        result.forces = {{30, campaign::ForceDisposition::retreated}, {31, campaign::ForceDisposition::destroyed, 2}};
        if (raid) result.retreat_player.reset(); // WAR-57 also applies without a tactical escape flag.
        if (no_survivors) result.forces.front() = {30, campaign::ForceDisposition::destroyed, 2};
        campaign::AutoResolveRoster roster; roster.planet.id = 1; roster.planet.landed = {30, 31, 32};
        roster.orbit_fleets = {10, 12};
        for (const auto& fleet : setup.fleets) roster.fleets.push_back({fleet, {}, true, false});
        for (const auto& force : c.forces) {
            campaign::AutoResolveObject row; row.id = force.id; row.owner = force.owner;
            row.original_type = row.current_type = "ModTransport"; row.kind = campaign::AutoResolveObjectKind::transport;
            roster.objects.push_back(row);
        }
        campaign::AutoResolveRoundOutcome outcome; outcome.winner = 2; outcome.retreating_player = 1;
        if (raid) outcome.retreating_player = 0;
        campaign::AutoResolveAllocation death; death.id = 31; death.owner = 1; death.killed = true; death.final_blow_player = 2;
        outcome.allocations.push_back(death);
        if (no_survivors) { death.id = 30; outcome.allocations.push_back(death); }
        campaign::AutoResolveOutcomeInputs inputs; inputs.planet_type = "ModWorld";
        inputs.lethal_closure = [](const auto& loss) { return eawr::core::Result<std::vector<eawr::sim::EntityId>>::success({loss.id}); };
        inputs.post_delivery_record = [](const auto&) { return eawr::core::Result<std::vector<campaign::AutoResolveRecordEntry>>::success({}); };
        std::vector<std::string> reference;
        for (const auto count : eawr::platform::determinism_worker_counts()) {
            eawr::platform::ThreadWorkerAdapter executor(count);
            auto world = checked(gc::GalacticSession::create(setup));
            if (automatic) {
                const auto plan = checked(campaign::plan_auto_resolve_outcome(c, roster, outcome, inputs));
                expect(plan.retreat_fleets == (raid ? std::vector<gc::FleetId>{10} : std::vector<gc::FleetId>{}),
                    "WGM-201 auto-resolve includes orbit fleets only for WAR-57 raid loss");
                campaign::AutoResolveOutcomeServices services;
                services.control = [](auto& galaxy, const auto& a) {
                    gc::ControlBattleReturn returned; returned.planet = a.planet; returned.invader = a.invader;
                    returned.defender = a.defender; returned.winner = a.result.winner; returned.land = a.land; returned.destroyed = a.destroyed;
                    return galaxy.apply_control_battle(returned);
                };
                services.retreat = [](auto& galaxy, const auto& a) {
                    return galaxy.apply_retreat_return(*a.result.retreat_player, a.planet, 2, a.land, a.retreat_fleets, a.destroyed);
                };
                okay(campaign::apply_auto_resolve_outcome(world, plan, services));
            } else {
                const auto plan = checked(campaign::plan_tactical_return(c, result, *world.snapshot()));
                expect(plan.retreat_fleets == (raid ? std::vector<gc::FleetId>{10} : std::vector<gc::FleetId>{}),
                    "WGM-201 tactical land return includes orbit fleets only for raid loss");
                // The return API requires its caller's control result first,
                // as GameSession does before committing ordinary losses/retreat.
                gc::ControlBattleReturn controlled; controlled.planet = c.planet;
                controlled.invader = c.invader; controlled.defender = c.defender;
                controlled.winner = plan.result.winner; controlled.land = true; controlled.destroyed = plan.destroyed;
                okay(world.apply_control_battle(controlled));
                campaign::TacticalReturnState state;
                okay(campaign::apply_tactical_return(world, c, plan, state, executor));
            }
            const auto snapshot = world.snapshot();
            const auto orbit = std::find_if(snapshot->fleets().begin(), snapshot->fleets().end(), [](const auto& f) { return f.id == 10; });
            expect(orbit != snapshot->fleets().end() && (raid ? orbit->motion.transit.has_value() : orbit->orbit == 1 && !orbit->motion.transit),
                "ordinary land loss keeps the space fleet in orbit; raid loss leaves orbit");
            const auto surface = std::find_if(snapshot->fleets().begin(), snapshot->fleets().end(), [](const auto& f) {
                return std::any_of(f.members.begin(), f.members.end(), [](const auto& m) { return m.id == 30; });
            });
            if (no_survivors) expect(surface == snapshot->fleets().end(), "zero landed survivors create no departing surface fleet");
            // The player's own fleet came first and holds the orbit: the lifted force stays, though its player has a base elsewhere
            // (#7983). A losing raid leaves the orbit. The auto-resolve service of this case names the other planet itself.
            else expect(surface != snapshot->fleets().end() && surface->id != 10 && surface->motion.transit.has_value() == (raid || automatic)
                    && surface->members == std::vector<gc::FleetMember>{{30, 2}},
                    "only living landed transports form a new fleet");
            expect(snapshot->control()->planets.front().landed == std::vector<gc::SurfaceForce>{{32, 2, 2}},
                "surface return removes casualties and survivors while retaining the other owner");
            std::vector<std::string> hashes{world.state_sha256()};
            for (unsigned tick = 0; tick < 3; ++tick) hashes.push_back(checked(world.step(executor)).state_sha256);
            if (reference.empty()) reference = hashes; else expect(hashes == reference, "land returns agree on 1/2/4/8 workers");
        }
    }
}
// #13093: the prompt's Retreat of a defender. `services` stand for the installed layer: both sides may retreat, every unit can leave.
campaign::PendingRetreatPlanner plain_retreat_planner() {
    return [](const campaign::ConflictRecord& record) {
        campaign::PendingRetreatRules rules;
        for (const auto player : {record.invader, record.defender}) {
            campaign::PendingRetreatSide side; side.player = player;
            side.forfeit_assets = campaign::pending_retreat_forfeits(record, player);
            rules.sides.push_back(side);
        }
        for (const auto& force : record.forces) {
            tactical::RetreatActor actor; actor.id = force.id; actor.owner = force.owner;
            actor.live = actor.locomotion = actor.hyperspace = actor.locomotor_allowed = actor.persistent = true;
            rules.actors.push_back(actor);
        }
        return eawr::core::Result<campaign::PendingRetreatRules>::success(std::move(rules));
    };
}
// The human player 2 answers the open prompt of `record` with Retreat: live, from a save at the open prompt, and in a replay, on
// 1/2/4/8 workers. `check` reads the galaxy after the retreat.
void prompt_retreat_of_the_defender(gc::GalacticSetup setup, const campaign::ConflictRecord& record,
    const std::function<void(const campaign::GameSession&)>& check) {
    namespace ck = eawr::checkpoint;
    setup.seats = {{{1}, 1, gc::SeatKind::ai, 0, true, 0}, {{2}, 2, gc::SeatKind::human, 1, true, 1}};
    const auto quiet = [](const auto&, const auto&, auto) {
        return eawr::core::Result<std::optional<campaign::RecordedAdmission>>::success({}); };
    const auto configure = [&](campaign::GameSession& game) -> eawr::core::Result<void> {
        game.set_conflict_service(quiet, resolve_content, {}, campaign::ScriptRequirement::none);
        if (record.layer == campaign::BattleLayer::land) {
            campaign::GameSession::ConflictLayerServices layer;
            layer.script_requirement = campaign::ScriptRequirement::none; layer.content = resolve_content; layer.admission = quiet;
            if (auto installed = game.install_conflict_layer(campaign::BattleLayer::land, std::move(layer)); !installed) return installed;
        }
        game.set_pending_retreat_planner(record.layer, plain_retreat_planner());
        return eawr::core::Result<void>::success();
    };
    const auto identities = ck::game_identities(setup);
    ck::GameLoadOptions options; options.script_requirement = campaign::ScriptRequirement::none;
    options.content = resolve_content; options.conflict_service = quiet; options.configure_session = configure;
    std::vector<std::string> reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers), other(workers == 8 ? 1 : workers * 2);
        auto game = checked(campaign::GameSession::create(setup));
        okay(configure(game));
        okay(game.queue_conflict(record, {campaign::ConflictRoute::pending_tactical}));
        for (unsigned tick = 0; tick < 3; ++tick) (void)checked(game.step(executor));
        const auto view = game.pending_conflict_view(gc::SeatId{2});
        expect(view && view->choice_ready && view->retreat.offered, "the prompt offers the defender its retreat");
        if (!view || !view->retreat.offered) return;
        auto loaded = checked(ck::load_game_checkpoint(checked(ck::save_game_checkpoint(game, identities)), identities, options, other));
        const auto retreat = [&](campaign::GameSession& owner, const eawr::sim::PartitionExecutor& pool) {
            okay(owner.submit({{owner.completed_tick(), {2}, 1}, gc::PendingBattleRetreat{record.id}}));
            const auto step = checked(owner.step(pool));
            expect(step.diagnostics.empty() && !owner.pending_conflict() && !owner.battle(), "the retreat ends the prompt without a battle");
            const auto* result = owner.latest_tactical_result();
            expect(result && result->winner == 1 && result->retreat_player == std::optional<gc::PlayerId>{2} && result->casualties.empty(),
                "the opponent wins and no unit is lost");
            check(owner);
            std::vector<std::string> hashes{step.state_hash.get()};
            for (unsigned tick = 0; tick < 3; ++tick) hashes.push_back(checked(owner.step(pool)).state_hash.get());
            return hashes;
        };
        const auto hashes = retreat(game, executor);
        expect(retreat(loaded.session, other) == hashes, "a game loaded at the open prompt retreats alike");
        auto replayed = checked(ck::replay_game_checkpoint_for_testing(checked(ck::save_game_checkpoint(game, identities)), identities, options, other));
        expect(replayed.session.state_sha256() == game.state_sha256(), "the replay retreats alike");
        if (reference.empty()) reference = hashes; else expect(hashes == reference, "the defender's retreat is equal on 1/2/4/8 workers");
    }
}
// Space structures of player 2 at planet 1, with the production, economy and census rows that a galaxy with production has.
void add_shipyards(gc::GalacticSetup& setup, const std::vector<eawr::sim::EntityId>& ids) {
    const auto full = company_galaxy(false);
    setup.rules.fiscal_cycle_frames = full.rules.fiscal_cycle_frames;
    setup.player_economy = full.player_economy; setup.fiscal = full.fiscal; setup.production = full.production;
    for (auto& row : setup.production->players) { // player 2 answers the prompt
        row.human = row.uses_population_cap = row.player == 2; row.pay_as_you_go = !row.human;
    }
    setup.census = full.census; setup.census->objects.clear();
    std::map<eawr::sim::EntityId, gc::CensusObject> rows;
    for (const auto& fleet : setup.fleets) for (const auto& member : fleet.members) {
        gc::CensusObject row; row.id = member.id; row.original_type = row.current_type = member.type; row.owner = fleet.owner;
        row.planet = fleet.orbit; row.container = fleet.id; row.combat_role = gc::ActorCombatRole::ordinary; rows.emplace(row.id, row);
    }
    for (const auto id : ids) {
        gc::CensusObject row; row.id = id; row.original_type = row.current_type = 4; row.owner = 2; row.planet = 1;
        rows.emplace(id, row);
        gc::ProductionObject object; object.id = id; object.type = 4; object.owner = 2;
        object.domain = gc::ProductionDomain::space; object.kind = gc::ProductionKind::structure;
        setup.production->planets[0].objects.push_back(object);
    }
    for (const auto& [id, row] : rows) setup.census->objects.push_back(row);
}
// DEV-43 / WR-52: only the planet's station meets the attacker, and at the prompt no force stands for it. The defender may still
// retreat: the station is lost, the opponent wins, no fleet leaves and the planet keeps its owner.
void station_only_forfeit() {
    auto side = full_side_case(true);
    auto& setup = side.setup;
    setup.fleets[1].orbit = 2; // the defender's only fleet is elsewhere
    setup.control->planets[0].landed.clear(); setup.control->planets[0].starbase = {2, 3};
    setup.movement->contents.clear();
    // The planet has two shipyards. None stands on a battle map, for no battle is loaded.
    add_shipyards(setup, {35, 36});
    auto record = side.conflict; record.layer = campaign::BattleLayer::space;
    record.forces = {{20, 1, 1, 10}}; record.tactical.units.clear();
    record.station = 0; record.station_level = 3;
    for (const gc::PlayerId named : {2U, 0U}) { // zero names the defender
        record.station_owner = named;
        prompt_retreat_of_the_defender(setup, record, [&](const campaign::GameSession& game) {
            const auto snapshot = game.galaxy().snapshot();
            expect(game.latest_tactical_result()->station_level == 0 && snapshot->control()->planets[0].starbase == gc::ControlBase{},
                "the station is given up");
            const auto& yards = snapshot->production()->planets[0].objects;
            expect(yards.size() == 2 && yards[0].id == 35 && yards[1].id == 36, "the shipyards stay (DEV-43, #13794)");
            expect(snapshot->planets()[0].owner == 2 && snapshot->control()->planets[0].ground_base == gc::ControlBase{2, 1},
                "the planet and its ground base stay with their owner");
            expect(snapshot->fleets().size() == 2 && std::none_of(snapshot->fleets().begin(), snapshot->fleets().end(),
                [](const auto& fleet) { return fleet.motion.transit.has_value(); }), "no fleet leaves");
        });
    }
    // The station of somebody else, or none at all, is nothing to forfeit.
    record.forces.clear(); // the attacker's own ship would count for the attacker
    record.station_owner = 3;
    expect(!campaign::pending_retreat_forfeits(record, 2), "a third player's station is not the defender's to give up");
    record.station_owner = 2;
    expect(!campaign::pending_retreat_forfeits(record, 1), "the attacker gives up nothing that it does not own");
    record.station_level = 0;
    expect(!campaign::pending_retreat_forfeits(record, 2), "a planet without a station has nothing to forfeit");
    record.station_level = 3; record.layer = campaign::BattleLayer::land;
    expect(!campaign::pending_retreat_forfeits(record, 2), "a land retreat gives no station up");
}
// WGM-62/140/201 (#13093): the defender loses the ground and retreats. Its living landed transports leave with their cargo in a new
// fleet, though the conquest clears the ground of everybody but the invader; its orbit fleet stays.
void land_defender_evacuates() {
    const auto evacuation = [](const gc::GalacticSnapshot& snapshot, const eawr::sim::EntityId transport) -> const gc::Fleet* {
        for (const auto& fleet : snapshot.fleets())
            if (std::any_of(fleet.members.begin(), fleet.members.end(), [&](const auto& member) { return member.id == transport; })) return &fleet;
        return nullptr;
    };
    // At the prompt, through the whole campaign session.
    {
        const auto side = full_side_case(true);
        auto record = side.conflict;
        prompt_retreat_of_the_defender(side.setup, record, [&](const campaign::GameSession& game) {
            const auto snapshot = game.galaxy().snapshot();
            const auto* fleet = evacuation(*snapshot, 31);
            expect(fleet && fleet->owner == 2 && fleet->id != 12 && fleet->motion.transit
                && fleet->members == std::vector<gc::FleetMember>{{31, 2}}, "the landed transport leaves in a new fleet");
            expect(snapshot->control()->planets[0].landed == std::vector<gc::SurfaceForce>{{30, 2, 1}}, "the invader alone holds the ground");
            expect(std::any_of(snapshot->fleets().begin(), snapshot->fleets().end(), [](const auto& row) {
                return row.id == 12 && row.orbit == 1 && !row.motion.transit; }), "the defender's orbit fleet stays");
        });
    }
    // After a played battle: one transport is lost, the other one leaves with its hero aboard. Then the same with a single place on
    // the ground, which the leaving transport does not take from the invader landing from orbit, and with no other planet to go to.
    enum class Case { lost_transport, full_ground, no_other_planet };
    for (const auto which : {Case::lost_transport, Case::full_ground, Case::no_other_planet}) {
        auto setup = company_galaxy(false);
        auto& ground = setup.control->planets[0];
        campaign::ConflictRecord c; c.id = 90; c.planet = 1; c.invader = 2; c.defender = 1; c.layer = campaign::BattleLayer::land;
        c.forces = {{30, 2, 1, 1}, {31, 2, 1, 1}, {32, 2, 2, 1}};
        campaign::BattleResult result; result.conflict = c.id; result.winner = 2; result.retreat_player = 1;
        result.forces = {{30, campaign::ForceDisposition::retreated}, {31, campaign::ForceDisposition::destroyed, 2},
            {32, campaign::ForceDisposition::survived}};
        if (which == Case::full_ground) {
            setup.control->max_ground_forces = 1;
            for (auto& row : setup.production->planets) row.maximum_ground_forces = 1;
            ground.landed = {{30, 2, 1}};
            setup.fleets[1].members.push_back({32, 2});
            std::erase_if(setup.census->objects, [](const auto& row) { return row.id == 31; });
            for (auto& row : setup.census->objects) if (row.id == 32) row.container = 12;
            std::erase_if(setup.movement->contents, [](const auto& row) { return row.container == 31; });
            c.forces.erase(c.forces.begin() + 1); result.forces.erase(result.forces.begin() + 1);
        }
        std::vector<std::string> reference;
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto world = checked(gc::GalacticSession::create(setup));
            const auto plan = checked(campaign::plan_tactical_return(c, result, *world.snapshot()));
            auto returned = campaign::build_control_battle_return(c, plan.result, campaign::resolve_conflict_parties(nullptr, {.admitted = &c}), 0, true, plan.destroyed);
            returned.surviving_invaders = {{32, 2, 2}};
            okay(world.apply_control_battle(returned)); // the order of a played battle: control, then the losses and the departure
            if (which == Case::no_other_planet) okay(world.apply_retreat_return(1, 1, 1, true, {}, plan.destroyed));
            else {
                campaign::TacticalReturnState state;
                okay(campaign::apply_tactical_return(world, c, plan, state, executor));
            }
            const auto snapshot = world.snapshot();
            const auto* fleet = evacuation(*snapshot, 30);
            expect(fleet && fleet->owner == 1 && fleet->id != 10 && fleet->members == std::vector<gc::FleetMember>{{30, 2}}
                && !fleet->motion.transit && fleet->orbit == 1,
                "the living transport alone forms the evacuation fleet, over the planet whose orbit its player holds");
            const auto& contents = snapshot->movement()->contents;
            const auto aboard = std::find_if(contents.begin(), contents.end(), [](const auto& row) { return row.container == 30; });
            expect(aboard != contents.end() && aboard->children == std::vector<gc::FleetMember>{{33, 1}}, "its hero is aboard");
            expect(snapshot->control()->planets[0].landed == std::vector<gc::SurfaceForce>{{32, 2, 2}}, "the invader alone holds the ground");
            const auto orbit = std::find_if(snapshot->fleets().begin(), snapshot->fleets().end(), [](const auto& row) { return row.id == 10; });
            expect(orbit != snapshot->fleets().end() && orbit->orbit == 1 && !orbit->motion.transit, "the unrelated orbit fleet stays");
            const auto& returned_row = snapshot->production()->planets[0];
            expect(returned_row.ground_occupier == 2 && returned_row.landed_transports == 1,
                "the planet's production sees the invader's one transport before the first tick");
            const auto saved = checked(world.save_checkpoint_state());
            auto restored = checked(gc::GalacticSession::from_replay(world.record()));
            okay(restored.load_checkpoint_state(saved));
            std::vector<std::string> hashes{world.state_sha256()}, again{restored.state_sha256()};
            for (unsigned tick = 0; tick < 3; ++tick) {
                hashes.push_back(checked(world.step(executor)).state_sha256);
                again.push_back(checked(restored.step(executor)).state_sha256);
            }
            const auto& production = world.snapshot()->production()->planets[0];
            expect(production.ground_occupier == 2 && production.landed_transports == 1, "the planet's production still sees it after the ticks");
            expect(again == hashes, "a save after the evacuation goes on alike");
            if (reference.empty()) reference = hashes; else expect(hashes == reference, "the evacuation is equal on 1/2/4/8 workers");
        }
    }
}
const gc::Fleet* fleet_of(const gc::GalacticSnapshot& snapshot, const eawr::sim::EntityId member) {
    for (const auto& fleet : snapshot.fleets())
        if (std::any_of(fleet.members.begin(), fleet.members.end(), [&](const auto& row) { return row.id == member; })) return &fleet;
    return nullptr;
}
// A galaxy of company_galaxy whose fleets at planet 1 are `orbit`, in that order; player 1 has company 30 with a hero and the empty
// transport 31 landed, player 2 transport 32.
struct OrbitFleet { gc::PlayerId owner{}; std::uint8_t slot{}; bool stealth{}; };
gc::GalacticSetup orbit_galaxy(const std::vector<OrbitFleet>& orbit) {
    auto setup = company_galaxy(false);
    setup.fleets.clear();
    std::erase_if(setup.census->objects, [](const auto& row) { return row.id == 20 || row.id == 40; });
    for (std::size_t i = 0; i < orbit.size(); ++i) {
        const gc::FleetId id = 10 + i; const eawr::sim::EntityId ship = 40 + i;
        setup.fleets.push_back({id, orbit[i].owner, 1, {{ship, 1}}, orbit[i].slot});
        gc::CensusObject row; row.id = ship; row.original_type = row.current_type = 1; row.owner = orbit[i].owner; row.planet = 1;
        row.container = id; row.combat_role = gc::ActorCombatRole::ordinary;
        row.abilities.present = true; row.abilities.combat_skip = orbit[i].stealth;
        setup.census->objects.push_back(row);
    }
    return setup;
}
// WGM-62/63/140 (#7983): a surface retreat asks for an own orbit, an own base, a neutral planet and any planet, and leaves the battle's
// planet out of the last choice only. The new fleet is in that orbit before the choice. An orbital retreat never stays.
void surface_retreat_may_stay() {
    using Base = gc::ControlBase;
    const OrbitFleet own{1}, enemy{2}, enemy_spy{2, 0, true};
    struct Row {
        const char* what; std::vector<OrbitFleet> orbit; Base ground_here, station_here, ground_there, station_there;
        gc::PlayerId here_owner; gc::PlanetId expected; gc::PlanetId base_first;
    };
    const std::vector<Row> rows = {
        {"own orbit here, base elsewhere", {own, enemy}, {2, 1}, {}, {1, 1}, {}, 2, 1, 2},
        {"base here, own station elsewhere", {enemy}, {1, 1}, {}, {}, {1, 1}, 1, 2, 1},
        {"base here, base elsewhere", {enemy}, {1, 1}, {}, {1, 1}, {}, 1, 1, 1},
        {"base elsewhere only", {enemy}, {2, 1}, {}, {1, 1}, {}, 2, 2, 2},
        {"own station here", {enemy}, {}, {1, 1}, {1, 1}, {}, 1, 1, 1},
        {"neutral planet, foreign orbit", {enemy}, {}, {}, {}, {}, 3, 1, 1},
        {"nothing", {enemy}, {}, {}, {}, {}, 1, 2, 2},
        {"the owner of a missing base", {enemy}, {1, 0}, {}, {}, {}, 1, 2, 2},
        {"empty orbit, base elsewhere", {}, {2, 1}, {}, {1, 1}, {}, 2, 1, 2},
        {"enemy station, no fleet", {}, {}, {2, 1}, {1, 1}, {}, 2, 2, 2},
        {"enemy station, own fleet", {own}, {}, {2, 1}, {1, 1}, {}, 2, 2, 2},
        {"stealth fleet only", {enemy_spy}, {}, {}, {1, 1}, {}, 2, 1, 2},
        {"enemy first, own fleet later", {enemy, own}, {}, {}, {1, 1}, {}, 2, 2, 2},
    };
    for (const auto& row : rows) {
        auto world = checked(gc::GalacticSession::create(orbit_galaxy(row.orbit)));
        const auto snapshot = world.snapshot();
        std::vector<gc::Planet> planets(snapshot->planets().begin(), snapshot->planets().end());
        planets[0].owner = row.here_owner; planets[1].owner = 2;
        auto control = *snapshot->control();
        control.planets[0].ground_base = row.ground_here; control.planets[0].starbase = row.station_here;
        control.planets[1].ground_base = row.ground_there; control.planets[1].starbase = row.station_there;
        const auto choose = [&](const bool surface, const bool base_first) {
            return checked(gc::select_retreat_destination(planets, &control, snapshot->fleets(), snapshot->movement(),
                snapshot->actor_records(), 1, 1, surface, {}, base_first));
        };
        expect(choose(true, false) == row.expected, std::string("a surface retreat asks for the orbit first: ") + row.what);
        expect(choose(true, true) == row.base_first, std::string("a story-linked played battle asks for the base first: ") + row.what);
        expect(choose(false, false) == 2 && choose(false, true) == 2, std::string("an orbital retreat never stays: ") + row.what);
    }
    {
        auto setup = orbit_galaxy({{2}});
        for (auto& row : setup.control->planets) row.ground_base = {};
        auto world = checked(gc::GalacticSession::create(setup));
        expect(world.snapshot()->control()->planets[0].ground_base == Base{} && world.snapshot()->control()->planets[0].starbase == Base{},
            "a planet without a base names no base owner");
    }
    // Auto-resolve chooses before the losses are committed: a base counts while one of its structures stands, a fleet while a ship of it
    // lives.
    for (const bool standing : {true, false}) for (const bool enemy_lives : {true, false}) {
        auto built = orbit_galaxy({{2}});
        built.control->planets[0].ground_base = {1, 1}; built.control->planets[1].ground_base = {};
        gc::ProductionObject object; object.id = 35; object.type = 4; object.owner = 1;
        object.domain = gc::ProductionDomain::ground; object.kind = gc::ProductionKind::structure;
        built.production->planets[0].objects = {object}; built.production->planets[0].ground_level = 1;
        gc::CensusObject row; row.id = 35; row.original_type = row.current_type = 4; row.owner = 1; row.planet = 1;
        built.census->objects.insert(std::find_if(built.census->objects.begin(), built.census->objects.end(),
            [](const auto& at) { return at.id > 35; }), row);
        auto game = checked(gc::GalacticSession::create(built));
        std::vector<eawr::sim::EntityId> dead{31};
        if (!standing) dead.push_back(35);
        if (!enemy_lives) dead.push_back(40);
        expect(checked(campaign::surface_retreat_destination(*game.snapshot(), 1, 1, dead)) == (standing || !enemy_lives ? 1U : 2U),
            "a fallen base and a destroyed fleet hold nothing");
    }
}
// The same through the return of a played battle, with the loser's base standing elsewhere. Who held the orbit before the victor landed
// decides, and only a story-linked battle prefers the base.
void surface_return_chooses_by_orbit() {
    enum class Orbit { loser_first, loser_first_linked, nobody, victor_first, victor_lands_all };
    for (const auto which : {Orbit::loser_first, Orbit::loser_first_linked, Orbit::nobody, Orbit::victor_first, Orbit::victor_lands_all}) {
        const bool stays = which == Orbit::loser_first || which == Orbit::nobody;
        auto setup = orbit_galaxy(which == Orbit::nobody ? std::vector<OrbitFleet>{}
            : which == Orbit::victor_first || which == Orbit::victor_lands_all ? std::vector<OrbitFleet>{{2}, {1}} : std::vector<OrbitFleet>{{1}, {2}});
        campaign::ConflictRecord c; c.id = 90; c.planet = 1; c.invader = 2; c.defender = 1; c.layer = campaign::BattleLayer::land;
        c.forces = {{30, 2, 1, 1}, {31, 2, 1, 1}, {32, 2, 2, 1}};
        if (which == Orbit::loser_first_linked) c.linked_mission_options.assign(7, 0);
        if (which == Orbit::victor_lands_all) {
            // The victor's fleet is transport 32 alone, with a unit aboard: an empty transport holds no orbit.
            std::find_if(setup.movement->contents.begin(), setup.movement->contents.end(),
                [](const auto& row) { return row.container == 32; })->children = {{40, 1}};
            setup.fleets[0].members = {{32, 2}}; std::erase(setup.control->planets[0].landed, gc::SurfaceForce{32, 2, 2});
            c.forces[2].parent = 10;
            for (auto& row : setup.census->objects) { if (row.id == 32) row.container = 10; if (row.id == 40) row.container = 32; }
        }
        campaign::BattleResult result; result.conflict = c.id; result.winner = 2; result.retreat_player = 1;
        result.forces = {{30, campaign::ForceDisposition::retreated}, {31, campaign::ForceDisposition::destroyed, 2},
            {32, campaign::ForceDisposition::survived}};
        std::vector<std::string> reference;
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto world = checked(gc::GalacticSession::create(setup));
            const auto plan = checked(campaign::plan_tactical_return(c, result, *world.snapshot()));
            auto returned = campaign::build_control_battle_return(c, plan.result, campaign::resolve_conflict_parties(nullptr, {.admitted = &c}), 0, true, plan.destroyed);
            returned.surviving_invaders = {{32, 2, 2}};
            okay(world.apply_control_battle(returned));
            campaign::TacticalReturnState state;
            okay(campaign::apply_tactical_return(world, c, plan, state, executor));
            const auto snapshot = world.snapshot();
            const auto* fleet = fleet_of(*snapshot, 30);
            expect(fleet && fleet->owner == 1 && fleet->members.size() == 1 && fleet->motion.transit.has_value() == !stays
                && (stays ? fleet->orbit == 1 : fleet->motion.transit->path.back() == 2),
                "who held the orbit before the landing decides whether the new fleet stays, case " + std::to_string(static_cast<unsigned>(which)));
            expect(snapshot->control()->planets[0].landed == std::vector<gc::SurfaceForce>{{32, 2, 2}}, "the victor alone holds the ground");
            const auto saved = checked(world.save_checkpoint_state());
            auto restored = checked(gc::GalacticSession::from_replay(world.record()));
            okay(restored.load_checkpoint_state(saved));
            std::vector<std::string> hashes{world.state_sha256()}, again{restored.state_sha256()};
            for (unsigned tick = 0; tick < 3; ++tick) {
                hashes.push_back(checked(world.step(executor)).state_sha256);
                again.push_back(checked(restored.step(executor)).state_sha256);
            }
            expect(again == hashes, "a save after the retreat goes on alike");
            if (reference.empty()) reference = hashes; else expect(hashes == reference, "the choice is equal on 1/2/4/8 workers");
        }
    }
}
// WGM-15/140: the new fleet takes slot 1, then slot 2, and slot 0 only when its player holds both. Another player's fleet takes none.
void surface_retreat_slot() {
    struct Row { std::vector<OrbitFleet> orbit; std::uint8_t slot; };
    const std::vector<Row> rows = {{{{1}}, 1}, {{{1, 0}, {1, 1}}, 2}, {{{1, 0}, {1, 1}, {1, 2}}, 0}, {{{1, 0}, {2, 1}}, 1}, {{{1, 2}}, 1}};
    for (const auto& row : rows) {
        auto world = checked(gc::GalacticSession::create(orbit_galaxy(row.orbit)));
        okay(world.apply_retreat_return(1, 1, 1, true, {}, {}));
        const auto* fleet = fleet_of(*world.snapshot(), 30);
        expect(fleet && fleet->orbit == 1 && !fleet->motion.transit && fleet->orbit_slot == row.slot, "the staying fleet takes the first free slot of its player");
        expect(fleet && fleet->motion.position == eawr::sim::math::Vec3{f(18), f(10), {}}
            && fleet->motion.facing == eawr::sim::math::Vec3{{}, f(1), {}}, "lifted survivors enter orbit at the same point in every slot");
        expect(!fleet || !fleet->motion.orbit_entry || std::all_of(world.snapshot()->fleets().begin(), world.snapshot()->fleets().end(),
            [&](const auto& other) { return other.id == fleet->id || other.motion.orbit_entry < fleet->motion.orbit_entry; }), "it entered the orbit last");
    }
}
// WST-42 (#7983): a story gives the planet to another faction. The previous owner's orbit leaves first, then its surface, so the lifted
// force stays in the orbit when nobody else holds it.
void faction_change_departure() {
    for (const bool foreign : {false, true}) {
        auto world = checked(gc::GalacticSession::create(orbit_galaxy(foreign ? std::vector<OrbitFleet>{{1}, {2}} : std::vector<OrbitFleet>{{1}})));
        expect(checked(world.send_planet_forces_away(1, 1)), "the previous owner's forces are sent away");
        const auto snapshot = world.snapshot();
        const auto* orbit = fleet_of(*snapshot, 40); const auto* lifted = fleet_of(*snapshot, 30);
        expect(orbit && orbit->motion.transit && orbit->motion.transit->path.back() == 2, "the orbit fleet leaves");
        expect(lifted && lifted == fleet_of(*snapshot, 31) && lifted->motion.transit.has_value() == foreign && (foreign || lifted->orbit == 1),
            "the lifted force stays unless somebody else holds the orbit");
    }
}
// WGCH-17 (#7983): the revolt after the removal of a corrupt militia asks each owner for the surface first, then the orbit. The lifted
// force would stay in the orbit its player holds, and leaves with the second step.
void revolt_departure() {
    std::vector<std::string> reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto setup = ability_fixture::base_setup();
        const auto target = setup.planets[0].id;
        const auto owner = setup.fleets[1].owner; const auto ship = setup.fleets[1].members.front().id;
        constexpr eawr::sim::EntityId transport = 50000, unit = 50001;
        setup.economy_corruption->planets[0].corruption = gc::corruption_fixture::Type::militia;
        setup.fleet_control->types.push_back({2000, true, true, false});
        setup.census->types.push_back({2000, {}, 0}); setup.census->types.push_back({3000, {}, 0});
        auto& control = ability_fixture::add_control(setup); control.types = {{1000, 0, false, false}, {2000, 0, false, true}};
        for (const auto& planet : setup.planets) {
            gc::ControlPlanet row; row.planet = planet.id; row.type = 3000; row.surface_accessible = true; control.planets.push_back(row);
            gc::CorruptionPlanet corrupt; corrupt.planet = planet.id; corrupt.type = 3000; setup.ability_host->corruption_planets.push_back(corrupt);
        }
        for (const auto player : ability_fixture::all_players) {
            gc::CorruptionPlayer row; row.player = player; setup.ability_host->corruption_players.push_back(row);
        }
        control.planets[0].landed = {{transport, 2000, owner}};
        auto& movement = ability_fixture::add_movement(setup);
        for (auto& row : movement.types) if (row.type == 2000) row.transport = true;
        movement.contents = {{transport, {{unit, 1000}}}};
        auto lifted_row = ability_fixture::census_actor(transport, 2000, owner, target, 0);
        lifted_row.combat_role = gc::ActorCombatRole::transport;
        setup.census->objects.push_back(lifted_row);
        setup.census->objects.push_back(ability_fixture::census_actor(unit, 1000, owner, target, transport));
        auto world = checked(gc::GalacticSession::create(setup));
        expect(checked(world.begin_corruption(target, gc::corruption_fixture::Type::none, f(1))), "the militia's removal begins");
        std::vector<std::string> hashes;
        bool revolted{};
        for (unsigned tick = 0; tick < 60 && !revolted; ++tick) {
            hashes.push_back(checked(world.step(executor)).state_sha256);
            revolted = world.snapshot()->control()->planets[0].landed.empty();
        }
        const auto snapshot = world.snapshot();
        const auto* orbit = fleet_of(*snapshot, ship); const auto* lifted = fleet_of(*snapshot, transport);
        expect(revolted && orbit && orbit->motion.transit, "the revolt sends the orbit fleet away");
        expect(lifted && orbit && lifted != orbit && lifted->motion.transit && lifted->motion.transit->path == orbit->motion.transit->path,
            "the lifted force leaves with the orbit fleet");
        if (reference.empty()) reference = hashes; else expect(hashes == reference, "the revolt is equal on 1/2/4/8 workers");
    }
}
// The admitted manifest includes another fleet and is ID-sorted. The native order
// selects only fleet 10, in reverse ID order, even after saving at the prompt.
enum class InvasionCase { full_defence, mixed, single, withdraw, played };
void ordered_invasion_return(const InvasionCase which) {
    namespace ck = eawr::checkpoint;
    using Id = eawr::sim::EntityId;
    const bool played = which == InvasionCase::played, withdraw = which == InvasionCase::withdraw;
    auto [record, setup] = full_side_case(true);
    if (!withdraw && !played) setup.seats = {{{1}, 1, gc::SeatKind::ai, 0, true, 0}, {{2}, 2, gc::SeatKind::human, 1, true, 1}};
    const gc::SeatId human = setup.seats[0].kind == gc::SeatKind::human ? gc::SeatId{1} : gc::SeatId{2};
    auto& ground = setup.control->planets.front().landed;
    ground.clear();
    setup.movement->contents.clear();
    record.forces.clear();
    const auto capacity = setup.control->max_ground_forces;
    const unsigned held = which == InvasionCase::mixed ? 4 : 0;
    const unsigned defenders = played ? 0 : which == InvasionCase::full_defence ? capacity : 1;
    for (unsigned i = 0; i < held + defenders; ++i) {
        const gc::PlayerId owner = i < held ? 1 : 2;
        ground.push_back({30 + i, 2, owner});
        setup.movement->contents.push_back({30 + i, {}});
        record.forces.push_back({30 + i, 2, owner, 1});
    }
    setup.fleets.insert(setup.fleets.begin() + 1, gc::Fleet{11, 1, 1, {{41, 2}}, 1});
    setup.movement->contents.push_back({41, {{141, 1}}});
    record.forces.push_back({41, 2, 1, 11, campaign::ForceRole::retained});
    std::vector<Id> order;
    const unsigned count = which == InvasionCase::mixed ? 8 : 13;
    for (Id id = 50; id < 50 + count; ++id) {
        setup.fleets[0].members.push_back({id, 2});
        setup.movement->contents.push_back({id, {{id + 100, 1}}});
        record.forces.push_back({id, 2, 1, 10, campaign::ForceRole::retained});
        order.push_back(id);
    }
    std::reverse(order.begin(), order.end());
    if (which == InvasionCase::single) order.resize(1);
    if (played) {
        // Deploy the first transport as a tactical unit and shoot it before the defender falls.
        record.forces.back().role = campaign::ForceRole::deployed;
        record.forces.back().tactical_type = 1;
        record.forces.insert(record.forces.begin(), {{20, 1, 1, 10}, {40, 1, 2, 12}});
        for (const auto& force : record.forces) if (force.role == campaign::ForceRole::deployed) {
            tactical::UnitState unit; unit.entity_id = force.id; unit.type_id = 1; unit.owner = force.owner;
            record.tactical.units.push_back(unit);
        }
    }
    record.id = checked(gc::GalacticSession::create(setup)).next_entity_id();
    record.tactical.first_free_entity_id = record.id + 1;
    const auto configure = [&](campaign::GameSession& game) {
        game.set_conflict_service({}, resolve_content, {}, campaign::ScriptRequirement::none);
        campaign::GameSession::ConflictLayerServices layer;
        layer.script_requirement = campaign::ScriptRequirement::none;
        layer.content = resolve_content; layer.pending_retreat = plain_retreat_planner();
        layer.native_admission = [&](const auto& snapshot, const auto&, Id first) {
            expect(first == record.id, "native admission reserves the fixture conflict");
            return eawr::core::Result<std::optional<campaign::RecordedAdmission>>::success(
                campaign::RecordedAdmission{snapshot.completed_tick(), record, {campaign::ConflictRoute::pending_tactical}});
        };
        return game.install_conflict_layer(campaign::BattleLayer::land, std::move(layer));
    };
    const auto identities = ck::game_identities(setup);
    ck::GameLoadOptions options; options.script_requirement = campaign::ScriptRequirement::none;
    options.content = resolve_content; options.configure_session = configure;
    auto expected = ground;
    if (!withdraw) {
        expected.resize(held);
        for (const auto id : order) {
            if (played && id == order.front()) continue;
            if (expected.size() == capacity) break;
            expected.push_back({id, 2, 1});
        }
    }
    std::string reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers), other(workers == 8 ? 1 : workers * 2);
        auto game = checked(campaign::GameSession::create(setup));
        okay(configure(game));
        okay(game.configure_native_replay_owners([&](auto& world) {
            expect(checked(world.admit_native_invasion(1, 10, order)).queued, "the native order is queued");
            return eawr::core::Result<void>::success();
        }));
        for (unsigned tick = 0; tick < 3; ++tick) (void)checked(game.step(executor));
        const auto view = game.pending_conflict_view(human);
        expect(view && view->choice_ready && view->retreat.offered, "the invasion reaches the open prompt");
        if (!view || !view->retreat.offered) return;
        auto loaded = checked(ck::load_game_checkpoint(checked(ck::save_game_checkpoint(game, identities)), identities, options, other));
        const auto finish = [&](campaign::GameSession& session, const eawr::sim::PartitionExecutor& pool) {
            if (played) {
                okay(session.submit({{session.completed_tick(), human, 1}, gc::BattleChoice{record.id, true}}));
                (void)checked(session.step(pool));
                expect(session.battle() != nullptr, "Begin opens the land battle");
                const auto kill = [&](Id id) { return envelope(record, {{0, 1, 1}, {id}, tactical::DamagePayload{f(1000)}}); };
                okay(session.submit({{session.completed_tick(), human, 2}, kill(order.front())}));
                okay(session.submit({{session.completed_tick() + 1, human, 3}, kill(40)}));
                for (unsigned tick = 0; tick < 600 && session.battle(); ++tick) (void)checked(session.step(pool));
            } else {
                okay(session.submit({{session.completed_tick(), human, 1}, gc::PendingBattleRetreat{record.id}}));
                (void)checked(session.step(pool));
            }
            const auto* result = session.latest_tactical_result();
            expect(result && result->winner == (withdraw ? 2U : 1U), "the expected side wins the land conflict");
            const auto snapshot = session.galaxy().snapshot();
            expect(snapshot->control()->planets.front().landed == expected, "only living selected transports land in order up to capacity");
            if (!withdraw) {
                for (const auto& unit : ground) if (unit.owner == 2) {
                    const auto* lifted = fleet_of(*snapshot, unit.id);
                    expect(lifted && lifted->owner == 2, "each departing defender leaves its place free");
                }
                for (const auto& member : setup.fleets[0].members) if (member.type == 2) {
                    const auto* fleet = fleet_of(*snapshot, member.id);
                    const bool absent = (played && member.id == order.front())
                        || std::find(expected.begin(), expected.end(), gc::SurfaceForce{member.id, 2, 1}) != expected.end();
                    expect(absent ? !fleet : fleet && fleet->id == 10 && fleet->orbit == 1, "surplus stays in the source fleet");
                }
                const auto* other_fleet = fleet_of(*snapshot, 41);
                expect(other_fleet && other_fleet->id == 11 && other_fleet->orbit == 1, "the unselected fleet stays in orbit");
            }
            return session.state_sha256();
        };
        const auto hash = finish(game, executor);
        expect(finish(loaded.session, other) == hash, "an open-prompt save preserves the invasion order");
        auto replay = checked(ck::replay_game_checkpoint_for_testing(checked(ck::save_game_checkpoint(game, identities)), identities, options, other));
        expect(replay.session.state_sha256() == hash, "replay preserves the invasion return");
        if (reference.empty()) reference = hash; else expect(reference == hash, "invasion return agrees on 1/2/4/8 workers");
    }
}
// WGM-60 (#13789): a land defender who retreats at the prompt leaves the ground to the invader, whose living transports land from orbit as
// after a won battle, up to the places on the ground. The defender's leaving transport takes none of them.
void prompt_retreat_lands_the_invader() {
    for (const auto which : {InvasionCase::full_defence, InvasionCase::mixed, InvasionCase::single, InvasionCase::withdraw, InvasionCase::played})
        ordered_invasion_return(which);
    enum class Case { ground, orbit, both, more_than_places, whole_fleet };
    for (const auto which : {Case::ground, Case::orbit, Case::both, Case::more_than_places, Case::whole_fleet})
        for (const bool defender_first : {false, true}) {
        auto side = full_side_case(true);
        auto& setup = side.setup; auto& ground = setup.control->planets[0]; auto& record = side.conflict;
        const bool on_ground = which != Case::orbit && which != Case::whole_fleet;
        auto& invaders = setup.fleets[0].members;
        if (which == Case::whole_fleet) { invaders.clear(); setup.fleets[0].members = {{32, 2}}; }
        else if (which != Case::ground) invaders.push_back({32, 2});
        if (which == Case::both || which == Case::more_than_places) invaders.push_back({33, 2});
        if (which == Case::more_than_places) setup.control->max_ground_forces = 2; // both taken before the retreat
        if (!on_ground) {
            std::erase(ground.landed, gc::SurfaceForce{30, 2, 1});
            std::erase_if(record.forces, [](const auto& force) { return force.id == 30; });
            std::erase_if(setup.movement->contents, [](const auto& row) { return row.container == 30; });
        }
        for (const auto& member : invaders) if (member.type == 2) {
            record.forces.push_back({member.id, 2, 1, 10}); setup.movement->contents.push_back({member.id, {{member.id + 3, 1}}}); // an empty transport holds no orbit
        }
        if (defender_first) { // the defender's fleet came first and holds the orbit
            auto fleet = setup.fleets[1]; fleet.id = 9; setup.fleets = {fleet, setup.fleets[0]};
        }
        std::vector<gc::SurfaceForce> landed;
        if (on_ground) landed.push_back({30, 2, 1});
        if (which != Case::ground) landed.push_back({32, 2, 1});
        if (which == Case::both) landed.push_back({33, 2, 1});
        prompt_retreat_of_the_defender(setup, record, [&](const campaign::GameSession& game) {
            const auto snapshot = game.galaxy().snapshot();
            expect(snapshot->control()->planets[0].landed == landed, "the invader's transports land, up to the places on the ground");
            for (const auto& force : landed) expect(!fleet_of(*snapshot, force.id), "a landed transport is in no fleet");
            const auto* surplus = fleet_of(*snapshot, 33);
            expect((surplus != nullptr) == (which == Case::more_than_places) && (!surplus || (surplus->id == 10 && surplus->orbit == 1)),
                "a transport without a place stays in its fleet in orbit");
            const bool emptied = std::none_of(snapshot->fleets().begin(), snapshot->fleets().end(), [](const auto& row) { return row.id == 10; });
            expect(emptied == (which == Case::whole_fleet), "only a fleet that landed whole is gone");
            const auto* lifted = fleet_of(*snapshot, 31);
            expect(lifted && lifted->owner == 2 && lifted->id != 9 && lifted->id != 12 && lifted->motion.transit.has_value() == !defender_first
                && (!defender_first || lifted->orbit == 1), "the defender's transport stays over the planet only when its player holds the orbit");
        });
    }
}
// WGM-140/141: a surface retreat with no other planet in the galaxy. The living survivors leave the surface into one new fleet; its
// departure is refused before anything is packed or unlinked, so it stays in the source orbit.
void surface_retreat_without_alternative() {
    std::vector<std::string> reference;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        auto setup = galaxy();
        setup.planets.resize(1); setup.routes.clear();
        setup.fleets = {{10, 1, 1, {{20, 1}}}, {12, 2, 1, {{40, 1}}}};
        setup.fleet_control->types[1] = {2, true, true, false};
        setup.players.push_back({3, 3, 0});
        auto& movement = *setup.movement;
        movement.players.push_back({3, f(1), f(1), false});
        movement.planets.resize(1); movement.access.clear();
        for (const auto& player : setup.players) movement.access.push_back({player.player_id, 1, true, false});
        movement.contents = {{30, {}}, {31, {}}, {32, {}}, {33, {}}};
        movement.types[1].hyperspace_speed = f(2); movement.types[1].hyperspace_eligible = true;
        movement.types[1].squadron = false; movement.types[1].transport = true;
        setup.control.emplace(); auto& control = *setup.control;
        control.change_seconds = f(7); control.max_ground_forces = 10;
        control.players = {{1, false, true, 1}, {2, false, true, 2}, {3, true, false, 3}};
        for (const auto& a : control.players) for (const auto& b : control.players)
            control.relations.push_back({a.player, b.player, a.player == b.player});
        control.types = {{1, 0, false, false}, {2, 0, false, true}};
        gc::ControlPlanet row; row.planet = 1; row.type = 101; row.surface_accessible = true; row.ground_base = {2, 1};
        row.landed = {{30, 2, 1}, {31, 2, 1}, {32, 2, 2}, {33, 2, 1}};
        control.planets.push_back(row);

        auto world = checked(gc::GalacticSession::create(setup));
        eawr::platform::ThreadWorkerAdapter executor(workers);
        expect(checked(campaign::retreat_destination(*world.snapshot(), 1, 1, true)) == 1, "the only planet is its own surface fallback");
        const std::array<eawr::sim::EntityId, 1> dead{31};
        okay(world.apply_retreat_return(1, 1, 1, true, {}, dead));
        const auto check = [&](const gc::GalacticSnapshot& snapshot, const char* message) {
            const auto fleets = snapshot.fleets();
            const auto survivors = std::find_if(fleets.begin(), fleets.end(), [](const auto& fleet) {
                return std::any_of(fleet.members.begin(), fleet.members.end(), [](const auto& member) { return member.id == 30; }); });
            expect(fleets.size() == 3 && survivors != fleets.end() && survivors->id != 10 && survivors->owner == 1
                && survivors->orbit == 1 && !survivors->motion.transit
                && survivors->members == std::vector<gc::FleetMember>{{30, 2}, {33, 2}}, message);
        };
        check(*world.snapshot(), "the survivors keep their identities in one new fleet in the source orbit");
        const auto& landed = world.snapshot()->control()->planets.front().landed;
        expect(landed == std::vector<gc::SurfaceForce>{{31, 2, 1}, {32, 2, 2}},
            "the confirmed casualty and the other owner's transport are not lifted");
        const auto events = world.snapshot()->events();
        const auto count = [&](const gc::GalacticEventKind kind) {
            return std::count_if(events.begin(), events.end(), [&](const auto& event) { return event.kind == kind; }); };
        expect(count(gc::GalacticEventKind::fleet_created) == 1 && count(gc::GalacticEventKind::movement_canceled) == 1
            && count(gc::GalacticEventKind::movement_begin) == 0, "one fleet is made and its one departure is canceled");
        const auto saved = checked(world.save_checkpoint_state());
        auto restored = checked(gc::GalacticSession::from_replay(world.record()));
        okay(restored.load_checkpoint_state(saved));
        expect(restored.state_sha256() == world.state_sha256(), "the source-orbit survivors restore exactly");
        std::vector<std::string> hashes{world.state_sha256()};
        for (unsigned tick = 0; tick < 3; ++tick) hashes.push_back(checked(world.step(executor)).state_sha256);
        // The planet clearing of a revolt or an owner change takes the same departure for the one owner it names.
        auto cleared = checked(gc::GalacticSession::create(setup));
        expect(checked(cleared.send_planet_forces_away(1, 1)), "the planet's own forces are sent away");
        const auto fleets = cleared.snapshot()->fleets();
        const auto lifted = std::find_if(fleets.begin(), fleets.end(), [](const auto& fleet) {
            return std::any_of(fleet.members.begin(), fleet.members.end(), [](const auto& member) { return member.id == 30; }); });
        expect(lifted != fleets.end() && lifted->owner == 1 && lifted->orbit == 1 && !lifted->motion.transit
            && lifted->members == std::vector<gc::FleetMember>{{30, 2}, {31, 2}, {33, 2}}, "the cleared force stays in the source orbit as a fleet");
        expect(cleared.snapshot()->control()->planets.front().landed == std::vector<gc::SurfaceForce>{{32, 2, 2}},
            "the other owner's force stays on the ground");
        hashes.push_back(checked(cleared.step(executor)).state_sha256);
        if (reference.empty()) reference = hashes; else expect(hashes == reference, "source-only retreat agrees on 1/2/4/8 workers");
    }
}
// #8672 / WGM-55: with no explicit retreat player an ordinary space return retreats the nonwinner's surviving fleets. The loser's
// units that the win did not need (alive, not destroyed) leave with their fleets; an orbital structure stand-in (no hyperspace) stays;
// a loser with nothing mobile left, and a land return, designate nobody.
void nonwinner_space_return() {
    enum class Case { survivors, all_destroyed, only_stand_ins, land };
    for (const auto which : {Case::survivors, Case::all_destroyed, Case::only_stand_ins, Case::land}) {
        std::optional<std::string> reference;
        for (const auto workers : eawr::platform::determinism_worker_counts()) {
            auto setup = galaxy();
            setup.fleets = {{10, 1, 1, {{20, 1}}}, {12, 2, 1, {{40, 1}}}, {13, 2, 1, {{41, 3}}}};
            if (which == Case::only_stand_ins) setup.fleets = {{10, 1, 1, {{20, 1}}}, {13, 2, 1, {{41, 3}}}};
            setup.movement->contents.clear();
            setup.players.push_back({3, 3, 0});
            setup.movement->players.push_back({3, f(1), f(1), false});
            for (const auto& planet : setup.planets) setup.movement->access.push_back({3, planet.id, true, false});
            setup.control.emplace(); auto& control = *setup.control;
            control.change_seconds = f(1); control.max_ground_forces = 10;
            control.routes = {{4, f(1)}};
            control.players = {{1, false, true, 1}, {2, false, true, 2}, {3, true, false, 3}};
            for (const auto& a : control.players) for (const auto& b : control.players)
                control.relations.push_back({a.player, b.player, a.player == b.player});
            control.types = {{1, 0, false, false}, {2, 0, false, true}, {3, 0, false, false}};
            for (const auto& planet : setup.planets) {
                gc::ControlPlanet row; row.planet = planet.id; row.type = 100 + planet.id; row.surface_accessible = true;
                control.planets.push_back(row);
            }
            auto world = checked(gc::GalacticSession::create(setup));
            eawr::platform::ThreadWorkerAdapter executor(workers);
            campaign::ConflictRecord c; c.id = 91; c.planet = 1; c.invader = 1; c.defender = 2;
            c.layer = which == Case::land ? campaign::BattleLayer::land : campaign::BattleLayer::space;
            c.forces = {{20, 1, 1, 10}};
            if (which != Case::only_stand_ins) c.forces.push_back({40, 1, 2, 12});
            c.forces.push_back({41, 3, 2, 13});
            campaign::BattleResult result; result.conflict = c.id; result.winner = 1;
            for (const auto& force : c.forces) result.forces.push_back({force.id, campaign::ForceDisposition::survived});
            if (which == Case::all_destroyed) for (auto& row : result.forces) if (row.id != 20) row.disposition = campaign::ForceDisposition::destroyed;
            const auto plan = checked(campaign::plan_tactical_return(c, result, *world.snapshot()));
            const auto row = [&](const eawr::sim::EntityId id) {
                return std::find_if(plan.result.forces.begin(), plan.result.forces.end(), [&](const auto& r) { return r.id == id; });
            };
            if (which == Case::survivors) {
                expect(plan.result.retreat_player == 2U && plan.retreat_fleets == std::vector<gc::FleetId>{12},
                    "WGM-55 the nonwinner's mobile survivor fleet retreats, its structure stand-in and the winner stay");
                expect(row(40)->disposition == campaign::ForceDisposition::retreated && row(41)->disposition == campaign::ForceDisposition::survived
                    && row(20)->disposition == campaign::ForceDisposition::survived, "only the retreating fleet's force is reported as retreated");
                // #10023: the designated nonwinner is the planet's defender; its base goes with it even when the station survived.
                const auto parties = campaign::resolve_conflict_parties(nullptr, {.admitted = &c});
                const auto returned = campaign::build_control_battle_return(c, plan.result, parties, 1, true);
                expect(returned.clear_space_structures && returned.station_level == 0,
                    "WGM-58 the nonwinner defender's surviving base and space structures leave with it");
            } else {
                expect(!plan.result.retreat_player && plan.retreat_fleets.empty(),
                    "no mobile loser survivor (all destroyed, only stand-ins, or a land return) designates no retreat");
            }
            campaign::TacticalReturnState state;
            okay(campaign::apply_tactical_return(world, c, plan, state, executor));
            const auto snapshot = world.snapshot();
            const auto find = [&](const gc::FleetId id) {
                return std::find_if(snapshot->fleets().begin(), snapshot->fleets().end(), [&](const auto& fleet) { return fleet.id == id; });
            };
            const auto parked = [&](const gc::FleetId id) { const auto it = find(id); return it != snapshot->fleets().end() && it->orbit == 1 && !it->motion.transit; };
            expect(parked(10), "the winner's fleet stays in orbit");
            if (which != Case::only_stand_ins) {
                if (which == Case::survivors) {
                    const auto it = find(12);
                    expect(it != snapshot->fleets().end() && it->motion.transit && it->motion.transit->path.back() == 2,
                        "the loser's survivor fleet leaves orbit through ordinary movement");
                } else if (which == Case::land) expect(parked(12), "a land return keeps the loser's orbit fleet (WGM-201)");
                else expect(find(12) == snapshot->fleets().end() && find(13) == snapshot->fleets().end(), "the loss commit removes the destroyed fleets");
            }
            if (which != Case::all_destroyed) expect(parked(13), "the orbital structure stand-in fleet stays in orbit");
            std::vector<std::string> hashes{world.state_sha256()};
            for (unsigned tick = 0; tick < 3; ++tick) hashes.push_back(checked(world.step(executor)).state_sha256);
            const auto joined = hashes.front() + hashes.back();
            if (reference) expect(*reference == joined, "nonwinner return agrees on 1/2/4/8 workers"); else reference = joined;
        }
    }
}
// #8767: which beaten fleet leaves is the departure's own answer: none without a movement setup, a squadron by its living craft
// (WGM-26/118), a defender's win as well as an invader's, a stand-in carried along by a ship, and WGM-99 with no other planet.
void nonwinner_departure_edges() {
    enum class Case { no_movement, defender_wins, stand_in_with_ship, capable_craft, incapable_craft, lost_capable_craft, no_destination };
    for (const auto which : {Case::no_movement, Case::defender_wins, Case::stand_in_with_ship, Case::capable_craft,
        Case::incapable_craft, Case::lost_capable_craft, Case::no_destination}) {
        const auto label = "departure edge " + std::to_string(static_cast<int>(which)) + ": ";
        std::optional<std::string> reference;
        for (const auto workers : eawr::platform::determinism_worker_counts()) {
            const bool squadron = which == Case::capable_craft || which == Case::incapable_craft || which == Case::lost_capable_craft;
            auto setup = galaxy(); auto& movement = *setup.movement;
            // Fleet 12 is the loser's, except where the defender wins; type 5 is a squadron, 6 and 7 are its craft.
            setup.fleets = {{10, 1, 1, {{20, 1}}}, {12, 2, 1, {{40, 1}}}};
            movement.contents.clear();
            if (which == Case::stand_in_with_ship) setup.fleets[1].members.push_back({41, 3});
            if (squadron) {
                setup.fleets[1].members = {{40, 5}};
                for (const gc::TypeId type : {5U, 6U, 7U}) setup.fleet_control->types.push_back({type, false, true, false});
                // The squadron type's own flag says the opposite of its living craft; 7 is always incapable.
                const bool capable = which != Case::incapable_craft;
                movement.types.push_back({5, f(2), f(10), 0, which != Case::capable_craft, true, false, false});
                movement.types.push_back({6, capable ? f(2) : Fixed{}, {}, 0, capable, false, false, false});
                movement.types.push_back({7, {}, {}, 0, false, false, false, false});
                movement.contents = {{40, {{42, 7}, {43, 6}}}};
            }
            if (which == Case::no_destination) {
                setup.planets.resize(1); setup.routes.clear(); movement.planets.resize(1);
                std::erase_if(movement.access, [](const auto& row) { return row.planet != 1; });
            }
            if (which == Case::no_movement) setup.movement.reset();
            auto world = checked(gc::GalacticSession::create(setup));
            eawr::platform::ThreadWorkerAdapter executor(workers);
            campaign::ConflictRecord c; c.id = 91; c.planet = 1; c.invader = 1; c.defender = 2; c.layer = campaign::BattleLayer::space;
            c.forces = {{20, 1, 1, 10}, {40, squadron ? gc::TypeId{5} : gc::TypeId{1}, 2, 12}};
            if (which == Case::stand_in_with_ship) c.forces.push_back({41, 3, 2, 12});
            if (which == Case::lost_capable_craft) c.forces.push_back({43, 6, 2, 12});
            campaign::BattleResult result; result.conflict = c.id; result.winner = which == Case::defender_wins ? 2 : 1;
            for (const auto& force : c.forces) result.forces.push_back({force.id, campaign::ForceDisposition::survived});
            if (which == Case::lost_capable_craft) result.forces.back().disposition = campaign::ForceDisposition::destroyed;
            const auto plan = checked(campaign::plan_tactical_return(c, result, *world.snapshot()));
            const auto told = [&](const eawr::sim::EntityId id) {
                return std::find_if(plan.result.forces.begin(), plan.result.forces.end(), [&](const auto& r) { return r.id == id; })->disposition;
            };
            const bool leaves = which != Case::no_movement && which != Case::incapable_craft
                && which != Case::lost_capable_craft;
            const gc::PlayerId loser = which == Case::defender_wins ? 1 : 2;
            const gc::FleetId fleet = loser == 1 ? 10 : 12; const eawr::sim::EntityId ship = loser == 1 ? 20 : 40;
            expect(plan.result.retreat_player == (leaves ? std::optional<gc::PlayerId>{loser} : std::nullopt)
                && plan.retreat_fleets == (leaves ? std::vector<gc::FleetId>{fleet} : std::vector<gc::FleetId>{}),
                label + "the beaten side retreats exactly when its fleet can depart");
            expect(told(ship) == (leaves ? campaign::ForceDisposition::retreated : campaign::ForceDisposition::survived),
                label + "a fleet that cannot depart is not told as retreated");
            if (which == Case::stand_in_with_ship) expect(told(41) == campaign::ForceDisposition::retreated, label + "the ship takes the stand-in along");
            campaign::TacticalReturnState state;
            okay(campaign::apply_tactical_return(world, c, plan, state, executor));
            const auto snapshot = world.snapshot();
            const auto at = std::find_if(snapshot->fleets().begin(), snapshot->fleets().end(), [&](const auto& row) { return row.id == fleet; });
            expect(at != snapshot->fleets().end(), label + "the beaten fleet lives on");
            if (at != snapshot->fleets().end()) {
                expect(at->motion.transit.has_value() == (leaves && which != Case::no_destination), label + "the fleet moves when it can");
                if (which == Case::stand_in_with_ship) expect(at->members.size() == 2, label + "the departing fleet keeps both members");
                // WGM-99: the departure is cancelled, the retreat still counts and the units still read as retreated.
                if (which == Case::no_destination) expect(at->orbit == 1 && at->retreats == 1, label + "with no other planet the fleet stays in the source orbit");
            }
            std::vector<std::string> hashes{world.state_sha256()};
            if (setup.movement) for (unsigned tick = 0; tick < 3; ++tick) hashes.push_back(checked(world.step(executor)).state_sha256);
            const auto joined = hashes.front() + hashes.back();
            if (reference) expect(*reference == joined, label + "agrees on 1/2/4/8 workers"); else reference = joined;
        }
    }
}
// WST-120 / WGM-55: a story battle's human on neither side can win it. The galaxy counts the defender as beaten: a story
// VICTORY makes only the defender leave, destroying every enemy unit makes both sides leave.
void third_side_story_victory() {
    for (const bool scripted : {true, false}) {
        auto setup = galaxy();
        setup.players = {{1, 1, 0}, {2, 2, 0}, {3, 3, 0}};
        setup.seats = {{{1}, 1, gc::SeatKind::ai, 1, true, 0}, {{2}, 2, gc::SeatKind::ai, 2, true, 0},
            {{3}, 3, gc::SeatKind::human, 0, true, 1}};
        setup.fleets = {{10, 1, 1, {{20, 1}, {22, 1}}}, {12, 2, 1, {{40, 1}, {42, 1}}}};
        setup.movement->contents.clear();
        setup.movement->players.push_back({3, f(1), f(3), false});
        for (const auto& planet : setup.planets) setup.movement->access.push_back({3, planet.id, true, false});
        campaign::ConflictRecord c; c.id = checked(gc::GalacticSession::create(setup)).next_entity_id();
        c.planet = 1; c.invader = 1; c.defender = 2; c.story_plot = "mission.xml";
        // 22 and 42 stay in reserve, so each side still holds a ship at the planet after the battle.
        c.forces = {{20, 1, 1, 10}, {22, 1, 1, 10, campaign::ForceRole::reinforcement}, {40, 1, 2, 12},
            {42, 1, 2, 12, campaign::ForceRole::reinforcement}};
        c.seats = {{{3}, 3}};
        if (scripted) c.tactical.story = tactical::StoryBattleSetup{};
        c.tactical.players = {{1, 1, 1, 1}, {2, 2, 2, 1}, {3, 3, 3, 1}};
        c.tactical.first_free_entity_id = c.id + 2;
        // The human's own ship (no galactic force) keeps the third side alive while the two sides are destroyed.
        for (const auto id : {eawr::sim::EntityId{20}, eawr::sim::EntityId{40}, eawr::sim::EntityId{c.id + 1}}) {
            tactical::UnitState unit; unit.entity_id = id; unit.type_id = 1; unit.owner = id == 20 ? 1 : id == 40 ? 2 : 3;
            c.tactical.units.push_back(unit);
        }
        auto rules = content(c); rules.retreat.reset();
        rules.victory.contenders = rules.victory.controlled_players = {1, 2, 3};
        rules.victory.humans = {3};
        std::vector<std::string> reference;
        for (const auto workers : eawr::platform::determinism_worker_counts()) {
            eawr::platform::ThreadWorkerAdapter executor(workers);
            auto game = checked(campaign::GameSession::create(setup)); hero(game);
            okay(game.stage_battle(c, rules, eawr::campaign::ScriptRequirement::none));
            std::vector<std::string> hashes{checked(game.step(executor)).state_hash.get()};
            std::uint64_t sequence{};
            std::optional<campaign::BattleResult> result;
            for (unsigned tick = 1; tick <= 900 && !result; ++tick) {
                if (tick == 1 && scripted) {
                    okay(game.submit({{game.completed_tick(), {3}, ++sequence},
                        envelope(c, {{0, 3, 1}, {}, tactical::ScriptStoryPayload{tactical::StoryCommand::victory, 3, false}})}));
                }
                if (tick == 1 && !scripted) {
                    okay(game.submit({{game.completed_tick(), {3}, ++sequence},
                        envelope(c, {{0, 3, 1}, {20}, tactical::DamagePayload{f(1000)}})}));
                    okay(game.submit({{game.completed_tick(), {3}, ++sequence},
                        envelope(c, {{0, 3, 2}, {40}, tactical::DamagePayload{f(1000)}})}));
                }
                game.scramble_storage_for_testing();
                const auto stepped = checked(game.step(executor)); hashes.push_back(stepped.state_hash.get());
                if (stepped.result) result = stepped.result;
            }
            const std::string label = scripted ? "third-side story VICTORY: " : "third side left alone: ";
            expect(result && result->winner == 3, label + "the battle ends with the third side as winner");
            expect(game.mode() == campaign::SessionMode::galaxy, label + "the return reaches the galaxy");
            expect(result && (scripted ? result->retreat_player == 2U : !result->retreat_player || result->retreat_player == 2U),
                label + "only the defender can be the retreating player");
            const auto snapshot = game.galaxy().snapshot();
            const auto leaving = [&](const gc::FleetId id) {
                const auto at = std::find_if(snapshot->fleets().begin(), snapshot->fleets().end(),
                    [&](const auto& fleet) { return fleet.id == id; });
                return at != snapshot->fleets().end() && at->motion.transit.has_value();
            };
            expect(leaving(12), label + "the defender's fleet leaves");
            expect(leaving(10) == !scripted, label + (scripted ? "the invader stays" : "the invader's fleet leaves too"));
            if (reference.empty()) reference = hashes; else expect(hashes == reference, label + "agrees on 1/2/4/8 workers");
        }
    }
    // A third side that withdraws moves nothing; an ordinary battle still refuses a winner that is neither side.
    auto setup = galaxy(); setup.players.push_back({3, 3, 0});
    setup.movement->players.push_back({3, f(1), f(1), false});
    for (const auto& planet : setup.planets) setup.movement->access.push_back({3, planet.id, true, false});
    const auto world = checked(gc::GalacticSession::create(setup));
    campaign::ConflictRecord c; c.id = 91; c.planet = 1; c.invader = 1; c.defender = 2;
    c.forces = {{20, 1, 1, 10}}; c.tactical.players = {{1, 1, 1, 1}, {2, 2, 2, 1}, {3, 3, 3, 1}};
    campaign::BattleResult result; result.conflict = c.id; result.winner = 3;
    result.forces = {{20, campaign::ForceDisposition::survived}};
    expect(!campaign::plan_tactical_return(c, result, *world.snapshot()), "an ordinary battle names one of its two sides");
    c.story_plot = "mission.xml"; result.winner = 1; result.retreat_player = 3;
    const auto withdrawn = checked(campaign::plan_tactical_return(c, result, *world.snapshot()));
    expect(withdrawn.retreat_fleets.empty() && withdrawn.invader_retreat_fleets.empty(), "a third side's withdrawal moves no fleet");
}
void battle_only_story_victory() {
    // A story VICTORY can name a faction that is no side of the battle: the battle map gave it its own player (5), which the
    // galaxy does not list. The return reads it as the galaxy's player of that faction (3).
    constexpr gc::PlayerId battle_only = 5;
    auto setup = galaxy();
    setup.players = {{1, 1, 0}, {2, 2, 0}, {3, 3, 0}, {4, 4, 0}}; // 4: the neutral player control needs
    setup.seats = {{{1}, 1, gc::SeatKind::human, 0, true, 1}, {{2}, 2, gc::SeatKind::ai, 1, true, 0},
        {{3}, 3, gc::SeatKind::ai, 2, true, 0}};
    setup.fleets = {{10, 1, 1, {{20, 1}}}, {12, 2, 1, {{40, 1}}}};
    setup.movement->contents.clear();
    for (const gc::PlayerId id : {3U, 4U}) {
        setup.movement->players.push_back({id, f(1), f(3), false});
        for (const auto& planet : setup.planets) setup.movement->access.push_back({id, planet.id, true, false});
    }
    setup.control.emplace(); auto& control = *setup.control;
    control.change_seconds = f(7); control.max_ground_forces = 10;
    control.routes = {{4, f(1)}};
    control.players = {{1, false, true, 1}, {2, false, true, 2}, {3, false, false, 3}, {4, true, false, 4}};
    for (const auto& a : control.players) for (const auto& b : control.players)
        control.relations.push_back({a.player, b.player, a.player == b.player});
    control.types = {{1, 0, false, false}, {2, 0, false, true}};
    for (const auto& planet : setup.planets) {
        gc::ControlPlanet row; row.planet = planet.id; row.type = 100 + planet.id; row.surface_accessible = true;
        control.planets.push_back(row);
    }
    campaign::ConflictRecord c; c.id = checked(gc::GalacticSession::create(setup)).next_entity_id();
    c.planet = 1; c.invader = 1; c.defender = 2; c.story_plot = "mission.xml";
    c.forces = {{20, 1, 1, 10}, {40, 1, 2, 12}};
    c.seats = {{{1}, 1}};
    c.tactical.story = tactical::StoryBattleSetup{};
    c.tactical.players = {{1, 1, 1, 1}, {2, 2, 2, 1}, {battle_only, battle_only, eawr::battle::faction_id("Outsiders"), 1}};
    c.tactical.first_free_entity_id = c.id + 2;
    for (const auto id : {eawr::sim::EntityId{20}, eawr::sim::EntityId{40}, eawr::sim::EntityId{c.id + 1}}) {
        tactical::UnitState unit; unit.entity_id = id; unit.type_id = 1;
        unit.owner = id == 20 ? 1 : id == 40 ? 2 : battle_only;
        c.tactical.units.push_back(unit);
    }
    auto rules = content(c); rules.retreat.reset();
    rules.victory.contenders = rules.victory.controlled_players = {1, 2, battle_only};
    rules.victory.humans = {1};
    std::vector<std::string> reference;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = checked(campaign::GameSession::create(setup)); hero(game);
        game.set_story_identities({}, {{1, "Rebels"}, {2, "Imperials"}, {3, "Outsiders"}});
        okay(game.stage_battle(c, rules, eawr::campaign::ScriptRequirement::none));
        std::vector<std::string> hashes{checked(game.step(executor)).state_hash.get()};
        okay(game.submit({{game.completed_tick(), {1}, 1},
            envelope(c, {{0, 1, 1}, {}, tactical::ScriptStoryPayload{tactical::StoryCommand::victory, battle_only, false}})}));
        std::optional<campaign::BattleResult> result;
        for (unsigned tick = 1; tick <= 900 && !result; ++tick) {
            const auto stepped = checked(game.step(executor)); hashes.push_back(stepped.state_hash.get());
            if (stepped.result) result = stepped.result;
        }
        expect(result && result->winner == 3, "a battle-only winner returns as its faction's galactic player");
        expect(game.mode() == campaign::SessionMode::galaxy, "the battle-only victory reaches the galaxy");
        if (reference.empty()) reference = hashes; else expect(hashes == reference, "battle-only victory agrees on 1/2/4/8 workers");
    }
    // Empire mission 4, isolated from the campaign walk. The map made the Pirates side 4, already
    // somebody else's number on the galaxy map. Only campaign player 3 may lose its AI.
    namespace st = gc::story;
    namespace foc = eawr::script::foc;
    namespace auth = eawr::script::authoritative;
    using Real = eawr::script::numeric::LuaNumber;
    c.tactical.players.back() = {4, 4, eawr::battle::faction_id("Pirates"), 1};
    c.tactical.units.back().owner = 4;
    rules.victory.contenders = rules.victory.controlled_players = {1, 2, 4};
    const eawr::platform::ThreadWorkerAdapter executor(1);
    auto game = checked(campaign::GameSession::create(setup)); hero(game);
    st::Config config; config.factions = {{"EMPIRE", 1}, {"REBELS", 2}, {"PIRATES", 3}, {"NEUTRAL", 4}};
    st::SubPlotDef parent; parent.name = "PARENT.XML"; parent.owner = 1; parent.active = true;
    okay(game.install_story(config, {{1, parent.name}}, {parent}));
    game.set_story_identities({}, {{1, "Empire"}, {2, "Rebels"}, {3, "Pirates"}, {4, "Neutral"}});
    st::SubPlotDef mission; mission.name = "MISSION.XML"; mission.active = true;
    st::EventDef change; change.name = "HANDOVER"; change.type = "STORY_ELAPSED"; change.params[0] = {"0"};
    change.reward_type = "SWITCH_CONTROL"; change.reward_params[0] = {"Pirates"}; change.reward_params[1] = {"Human"};
    auto finish = change; finish.name = "FINISH"; finish.reward_type = "VICTORY";
    finish.reward_params[0] = {"Empire"}; finish.reward_params[1] = {"1"};
    mission.events = {change, finish};
    game.set_story_missions({{mission.name, {mission}}});
    campaign::GameSession::BattleAiTypes controllers{{1, "HUMAN"}, {2, "REBEL_AI"}, {3, "NONE"}, {4, "NEUTRAL_AI"}};
    auto expected = controllers; expected.at(3) = "HUMAN";
    *game.ai_control_switch_slot() = [&](gc::PlayerId player, std::string_view type) {
        controllers.at(player) = type;
        return eawr::core::Result<std::string>::success({});
    };
    campaign::GameSession::ConflictLayerServices layer;
    layer.content = [&](const auto&) { return eawr::core::Result<tactical::TacticalContent>::success(rules); };
    campaign::GameSession::ChildConfigurator bind;
    layer.scripts = [&](const auto& conflict) {
        const auto hooks = checked(game.story_battle_hooks(conflict)).value();
        foc::AiSetup host;
        host.players = {{1, "EMPIRE", false, false, ""}, {2, "REBELS", false, false, ""}, {4, "PIRATES", false, true, "NONE"}};
        host.story_plots = hooks.link; host.switches_control = hooks.switches_control; host.wrap_engine = hooks.wrap;
        foc::AiType ship; ship.name = "SHIP"; ship.type_id = 1;
        host.content.types = {ship};
        host.bounds = foc::AiBounds{-Real(1000), Real(1000), Real(1000), -Real(1000)};
        host.xml = {{"data/xml/gameconstants.xml", "<Root><AI_SpaceEvaluatorRegionSize>1000</AI_SpaceEvaluatorRegionSize></Root>"},
            {"data/xml/ai/players/none.xml", "<AIPlayerType><Name>None</Name><SpaceFreeStoreScript>Idle</SpaceFreeStoreScript></AIPlayerType>"}};
        auto prepared = checked(foc::prepare_session(host, {
            {"Data/Scripts/Library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end"},
            {"Data/Scripts/FreeStore/Idle.lua", "function Base_Definitions() ServiceRate=0 end function main() end"}}));
        bind = std::move(prepared.bind);
        return eawr::core::Result<auth::ScriptScheduler>::success(std::move(prepared.scripts));
    };
    layer.configure = [&](auto& child) { return bind(child); };
    okay(game.install_conflict_layer(campaign::BattleLayer::space, std::move(layer)));
    okay(game.stage_battle(c, rules));
    std::optional<campaign::BattleResult> result;
    for (unsigned tick = 0; tick < 90 && !result; ++tick) result = checked(game.step(executor)).result;
    expect(result && game.mode() == campaign::SessionMode::galaxy && controllers == expected,
        "the Pirates alone return to the campaign without AI after the mission 4 handover");
}
// The same id rule for the rest of the return: kill credit moves to the faction's galactic player, and a battle-only
// player's credit ledger is dropped.
void battle_only_return_ids() {
    auto setup = galaxy();
    setup.players.push_back({3, 3, 0}); // the neutral player control needs
    setup.movement->players.push_back({3, f(1), f(3), false});
    for (const auto& planet : setup.planets) setup.movement->access.push_back({3, planet.id, true, false});
    setup.control.emplace(); auto& control = *setup.control;
    control.change_seconds = f(7); control.max_ground_forces = 10; control.routes = {{4, f(1)}};
    control.players = {{1, false, true, 1}, {2, false, true, 2}, {3, true, false, 3}};
    for (const auto& a : control.players) for (const auto& b : control.players)
        control.relations.push_back({a.player, b.player, a.player == b.player});
    control.types = {{1, 0, false, false}, {2, 0, false, true}, {3, 0, false, false}};
    for (const auto& planet : setup.planets) {
        gc::ControlPlanet row; row.planet = planet.id; row.type = 100 + planet.id; row.surface_accessible = true;
        control.planets.push_back(row);
    }
    const auto world = checked(gc::GalacticSession::create(setup));
    // 5 is no galactic id. 2 is one, but of another faction: the map numbers its players after the highest side id.
    struct Case { gc::PlayerId battle_only; const char* faction; gc::PlayerId galactic; };
    for (const auto& row : {Case{5, "Imperials", 2}, Case{2, "Outsiders", 3}}) {
        campaign::ConflictRecord c;
        c.tactical.players = {{1, 1, eawr::battle::faction_id("Rebels"), 1},
            {row.battle_only, row.battle_only, eawr::battle::faction_id(row.faction), 1}};
        campaign::TacticalReturnPlan plan;
        plan.result.winner = row.battle_only; plan.result.superweapon_killer = row.battle_only;
        plan.result.forces = {{20, campaign::ForceDisposition::destroyed, row.battle_only}};
        plan.killers = {{20, row.battle_only}};
        plan.result.credits = {{1, f(10)}, {row.battle_only, f(20)}};
        campaign::GameSession::BattleAiTypes controllers{{row.battle_only, "REPLACEMENT"}};
        campaign::to_galactic_players(*world.snapshot(), c, {{1, "Rebels"}, {2, "Imperials"}, {3, "Outsiders"}}, plan, &controllers);
        expect(controllers == campaign::GameSession::BattleAiTypes{{row.galactic, "REPLACEMENT"}},
            "the switched stand-in returns by faction even when its number belongs to another player");
        expect(plan.result.winner == row.galactic && plan.result.superweapon_killer == row.galactic
                && plan.result.forces[0].final_blow_player == row.galactic && plan.killers[0].killer == row.galactic,
            "every battle-only id returns as its faction's galactic player");
        expect(plan.result.credits.size() == 1 && plan.result.credits[0].player == 1, "a battle-only ledger is dropped");
    }
}
// WST-134: the post-battle resolution of a linked space mission, after its ordinary return.
void linked_resolution_return() {
    constexpr std::uint8_t destroy_ai = 0, retreat_player = 1, retreat_ai = 2;
    struct Case {
        const char* name; std::optional<std::uint8_t> resolution; gc::PlayerId invader, winner; bool escaped{};
        bool human_stays, enemy_stays, enemy_gone;
    };
    const Case cases[] = {
        {"RETREAT_PLAYER", retreat_player, 1, 1, false, false, true, false},
        {"RETREAT_AI", retreat_ai, 1, 1, false, true, false, false},
        {"DESTROY_AI", destroy_ai, 1, 1, false, true, false, true},
        {"RETREAT_PLAYER after the defender escaped", retreat_player, 1, 1, true, false, true, false},
        {"RETREAT_PLAYER, the human defends", retreat_player, 2, 1, false, false, false, false},
        {"RETREAT_PLAYER, the human loses", retreat_player, 1, 2, false, false, true, false},
        {"DESTROY_AI, the human loses", destroy_ai, 1, 2, false, false, true, false},
        {"an ordinary battle", std::nullopt, 1, 1, false, true, false, false},
    };
    for (const auto& item : cases) {
        const std::string label = std::string(item.name) + ": ";
        std::optional<std::string> reference;
        for (const auto workers : eawr::platform::determinism_worker_counts()) {
            auto setup = galaxy();
            // Player 2: a ship, and a transport with its passenger. Player 3, no side of the battle: one ship.
            setup.players.push_back({3, 3, 0});
            setup.fleets = {{10, 1, 1, {{20, 1}}}, {11, 1, 2, {{30, 1}}}, {12, 2, 1, {{40, 1}, {41, 4}}}, {14, 3, 1, {{50, 1}}}};
            setup.planets[0].owner = 2; setup.planets[1].owner = 1;
            setup.fleet_control->types.push_back({4, true, true, false});
            setup.movement->types.push_back({4, f(2), f(10), 0, true, false, false, false, true});
            setup.movement->contents = {{41, {{42, 3}}}};
            setup.movement->players.push_back({3, f(1), f(1), false});
            for (const auto& planet : setup.planets) setup.movement->access.push_back({3, planet.id, true, false});
            setup.player_economy = gc::PlayerEconomySetup{{{1, f(100), f(10000), 0, 0}, {2, f(100), f(10000), 0, 0}, {3, f(100), f(150), 0, 0}}};
            setup.census.emplace();
            for (const gc::TypeId type : {1U, 2U, 3U, 4U}) { gc::CensusType row; row.type = type; row.authored_price = f(type * 100); setup.census->types.push_back(row); }
            setup.rules.fiscal_cycle_frames = 1000;
            setup.fiscal.emplace(); setup.fiscal->credit_cap_per_planet = f(1000);
            setup.production.emplace(); setup.production->maximum_human_queue = 5;
            for (const auto& player : setup.players) {
                setup.census->players.push_back({player.player_id, 100, false, {}});
                setup.fiscal->players.push_back({player.player_id, true, player.player_id == 2 ? Fixed::from_raw(Fixed::scale / 2) : f(1)});
                gc::ProductionPlayer row; row.player = player.player_id; row.human = player.player_id == 1; row.pay_as_you_go = !row.human;
                row.uses_population_cap = row.human; row.population_capacity = f(100); setup.production->players.push_back(row);
            }
            for (const auto& planet : setup.planets) {
                setup.fiscal->planets.push_back({planet.id, f(1)});
                gc::PlanetProduction row; row.planet = planet.id; row.target_owner = planet.owner; row.enabled = true;
                row.maximum_space_level = 5; row.ground_slots = 3; row.space_slots = 3; setup.production->planets.push_back(row);
            }
            for (const auto& fleet : setup.fleets) {
                for (const auto& member : fleet.members) {
                    gc::CensusObject row; row.id = member.id; row.original_type = row.current_type = member.type; row.owner = fleet.owner;
                    row.planet = fleet.orbit; row.container = fleet.id;
                    row.combat_role = member.type == 4 ? gc::ActorCombatRole::transport : gc::ActorCombatRole::ordinary;
                    setup.census->objects.push_back(row);
                }
            }
            {
                gc::CensusObject passenger; passenger.id = 42; passenger.original_type = passenger.current_type = 3; passenger.owner = 2;
                passenger.planet = 1; passenger.container = 41; passenger.combat_role = gc::ActorCombatRole::ordinary; setup.census->objects.push_back(passenger);
            }
            std::sort(setup.census->objects.begin(), setup.census->objects.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
            auto world = checked(gc::GalacticSession::create(setup));
            eawr::platform::ThreadWorkerAdapter executor(workers);
            campaign::ConflictRecord c; c.id = 91; c.planet = 1; c.invader = item.invader; c.defender = item.invader == 1 ? 2 : 1;
            c.forces = {{20, 1, 1, 10}};
            if (item.resolution) c.linked_mission_options = {1, 1, 1, 0, 0, *item.resolution, 1, 1};
            campaign::BattleResult result; result.conflict = c.id; result.winner = item.winner;
            result.forces = {{20, campaign::ForceDisposition::survived}};
            if (item.escaped) result.retreat_player = c.defender;
            const auto plan = checked(campaign::plan_tactical_return(c, result, *world.snapshot()));
            campaign::TacticalReturnState state;
            okay(campaign::apply_tactical_return(world, c, plan, state, executor));
            std::vector<eawr::sim::EntityId> heroes;
            okay(campaign::apply_linked_resolution(world, c, item.winner, [&](const campaign::ConflictForce& hero, const auto removed) {
                heroes.push_back(hero.id);
                expect(hero.owner == 2 && hero.parent == 41 && hero.hero
                    && std::vector<eawr::sim::EntityId>(removed.begin(), removed.end()) == std::vector<eawr::sim::EntityId>{40, 41, 42, 50},
                    label + "the passenger is offered to the hero return with everything that leaves");
                return eawr::core::Result<std::vector<eawr::sim::EntityId>>::success({});
            }, executor));
            const auto snapshot = world.snapshot();
            const auto find = [&](const gc::FleetId id) {
                return std::find_if(snapshot->fleets().begin(), snapshot->fleets().end(), [&](const auto& fleet) { return fleet.id == id; });
            };
            const auto parked = [&](const gc::FleetId id) { const auto at = find(id); return at != snapshot->fleets().end() && at->orbit == 1 && !at->motion.transit; };
            const auto gone = [&](const gc::FleetId id) { return find(id) == snapshot->fleets().end(); };
            expect(parked(10) == item.human_stays && !gone(10), label + "the human's fleet " + (item.human_stays ? "stays" : "leaves"));
            if (!item.human_stays && !gone(10)) expect(find(10)->motion.transit && find(10)->motion.transit->path.back() == 2,
                label + "the human's fleet heads for the planet where another fleet of its player is");
            expect(parked(12) == item.enemy_stays && gone(12) == item.enemy_gone, label + "the enemy's fleet "
                + (item.enemy_gone ? "is removed" : item.enemy_stays ? "stays" : "leaves"));
            expect(gone(14) == item.enemy_gone && parked(14) != item.enemy_gone, label + "only DESTROY_AI touches a third player's fleet");
            expect(heroes == (item.enemy_gone ? std::vector<eawr::sim::EntityId>{42} : std::vector<eawr::sim::EntityId>{}),
                label + "only a removed transport's passenger can return as a hero");
            const auto& accounts = snapshot->player_economy()->players;
            expect(accounts[0].credits == f(100) && accounts[1].credits == (item.enemy_gone ? f(350) : f(100))
                && accounts[2].credits == (item.enemy_gone ? f(150) : f(100)),
                label + "the removed ships and transports are paid back at their build cost times the owner's credit multiplier, up to the credit cap, their passengers are not");
            const auto parties = campaign::resolve_conflict_parties(nullptr, {.admitted = &c});
            if (item.resolution && item.winner == 1) expect(!campaign::build_control_battle_return(c, plan.result, parties, 0, true).clear_space_structures,
                label + "the planet's space structures stay");
            std::vector<std::string> hashes{world.state_sha256()};
            for (unsigned tick = 0; tick < 3; ++tick) hashes.push_back(checked(world.step(executor)).state_sha256);
            const auto joined = hashes.front() + hashes.back();
            if (reference) expect(*reference == joined, label + "agrees on 1/2/4/8 workers"); else reference = joined;
        }
    }
}
// #9990 / WGM-58 / WGM-188: a retreating owner of the planet's starbase takes the planet's space specials (the yards) with it.
void retreat_clears_space_structures() {
    const auto build = [&](const campaign::BattleLayer layer, const std::optional<gc::PlayerId> retreat, const std::uint32_t level,
        const gc::PlayerId station_owner, const bool fleet = true) {
        campaign::ConflictRecord conflict; conflict.id = 5; conflict.planet = 1; conflict.invader = 1; conflict.defender = 2;
        conflict.layer = layer; conflict.station_owner = station_owner;
        campaign::BattleResult result; result.conflict = conflict.id; result.winner = 1; result.retreat_player = retreat;
        const auto parties = campaign::resolve_conflict_parties(nullptr, {.admitted = &conflict});
        return campaign::build_control_battle_return(conflict, result, parties, level, fleet);
    };
    const auto space = campaign::BattleLayer::space;
    expect(build(space, 2, 0, 0).clear_space_structures, "the retreating defender whose starbase ends at level 0 clears the yards");
    const auto living = build(space, 2, 3, 0);
    expect(living.clear_space_structures && living.station_level == 0, "a station that survived goes with its retreating owner (#10023)");
    const auto fleetless = build(space, 2, 3, 0, false);
    expect(!fleetless.clear_space_structures && fleetless.station_level == 3, "a retreat with no fleet writes nothing of its own (WGM-58)");
    const auto forfeited = build(space, 2, 0, 0, false);
    expect(!forfeited.clear_space_structures && forfeited.station_level == 0, "a forfeited station is still lost, the yards stay");
    const auto attacker = build(space, 1, 3, 0);
    expect(!attacker.clear_space_structures && attacker.station_level == 3, "an attacker's retreat keeps the base and the yards");
    const auto held = build(space, std::nullopt, 3, 0);
    expect(!held.clear_space_structures && held.station_level == 3, "a return with no retreat keeps the station's level (WGM-57)");
    expect(!build(campaign::BattleLayer::land, 2, 0, 0).clear_space_structures, "a land return clears no space structures");
    expect(build(space, 3, 0, 3).clear_space_structures && !build(space, 2, 0, 3).clear_space_structures,
        "the starbase owner is the retreater that clears, when it is not the defender (WGM-202)");
    const auto allied = build(space, 2, 3, 3);
    expect(!allied.clear_space_structures && allied.station_level == 3, "a defender's retreat leaves an ally's living base (co-op side)");
}
void stock_faction_retreat() {
    namespace dg = eawr::data::galactic;
    struct XmlTree {
        std::filesystem::path root = std::filesystem::temp_directory_path() /
            ("eawr-retreat-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        ~XmlTree() { eawr::testing::remove_temp_directory(root); }
    } tree;
    std::filesystem::create_directories(tree.root / "XML");
    const auto write = [&](const std::string& file, const std::string_view text) {
        std::ofstream out(tree.root / "XML" / file); out << text;
    };
    for (const auto* registry : {"GameObjectFiles", "HardpointDataFiles", "CampaignFiles", "SFXEventFiles"})
        write(std::string(registry) + ".xml", "<Files/>");
    write("FactionFiles.xml", "<Faction_Files><File>Factions.xml</File></Faction_Files>");
    write("GameObjectFiles.xml", "<Game_Object_Files><File>Objects.xml</File></Game_Object_Files>");
    write("Objects.xml", R"xml(<Types>
        <GroundCompany Name="ScoutGroup">
            <Is_Homogeneous>No</Is_Homogeneous>
            <Ignore_For_Reoptimization> ScoutUnit </Ignore_For_Reoptimization>
        </GroundCompany>
        <GroundInfantry Name="ScoutUnit"/>
        <GroundCompany Name="SeparateGroup"><Is_Homogeneous>No</Is_Homogeneous></GroundCompany>
        <GroundCompany Name="CombinedGroup"><Is_Homogeneous>Yes</Is_Homogeneous></GroundCompany>
        <GroundCompany Name="DefaultGroup"/>
        </Types>)xml");
    // Two differently named factions exercise overrides, omission and request eligibility.
    const auto factions = [&](const std::string_view second_tags) {
        write("Factions.xml", std::string(R"xml(<Factions>
            <Faction Name="First"><Is_Playable>Yes</Is_Playable><Space_Retreat_Countdown_Seconds>1.125</Space_Retreat_Countdown_Seconds>
                <Space_Retreat_Pursue_Max_Speed_Mod_Factor>3.0</Space_Retreat_Pursue_Max_Speed_Mod_Factor>
                <Space_Retreat_Units_Damaged_Mod_Factor>4.0</Space_Retreat_Units_Damaged_Mod_Factor></Faction>
            <Faction Name="Second">)xml") + std::string(second_tags) + "</Faction></Factions>");
    };
    write("GameConstants.xml", R"xml(<GameConstants><Default_Hero_Respawn_Time>1</Default_Hero_Respawn_Time>
        <Space_Retreat_Attrition_Factor>0</Space_Retreat_Attrition_Factor>
        <Space_Retreat_Allowed_Countdown_Seconds>0</Space_Retreat_Allowed_Countdown_Seconds></GameConstants>)xml");
    const std::vector<eawr::vfs::MountSpec> mounts{{"synthetic", tree.root, "data", {}}};
    dg::GalacticData data;
    for (const auto* name : {"First", "Second", "Neutral"}) {
        dg::Faction faction; faction.name = name; faction.is_neutral = std::string_view(name) == "Neutral";
        data.factions.push_back(faction);
    }
    dg::Planet planet; planet.name = "Place"; planet.galactic_position = dg::Position{};
    planet.behaviors = {"PLANET"}; data.planets.push_back(planet);
    dg::Campaign authored; authored.name = "Synthetic"; authored.locations = {"Place"}; authored.planets = authored.locations;
    data.campaigns.push_back(authored);
    data.constants = {{"MaximumFleetMovementDistance", "10", f(10)}, {"Fiscal_Cycle_Time_In_Secs", "1", f(1)}};
    eawr::units::GalacticType ship; ship.name = "RenamedWell"; ship.object_class = "SpaceUnit"; ship.hyperspace_capable = true;
    auto other = ship; other.name = "RenamedOther";
    eawr::units::GalacticTypeTable types; types.types = {ship, other};
    campaign::CampaignSetupOptions options;
    options.players = {{{1, 1, 0}, "First", true}, {{2, 2, 0}, "Second", true}, {{3, 3, 0}, "Neutral", true}};
    options.types = {{1, "RenamedWell"}, {3, "RenamedOther"}};
    eawr::units::GalacticType company; company.name = "ScoutGroup"; company.object_class = "GroundCompany";
    auto scout = ship; scout.name = "ScoutUnit"; scout.object_class = "GroundInfantry";
    types.types.push_back(scout);
    options.types.push_back({4, scout.name});
    company.company_units = {ship.name, scout.name};
    types.types.push_back(company);
    options.types.push_back({5, company.name});
    // The setup also binds a company absent from the catalog. It contributes no return rules.
    for (const auto* name : {"SeparateGroup", "CombinedGroup", "DefaultGroup", "MissingGroup"}) {
        company.name = name;
        types.types.push_back(company);
        options.types.push_back({options.types.back().id + 1, company.name});
    }
    const auto plan = checked(campaign::plan_campaign_setup(data, types, authored.name, options));
    for (const auto second_tags : {"<Is_Playable>Yes</Is_Playable>", "<Is_Playable>No</Is_Playable>", ""}) {
        factions(second_tags);
        const auto files = checked(eawr::vfs::Vfs::mount(mounts));
        const bool playable = std::string_view(second_tags) == "<Is_Playable>Yes</Is_Playable>";
        const auto catalog = checked(eawr::data::load_catalog(files, eawr::data::Profile::foc));
        const auto services = checked(campaign::prepare_stock_tactical_return(files, catalog.catalog, plan));
        const auto c = conflict(galaxy());
        auto binding = content(c);
        okay(services.bind(c, binding));
        expect(binding.motion.companies.threshold == Fixed::from_raw(Fixed::scale / 2), "omitted transport threshold defaults to half");
        auto land = c; land.layer = campaign::BattleLayer::land;
        auto ground = content(land);
        okay(services.bind(land, ground));
        expect(ground.motion.companies.excluded == std::vector<gc::TypeId>{6}
            && ground.motion.companies.support_types == std::map<gc::TypeId, gc::TypeId>{{5, 4}},
            "named support overrides Is_Homogeneous No, which excludes the untagged company");
        const auto& rules = binding.retreat->rules;
        expect(rules.players[0].countdown_frames == 33, "WR-86 XML override truncates fractional seconds times FPS");
        expect(rules.players[1].countdown_frames == 479, "WR-86 omitted countdown uses 15.99 seconds times 30 FPS, truncated");
        expect(rules.players[1].playable == playable, "WR-87 omitted or false playability remains retreat ineligible");
        const auto& mods = binding.retreat->faction_mods;
        expect(mods.size() == 2 && mods[0] == tactical::RetreatFactionMods{1, f(3), f(4)}
            && mods[1] == tactical::RetreatFactionMods{2, f(1), f(1)},
            "WR-91/WR-92 each battle player's authored retreat factors are read from its faction, an omitted tag reads 1.0");
        std::vector<std::string> reference;
        for (const auto workers : eawr::platform::determinism_worker_counts()) {
            eawr::platform::ThreadWorkerAdapter executor(workers);
            auto session = checked(tactical::TacticalSession::create(c.tactical, binding));
            tactical::RetreatState request;
            expect(tactical::request_retreat(rules, request, 2, tactical::RetreatAction::start, 0, {}, binding.retreat->actors)
                == (playable ? tactical::RetreatRefusal::none : tactical::RetreatRefusal::faction),
                "WR-87 faction eligibility is checked at the retreat request");
            okay(session.submit({{0, 2, 1}, {}, tactical::RetreatPayload{tactical::RetreatAction::start}}));
            std::vector<std::string> hashes{checked(session.step(executor)).state_sha256};
            expect(session.completed_tick() == 1 && !session.outcome(),
                "WR-87 battle advances with a participant that omits retreat tags");
            expect(session.retreat_state().phase == (playable ? tactical::RetreatPhase::countdown : tactical::RetreatPhase::idle),
                "WR-86/87 defaulted playable countdown starts; non-playable request leaves battle idle");
            if (playable) expect(session.retreat_state().deadline == 479, "WR-86 native request uses the defaulted countdown");
            else {
                okay(session.submit({{1, 1, 1}, {}, tactical::RetreatPayload{tactical::RetreatAction::start}}));
                hashes.push_back(checked(session.step(executor)).state_sha256);
                expect(session.retreat_state().player == 1 && session.retreat_state().deadline == 34,
                    "WR-87 rejected faction does not block the playable opponent's authored countdown");
            }
            const auto log = checked(tactical::parse_replay(checked(tactical::write_replay(session.record()))));
            auto replayed = checked(tactical::TacticalSession::from_replay(log, binding));
            for (const auto& hash : hashes) expect(checked(replayed.step(executor)).state_sha256 == hash,
                "WR-86/87 parsed replay reproduces defaulted countdown and faction refusal");
            auto restored = checked(tactical::TacticalSession::from_replay(log, binding));
            okay(restored.load_checkpoint_state(checked(session.save_checkpoint_state())));
            expect(restored.state_sha256() == session.state_sha256(), "WR-86/87 checkpoint restores the current countdown");
            for (unsigned tick = 0; tick < 4; ++tick) {
                session.scramble_storage_for_testing();
                hashes.push_back(checked(session.step(executor)).state_sha256);
                expect(checked(restored.step(executor)).state_sha256 == hashes.back(), "WR-86/87 checkpoint continuation matches");
            }
            if (reference.empty()) reference = hashes;
            else expect(hashes == reference, "WR-86/87 every tick agrees on 1/2/4/8 workers");
        }
    }
}
// WR-43: only an owned object with the TACTICAL_SUPER_WEAPON behaviour forbids the retreat. The conflict's recorded ship of the
// Super category (WGT-20) does not by itself, so a mod's hero city ship may leave.
void superweapon_retreat(const campaign::StockTacticalReturnServices& services) {
    auto c = conflict(galaxy());
    c.superweapon = 40; // the defender's ship, of the Super category
    const auto bound = [&](const std::optional<tactical::TypeId> weapon) {
        auto binding = content(c);
        if (weapon) {
            tactical::CombatProfile profile; profile.type_id = *weapon; profile.tactical_super_weapon.emplace();
            binding.combat.profiles.push_back(profile);
        }
        okay(services.bind(c, binding));
        return binding;
    };
    const auto category = bound(std::nullopt), behaviour = bound(tactical::TypeId{3}); // type 3: the invader's 21, 25 and station
    expect(category.retreat->superweapons.empty(), "WR-43: the Super category alone gives no superweapon that forbids a retreat");
    std::vector<std::string> reference;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        const auto refusal = [](const tactical::TacticalSession& session, const tactical::PlayerId player) {
            const auto views = session.retreat_views();
            return std::find_if(views.begin(), views.end(), [&](const auto& row) { return row.player == player; })->refusal;
        };
        auto city = checked(tactical::TacticalSession::create(c.tactical, category));
        expect(refusal(city, 1) == tactical::RetreatRefusal::none && refusal(city, 2) == tactical::RetreatRefusal::none,
            "WR-43: the owner of a Super-category ship without the behaviour may retreat");
        okay(city.submit({{0, 2, 1}, {}, tactical::RetreatPayload{tactical::RetreatAction::start}}));
        hashes.push_back(checked(city.step(executor)).state_sha256);
        expect(city.retreat_state().phase == tactical::RetreatPhase::countdown && city.retreat_state().player == 2,
            "WR-43: that owner's retreat starts");
        auto weapon = checked(tactical::TacticalSession::create(c.tactical, behaviour));
        expect(refusal(weapon, 1) == tactical::RetreatRefusal::superweapon,
            "WR-43: the owner of an object with the behaviour may not retreat, also when the enemy's Super ship is the recorded one");
        expect(refusal(weapon, 2) == tactical::RetreatRefusal::none, "WR-43: the enemy of a superweapon may retreat");
        okay(weapon.submit({{0, 1, 1}, {}, tactical::RetreatPayload{tactical::RetreatAction::start}}));
        hashes.push_back(checked(weapon.step(executor)).state_sha256);
        expect(weapon.retreat_state().phase == tactical::RetreatPhase::idle, "WR-43: the superweapon owner's request is refused");
        for (const auto id : {eawr::sim::EntityId{21}, eawr::sim::EntityId{25}, c.station}) okay(weapon.stage_remove(id));
        expect(refusal(weapon, 1) == tactical::RetreatRefusal::none, "WR-43: losing the last superweapon frees its owner's retreat");
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "WR-43: superweapon retreat gates agree on 1/2/4/8 workers");
    }
    c.tactical.campaign.emplace();
    c.tactical.campaign->reserves = {{22, 3, 1, false, 0, {}}};
    const auto reserve = bound(tactical::TypeId{3});
    expect(std::count(reserve.retreat->superweapons.begin(), reserve.retreat->superweapons.end(), eawr::sim::EntityId{22}) == 1,
        "WR-43: a superweapon in reserve is known, and forbids the retreat once it is deployed");
    // DEV-43: the prompt too offers the retreat to the owner of a Super-category ship.
    eawr::units::UnitTables tables; tables.campaign_scene = true;
    eawr::units::UnitType plain; plain.id = "RenamedWell"; plain.xml_type = "SpaceUnit";
    eawr::units::UnitType armed; armed.id = "RenamedOther"; armed.xml_type = "SpaceUnit"; armed.tactical_super_weapon.emplace();
    tables.units = {plain, armed}; tables.rebuild_unit_name_index();
    campaign::ConflictRecord pending; pending.id = 5; pending.invader = 1; pending.defender = 2;
    pending.forces = {{101, 1, 1}, {102, 3, 2}};
    expect(campaign::pending_retreat_gate(checked(services.pending_retreat(pending, tables)), 1).offered,
        "WR-43: the prompt offers the retreat to the owner of a Super-category ship without the behaviour");
}
void stock_interdiction() {
    namespace dg = eawr::data::galactic;
    struct XmlTree {
        std::filesystem::path root = std::filesystem::temp_directory_path() /
            ("eawr-retreat-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        ~XmlTree() { eawr::testing::remove_temp_directory(root); }
    } tree;
    std::filesystem::create_directories(tree.root / "XML");
    const auto write = [&](const std::string& file, const std::string_view text) {
        std::ofstream out(tree.root / "XML" / file); out << text;
    };
    for (const auto* registry : {"GameObjectFiles", "HardpointDataFiles", "CampaignFiles", "SFXEventFiles"})
        write(std::string(registry) + ".xml", "<Files/>");
    write("FactionFiles.xml", "<Faction_Files><File>Factions.xml</File></Faction_Files>");
    write("Factions.xml", R"xml(<Factions>
        <Faction Name="First"><Is_Playable>Yes</Is_Playable><Space_Retreat_Countdown_Seconds>1</Space_Retreat_Countdown_Seconds></Faction>
        <Faction Name="Second"><Is_Playable>Yes</Is_Playable><Space_Retreat_Countdown_Seconds>1</Space_Retreat_Countdown_Seconds></Faction>
        </Factions>)xml");
    write("GameConstants.xml", R"xml(<GameConstants><Default_Hero_Respawn_Time>1</Default_Hero_Respawn_Time>
        <Space_Retreat_Attrition_Factor>0</Space_Retreat_Attrition_Factor>
        <Space_Retreat_Allowed_Countdown_Seconds>0</Space_Retreat_Allowed_Countdown_Seconds></GameConstants>)xml");
    const std::vector<eawr::vfs::MountSpec> mounts{{"synthetic", tree.root, "data", {}}};
    const auto files = checked(eawr::vfs::Vfs::mount(mounts));
    const auto catalog = checked(eawr::data::load_catalog(files, eawr::data::Profile::foc));
    dg::GalacticData data;
    for (const auto* name : {"First", "Second", "Neutral"}) {
        dg::Faction faction; faction.name = name; faction.is_neutral = std::string_view(name) == "Neutral";
        data.factions.push_back(faction);
    }
    dg::Planet planet; planet.name = "Place"; planet.galactic_position = dg::Position{};
    planet.behaviors = {"PLANET"}; data.planets.push_back(planet);
    dg::Campaign authored; authored.name = "Synthetic"; authored.locations = {"Place"}; authored.planets = authored.locations;
    data.campaigns.push_back(authored);
    data.constants = {{"MaximumFleetMovementDistance", "10", f(10)}, {"Fiscal_Cycle_Time_In_Secs", "1", f(1)}};
    eawr::units::GalacticType ship; ship.name = "RenamedWell"; ship.object_class = "SpaceUnit"; ship.hyperspace_capable = true;
    auto other = ship; other.name = "RenamedOther";
    eawr::units::GalacticTypeTable types; types.types = {ship, other};
    campaign::CampaignSetupOptions options;
    options.players = {{{1, 1, 0}, "First", true}, {{2, 2, 0}, "Second", true}, {{3, 3, 0}, "Neutral", true}};
    options.types = {{1, "RenamedWell"}, {3, "RenamedOther"}};
    const auto plan = checked(campaign::plan_campaign_setup(data, types, authored.name, options));
    for (const auto& [seconds, expected] : std::array<std::pair<std::string_view, std::uint32_t>, 4>{{
            {"-2.5", 0}, {"text", 0}, {"2.5", 75}, {"999999999999999999999", UINT32_MAX}}}) {
        for (const auto factor : {"-2", "3"}) {
            write("GameConstants.xml", "<GameConstants><Default_Hero_Respawn_Time>1</Default_Hero_Respawn_Time>"
                "<Space_Retreat_Attrition_Factor>" + std::string(factor) + "</Space_Retreat_Attrition_Factor>"
                "<Space_Retreat_Allowed_Countdown_Seconds>" + std::string(seconds)
                + "</Space_Retreat_Allowed_Countdown_Seconds><Transport_Refill_Threshold>0.75</Transport_Refill_Threshold></GameConstants>");
            // The VFS indexes loose-file sizes at mount time; refresh after rewriting the fixture.
            const auto numeric_files = checked(eawr::vfs::Vfs::mount(mounts));
            const auto parsed = checked(campaign::prepare_stock_tactical_return(numeric_files, catalog.catalog, plan));
            auto probe = conflict(galaxy()); auto bound = content(probe);
            okay(parsed.bind(probe, bound));
            expect(bound.motion.companies.threshold == Fixed::from_raw(3 * Fixed::scale / 4), "mod transport threshold is bound");
            expect(bound.retreat && bound.retreat->rules.lockout_frames == expected,
                "LSA-37 countdown accepts negative/text/fraction/overflow with bounded frame conversion");
            expect(bound.retreat && bound.retreat->attrition_factor == (std::string_view(factor) == "-2" ? f(0) : f(1)),
                "LSA-39 unit float clamps to zero or one");
        }
    }
    write("GameConstants.xml", "<GameConstants><Default_Hero_Respawn_Time>1</Default_Hero_Respawn_Time>"
        "<Space_Retreat_Attrition_Factor>0</Space_Retreat_Attrition_Factor>"
        "<Space_Retreat_Allowed_Countdown_Seconds>0</Space_Retreat_Allowed_Countdown_Seconds></GameConstants>");
    const auto reset_files = checked(eawr::vfs::Vfs::mount(mounts));
    const auto services = checked(campaign::prepare_stock_tactical_return(reset_files, catalog.catalog, plan));
    superweapon_retreat(services);
    auto c = conflict(galaxy());
    c.tactical.first_free_entity_id = 100;
    c.tactical.players.push_back({3, 2, 3, 1}); // allied observer must not receive prevention
    c.tactical.campaign.emplace();
    c.tactical.campaign->players = {{1, {}, 20}, {2, {}, 20}, {3, {}, 20}};
    for (auto& player : c.tactical.campaign->players) player.credit_cap = f(100);
    c.tactical.campaign->reserves = {{22, 3, 1, false, 0, {}}};
    tactical::UnitState second; second.entity_id = 41; second.type_id = 1; second.owner = 2;
    second.position = {f(10000), {}, {}}; c.tactical.units.push_back(second);
    std::sort(c.tactical.units.begin(), c.tactical.units.end(), [](const auto& a, const auto& b) { return a.entity_id < b.entity_id; });
    auto binding = content(c);
    tactical::AbilityProfile well; well.kind = tactical::AbilityKind::interdict; well.disable_movement = true;
    binding.abilities.profiles.front().abilities.push_back(well); // slot 1, never assume primary
    binding.abilities.profiles.front().gravity_well_hardpoints = {0};
    binding.durability.profiles.front().hardpoints = {{tactical::HardpointRole::other, true, f(50)}};
    binding.economy.campaign = true; binding.economy.players = c.tactical.campaign->players;
    binding.economy.campaign_population = {{1, 1}, {3, 0}};
    binding.economy.heroes = {{3, 1, {}}}; // authored purchase-to-tactical deployment mapping
    okay(services.bind(c, binding));
    expect(binding.retreat->prevention.size() == 4, "WIN-03: GC binder covers renamed deployed and reserve types with authored slots");
    for (const auto& source : binding.retreat->prevention) {
        expect(source.ability_slot == 1, "WIN-03: only INTERDICT slot binds, unrelated ability does not");
        expect(source.enemies == (source.unit == 40 || source.unit == 41
            ? std::vector<tactical::PlayerId>{1} : std::vector<tactical::PlayerId>{2, 3}),
            "WIN-03: recipients follow enemy teams, including every enemy player and excluding allies");
    }
    auto invalid = binding; invalid.retreat->prevention.push_back({999, 1, {2}});
    expect(!tactical::TacticalSession::create(c.tactical, invalid), "unknown absent prevention actor remains invalid");
    invalid = binding; invalid.retreat->prevention.back().ability_slot = 99;
    expect(!tactical::TacticalSession::create(c.tactical, invalid), "unbound prevention ability slot remains invalid");
    {
        auto passive_setup = c.tactical;
        auto passive = binding;
        passive.retreat->prevention.clear();
        passive_setup.units.front().contained.front().type_id = 777;
        auto second_carrier = std::find_if(passive_setup.units.begin(), passive_setup.units.end(),
            [](const auto& unit) { return unit.entity_id == 25; });
        tactical::CarriedObject second_rider; second_rider.entity_id = 26; second_rider.type_id = 777; second_rider.parent = 25;
        second_carrier->contained.push_back(second_rider);
        tactical::CommandBonusProfile source;
        source.type = 777; source.battlefield = true; source.retreat_prevention = true;
        source.enabled_players = {1}; source.bonus.applicable = {777};
        passive.economy.command_bonuses.push_back(source);
        std::vector<std::string> reference_passive;
        for (const auto workers : eawr::platform::determinism_worker_counts()) {
            eawr::platform::ThreadWorkerAdapter executor(workers);
            auto session = checked(tactical::TacticalSession::create(passive_setup, passive));
            const auto refusal = [&](const tactical::PlayerId player) {
                const auto views = session.retreat_views();
                return std::find_if(views.begin(), views.end(), [&](const auto& row) { return row.player == player; })->refusal;
            };
            expect(refusal(1) == tactical::RetreatRefusal::prevention && refusal(2) == tactical::RetreatRefusal::none,
                "WRP-02: a carried source blocks its own player, not the enemy");
            okay(session.submit({{0, 1, 1}, {}, tactical::RetreatPayload{tactical::RetreatAction::start}}));
            std::vector<std::string> hashes{checked(session.step(executor)).state_sha256};
            expect(session.retreat_state().phase == tactical::RetreatPhase::idle,
                "WRP-02: owner retreat request is refused");
            auto restored = checked(tactical::TacticalSession::create(passive_setup, passive));
            okay(restored.load_checkpoint_state(checked(session.save_checkpoint_state())));
            for (int tick = 0; tick < 3; ++tick) {
                hashes.push_back(checked(session.step(executor)).state_sha256);
                expect(checked(restored.step(executor)).state_sha256 == hashes.back(), "WRP-03: checkpoint continues with source");
            }
            okay(session.stage_remove(20));
            expect(refusal(1) == tactical::RetreatRefusal::prevention,
                "WRP-03: a second bearer continues to prevent retreat");
            okay(session.stage_remove(25));
            expect(refusal(1) == tactical::RetreatRefusal::none,
                "WRP-03: removing the last carried source releases its owner");
            // Construct the otherwise unreachable WRP-04 boundary: the source is
            // present after an escape has already begun. Keep the real checkpoint
            // ledger and replace only its encoded retreat state.
            auto escape_setup = passive_setup;
            escape_setup.cinematic_seats = {{1, false}, {2, false}, {3, false}};
            auto escaped = checked(tactical::TacticalSession::create(escape_setup, passive));
            auto bytes = checked(escaped.save_checkpoint_state());
            const auto idle = tactical::encode_retreat_state(escaped.retreat_state());
            tactical::RetreatState flight; flight.phase = tactical::RetreatPhase::escaping;
            flight.player = 1; flight.deadline = 1; flight.cinematic_duration = 150; flight.actors = {20};
            const auto flying = tactical::encode_retreat_state(flight);
            std::vector<std::uint8_t> needle(8, 0); needle[0] = static_cast<std::uint8_t>(idle.size());
            needle.insert(needle.end(), idle.begin(), idle.end());
            const auto position = std::search(bytes.begin(), bytes.end(), needle.begin(), needle.end());
            expect(position != bytes.end() && std::search(position + 1, bytes.end(), needle.begin(), needle.end()) == bytes.end(),
                "WRP-04: checkpoint contains one retreat state");
            const auto offset = static_cast<std::size_t>(position - bytes.begin());
            bytes.erase(bytes.begin() + offset, bytes.begin() + offset + needle.size());
            std::vector<std::uint8_t> replacement(8, 0); replacement[0] = static_cast<std::uint8_t>(flying.size());
            replacement.insert(replacement.end(), flying.begin(), flying.end());
            bytes.insert(bytes.begin() + offset, replacement.begin(), replacement.end());
            okay(escaped.load_checkpoint_state(bytes));
            const auto flight_views = escaped.retreat_views();
            expect(std::find_if(flight_views.begin(), flight_views.end(), [](const auto& row) { return row.player == 1; })->refusal
                == tactical::RetreatRefusal::prevention, "WRP-04: source remains active during an already-started escape");
            while (escaped.retreat_state().phase == tactical::RetreatPhase::escaping && escaped.completed_tick() < 200)
                checked(escaped.step(executor));
            const auto escaped_units = escaped.units();
            expect(escaped.retreat_state().phase == tactical::RetreatPhase::escaped
                && std::any_of(escaped_units.begin(), escaped_units.end(), [](const auto& unit) { return unit.entity_id == 20; }),
                "WRP-04: escaping bearer remains until battle teardown");
            // The checkpoint's command-source row starts with rider and host IDs.
            // The battle-decided gate masks prevention after escape, so inspect
            // that retained row directly at the terminal boundary.
            std::vector<std::uint8_t> source_ids;
            for (const std::uint64_t id : {23ULL, 20ULL})
                for (unsigned byte = 0; byte < 8; ++byte)
                    source_ids.push_back(static_cast<std::uint8_t>(id >> (8 * byte)));
            const auto terminal = checked(escaped.save_checkpoint_state());
            const auto source_row = std::search(terminal.begin(), terminal.end(), source_ids.begin(), source_ids.end());
            expect(source_row != terminal.end()
                && std::search(source_row + 1, terminal.end(), source_ids.begin(), source_ids.end()) == terminal.end(),
                "WRP-04: escaped rider's source remains in the ledger until teardown");
            auto destroyed = checked(tactical::TacticalSession::create(passive_setup, passive));
            okay(destroyed.stage_remove(20));
            okay(destroyed.submit({{0, 1, 1}, {25}, tactical::DamagePayload{f(10000)}}));
            checked(destroyed.step(executor));
            const auto destroyed_views = destroyed.retreat_views();
            const auto owner_view = std::find_if(destroyed_views.begin(), destroyed_views.end(),
                [](const auto& row) { return row.player == 1; });
            expect(owner_view->refusal == tactical::RetreatRefusal::none,
                "WRP-03: destruction of the last rider with its carrier removes prevention");
            std::vector<std::uint8_t> destroyed_source_ids;
            for (const std::uint64_t id : {26ULL, 25ULL})
                for (unsigned byte = 0; byte < 8; ++byte)
                    destroyed_source_ids.push_back(static_cast<std::uint8_t>(id >> (8 * byte)));
            const auto after_destruction = checked(destroyed.save_checkpoint_state());
            expect(std::search(after_destruction.begin(), after_destruction.end(), destroyed_source_ids.begin(),
                destroyed_source_ids.end()) == after_destruction.end(),
                "WRP-03: destroyed rider's source is removed from the ledger");
            // WRP-03 (debug build): a hero rider dies with its carrier and is never re-homed. Only upgrade
            // dummies relocate (WGT-51, WGT-116), and those are held in the economy ledgers, not carried here.
            {
                auto split = checked(tactical::TacticalSession::create(passive_setup, passive));
                okay(split.submit({{0, 1, 1}, {25}, tactical::DamagePayload{f(10000)}}));
                checked(split.step(executor));
                const auto remaining = split.units();
                const auto first_carrier = std::find_if(remaining.begin(), remaining.end(),
                    [](const auto& unit) { return unit.entity_id == 20; });
                expect(std::none_of(remaining.begin(), remaining.end(), [](const auto& unit) { return unit.entity_id == 25; })
                    && first_carrier != remaining.end() && first_carrier->contained.size() == 1
                    && first_carrier->contained.front().entity_id == 23,
                    "WRP-03: a destroyed carrier's hero rider is not re-homed to the other eligible flagship");
                const auto split_views = split.retreat_views();
                expect(std::find_if(split_views.begin(), split_views.end(), [](const auto& row) { return row.player == 1; })->refusal
                    == tactical::RetreatRefusal::prevention, "WRP-03: the surviving carrier's own rider keeps its source");
                const auto ledger_row = [](const std::uint64_t rider, const std::uint64_t host) {
                    std::vector<std::uint8_t> ids;
                    for (const std::uint64_t id : {rider, host})
                        for (unsigned byte = 0; byte < 8; ++byte) ids.push_back(static_cast<std::uint8_t>(id >> (8 * byte)));
                    return ids;
                };
                const auto saved = checked(split.save_checkpoint_state());
                const auto has_row = [&](const std::vector<std::uint8_t>& ids) {
                    return std::search(saved.begin(), saved.end(), ids.begin(), ids.end()) != saved.end();
                };
                expect(has_row(ledger_row(23, 20)) && !has_row(ledger_row(26, 25)) && !has_row(ledger_row(26, 20)),
                    "WRP-03: the dead rider's source is gone and no source moved to the other carrier");
            }
            if (reference_passive.empty()) reference_passive = hashes;
            else expect(hashes == reference_passive, "WRP-02: passive source matches at 1/2/4/8 workers");
        }
    }
    std::vector<std::string> reference;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto session = checked(tactical::TacticalSession::create(c.tactical, binding));
        std::vector<std::string> hashes;
        std::uint64_t sequence{};
        const auto advance = [&] {
            session.scramble_storage_for_testing(); hashes.push_back(checked(session.step(executor)).state_sha256);
        };
        const auto step = [&](const tactical::PlayerId player, tactical::CommandPayload payload,
            std::vector<eawr::sim::EntityId> units = {}) {
            okay(session.submit({{session.completed_tick(), player, ++sequence}, std::move(units), std::move(payload)}));
            advance();
        };
        const auto refusal = [&](const tactical::PlayerId player) {
            const auto views = session.retreat_views();
            return std::find_if(views.begin(), views.end(), [&](const auto& row) { return row.player == player; })->refusal;
        };
        expect(refusal(1) == tactical::RetreatRefusal::none && refusal(2) == tactical::RetreatRefusal::none,
            "inactive wells and undeployed reserves permit retreat");
        step(2, tactical::AbilityPayload{tactical::AbilityKind::interdict, tactical::AbilityAction::activate}, {40, 41});
        expect(refusal(1) == tactical::RetreatRefusal::prevention && refusal(2) == tactical::RetreatRefusal::none,
            "active wells block the enemy regardless of distance, without blocking their owner");
        step(1, tactical::RetreatPayload{tactical::RetreatAction::start});
        expect(session.retreat_state().phase == tactical::RetreatPhase::idle, "prevented GC retreat request is refused");
        step(2, tactical::AbilityPayload{tactical::AbilityKind::interdict, tactical::AbilityAction::deactivate}, {40});
        expect(refusal(1) == tactical::RetreatRefusal::prevention, "second source survives first source switch-off");
        step(2, tactical::DamagePayload{f(1000), 0}, {41});
        advance(); // existing ability lifecycle consumes generator loss on its next service
        expect(refusal(1) == tactical::RetreatRefusal::none, "WHD-04: generator loss releases the last active source");
        step(2, tactical::AbilityPayload{tactical::AbilityKind::interdict, tactical::AbilityAction::activate}, {40});
        expect(refusal(1) == tactical::RetreatRefusal::prevention, "surviving source can resume prevention");
        step(2, tactical::DamagePayload{f(1000)}, {40});
        expect(refusal(1) == tactical::RetreatRefusal::none, "destroying the last active source releases retreat");
        step(1, tactical::ReinforcePayload{3, {f(-500), {}, {}}, 22});
        const auto deployed = session.units();
        expect(std::any_of(deployed.begin(), deployed.end(), [](const auto& unit) { return unit.entity_id == 22 && unit.type_id == 1; }),
            "reserve deploys as its authored alternate tactical type with persistent identity");
        expect(refusal(2) == tactical::RetreatRefusal::none, "deployed but inactive reserve does not prevent retreat");
        for (unsigned frame = 0; session.arrivals().contains(22) && frame < 200; ++frame) advance();
        expect(!session.arrivals().contains(22), "reserve completes arrival before manual ability activation");
        step(1, tactical::AbilityPayload{tactical::AbilityKind::interdict, tactical::AbilityAction::activate}, {22});
        const auto activated = session.ability_state(22);
        expect(activated && activated->slots.size() == 2 && activated->slots[1].active,
            "later-deployed reserve's authored INTERDICT activation succeeds");
        expect(refusal(2) == tactical::RetreatRefusal::prevention, "later-deployed reserve supplies active enemy prevention");
        step(1, tactical::AbilityPayload{tactical::AbilityKind::interdict, tactical::AbilityAction::deactivate}, {22});
        expect(refusal(2) == tactical::RetreatRefusal::none, "reserve switch-off removes only its source");
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "GC active and reserve interdiction hashes match at 1/2/4/8 workers");
    }
}
// #10201 (TP-03a): a reinforcement call-in made while a campaign battle is paused runs between two session ticks, in the child's
// paused frame, and the galaxy's recording runs it again at the same point.
void paused_battle_call_in() {
    auto c = conflict(galaxy()); c.tactical.first_free_entity_id = 51;
    c.tactical.campaign.emplace();
    auto& campaign_setup = *c.tactical.campaign;
    campaign_setup.players = {{1, {}, 20}, {2, {}, 20}};
    for (auto& player : campaign_setup.players) player.credit_cap = f(100);
    tactical::CarriedObject passenger; passenger.entity_id = 50; passenger.type_id = 3;
    passenger.parent = 22; passenger.named_hero = true;
    campaign_setup.reserves = {{22, 1, 1, false, 0, {passenger}}};
    auto binding = content(c); binding.economy.campaign = true;
    binding.economy.players = campaign_setup.players;
    binding.economy.campaign_population = {{1, 1}, {3, 0}};
    eawr::sim::InlineExecutor executor;
    const auto reserve_order = [&](const std::uint64_t tick, const std::uint64_t sequence, const bool paused) {
        auto order = envelope(c, {{0, 1, 1}, {}, tactical::ReinforcePayload{1, {f(-500), {}, {}}, 22}});
        order.paused = paused;
        return gc::GameCommand{{tick, {1}, sequence}, order};
    };
    const auto deployed = [](const campaign::GameSession& game) {
        const auto units = game.battle()->units();
        return std::any_of(units.begin(), units.end(), [](const auto& unit) { return unit.entity_id == 22; });
    };
    const auto start = [&](const gc::GalacticSetup& setup) {
        auto game = checked(campaign::GameSession::create(setup)); okay(game.stage_battle(c, binding, campaign::ScriptRequirement::none));
        return game;
    };
    // The flag is part of the command's wire form; a plain command has none.
    {
        const auto flagged = reserve_order(0, 1, true), plain = reserve_order(0, 1, false);
        const auto layer = gc::layer_of(flagged.payload);
        expect(gc::opcode_of(flagged.payload) == (gc::opcode_of(plain.payload) | gc::tactical_paused_flag)
            && gc::decode_payload(layer, gc::opcode_of(flagged.payload), gc::encode_payload(flagged.payload)) == std::optional(flagged.payload)
            && gc::decode_payload(layer, gc::opcode_of(plain.payload), gc::encode_payload(plain.payload)) == std::optional(plain.payload)
            && !gc::decode_payload(layer, gc::tactical_paused_flag, gc::encode_payload(flagged.payload))
            && !gc::decode_payload(layer, 0x200U | gc::opcode_of(plain.payload), gc::encode_payload(plain.payload)),
            "the paused flag rides as bit 8 of the tactical opcode and nothing else is accepted");
    }
    auto game = start(galaxy());
    std::vector<std::string> hashes{checked(game.step(executor)).state_hash.get()};
    const auto tick = game.completed_tick(), child_tick = game.battle()->completed_tick();
    expect(!deployed(game), "the reserve is not in the battle yet");
    expect(!game.submit(reserve_order(tick, 1, true)), "a paused-frame call-in is serviced, never queued");
    const auto ran = checked(game.service_paused_battle(reserve_order(tick, 1, true)));
    expect(ran && deployed(game) && game.completed_tick() == tick && game.battle()->completed_tick() == child_tick
        && game.battle()->arrivals().contains(22),
        "the call-in made while paused creates the unit at once, and no tick runs");
    {
        const auto record = game.record();
        expect(record.final_tick_count == tick + 1 && record.commands.size() == 1
            && std::get<gc::TacticalLayerCommand>(record.commands.front().payload).paused,
            "the recording lists the paused call-in and ends after its tick");
    }
    // A save made in the paused frame keeps the battle as it stands, with the call-in already made: it loads to the same state,
    // saves the same bytes, and goes on to the hashes of the session it was saved from.
    const auto identities = eawr::checkpoint::game_identities(galaxy());
    const auto saved = checked(eawr::checkpoint::save_game_checkpoint(game, identities));
    for (unsigned step = 0; step < 3; ++step) hashes.push_back(checked(game.step(executor)).state_hash.get());
    expect(deployed(game) && game.battle()->completed_tick() == child_tick + 3, "the battle goes on from the paused frame");
    {
        eawr::checkpoint::GameLoadOptions options; options.script_requirement = campaign::ScriptRequirement::none;
        options.content = [&](const auto&) { return eawr::core::Result<tactical::TacticalContent>::success(binding); };
        auto loaded = checked(eawr::checkpoint::load_game_checkpoint(saved, identities, options, executor));
        expect(deployed(loaded.session) && loaded.session.completed_tick() == tick && loaded.session.battle()->completed_tick() == child_tick,
            "a save made in the paused frame loads with the call-in made");
        expect(checked(eawr::checkpoint::save_game_checkpoint(loaded.session, identities)) == saved,
            "a loaded paused-frame save saves the same bytes");
        for (std::size_t i = 1; i < hashes.size(); ++i)
            expect(checked(loaded.session.step(executor)).state_hash.get() == hashes[i],
                "a battle loaded from a paused-frame save goes on to the saved session's hashes");
        expect(loaded.session.battle()->units().size() == game.battle()->units().size(),
            "the call-in is not made a second time after the load");
    }
    // The recording runs the call-in before the commands of its tick and reaches the same hashes.
    auto replayed = checked(campaign::GameSession::from_recording(game.recording(), [&](const auto&) {
        return eawr::core::Result<tactical::TacticalContent>::success(binding);
    }, {}, campaign::ScriptRequirement::none));
    for (std::size_t i = 0; i < hashes.size(); ++i) {
        const auto stepped = checked(replayed.step(executor));
        expect(stepped.state_hash.get() == hashes[i], "the recording reproduces the paused call-in's hashes");
        if (i == 1) expect(deployed(replayed) && replayed.battle()->completed_tick() == child_tick + 1,
            "the replay creates the unit in its tick, before that tick's world service");
    }
    // A session that cannot take it in the paused frame says so and changes nothing; the ordinary command still works there.
    auto controlled_setup = galaxy(); controlled_setup.seat_control.emplace();
    controlled_setup.seat_control->teams = {{1, {1}, false}};
    controlled_setup.seat_control->controllers = {{1, gc::FactionControl::human, gc::FactionControl::ai, {}, {}},
        {2, gc::FactionControl::ai, gc::FactionControl::ai, {}, {}}};
    auto controlled = start(controlled_setup);
    checked(controlled.step(executor));
    const auto refused = checked(controlled.service_paused_battle(reserve_order(controlled.completed_tick(), 1, true)));
    expect(!refused && !deployed(controlled) && controlled.record().commands.empty() && controlled.record().final_tick_count == controlled.completed_tick(),
        "a seat-controlled session keeps the call-in for its tick");
}
std::optional<std::string> game_root() {
    return eawr::testing::game_root();
}
void installed() {
    const auto root = game_root();
    if (!root) { eawr::testing::skip_installed("SKIPPED: installed return bindings need game data\n", 0, std::cout); return; }
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto* folder : {"corruption", "GameData"}) mounts.push_back(checked(eawr::vfs::resolve_manifest_mount(folder, std::filesystem::path(*root) / folder / "Data")).mount);
    const auto filesystem = checked(eawr::vfs::Vfs::mount(mounts));
    const auto catalog = checked(eawr::data::load_catalog(filesystem, eawr::data::Profile::foc));
    auto data = checked(eawr::data::galactic::load_galactic_data(filesystem, catalog.catalog));
    const auto types = eawr::units::galactic_type_table(catalog.catalog);
    eawr::data::galactic::Campaign authored; authored.name = "ReturnFixture"; authored.locations = {"Shola", "Kamino"}; authored.planets = authored.locations; authored.starting_active_player = "Rebel";
    authored.starting_tech_levels = {{"Rebel", 0}, {"Empire", 0}}; authored.max_tech_levels = {{"Rebel", 5}, {"Empire", 5}}; data.campaigns.push_back(authored);
    campaign::CampaignSetupOptions options; options.seed = 123; options.solo_reference_human = 1;
    options.players = {{{1, 1, 0}, "Rebel", true}, {{2, 2, 0}, "Empire", true}, {{3, 3, 0}, "Neutral", true}};
    options.seats = {{{1}, 1, gc::SeatKind::human, 0, true, 1}, {{2}, 2, gc::SeatKind::ai, 1, true, 0}};
    for (const auto& type : types.types) options.types.push_back({eawr::assets::object_type_crc(type.name), type.name});
    std::sort(options.types.begin(), options.types.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    const auto plan = checked(campaign::plan_campaign_setup(data, types, authored.name, options));
    const auto services = checked(campaign::prepare_stock_tactical_return(filesystem, catalog.catalog, plan));
    campaign::ConflictRecord c; c.invader = 1; c.defender = 2;
    const auto reserve_type = std::find_if(types.types.begin(), types.types.end(), [](const auto& type) { return type.hyperspace_capable.value_or(false); });
    expect(reserve_type != types.types.end(), "stock fixture has a hyperspace-capable reserve type");
    if (reserve_type == types.types.end()) return;
    const auto reserve_id = eawr::assets::object_type_crc(reserve_type->name);
    c.forces = {{101, reserve_id, 1, 0, campaign::ForceRole::reinforcement},
        {102, reserve_id, 1, 0, campaign::ForceRole::reinforcement}};
    c.forces.back().carrier = 101;
    c.tactical.campaign.emplace();
    tactical::CarriedObject passenger; passenger.entity_id = 102; passenger.type_id = reserve_id; passenger.named_hero = true;
    c.tactical.campaign->reserves = {{101, reserve_id, 1, false, 0, {passenger}}};
    tactical::TacticalContent binding; okay(services.bind(c, binding));
    expect(binding.retreat && binding.retreat->rules.lockout_frames > 0 && binding.retreat->rules.players.size() == 2
        && binding.retreat->flight_qualified, "stock authored countdowns bind qualified base locomotion");
    expect(binding.retreat && binding.retreat->actors.size() == 1 && binding.retreat->actors.front().id == 101
        && binding.retreat->actors.front().carries_named_hero,
        "stock binder includes reserve roots, excludes passengers and protects their recorded named heroes");
    expect(binding.retreat && binding.retreat->prevention.empty(), "types without authored INTERDICT have no prevention sources");
    // DEV-43: the pending-prompt rules read the same authored INTERDICT from the effective tables, not from a unit list: an enemy
    // Interdictor Cruiser in the battle blocks the other side's retreat and is named; a unit held in reserve does not.
    {
        const auto space = checked(campaign::prepare_stock_space_entry(filesystem, catalog.catalog, data, types, plan));
        const auto interdictor = eawr::assets::object_type_crc("Interdictor_Cruiser"), frigate = eawr::assets::object_type_crc("Nebulon_B_Frigate");
        const bool known = std::any_of(types.types.begin(), types.types.end(), [](const auto& type) { return type.name == "Interdictor_Cruiser"; });
        expect(known, "the stock fixture has an Interdictor Cruiser type");
        if (known) {
            campaign::ConflictRecord pending; pending.id = 5; pending.invader = 1; pending.defender = 2;
            pending.forces = {{101, interdictor, 2}, {102, frigate, 1}};
            const auto rules = checked(space->pending_retreat(pending));
            const auto invader = std::find_if(rules.sides.begin(), rules.sides.end(), [](const auto& row) { return row.player == 1; });
            const auto defender = std::find_if(rules.sides.begin(), rules.sides.end(), [](const auto& row) { return row.player == 2; });
            expect(invader != rules.sides.end() && defender != rules.sides.end() && invader->enemy_source == 101 && defender->enemy_source == 0,
                "the authored INTERDICT of an enemy unit blocks the other side only and names its force");
            const auto gate = campaign::pending_retreat_gate(rules, 1);
            expect(!gate.offered && gate.refusal == campaign::PendingRetreatRefusal::enemy_interdict && gate.source == 101,
                "the stock Interdictor Cruiser refuses the enemy's retreat at the prompt");
            pending.forces[0].role = campaign::ForceRole::reinforcement;
            const auto reserve = checked(space->pending_retreat(pending));
            expect(std::all_of(reserve.sides.begin(), reserve.sides.end(), [](const auto& row) { return row.enemy_source == 0; }),
                "an Interdictor Cruiser held in reserve is not in the battle and blocks nothing");
            pending.forces[0].role = campaign::ForceRole::deployed; pending.forces[0].type = frigate; pending.forces[0].id = 103;
            const auto plain = checked(space->pending_retreat(pending));
            expect(std::all_of(plain.sides.begin(), plain.sides.end(), [](const auto& row) { return row.enemy_source == 0 && !row.own_prevention; }),
                "units without an INTERDICT or retreat-prevention ability block nothing");
            // a side's forfeit flag says it has a deployed object a retreat would give up; a reserve is not in the battle.
            const auto forfeits = [](const campaign::PendingRetreatRules& set, const unsigned player) {
                const auto row = std::find_if(set.sides.begin(), set.sides.end(), [&](const auto& side) { return side.player == player; });
                return row != set.sides.end() && row->forfeit_assets;
            };
            expect(forfeits(plain, 1) && forfeits(plain, 2) && forfeits(reserve, 1) && !forfeits(reserve, 2),
                "a side with a deployed object has something to forfeit; a side with only a reserve has not");
            // #13093: only the planet's station is there, and at the prompt no force stands for it.
            pending.forces = {{102, frigate, 1}}; pending.station_level = 1; pending.station_owner = 2;
            const auto alone = checked(space->pending_retreat(pending));
            expect(forfeits(alone, 2) && campaign::pending_retreat_gate(alone, 2).offered, "the station alone lets its owner forfeit");
        }
    }
    // #9634 (owner): any retreat-preventing source of the effective tables disables the ENEMY side's Retreat at the prompt, mod
    // data included. The fixture is a mod's table: two stock-bound hyperspace-capable types, one carrying an enabled
    // `retreat_prevention` ability (WRP-01) and no INTERDICT. The bearer's own side stays refused too, as the in-battle gate
    // (WRP-02/04) refuses its own player's retreat while its source is present; that is the only own-side gate.
    {
        std::vector<std::string> mobile;
        for (const auto& type : types.types) if (type.hyperspace_capable.value_or(false)) mobile.push_back(type.name);
        expect(mobile.size() >= 2, "stock fixture has two hyperspace-capable types for the mod table");
        if (mobile.size() >= 2) {
            const auto plain_id = eawr::assets::object_type_crc(mobile[0]), source_id = eawr::assets::object_type_crc(mobile[1]);
            const auto offer = [&](const eawr::units::UnitTables& mod, const campaign::ConflictRecord& pending, const unsigned player) {
                const auto rules = checked(services.pending_retreat(pending, mod));
                return campaign::pending_retreat_gate(rules, player);
            };
            const auto table = [&](const bool enabled, const bool interdict) {
                eawr::units::UnitTables mod; mod.campaign_scene = true;
                eawr::units::UnitType plain; plain.id = mobile[0]; plain.xml_type = "SpaceUnit";
                eawr::units::UnitType source; source.id = mobile[1]; source.xml_type = "SpaceUnit";
                if (interdict) { eawr::units::Ability ability; ability.type = "INTERDICT"; ability.authored_type = "Interdict"; source.abilities.push_back(ability); }
                else source.production.retreat_prevention = {{"Mod_Retreat", enabled}};
                mod.units = {plain, source}; mod.rebuild_unit_name_index();
                return mod;
            };
            const auto conflict_of = [&](const unsigned source_side) {
                campaign::ConflictRecord pending; pending.id = 5; pending.invader = 1; pending.defender = 2;
                pending.forces = {{101, plain_id, source_side == 1 ? 2U : 1U}, {102, source_id, source_side}};
                return pending;
            };
            using Refusal = campaign::PendingRetreatRefusal;
            for (const unsigned bearer : {1U, 2U}) {
                const unsigned enemy = bearer == 1 ? 2U : 1U;
                const auto pending = conflict_of(bearer);
                for (const bool interdict : {false, true}) {
                    const auto mod = table(true, interdict);
                    const auto rules = checked(services.pending_retreat(pending, mod));
                    const auto side = [&](const unsigned player) { return *std::find_if(rules.sides.begin(), rules.sides.end(), [&](const auto& row) { return row.player == player; }); };
                    expect(side(enemy).enemy_source == 102 && side(bearer).enemy_source == 0,
                        interdict ? "an enemy INTERDICT source blocks the opposing side only"
                                  : "an enemy enabled retreat-prevention source (no INTERDICT) blocks the opposing side only");
                    const auto blocked = offer(mod, pending, enemy);
                    expect(!blocked.offered && blocked.refusal == Refusal::enemy_interdict && blocked.source == 102,
                        interdict ? "the INTERDICT bearer's enemy is refused and the source is named"
                                  : "the retreat-prevention bearer's enemy is refused and the source is named");
                    const auto own = offer(mod, pending, bearer);
                    expect(interdict ? own.offered : (!own.offered && own.refusal == Refusal::own_prevention),
                        interdict ? "an INTERDICT bearer's own side keeps its retreat" : "a retreat-prevention bearer's own side is refused (WRP-02/04)");
                }
                // A switched-off source blocks nobody; the story/corruption lock switches it on for its owner or off again.
                const auto off = table(false, false);
                expect(offer(off, pending, enemy).offered && offer(off, pending, bearer).offered, "a disabled retreat-prevention source blocks no side");
                auto locked_on = off; locked_on.campaign_ability_locks = {{bearer, mobile[1], "Mod_Retreat", true}};
                expect(!offer(locked_on, pending, enemy).offered && offer(locked_on, pending, enemy).source == 102,
                    "a lock that enables a disabled source makes it block the enemy");
                auto locked_other = off; locked_other.campaign_ability_locks = {{enemy, mobile[1], "Mod_Retreat", true}};
                expect(offer(locked_other, pending, enemy).offered && offer(locked_other, pending, bearer).offered,
                    "a lock for the other player does not enable the source of its bearer");
                auto locked_off = table(true, false); locked_off.campaign_ability_locks = {{bearer, mobile[1], "Mod_Retreat", false}};
                expect(offer(locked_off, pending, enemy).offered && offer(locked_off, pending, bearer).offered, "a lock that disables an enabled source removes it");
                auto held = pending; held.forces[1].role = campaign::ForceRole::reinforcement;
                expect(offer(table(true, false), held, enemy).offered, "a retreat-prevention source held in reserve blocks nothing");
                // A hero rider carrying the source is in the battle with its carrier (the in-battle ledger follows riders).
                campaign::ConflictRecord ridden; ridden.id = 6; ridden.invader = 1; ridden.defender = 2;
                ridden.forces = {{101, plain_id, enemy}, {103, plain_id, bearer}, {104, source_id, bearer, 0, campaign::ForceRole::rider}};
                ridden.forces[2].carrier = 103;
                const auto by_rider = offer(table(true, false), ridden, enemy);
                expect(!by_rider.offered && by_rider.refusal == Refusal::enemy_interdict && by_rider.source == 104,
                    "an enabled retreat-prevention ability on a rider blocks the enemy side");
                ridden.forces[1].role = campaign::ForceRole::reinforcement;
                expect(offer(table(true, false), ridden, enemy).offered, "a rider of a carrier held in reserve blocks nothing");
                // The rider is the only INTERDICT source: it blocks the opposing side like a top-level unit and keeps its own.
                ridden.forces[1].role = campaign::ForceRole::deployed;
                const auto interdicted = table(true, true);
                const auto by_rider_interdict = offer(interdicted, ridden, enemy);
                expect(!by_rider_interdict.offered && by_rider_interdict.refusal == Refusal::enemy_interdict && by_rider_interdict.source == 104,
                    "an INTERDICT ability on a rider refuses the enemy side and names the rider");
                expect(offer(interdicted, ridden, bearer).offered, "an INTERDICT rider's own side keeps its retreat");
                ridden.forces[1].role = campaign::ForceRole::reinforcement;
                expect(offer(interdicted, ridden, enemy).offered, "an INTERDICT rider of a carrier held in reserve blocks nothing");
                ridden.forces[1].role = campaign::ForceRole::deployed;
                // DEV-43 names the FIRST source in force order, a rider standing at its carrier's position.
                for (const bool interdict : {false, true}) {
                    const auto mod = table(true, interdict);
                    campaign::ConflictRecord mixed; mixed.id = 7; mixed.invader = 1; mixed.defender = 2;
                    mixed.forces = {{101, plain_id, enemy}, {103, plain_id, bearer}, {104, source_id, bearer, 0, campaign::ForceRole::rider}, {105, source_id, bearer}};
                    mixed.forces[2].carrier = 103;
                    expect(offer(mod, mixed, enemy).source == 104, "a rider ahead of a later top-level source is the one named");
                    mixed.forces = {{101, plain_id, enemy}, {105, source_id, bearer}, {103, plain_id, bearer}, {104, source_id, bearer, 0, campaign::ForceRole::rider}};
                    mixed.forces[3].carrier = 103;
                    expect(offer(mod, mixed, enemy).source == 105, "a top-level source ahead of a later rider is the one named");
                    mixed.forces = {{101, plain_id, enemy}, {103, source_id, bearer}, {104, source_id, bearer, 0, campaign::ForceRole::rider}};
                    mixed.forces[2].carrier = 103;
                    expect(offer(mod, mixed, enemy).source == 103, "a carrier is named before its own rider");
                    mixed.forces = {{101, plain_id, enemy}, {103, plain_id, bearer}, {105, source_id, bearer}, {104, source_id, bearer, 0, campaign::ForceRole::rider}};
                    mixed.forces[3].carrier = 103;
                    expect(offer(mod, mixed, enemy).source == 104, "a rider stands at its carrier's position, not after the last force");
                }
            }
        }
    }
    squadron_return(&services, eawr::assets::object_type_crc("Rebel_X-Wing_Squadron"), eawr::assets::object_type_crc("Nebulon_B_Frigate"));
}
// #12776: a fought space battle that the attacker leaves (its own retreat, or a defeat with no retreat) keeps the station of the
// side that stays: untouched, damaged, or owned by an ally of either side. The attacker's own station goes with its retreat (WGM-58).
void attacker_leaves_station() {
    enum class End { retreat, defeat };
    struct Case { const char* label; End end; gc::PlayerId holder, friendly; std::int64_t damage; bool kept; };
    const Case cases[] = {
        {"the attacker retreats", End::retreat, 2, 0, 0, true},
        {"the attacker retreats from a damaged station", End::retreat, 2, 0, 60, true},
        {"the attacker retreats from the station of its own ally", End::retreat, 3, 1, 0, true},
        {"the attacker retreats from the station of the defender's ally", End::retreat, 3, 2, 60, true},
        {"the attacker is beaten without a retreat", End::defeat, 2, 0, 0, true},
        {"the attacker is beaten at a damaged station", End::defeat, 2, 0, 60, true},
        {"the attacker retreats and gives its own station up", End::retreat, 1, 0, 0, false}};
    for (const auto& row : cases) {
        const auto label = std::string(row.label) + ": ";
        auto setup = galaxy();
        for (const gc::PlayerId extra : {3U, 4U}) { // 3 owns a station and no fleet; 4 is the neutral player
            setup.players.push_back({extra, extra, 0});
            setup.movement->players.push_back({extra, f(1), f(3), false});
            for (const auto& planet : setup.planets) setup.movement->access.push_back({extra, planet.id, true, false});
        }
        setup.control.emplace(); auto& control = *setup.control;
        control.change_seconds = f(7); control.max_ground_forces = 10;
        control.players = {{1, false, true, 1}, {2, false, true, 2}, {3, false, true, 3}, {4, true, false, 4}};
        for (const auto& a : control.players) for (const auto& b : control.players)
            control.relations.push_back({a.player, b.player, a.player == b.player
                || (row.friendly && (a.player == 3 || b.player == 3) && (a.player == row.friendly || b.player == row.friendly))});
        control.types = {{1, 0, false, false}, {2, 0, false, false}, {3, 0, false, false}};
        for (const auto& planet : setup.planets) {
            gc::ControlPlanet presence; presence.planet = planet.id; presence.type = 100 + planet.id; presence.surface_accessible = true;
            control.planets.push_back(presence);
        }
        for (const auto& route : setup.routes) control.routes.push_back({route.id, {}});
        control.planets.front().starbase = {row.holder, 3};
        auto c = conflict(setup);
        // A station of neither side fights for the defender and keeps its real owner on the record (WGM-202).
        c.station_owner = row.holder; c.station_level = 3;
        const auto side = campaign::station_side(c);
        for (auto& force : c.forces) if (force.id == c.station) force.owner = side;
        for (auto& unit : c.tactical.units) if (unit.entity_id == c.station) unit.owner = side;
        auto binding = content(c); binding.retreat->prevention.clear(); binding.retreat->attrition_factor = {};
        std::vector<std::string> reference;
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto game = checked(campaign::GameSession::create(setup));
            okay(game.stage_battle(c, binding, campaign::ScriptRequirement::none));
            (void)checked(game.step(executor));
            expect(game.battle() != nullptr, label + "the battle runs");
            if (!game.battle()) break;
            std::uint64_t engine = 0;
            const auto hit = [&](const eawr::sim::EntityId target, const std::int64_t amount) {
                ++engine;
                okay(game.submit({{game.completed_tick(), {2}, engine}, envelope(c, {{0, 2, engine}, {target}, tactical::DamagePayload{f(amount)}})}));
            };
            if (row.damage) {
                hit(c.station, row.damage);
                (void)checked(game.step(executor));
                const auto view = game.battle()->snapshot();
                expect(std::any_of(view->instances().begin(), view->instances().end(), [&](const auto& unit) {
                    return unit.entity_id == c.station && unit.durability && unit.durability->hull < unit.durability->max_hull;
                }), label + "the damaged station stands");
            }
            if (row.end == End::retreat) {
                okay(game.submit({{game.completed_tick(), {1}, 1}, envelope(c, {{0, 1, 1}, {}, tactical::RetreatPayload{tactical::RetreatAction::start}})}));
            } else for (const auto& unit : c.tactical.units) if (unit.owner == 1) hit(unit.entity_id, 1000);
            std::optional<campaign::BattleResult> result;
            for (unsigned frame = 0; frame < 900 && !result; ++frame) {
                const auto tick = checked(game.step(executor));
                if (tick.result) result = tick.result;
            }
            expect(result && !game.battle() && result->winner == 2, label + "the battle returns with the defender as the winner");
            if (!result) break;
            expect(result->station_level == (row.kept ? 3U : 0U), label + "the result states the station's fate");
            const auto& starbase = game.galaxy().snapshot()->control()->planets.front().starbase;
            expect(starbase == (row.kept ? gc::ControlBase{row.holder, 3} : gc::ControlBase{}),
                label + (row.kept ? "the station stays on the galaxy map" : "the station is gone"));
            const std::vector<std::string> hashes{game.state_sha256()};
            if (reference.empty()) reference = hashes; else expect(hashes == reference, label + "equal on 1/2/4/8 workers");
        }
    }
}
}
int case_galactic_tactical_return_tests(int argc, char** argv) {
    if (argc > 1 && std::string_view(argv[1]) == "--ordered-invasion") {
        try { ordered_invasion_return(InvasionCase::full_defence); }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
        return galactic_test::failures ? 1 : 0;
    }
    try { if (argc > 1 && std::string_view(argv[1]) == "--nonadjacent-retreat") parent_return(true); else if (argc > 1) installed(); else { purchased_station_upgrade_return(); retreat_destination_ties(); retreat_orbital_occupation(); retreat_reported_geometry(); gift_keeps_campaign_return(); campaign_globals_round_trip(); restored_battle_campaign_globals(); pure_policy(); hero_fallback(); cinematic_authority(); countdown_turn(); countdown_turn_craft(); station_explosion(); faction_factors(); parent_return(); parent_return(true); hero_victory_return(); hero_space_battle_story(); land_loss_story_notices(); company_loss_scoring(); retreating_companies(); rider_company_loss_scoring(); rider_company_played_battle(); removed_company_return(); removed_company_played_battle(); stealth_loser_fleet_retreats(); despawned_family_return(); hero_respawn_negative_default(); selected_recording(); same_tick_landing(); vanished_force_begin(); vanished_side_begin(); squadron_return(); deployed_reserve(); paused_battle_call_in(); land_return_keeps_orbit(); surface_retreat_without_alternative(); station_only_forfeit(); land_defender_evacuates(); surface_retreat_may_stay(); surface_return_chooses_by_orbit(); surface_retreat_slot(); faction_change_departure(); revolt_departure(); prompt_retreat_lands_the_invader(); nonwinner_space_return(); nonwinner_departure_edges(); linked_resolution_return(); third_side_story_victory(); battle_only_story_victory(); battle_only_return_ids(); retreat_clears_space_structures(); attacker_leaves_station(); stock_faction_retreat(); stock_interdiction(); } }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    return galactic_test::failures ? 1 : 0;
}
