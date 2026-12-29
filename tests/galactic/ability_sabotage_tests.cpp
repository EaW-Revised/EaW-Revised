#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <vector>
#include "../support/result.hpp"
#include "galactic_support.hpp"
#include "ability_fixture.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/galactic/ability_host.hpp"
#include "eawr/sim/galactic/hero_actions.hpp"

#include <exception>
#include <utility>
using eawr::testing::take;

// WGCH-27..31/96..99/135: live special-structure sabotage on the shared ability host. Preparation lists ground then
// space structures with the escalated per-planet price; execution removes the exact structure, then pays, counts the
// planet's history and consumes the saboteur.
namespace {
namespace gc = eawr::sim::galactic;
namespace cp = eawr::checkpoint;
using galactic_test::expect;
using eawr::sim::math::Fixed;

Fixed f(std::int64_t n) { return take(Fixed::from_integer(n)); }
using ability_fixture::base_setup;
eawr::sim::EntityId saboteur(const gc::GalacticSetup& s) { return s.fleets[1].members[0].id; }
constexpr eawr::sim::EntityId second_saboteur = 60001;
void order(eawr::campaign::GameSession& game, std::uint64_t sequence, gc::CommandPayload payload) {
    take(game.submit({{game.completed_tick(), {2}, sequence}, std::move(payload)}));
}

gc::GalacticSetup setup(bool two_saboteurs = false) {
    auto s = base_setup(false); s.seed = 1;
    auto& profile = s.ability_host->profiles[0]; profile.has_market = false;
    profile.sabotage = gc::SabotageAbilityProfile{"SAB", true, f(2)};
    s.ability_host->activated_sabotage_abilities = {"SAB"};
    // Type 2002 authors a zero price (a negative authored price loads as no entry at all, legacy #8529), so it is never a target (WGCH-97).
    s.ability_host->sabotage_costs = {{2000, f(100)}, {2001, f(50)}, {2002, Fixed{}}};
    for (const gc::TypeId type : {2000U, 2001U, 2002U}) s.census->types.push_back({type, {}, 0});
    auto& control = ability_fixture::add_control(s);
    control.types = {{1000, 0, false, false}};
    for (const auto& planet : s.planets) {
        gc::ControlPlanet row; row.planet = planet.id; row.type = 1000;
        row.surface_accessible = true; row.ground_base = {planet.owner, 1}; row.starbase = {planet.owner, 1};
        control.planets.push_back(row);
    }
    using Domain = gc::ProductionDomain;
    const auto structure = [](eawr::sim::EntityId id, gc::TypeId type, Domain domain) {
        return gc::ProductionObject{id, type, 1, {}, domain, gc::ProductionKind::structure};
    };
    s.production->planets[0].objects = {structure(9001, 2000, Domain::ground), structure(9002, 2001, Domain::ground),
        structure(9003, 2000, Domain::space), structure(9004, 2002, Domain::ground)};
    if (two_saboteurs) {
        s.fleets[1].members.push_back({second_saboteur, 1000});
        s.census->objects.push_back(ability_fixture::census_actor(second_saboteur, 1000, 2, s.planets[0].id, s.fleets[1].id));
        std::sort(s.census->objects.begin(), s.census->objects.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    }
    return s;
}
// A computer player's saboteur on planet 0. It is given its landing order and acts in that one step.
gc::GalacticSetup computer_setup(const std::uint64_t seed = 1) {
    auto config = setup(); config.seed = seed; config.economy_corruption->players[1].human = false;
    config.ability_host->profiles[0].ground_activated = {gc::AbilityKind::structure_sabotage};
    return config;
}
gc::PreparedAbility prepare(eawr::campaign::GameSession& game, eawr::sim::EntityId actor, const gc::GalacticSetup& config,
    const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes, std::uint64_t sequence = 1) {
    order(game, sequence, gc::PrepareGalacticAbility{actor, config.planets[0].id, gc::AbilityKind::structure_sabotage});
    hashes.push_back(take(game.step(pool)).state_hash.get());
    const auto* state = game.galaxy().ability_state();
    const auto at = std::find_if(state->preparations.begin(), state->preparations.end(), [&](const auto& row) { return row.actor == actor; });
    expect(at != state->preparations.end() && at->open && at->kind == gc::AbilityKind::structure_sabotage, "sabotage preparation is retained and open");
    return gc::prepared_ability(*at, 0);
}
std::vector<eawr::sim::EntityId> structures(const eawr::campaign::GameSession& game) {
    std::vector<eawr::sim::EntityId> ids;
    for (const auto& object : game.galaxy().snapshot()->production()->planets[0].objects) ids.push_back(object.id);
    return ids;
}
Fixed credits(const eawr::campaign::GameSession& game) { return game.galaxy().snapshot()->player_economy()->players[1].credits; }

// A human landing scans the passengers in order. An unlisted ability cannot claim the landing.
void human_landing(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    for (const auto kind : {gc::AbilityKind::structure_sabotage, gc::AbilityKind::superweapon_hack}) {
        for (const bool with_second : {false, true}) {
            auto config = setup();
            const auto parent = saboteur(config), planet = config.planets[0].id;
            constexpr eawr::sim::EntityId first = 60000;
            config.fleets[1].members[0].type = 2000;
            config.census->objects[1].original_type = config.census->objects[1].current_type = 2000;
            config.fleet_control->types.push_back({2000, true, true, false});
            config.fleet_control->types.push_back({2001, false, true, false});
            config.control->types.push_back({2000, 0, false, false});
            config.control->types.push_back({2001, 0, false, false});
            auto& movement = ability_fixture::add_movement(config);
            movement.types[1].transport = true;
            movement.contents = {{parent, {{first, 2001}}}};
            config.census->objects.push_back(ability_fixture::census_actor(first, 2001, 2, planet, parent));
            if (with_second) {
                movement.contents.front().children.push_back({second_saboteur, 1000});
                config.census->objects.push_back(ability_fixture::census_actor(second_saboteur, 1000, 2, planet, parent));
            }
            auto& host = *config.ability_host;
            host.profiles.front().ground_activated = {gc::AbilityKind::structure_sabotage};
            host.activated_hack_abilities = {"HACK"};
            auto& unlisted = host.profiles.emplace_back();
            unlisted.type = 2001; unlisted.has_market = false; unlisted.ground_activated = {kind};
            if (kind == gc::AbilityKind::structure_sabotage) unlisted.sabotage = gc::SabotageAbilityProfile{"OTHER", true, f(2)};
            else unlisted.hack = gc::HackAbilityProfile{"OTHER", true};

            auto world = take(gc::GalacticSession::create(config));
            take(world.land_native_transports(2, config.fleets[1].id));
            const auto snapshot = world.snapshot();
            const auto& menus = world.ability_state()->preparations;
            if (with_second) expect(menus.size() == 1 && menus.front().actor == second_saboteur && menus.front().open,
                "an unlisted passenger leaves the landing to the listed saboteur");
            else expect(menus.empty() && std::none_of(snapshot->events().begin(), snapshot->events().end(),
                [](const auto& event) { return event.kind == gc::GalacticEventKind::command_rejected; }),
                "a lone unlisted passenger lands without a menu or rejection");
            hashes.push_back(take(world.step(pool)).state_hash.get());
        }
    }
}

void cases(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    human_landing(pool, hashes);
    {   // Choice list, forged capability, restore, success.
        const auto config = setup(); auto game = take(eawr::campaign::GameSession::create(config));
        const auto first = prepare(game, saboteur(config), config, pool, hashes);
        const auto& menu = game.galaxy().ability_state()->preparations.at(0);
        expect(menu.target_choices.size() == 3 && menu.target_choices[0].target == 9001 && menu.target_choices[0].price == f(100)
            && menu.target_choices[1].target == 9002 && menu.target_choices[1].price == f(50)
            && menu.target_choices[2].target == 9003 && menu.target_choices[2].price == f(100),
            "ground specials then space specials, unpriced types omitted, prior count zero");
        expect(first.kind == gc::AbilityKind::structure_sabotage && first.target == 9001 && first.absence == Fixed{} && first.valid,
            "the typed capability carries the structure identity and zero menu absence");
        const auto payload = gc::encode_payload(gc::ExecutePreparedAbility{first});
        expect(gc::decode_payload(gc::CommandLayer::galactic, gc::galactic_opcodes::special_execute, payload)
            == gc::CommandPayload{gc::ExecutePreparedAbility{first}}, "sabotage command round trip");
        auto forged = first; forged.price = f(1);
        order(game, 2, gc::ExecutePreparedAbility{forged}); hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(credits(game) == f(1000) && structures(game).size() == 4 && game.return_state().heroes.empty(), "forged price cannot sabotage or consume");
        const auto identities = cp::game_identities(config); const auto saved = take(cp::save_game_checkpoint(game, identities));
        auto fresh = take(cp::load_game_checkpoint(saved, identities, {}, pool));
        expect(take(cp::save_game_checkpoint(fresh.session, identities)) == saved, "prepared sabotage restores with its prices");
        game = std::move(fresh.session);
        order(game, 3, gc::ExecutePreparedAbility{first}); hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(credits(game) == f(900), "the prepared price is debited once");
        expect((structures(game) == std::vector<eawr::sim::EntityId>{9002, 9003, 9004}), "exactly the chosen structure is removed");
        const auto* state = game.galaxy().ability_state();
        expect(state->sabotage_history.size() == 1 && state->sabotage_history[0].planet == config.planets[0].id && state->sabotage_history[0].count == 1,
            "the planet's sabotage history counts the action");
        expect(state->results.size() == 1 && state->results[0].outcome == gc::AbilityOutcome::purchased
            && state->results[0].kind == gc::AbilityKind::structure_sabotage, "typed purchased result");
        expect(game.return_state().heroes.size() == 1, "the saboteur is consumed through the shared return owner");
        const auto settled = take(cp::save_game_checkpoint(game, identities)); auto restored = take(cp::load_game_checkpoint(settled, identities, {}, pool));
        expect(take(cp::save_game_checkpoint(restored.session, identities)) == settled, "settled sabotage and its history restore");
        hashes.push_back(restored.session.state_sha256());
    }
    {   // A space structure is a target; history escalates the next price (WGCH-28).
        const auto config = setup(true); auto game = take(eawr::campaign::GameSession::create(config));
        const auto first = prepare(game, saboteur(config), config, pool, hashes);
        order(game, 2, gc::ExecutePreparedAbility{first}); hashes.push_back(take(game.step(pool)).state_hash.get());
        const auto next = prepare(game, second_saboteur, config, pool, hashes, 3);
        const auto& menu = game.galaxy().ability_state()->preparations.at(1);
        expect(menu.actor == second_saboteur && menu.target_choices.size() == 2 && menu.target_choices[0].target == 9002
            && menu.target_choices[0].price == f(100) && menu.target_choices[1].target == 9003 && menu.target_choices[1].price == f(200),
            "one prior action doubles every price, rounded to a whole credit");
        auto space = gc::prepared_ability(menu, 1);
        order(game, 4, gc::ExecutePreparedAbility{space}); hashes.push_back(take(game.step(pool)).state_hash.get());
        expect((structures(game) == std::vector<eawr::sim::EntityId>{9002, 9004}) && credits(game) == f(700),
            "the space special leaves with its escalated price");
        expect(game.galaxy().ability_state()->sabotage_history.at(0).count == 2 && next.target == 9002, "history reaches two");
    }
    {   // A missing structure refuses before any debit or consumption (WGCH-29).
        const auto config = setup(); auto game = take(eawr::campaign::GameSession::create(config));
        const auto first = prepare(game, saboteur(config), config, pool, hashes);
        auto stale = first; stale.target = 9999;
        order(game, 2, gc::ExecutePreparedAbility{stale}); hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(credits(game) == f(1000) && structures(game).size() == 4 && game.return_state().heroes.empty()
            && game.galaxy().ability_state()->sabotage_history.empty(), "an unknown structure identity changes nothing");
    }
    {   // WGCH-77: a clean planet is not a sabotage target.
        auto config = setup(); config.economy_corruption->planets[0].corruption = gc::corruption_fixture::Type::none;
        auto game = take(eawr::campaign::GameSession::create(config));
        order(game, 1, gc::PrepareGalacticAbility{saboteur(config), config.planets[0].id, gc::AbilityKind::structure_sabotage});
        hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(game.galaxy().ability_state()->preparations.empty(), "an uncorrupted planet refuses the menu");
    }
    {   // The routing list gates the ability (WGCH-97).
        auto config = setup(); config.ability_host->activated_sabotage_abilities = {"OTHER"};
        auto game = take(eawr::campaign::GameSession::create(config));
        order(game, 1, gc::PrepareGalacticAbility{saboteur(config), config.planets[0].id, gc::AbilityKind::structure_sabotage});
        hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(game.galaxy().ability_state()->preparations.empty(), "an ability outside Activated_Sabotage_Ability_Names is refused");
    }
    {   // #13514: a structure whose price is too large for our numbers stays listed and cannot be bought; the one beside it can.
        auto config = setup(); config.ability_host->sabotage_costs[1].cost = Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
        auto game = take(eawr::campaign::GameSession::create(config));
        const auto first = prepare(game, saboteur(config), config, pool, hashes);
        const auto menu = game.galaxy().ability_state()->preparations.at(0);
        expect(menu.target_choices.size() == 3 && menu.target_choices[1].target == 9002
            && menu.target_choices[1].price.raw() == std::numeric_limits<std::int64_t>::max() && first.price == f(100), "the structure without a price stays listed");
        order(game, 2, gc::ExecutePreparedAbility{gc::prepared_ability(menu, 1)}); hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(structures(game).size() == 4 && credits(game) == f(1000), "it cannot be bought");
        order(game, 3, gc::ExecutePreparedAbility{first}); hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(structures(game).size() == 3 && credits(game) == f(900), "the structure beside it is sabotaged");
    }
    {   // The price helper is the fixture's: one shared escalation (WGCH-28).
        expect(take(gc::hero_actions::sabotage_price(f(100), f(2), 3)) == f(800), "escalation is cost times factor to the prior count");
    }
}
// WGCH-31: a generic saboteur on a planet that auto-captures minor heroes is captured before any menu opens. The structure,
// the credits and the planet's sabotage history stay as they are. WGUI-187-S8: its owner reads that it failed, the planet's
// owner that it was prevented, each in their own colour.
void capture(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    using Notice = gc::GalacticFeedbackNotice;
    const auto generic_on = [](std::optional<bool> flag) {
        auto config = setup(); config.ability_host->profiles[0].named = false; config.ability_host->generic_hero_types = {1000};
        for (const auto& planet : config.planets) config.ability_host->theft_planets.push_back({planet.id, {}, {}, {}, flag});
        ability_fixture::add_observer(config, 2, {1000, 2000, 2001, 2002});
        config.observer->human_observers = {1, 2}; config.observer->solo_reference_human = 0;
        return config;
    };
    const auto order_sabotage = [&](eawr::campaign::GameSession& game, const gc::GalacticSetup& config) {
        order(game, 1, gc::PrepareGalacticAbility{saboteur(config), config.planets[0].id, gc::AbilityKind::structure_sabotage});
        hashes.push_back(take(game.step(pool)).state_hash.get());
    };
    const auto alive = [](const eawr::campaign::GameSession& game, eawr::sim::EntityId id) {
        const auto snapshot = game.galaxy().snapshot(); const auto actors = snapshot->actor_records();
        return std::any_of(actors.begin(), actors.end(), [&](const auto& row) { return row.id == id && !row.dead; });
    };
    {
        const auto config = generic_on(true); auto game = take(eawr::campaign::GameSession::create(config));
        std::vector<Notice> notices; game.set_feedback_notice_handler([&](const auto& notice) { notices.push_back(notice); });
        order_sabotage(game, config);
        const auto* state = game.galaxy().ability_state();
        expect(state->preparations.empty() && !alive(game, saboteur(config)), "the generic saboteur is captured and no menu opens");
        expect(credits(game) == f(1000) && structures(game).size() == 4 && state->sabotage_history.empty(),
            "a captured saboteur costs nothing, removes no structure and is not counted in the history");
        expect(state->results.size() == 1 && state->results[0].outcome == gc::AbilityOutcome::refused
            && state->results[0].kind == gc::AbilityKind::structure_sabotage, "typed refused result");
        std::vector<Notice> lines;
        for (const auto& notice : notices) {
            expect(notice.kind != Notice::Kind::sabotage_success, "a captured saboteur does not voice the success cue");
            if (notice.kind == Notice::Kind::advisor_line) lines.push_back(notice);
        }
        expect(lines.size() == 2 && lines[0].advisor == Notice::Advisor::vigilance_failure && lines[0].player == 2 && lines[0].colour_player == 2
            && lines[1].advisor == Notice::Advisor::vigilance_prevented && lines[1].player == 1 && lines[1].colour_player == 1
            && lines[0].ability == gc::AbilityKind::structure_sabotage && lines[1].ability == gc::AbilityKind::structure_sabotage
            && lines[0].planet == config.planets[0].id, "failed to the saboteur's owner, prevented to the planet's owner");
        const auto identities = cp::game_identities(config); const auto saved = take(cp::save_game_checkpoint(game, identities));
        auto restored = take(cp::load_game_checkpoint(saved, identities, {}, pool));
        expect(take(cp::save_game_checkpoint(restored.session, identities)) == saved, "a captured saboteur's game restores");
        hashes.push_back(restored.session.state_sha256());
    }
    for (const auto flag : {std::optional<bool>{}, std::optional<bool>{false}}) { // no capture without the authored flag
        const auto config = generic_on(flag); auto game = take(eawr::campaign::GameSession::create(config));
        order_sabotage(game, config);
        expect(game.galaxy().ability_state()->preparations.size() == 1 && alive(game, saboteur(config)), "a planet without the flag opens the menu");
    }
    {   // A named saboteur without the generic mark is not captured.
        auto config = generic_on(true); config.ability_host->profiles[0].named = true; config.ability_host->generic_hero_types.clear();
        auto game = take(eawr::campaign::GameSession::create(config)); order_sabotage(game, config);
        expect(game.galaxy().ability_state()->preparations.size() == 1 && alive(game, saboteur(config)), "a named saboteur opens the menu");
    }
    {   // WGCH-27: without a special structure there is no sabotage to capture for.
        auto config = generic_on(true); config.production->planets[0].objects.clear();
        auto game = take(eawr::campaign::GameSession::create(config)); order_sabotage(game, config);
        expect(alive(game, saboteur(config)) && game.galaxy().ability_state()->results.empty(), "a planet without special structures refuses the sabotage");
    }
    {   // A menu left open in a save made before the capture existed: the choice captures, and nothing is sabotaged.
        const auto config = generic_on(false); auto game = take(eawr::campaign::GameSession::create(config));
        const auto open = prepare(game, saboteur(config), config, pool, hashes);
        for (auto& row : const_cast<gc::GalacticSetup&>(game.galaxy().setup()).ability_host->theft_planets) row.auto_capture_minor = true;
        order(game, 2, gc::ExecutePreparedAbility{open}); hashes.push_back(take(game.step(pool)).state_hash.get());
        const auto* state = game.galaxy().ability_state();
        expect(!alive(game, saboteur(config)) && credits(game) == f(1000) && structures(game).size() == 4 && state->sabotage_history.empty(),
            "a choice from an old open menu captures the saboteur and sabotages nothing");
        expect(state->results.size() == 1 && state->results[0].outcome == gc::AbilityOutcome::refused
            && state->results[0].preparation == open.preparation && !state->preparations.at(0).open, "the old menu closes with a refused result");
    }
    {   // WGCH-95: the capture takes the acting hero alone. The others aboard stay, and the last one takes its empty transport along.
        auto config = generic_on(true); const auto parent = saboteur(config), target = config.planets[0].id;
        constexpr eawr::sim::EntityId first = 50000, second = 50001, named = 50002;
        const auto capture_next = [&](eawr::campaign::GameSession& game, eawr::sim::EntityId actor, std::uint64_t sequence) {
            order(game, sequence, gc::PrepareGalacticAbility{actor, target, gc::AbilityKind::structure_sabotage});
            hashes.push_back(take(game.step(pool)).state_hash.get());
        };
        const auto has_fleet = [&](const eawr::campaign::GameSession& game) {
            const auto snapshot = game.galaxy().snapshot(); const auto fleets = snapshot->fleets();
            return std::any_of(fleets.begin(), fleets.end(), [&](const auto& fleet) { return fleet.id == config.fleets[1].id; });
        };
        config.fleets[1].members[0].type = 3000;
        auto& root = *std::find_if(config.census->objects.begin(), config.census->objects.end(), [&](const auto& row) { return row.id == parent; });
        root.original_type = root.current_type = 3000; root.combat_role = gc::ActorCombatRole::transport;
        auto hero = config.ability_host->profiles[0]; hero.type = 3001; hero.named = true; config.ability_host->profiles.push_back(hero);
        for (const auto& [id, type] : {std::pair{first, 1000U}, std::pair{second, 1000U}, std::pair{named, 3001U}})
            config.census->objects.push_back(ability_fixture::census_actor(id, type, 2, target, parent));
        for (const gc::TypeId type : {3000U, 3001U}) {
            config.census->types.push_back({type, {}, 0}); config.fleet_control->types.push_back({type, type == 3000, true, false});
            config.control->types.push_back({type, 0, false, false}); config.observer->types.push_back({type, false, false, false});
        }
        auto& movement = ability_fixture::add_movement(config); movement.types[1].transport = true;
        movement.contents = {{parent, {{first, 1000}, {second, 1000}, {named, 3001}}}};
        auto game = take(eawr::campaign::GameSession::create(config));
        capture_next(game, first, 1);
        expect(!alive(game, first) && alive(game, second) && alive(game, named) && alive(game, parent) && has_fleet(game),
            "the capture leaves the other passengers, the transport and the fleet");
        const auto identities = cp::game_identities(config); const auto saved = take(cp::save_game_checkpoint(game, identities));
        auto restored = take(cp::load_game_checkpoint(saved, identities, {}, pool));
        expect(take(cp::save_game_checkpoint(restored.session, identities)) == saved, "a transport that lost one passenger restores");
        // Without the named hero the second saboteur is the last passenger.
        config.census->objects.pop_back(); config.movement->contents[0].children.pop_back();
        auto emptied = take(eawr::campaign::GameSession::create(config));
        capture_next(emptied, first, 1);
        expect(alive(emptied, second) && alive(emptied, parent) && has_fleet(emptied), "one of two generic saboteurs is captured alone");
        capture_next(emptied, second, 2);
        expect(!alive(emptied, second) && !alive(emptied, parent) && !has_fleet(emptied), "the last passenger's capture removes the empty transport and fleet");
    }
}
// WGP-204: a carried-out sabotage voices the saboteur's faction's Sabotage_Success cue to whichever human listens: the saboteur's
// owner (2) and the planet's owner (1) alike.
void voiced(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>&) {
    std::vector<std::string> scratch; // the observer-seat variants are not part of the worker-count hash comparison
    for (const gc::PlayerId local : {2U, 1U}) {
        auto config = setup(); ability_fixture::add_observer(config, local, {1000, 2000, 2001, 2002});
        auto game = take(eawr::campaign::GameSession::create(config));
        std::vector<gc::GalacticFeedbackNotice> notices;
        game.set_feedback_notice_handler([&](const auto& notice) { notices.push_back(notice); });
        const auto first = prepare(game, saboteur(config), config, pool, scratch);
        order(game, 2, gc::ExecutePreparedAbility{first}); static_cast<void>(take(game.step(pool)));
        const auto heard = std::count_if(notices.begin(), notices.end(), [&](const auto& n) {
            return n.kind == gc::GalacticFeedbackNotice::Kind::sabotage_success && n.player == local && n.acting_player == 2
                && n.planet == config.planets[0].id; });
        expect(structures(game).size() == 3, "the sabotage was carried out");
        expect(heard == 1, "a carried-out sabotage voices the saboteur's cue once to the saboteur's owner and to the planet's owner");
    }
}
// WGP-50, WGCH-77/135 (legacy #3888, #10989): a carried-out sabotage asks every human's map for its effect, whoever did it. Only a
// computer player's is kept to the humans who have discovered the planet; a script's sabotage has no saboteur and no such gate.
void map_effect(const eawr::sim::PartitionExecutor& pool) {
    enum class Route { human, computer, script };
    // The second human stands for a player with nothing near the planet: the planet's owner discovers it by itself.
    constexpr auto watcher = ability_fixture::neutral_player;
    for (const auto route : {Route::human, Route::computer, Route::script}) for (const bool discovered : {true, false}) {
        auto config = setup(); auto& observer = ability_fixture::add_observer(config, 1, {1000, 2000, 2001, 2002});
        observer.human_observers = {2, watcher}; observer.solo_reference_human = 0;
        for (auto& row : observer.records) if (row.player == watcher) row.discovered = discovered;
        if (route == Route::computer)
        {
            for (auto& player : config.economy_corruption->players) if (player.player == 2) player.human = false;
            config.ability_host->profiles[0].ground_activated = {gc::AbilityKind::structure_sabotage};
        }
        std::vector<gc::PlayerId> shown, heard;
        const auto listen = [&](const auto& notice) {
            if (notice.kind == gc::GalacticFeedbackNotice::Kind::sabotage_success) {
                expect(notice.acting_player == 2 && notice.planet == config.planets[0].id, "the cue names the saboteur's owner and the planet");
                heard.push_back(notice.player);
            }
            if (notice.kind != gc::GalacticFeedbackNotice::Kind::ability_effect) return;
            expect(notice.ability == gc::AbilityKind::structure_sabotage && notice.planet == config.planets[0].id, "the effect names the sabotage and its planet");
            shown.push_back(notice.player);
        };
        if (route == Route::script) {
            auto world = take(gc::GalacticSession::create(config));
            world.set_feedback_notice_handler(listen);
            take(world.sabotage_script_structure(config.planets[0].id, 9001));
        } else {
            std::vector<std::string> scratch;
            auto game = take(eawr::campaign::GameSession::create(config));
            game.set_feedback_notice_handler(listen);
            if (route == Route::computer) order(game, 1, gc::DeployGroundAbility{saboteur(config), config.planets[0].id}); // no menu, WGCH-77
            else {
                const auto first = prepare(game, saboteur(config), config, pool, scratch);
                expect(shown.empty(), "an open menu shows no effect");
                order(game, 2, gc::ExecutePreparedAbility{first});
            }
            static_cast<void>(take(game.step(pool)));
        }
        const bool gated = route == Route::computer && !discovered;
        expect(shown == (gated ? std::vector<gc::PlayerId>{2} : std::vector<gc::PlayerId>{2, watcher}),
            "every human sees the effect; a computer player's only where the planet is discovered (route "
                + std::to_string(static_cast<int>(route)) + (discovered ? ", discovered)" : ", undiscovered)"));
        // WGCH-77/135: the cue goes where the effect goes; a script's sabotage has no saboteur and no cue.
        expect(heard == (route == Route::script ? std::vector<gc::PlayerId>{} : shown), "the humans who see a saboteur's effect hear the cue (route "
            + std::to_string(static_cast<int>(route)) + (discovered ? ", discovered)" : ", undiscovered)"));
    }
}
void lifecycle(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    const auto config = setup(); auto game = take(eawr::campaign::GameSession::create(config));
    const auto first = prepare(game, saboteur(config), config, pool, hashes);
    take(game.set_ability_lifecycle(saboteur(config), false, true, gc::AbilityKind::structure_sabotage));
    order(game, 2, gc::ExecutePreparedAbility{first}); hashes.push_back(take(game.step(pool)).state_hash.get());
    expect(credits(game) == f(1000) && structures(game).size() == 4, "a cancelled sabotage service refuses execution");
    take(game.set_ability_lifecycle(saboteur(config), true, false, gc::AbilityKind::structure_sabotage));
    order(game, 3, gc::ExecutePreparedAbility{first}); hashes.push_back(take(game.step(pool)).state_hash.get());
    expect(credits(game) == f(900), "a re-enabled service executes the retained preparation");
}
// WST-111/113: the human saboteur's menu opening reaches the plots as STORY_GENERIC "open_galactic_sabotage_menu", and the
// sabotaged structure as STORY_GALACTIC_SABOTAGE with its type name once it is gone.
void story_moments(const eawr::sim::PartitionExecutor& pool) {
    namespace st = gc::story;
    const auto config = setup(); auto game = take(eawr::campaign::GameSession::create(config));
    game.set_story_identities({{config.planets[0].id, "Alpha"}}, {}, {{2000, "Shield_Generator"}, {2001, "Turbolaser_Tower"}});
    const auto event = [](const char* name, const char* type, const char* text) {
        st::EventDef e; e.name = name; e.type = type; e.params[0] = {text};
        e.reward_type = "CREDITS"; e.reward_params[0] = {"1"};
        return e;
    };
    st::SubPlotDef plot; plot.name = "S.xml"; plot.owner = 2;
    plot.events = {event("MENU", "STORY_GENERIC", "OPEN_GALACTIC_SABOTAGE_MENU"), event("TOWER", "STORY_GALACTIC_SABOTAGE", "turbolaser_tower"),
        event("SHIELD", "STORY_GALACTIC_SABOTAGE", "Shield_Generator")};
    take(game.install_story({}, {{2, "p.xml"}}, {plot}));
    std::vector<std::string> scratch;
    const auto first = prepare(game, saboteur(config), config, pool, scratch);
    const auto* story = game.story_engine();
    expect(story->triggered("S.xml", "MENU") && !story->triggered("S.xml", "SHIELD"),
        "the human saboteur's menu opening is STORY_GENERIC open_galactic_sabotage_menu");
    order(game, 2, gc::ExecutePreparedAbility{first}); static_cast<void>(take(game.step(pool)));
    expect(structures(game).size() == 3 && story->triggered("S.xml", "SHIELD") && !story->triggered("S.xml", "TOWER"),
        "the sabotaged structure's type fires STORY_GALACTIC_SABOTAGE");
    // The original's direct route names no structure: a computer player's sabotage opens no menu and fires neither event.
    auto computer = computer_setup();
    std::erase_if(computer.production->planets[0].objects, [](const auto& object) { return object.id == 9004; }); // both types left have an event
    auto other = take(eawr::campaign::GameSession::create(computer));
    other.set_story_identities({{computer.planets[0].id, "Alpha"}}, {},
        {{1000, "Saboteur"}, {2000, "Shield_Generator"}, {2001, "Turbolaser_Tower"}});
    take(other.install_story({}, {{2, "p.xml"}}, {plot}));
    order(other, 1, gc::DeployGroundAbility{saboteur(computer), computer.planets[0].id});
    static_cast<void>(take(other.step(pool)));
    const auto* quiet = other.story_engine();
    expect(structures(other).size() == 2 && !quiet->triggered("S.xml", "MENU") && !quiet->triggered("S.xml", "SHIELD")
        && !quiet->triggered("S.xml", "TOWER"), "a computer player's sabotage reports neither a menu nor the structure");
}
eawr::campaign::GameSession land_saboteur(const gc::GalacticSetup& config, const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    auto game = take(eawr::campaign::GameSession::create(config));
    order(game, 1, gc::DeployGroundAbility{saboteur(config), config.planets[0].id});
    hashes.push_back(take(game.step(pool)).state_hash.get());
    return game;
}
// WGCH-77: the computer player's saboteur opens no menu. It destroys one structure its credits cover, drawn evenly over ground
// then space, and pays nothing. A structure without a price is always covered.
void computer_route(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    using Ids = std::vector<eawr::sim::EntityId>;
    const Ids all{9001, 9002, 9003, 9004};
    {
        auto config = computer_setup();
        config.ability_host->activated_sabotage_abilities = {"OTHER"};
        const auto game = land_saboteur(config, pool, hashes);
        expect(structures(game).size() == all.size() - 1, "a computer player sabotages on landing even when the name is unlisted");
    }
    const auto drawn = [&](const std::int64_t money, const Ids& allowed) {
        std::vector<Ids::value_type> seen;
        for (std::uint64_t seed = 1; seed <= 32; ++seed) {
            auto config = computer_setup(seed); config.player_economy->players[1].credits = f(money);
            const auto game = land_saboteur(config, pool, hashes);
            const auto left = structures(game);
            const auto* state = game.galaxy().ability_state();
            expect(left.size() == 3, "the computer player's saboteur destroys one structure in the step it lands");
            for (const auto id : all) if (std::find(left.begin(), left.end(), id) == left.end()) seen.push_back(id);
            expect(credits(game) == f(money), "it only has to be able to afford the price and pays nothing");
            expect(state->sabotage_history.size() == 1 && state->sabotage_history[0].count == 1, "the planet's history counts it, so the next price rises");
            expect(game.return_state().heroes.size() == 1 && state->results.size() == 1 && state->results[0].outcome == gc::AbilityOutcome::purchased,
                "the saboteur is spent on it");
            expect(std::none_of(state->preparations.begin(), state->preparations.end(), [](const auto& row) { return row.open; }), "no menu is left open");
        }
        std::sort(seen.begin(), seen.end()); seen.erase(std::unique(seen.begin(), seen.end()), seen.end());
        expect(seen == allowed, "exactly the structures the credits cover are drawn");
    };
    drawn(1000, all);
    drawn(60, {9002, 9004});
    drawn(0, {9004});
    // #13528 (WGCH-31): the planet captures a saboteur by the generic mark alone, on a human's menu route and on this one.
    for (const auto flag : {std::optional<bool>{}, std::optional<bool>{false}, std::optional<bool>{true}})
        for (const bool named : {false, true}) for (const bool generic : {false, true}) {
            const std::string who = std::string(named ? generic ? " (both marks" : " (named only" : generic ? " (generic only" : " (neither mark")
                + (flag ? *flag ? ", flag set)" : ", flag unset)" : ", flag absent)");
            for (const bool human : {true, false}) {
                auto config = human ? setup() : computer_setup();
                config.ability_host->profiles[0].named = named;
                if (generic) config.ability_host->generic_hero_types = {1000};
                for (const auto& planet : config.planets) config.ability_host->theft_planets.push_back({planet.id, {}, {}, {}, flag});
                const bool captured = generic && flag.value_or(false);
                auto game = take(eawr::campaign::GameSession::create(config));
                if (human && captured) order(game, 1, gc::PrepareGalacticAbility{saboteur(config), config.planets[0].id, gc::AbilityKind::structure_sabotage});
                else if (human) order(game, 2, gc::ExecutePreparedAbility{prepare(game, saboteur(config), config, pool, hashes)});
                else order(game, 1, gc::DeployGroundAbility{saboteur(config), config.planets[0].id});
                hashes.push_back(take(game.step(pool)).state_hash.get());
                const auto& results = game.galaxy().ability_state()->results;
                expect(results.size() == 1 && results[0].outcome == (captured ? gc::AbilityOutcome::refused : gc::AbilityOutcome::purchased),
                    "the saboteur is captured or acts" + who);
                expect(structures(game).size() == (captured ? 4U : 3U) && credits(game) == f(human && !captured ? 900 : 1000),
                    "a captured saboteur destroys nothing and pays nothing" + who);
            }
        }
    {   // Nothing it can afford: nobody acts and the saboteur stays.
        auto config = computer_setup(); config.player_economy->players[1].credits = f(10);
        std::erase_if(config.production->planets[0].objects, [](const auto& object) { return object.id == 9004; });
        const auto game = land_saboteur(config, pool, hashes);
        expect(structures(game).size() == 3 && game.return_state().heroes.empty() && game.galaxy().ability_state()->preparations.empty(),
            "a computer player that can afford no structure keeps its saboteur");
    }
    {   // WGCH-31: a planet that captures generic heroes takes the saboteur first, whatever its owner can afford.
        for (const std::int64_t money : {1000, 0}) {
            auto config = computer_setup(); config.player_economy->players[1].credits = f(money);
            std::erase_if(config.production->planets[0].objects, [](const auto& object) { return object.id == 9004; });
            config.ability_host->profiles[0].named = false; config.ability_host->generic_hero_types = {1000};
            gc::TheftPlanet row; row.planet = config.planets[0].id; row.auto_capture_minor = true;
            config.ability_host->theft_planets = {row};
            const auto game = land_saboteur(config, pool, hashes);
            const auto* state = game.galaxy().ability_state();
            expect(structures(game).size() == 3 && credits(game) == f(money) && state->sabotage_history.empty(), "a captured saboteur destroys nothing");
            expect(state->results.size() == 1 && state->results[0].outcome == gc::AbilityOutcome::refused
                && state->results[0].kind == gc::AbilityKind::structure_sabotage, "the capture is a refused sabotage");
            const auto records = game.galaxy().snapshot()->actor_records();
            expect(std::none_of(records.begin(), records.end(), [&](const auto& actor) { return actor.id == saboteur(config) && !actor.dead; }),
                "the planet takes the saboteur");
        }
    }
    {   // A save taken after it restores to the same state and goes on the same way.
        const auto config = computer_setup(); auto game = land_saboteur(config, pool, hashes);
        const auto identities = cp::game_identities(config); const auto saved = take(cp::save_game_checkpoint(game, identities));
        auto restored = take(cp::load_game_checkpoint(saved, identities, {}, pool));
        expect(take(cp::save_game_checkpoint(restored.session, identities)) == saved, "a computer player's sabotage restores");
        const auto next = take(game.step(pool)).state_hash.get();
        expect(take(restored.session.step(pool)).state_hash.get() == next, "the restored game steps to the same state");
        hashes.push_back(next);
    }
}
// WGUI-187-S8, WGCH-135: a computer player's sabotage tells the planet's owner alone which hero destroyed which structure where.
// A human saboteur's paid sabotage and a planet without a human owner tell nobody, and listening leaves the state as it is.
void victim_line(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    using Notice = gc::GalacticFeedbackNotice;
    constexpr auto bystander = ability_fixture::neutral_player; // a second human seat that owns no planet
    enum class Case { computer, human, unwatched };
    for (const auto which : {Case::computer, Case::human, Case::unwatched}) {
        auto config = which == Case::human ? setup() : computer_setup();
        auto& observer = ability_fixture::add_observer(config, 1, {1000, 2000, 2001, 2002});
        observer.solo_reference_human = 0;
        if (which == Case::computer) observer.human_observers = {1, bystander};
        else if (which == Case::human) observer.human_observers = {1, 2};
        else observer.human_observers = {bystander};
        const auto here = config.planets[0].id;
        std::vector<Notice> lines;
        std::vector<std::string> states;
        for (const bool listening : {true, false}) {
            auto game = take(eawr::campaign::GameSession::create(config));
            if (listening) game.set_feedback_notice_handler([&](const auto& notice) {
                if (notice.kind == Notice::Kind::advisor_line) lines.push_back(notice); });
            std::vector<std::string> scratch;
            if (which == Case::human) order(game, 2, gc::ExecutePreparedAbility{prepare(game, saboteur(config), config, pool, scratch)});
            else order(game, 1, gc::DeployGroundAbility{saboteur(config), here});
            states.push_back(take(game.step(pool)).state_hash.get());
            const auto left = structures(game);
            expect(left.size() == 3, "the sabotage was carried out");
            if (!listening || which != Case::computer) continue;
            gc::TypeId destroyed{};
            for (const auto& object : config.production->planets[0].objects)
                if (std::find(left.begin(), left.end(), object.id) == left.end()) destroyed = object.type;
            expect(lines.size() == 1 && lines[0].player == 1 && lines[0].advisor == Notice::Advisor::sabotage_victim
                && lines[0].ability == gc::AbilityKind::structure_sabotage && lines[0].planet == here && lines[0].actor_type == 1000
                && lines[0].target_type == destroyed && lines[0].colour_player == 2,
                "the planet's owner alone reads which hero sabotaged which structure on which planet");
        }
        if (which != Case::computer) expect(lines.empty(), "a human's sabotage and a planet without a human owner name no line");
        expect(states[0] == states[1], "the line does not change the state");
        hashes.push_back(states[0]);
    }
}
// WGCH-77 / WGCH-134: a computer player's sabotage tells every player's plots that the hero landed. A human's, paid through the
// menu, does not: the original's menu route reports the structure only (WGCH-30).
void landing_story(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    for (const bool human : {false, true}) {
        const auto config = human ? setup() : computer_setup();
        auto game = take(eawr::campaign::GameSession::create(config));
        take(ability_fixture::install_landing_story(game, config, config.planets[0].id, "BEARER"));
        if (human) order(game, 2, gc::ExecutePreparedAbility{prepare(game, saboteur(config), config, pool, hashes)});
        else order(game, 1, gc::DeployGroundAbility{saboteur(config), config.planets[0].id});
        const auto stepped = take(game.step(pool)); hashes.push_back(stepped.state_hash.get());
        std::vector<std::string> fired;
        for (const auto& row : stepped.story_triggers) fired.push_back(row.event);
        expect(structures(game).size() == 3, "the sabotage was carried out");
        if (human) expect(fired.empty(), "a human's paid sabotage reports no landing");
        else expect(ability_fixture::heard_landing(fired), "every player's plots hear a computer player's saboteur land, then deploy");
    }
}
} // namespace
int case_galactic_ability_sabotage_tests() {
    ability_fixture::arm_watchdog();
    try {
        std::vector<std::string> baseline; eawr::platform::ThreadWorkerAdapter one(1); cases(one, baseline); capture(one, baseline); lifecycle(one, baseline); computer_route(one, baseline); landing_story(one, baseline); victim_line(one, baseline); story_moments(one); map_effect(one);
        for (std::size_t workers : {2U, 4U, 8U}) {
            eawr::platform::ThreadWorkerAdapter pool(workers); std::vector<std::string> hashes; cases(pool, hashes); capture(pool, hashes); voiced(pool, hashes); lifecycle(pool, hashes); computer_route(pool, hashes); landing_story(pool, hashes); victim_line(pool, hashes);
            expect(hashes == baseline, "sabotage effects and restore hashes equal on 1/2/4/8");
        }
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    return galactic_test::failures ? 1 : 0;
}
