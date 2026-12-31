#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <vector>
#include "../support/result.hpp"
#include "galactic_support.hpp"
#include "ability_fixture.hpp"
#include "eawr/campaign/galactic_story_scripts.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/script/authoritative/scheduler.hpp"
#include "eawr/sim/galactic/ability_host.hpp"
#include "eawr/sim/galactic/story_engine.hpp"
#include "eawr/units/unit_tables.hpp"
#include "eawr/vfs/vfs.hpp"

#include <exception>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
using eawr::testing::take;

// WGCH-20..26/52/91..95/131..134: live hero neutralization on the shared ability host, over a fixture hero (the
// story bounty hunters are a later lane). Preparation prices each hostile hero and samples both absence times;
// execution removes the victim, counts the history, pays, then consumes the actor.
namespace {
namespace gc = eawr::sim::galactic;
namespace cp = eawr::checkpoint;
using galactic_test::expect;
using eawr::sim::math::Fixed;

Fixed f(std::int64_t n) { return take(Fixed::from_integer(n)); }
using ability_fixture::base_setup;
eawr::sim::EntityId neutralizer(const gc::GalacticSetup& s) { return s.fleets[1].members[0].id; }
eawr::sim::EntityId victim(const gc::GalacticSetup& s) { return s.fleets[0].members[0].id; }
void order(eawr::campaign::GameSession& game, std::uint64_t sequence, gc::CommandPayload payload) {
    take(game.submit({{game.completed_tick(), {2}, sequence}, std::move(payload)}));
}

// The fixture victim is the opposing hero of the same type, parked in orbit of the same planet.
gc::GalacticSetup setup(bool hostile_present = true) {
    auto s = base_setup(false); s.seed = 1;
    auto& profile = s.ability_host->profiles[0]; profile.has_market = false;
    auto& n = profile.neutralize.emplace(); n.name = "NEU"; n.initially_enabled = true;
    n.base_curve = {{f(0), f(0)}, {f(2), f(1)}};          // level 1 -> 1/2
    n.history_curve = {{f(0), f(0)}, {f(1000), f(750)}};
    n.corruption_curve = {{f(0), f(0)}, {f(4), f(1)}};    // corrupted -> 1/4
    n.minor_modifier = f(1); n.major_modifier = f(2);
    n.actor_absence_min = f(120); n.actor_absence_max = f(150);
    n.target_absence_min = f(240); n.target_absence_max = f(300);
    n.can_minor = n.can_major = true;
    s.ability_host->activated_neutralize_abilities = {"NEU"};
    s.ability_host->neutralization_targets = {{1000, f(20), true, true}};
    auto& control = ability_fixture::add_control(s);
    control.types = {{1000, 0, false, false}};
    for (const auto& planet : s.planets) {
        gc::ControlPlanet row; row.planet = planet.id; row.type = 1000;
        row.surface_accessible = true; row.ground_base = {planet.owner, 1}; row.starbase = {planet.owner, 1};
        control.planets.push_back(row);
        s.ability_host->theft_planets.push_back({planet.id, f(3), f(1), {}, false});
    }
    // The synthetic galaxy may already park the opposing fleet here: place it explicitly either way.
    const auto home = hostile_present ? s.planets[0].id : s.planets[1].id;
    s.fleets[0].orbit = home;
    for (auto& row : s.census->objects) if (row.id == victim(s)) row.planet = home;
    return s;
}
gc::PreparedAbility prepare(eawr::campaign::GameSession& game, const gc::GalacticSetup& config,
    const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    order(game, 1, gc::PrepareGalacticAbility{neutralizer(config), config.planets[0].id, gc::AbilityKind::hero_neutralization});
    hashes.push_back(take(game.step(pool)).state_hash.get());
    expect(game.galaxy().ability_state()->preparations.size() == 1, "neutralization preparation is retained");
    return gc::prepared_ability(game.galaxy().ability_state()->preparations.at(0), 0);
}
Fixed credits(const eawr::campaign::GameSession& game) { return game.galaxy().snapshot()->player_economy()->players[1].credits; }
// #6120: the reason of the refusal the last step produced, none when it produced no refusal.
gc::GalacticRejectReason refusal(const eawr::campaign::GameSession& game) {
    const auto snapshot = game.galaxy().snapshot();
    for (const auto& event : snapshot->events())
        if (event.kind == gc::GalacticEventKind::command_rejected) return event.reason;
    return gc::GalacticRejectReason::none;
}
bool present(const eawr::campaign::GameSession& game, eawr::sim::EntityId id) {
    const auto records = game.galaxy().snapshot()->actor_records();
    return std::any_of(records.begin(), records.end(), [&](const auto& row) { return row.id == id; });
}

void cases(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    {
        auto config = setup();
        auto& n = *config.ability_host->profiles[0].neutralize;
        n.base_curve = {{f(1), f(1)}, {f(1), f(1)}};
        n.history_curve = {{f(0), f(0)}, {f(1), f(2)}, {f(1), f(3)}};
        auto game = eawr::campaign::GameSession::create(config);
        expect(static_cast<bool>(game), "neutralization host accepts duplicate curve points");
        if (game) {
            const auto identities = cp::game_identities(config);
            const auto saved = cp::save_game_checkpoint(game.value(), identities);
            expect(static_cast<bool>(saved), "duplicate curves save in checkpoint");
            if (saved) {
                const auto restored = cp::load_game_checkpoint(saved.value(), identities, {}, pool);
                expect(static_cast<bool>(restored), "duplicate curves restore from checkpoint");
                if (restored) expect(restored.value().session.galaxy().setup().ability_host == config.ability_host,
                    "checkpoint preserves duplicate curve order and values");
            }
        }
    }
    {   // Price (WGCH-22), absence samples (WGCH-21/93), forgery, restore, success (WGCH-26).
        const auto config = setup(); auto game = take(eawr::campaign::GameSession::create(config));
        const auto prepared = prepare(game, config, pool, hashes);
        // Named victim: base 20 x major 2 = 40; + 40 x 1/2 (starbase level 1, ally of the controller); no history;
        // - 40 x 1/4 (corrupted planet) = 50.
        expect(prepared.kind == gc::AbilityKind::hero_neutralization && prepared.target == victim(config) && prepared.valid
            && prepared.price == f(50) && prepared.company == 1000, "prepared target, company type and WGCH-22 price");
        expect(prepared.absence >= f(120) && prepared.absence <= f(150) && prepared.target_absence >= f(240)
            && prepared.target_absence <= f(300), "actor and target absence come from their own authored ranges");
        const auto payload = gc::encode_payload(gc::ExecutePreparedAbility{prepared});
        expect(gc::decode_payload(gc::CommandLayer::galactic, gc::galactic_opcodes::special_execute, payload)
            == gc::CommandPayload{gc::ExecutePreparedAbility{prepared}}, "neutralization command round trip");
        auto forged = prepared; forged.price = f(1);
        order(game, 2, gc::ExecutePreparedAbility{forged}); hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(credits(game) == f(1000) && present(game, victim(config)) && game.return_state().heroes.empty(), "forged price changes nothing");
        const auto identities = cp::game_identities(config); const auto saved = take(cp::save_game_checkpoint(game, identities));
        auto fresh = take(cp::load_game_checkpoint(saved, identities, {}, pool));
        expect(take(cp::save_game_checkpoint(fresh.session, identities)) == saved, "prepared neutralization restores with draws and prices");
        game = std::move(fresh.session);
        order(game, 3, gc::ExecutePreparedAbility{prepared}); hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(credits(game) == f(950), "the prepared price is debited once");
        expect(!present(game, victim(config)) && !present(game, neutralizer(config)), "victim and actor both leave through the canonical loss");
        expect(game.return_state().heroes.size() == 2, "both heroes are scheduled by the shared return owner");
        const auto* state = game.galaxy().ability_state();
        expect(state->neutralization_history.size() == 1 && state->neutralization_history[0].company == 1000
            && state->neutralization_history[0].attacker == 2 && state->neutralization_history[0].count == 1,
            "history is keyed by company type and attacking player (WGCH-94)");
        expect(state->results.size() == 1 && state->results[0].outcome == gc::AbilityOutcome::purchased
            && state->results[0].kind == gc::AbilityKind::hero_neutralization, "typed purchased result");
        const auto settled = take(cp::save_game_checkpoint(game, identities)); auto restored = take(cp::load_game_checkpoint(settled, identities, {}, pool));
        expect(take(cp::save_game_checkpoint(restored.session, identities)) == settled, "settled neutralization and history restore");
        hashes.push_back(restored.session.state_sha256());
    }
    {   // A disabled option (the ability may not neutralize major heroes) stays listed but cannot execute (WGCH-24/132).
        auto config = setup(); config.ability_host->profiles[0].neutralize->can_major = false;
        auto game = take(eawr::campaign::GameSession::create(config));
        const auto prepared = prepare(game, config, pool, hashes);
        expect(!prepared.valid && prepared.target == victim(config), "an invalid option is still prepared");
        order(game, 2, gc::ExecutePreparedAbility{prepared}); hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(credits(game) == f(1000) && present(game, victim(config)) && game.return_state().heroes.empty()
            && game.galaxy().ability_state()->neutralization_history.empty(), "an invalid option never charges or removes");
    }
    {   // An unaffordable price refuses (WGCH-24/92).
        auto config = setup(); config.player_economy->players[1].credits = f(10);
        auto game = take(eawr::campaign::GameSession::create(config));
        const auto prepared = prepare(game, config, pool, hashes);
        order(game, 2, gc::ExecutePreparedAbility{prepared}); hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(credits(game) == f(10) && present(game, victim(config)), "insufficient credits refuse before any mutation");
    }
    {   // #6120: the human's drop on a planet slot (DeployGroundAbility) prepares the menu only while the profile lists
        // neutralization as ground-activated (WGCH-187); an unlisted profile is refused and the seat is told so.
        auto config = setup(); config.ability_host->profiles[0].ground_activated = {gc::AbilityKind::hero_neutralization};
        auto game = take(eawr::campaign::GameSession::create(config));
        order(game, 1, gc::DeployGroundAbility{neutralizer(config), config.planets[0].id});
        hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(game.galaxy().ability_state()->preparations.size() == 1, "a human's drop prepares the neutralization menu");
        auto unlisted = setup(); unlisted.ability_host->profiles[0].ground_activated.clear();
        auto refused = take(eawr::campaign::GameSession::create(unlisted));
        order(refused, 1, gc::DeployGroundAbility{neutralizer(unlisted), unlisted.planets[0].id});
        hashes.push_back(take(refused.step(pool)).state_hash.get());
        expect(refused.galaxy().ability_state()->preparations.empty(), "an unlisted profile prepares nothing on a drop");
        expect(refusal(refused) == gc::GalacticRejectReason::ability_not_usable_here, "the unlisted drop is still refused for the seat, with its own reason");
    }
    {   // #6270 (WGCH-24/93): an AI seat chooses among the valid options its credits cover and executes the same step;
        // nothing valid or affordable leaves the hero where it is. A human is given the menu instead (above).
        const auto ai_seat = [&](auto&& adjust) {
            auto config = setup(); config.ability_host->profiles[0].ground_activated = {gc::AbilityKind::hero_neutralization};
            for (auto& row : config.economy_corruption->players) if (row.player == 2) row.human = false;
            adjust(config);
            auto game = take(eawr::campaign::GameSession::create(config));
            order(game, 1, gc::DeployGroundAbility{neutralizer(config), config.planets[0].id});
            hashes.push_back(take(game.step(pool)).state_hash.get());
            return std::make_pair(std::move(game), std::move(config));
        };
        {
            auto [game, config] = ai_seat([](auto&) {});
            expect(credits(game) == f(950), "an AI seat pays the prepared price of its chosen option");
            expect(!present(game, victim(config)) && !present(game, neutralizer(config)), "an AI neutralization removes victim and actor");
            const auto* state = game.galaxy().ability_state();
            expect(state->results.size() == 1 && state->results[0].outcome == gc::AbilityOutcome::purchased
                && state->results[0].kind == gc::AbilityKind::hero_neutralization, "the AI's neutralization settles as a purchase");
            expect(state->neutralization_history.size() == 1 && state->neutralization_history[0].count == 1, "and counts in the history");
            expect(game.return_state().heroes.size() == 2, "both heroes are scheduled to return");
        }
        {   // Two admissible options: the one draw picks exactly one, and the same seed picks the same one every time.
            constexpr eawr::sim::EntityId second = 60000;
            const auto run = [&] {
                auto [game, config] = ai_seat([&](auto& c) {
                    c.fleets[0].members.push_back({second, 1000});
                    c.census->objects.push_back(ability_fixture::census_actor(second, 1000, 1, c.fleets[0].orbit, c.fleets[0].id));
                    std::sort(c.census->objects.begin(), c.census->objects.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
                });
                const bool first_gone = !present(game, victim(config)), second_gone = !present(game, second);
                expect(first_gone != second_gone, "exactly one of two admissible heroes is neutralized");
                expect(credits(game) == f(950) && game.galaxy().ability_state()->results.size() == 1, "one purchase of the prepared price");
                return second_gone;
            };
            expect(run() == run(), "a fixed seed picks the same option every time");
        }
        {   // The unaffordable option is not chosen: the hero stays, nothing is paid, no menu is left open.
            auto [game, config] = ai_seat([](auto& c) { c.player_economy->players[1].credits = f(10); });
            expect(credits(game) == f(10) && present(game, victim(config)) && present(game, neutralizer(config)),
                "an AI that cannot afford the option does nothing");
            expect(game.galaxy().ability_state()->preparations.empty() && game.galaxy().ability_state()->results.empty(),
                "an unaffordable AI option leaves no preparation or result");
        }
        {   // A disabled option (the ability may not neutralize major heroes) is not admissible for the AI.
            auto [game, config] = ai_seat([](auto& c) { c.ability_host->profiles[0].neutralize->can_major = false; });
            expect(credits(game) == f(1000) && present(game, victim(config)) && game.galaxy().ability_state()->preparations.empty(),
                "an AI never picks an option the ability may not use");
        }
    }
    {   // #6120: a human's hero landing from a transport is not a drop. With no hero to neutralize it says nothing (a stale
        // refusal would show on the next plain move of that hero); with one, the menu is prepared as before.
        const auto landing = [&](bool hostile_present) {
            auto config = setup(hostile_present);
            const auto parent = neutralizer(config), target = config.planets[0].id;
            constexpr eawr::sim::EntityId hero = 50000;
            config.fleets[1].members[0].type = 2000;
            config.census->objects[1].original_type = config.census->objects[1].current_type = 2000;
            config.census->objects.push_back(ability_fixture::census_actor(hero, 1000, 2, target, parent));
            config.census->types.push_back({2000, {}, 0});
            config.fleet_control->types.push_back({2000, true, true, false});
            config.control->types.push_back({2000, 0, false, false});
            auto& movement = ability_fixture::add_movement(config);
            movement.types[1].transport = true;
            movement.contents = {{parent, {{hero, 1000}}}};
            config.ability_host->profiles[0].ground_activated = {gc::AbilityKind::hero_neutralization};
            auto world = take(gc::GalacticSession::create(config));
            const auto landed = take(world.land_native_transports(2, config.fleets[1].id));
            expect(landed.admitted, "the hostile landing is admitted");
            hashes.push_back(world.state_sha256());
            const auto snapshot = world.snapshot();
            const bool refused = std::any_of(snapshot->events().begin(), snapshot->events().end(),
                [](const auto& event) { return event.kind == gc::GalacticEventKind::command_rejected; });
            return std::make_pair(world.ability_state()->preparations.size(), refused);
        };
        const auto empty = landing(false);
        expect(empty.first == 0 && !empty.second, "a landing with no hero to neutralize prepares nothing and refuses nothing");
        const auto hostile = landing(true);
        expect(hostile.first == 1 && !hostile.second, "a landing next to a hostile hero prepares the menu");
    }
    {   // No hostile hero at the planet: no menu (WGCH-20).
        const auto config = setup(false); auto game = take(eawr::campaign::GameSession::create(config));
        order(game, 1, gc::PrepareGalacticAbility{neutralizer(config), config.planets[0].id, gc::AbilityKind::hero_neutralization});
        hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(game.galaxy().ability_state()->preparations.empty(), "no hostile hero means no neutralization menu");
        expect(refusal(game) == gc::GalacticRejectReason::neutralize_no_hero, "an empty planet refuses as no hero to neutralize");
    }
    {   // An allied hero is never a target.
        auto config = setup();
        for (auto& relation : config.control->relations) if (relation.player == 1 && relation.other == 2) relation.allied = true;
        for (auto& relation : config.control->relations) if (relation.player == 2 && relation.other == 1) relation.allied = true;
        auto game = take(eawr::campaign::GameSession::create(config));
        order(game, 1, gc::PrepareGalacticAbility{neutralizer(config), config.planets[0].id, gc::AbilityKind::hero_neutralization});
        hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(game.galaxy().ability_state()->preparations.empty(), "an ally of the neutralizer is not offered");
        expect(refusal(game) == gc::GalacticRejectReason::neutralize_allied_hero, "an ally's hero refuses as allied, not as an empty planet");
    }
    {   // A hostile hero without a neutralization price is told apart from an empty planet and from an ally.
        auto config = setup(); config.ability_host->neutralization_targets.clear();
        auto game = take(eawr::campaign::GameSession::create(config));
        order(game, 1, gc::PrepareGalacticAbility{neutralizer(config), config.planets[0].id, gc::AbilityKind::hero_neutralization});
        hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(game.galaxy().ability_state()->preparations.empty(), "a hero with no neutralization price is not offered");
        expect(refusal(game) == gc::GalacticRejectReason::neutralize_not_targetable, "an unpriced hero refuses as not targetable");
    }
    {   // An ability the faction has not activated refuses as unavailable.
        auto config = setup(); config.ability_host->activated_neutralize_abilities.clear();
        auto game = take(eawr::campaign::GameSession::create(config));
        order(game, 1, gc::PrepareGalacticAbility{neutralizer(config), config.planets[0].id, gc::AbilityKind::hero_neutralization});
        hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(game.galaxy().ability_state()->preparations.empty(), "a deactivated ability prepares nothing");
        expect(refusal(game) == gc::GalacticRejectReason::neutralize_unavailable, "a deactivated ability refuses as unavailable");
    }
    {   // Execution refusals are plain too: a price the player cannot pay says so.
        auto config = setup(); config.player_economy->players[1].credits = f(10);
        auto game = take(eawr::campaign::GameSession::create(config));
        const auto prepared = prepare(game, config, pool, hashes);
        order(game, 2, gc::ExecutePreparedAbility{prepared}); hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(refusal(game) == gc::GalacticRejectReason::insufficient_credits, "an unaffordable price refuses as insufficient credits");
    }
}
// WGCH-20/63/94/105: the planet's active credit siphon is a target of its own. Its source left when it was deployed, so its type
// is on no planet; only the siphon's copied types name it. 3000 is the source, 4000 the transport it came in.
constexpr gc::TypeId envoy = 3000, envoy_company = 4000;
gc::GalacticSetup siphoned(const bool hostile_present = false) {
    auto config = setup(hostile_present);
    config.economy_corruption->planets[0].siphon = {true, 1, take(Fixed::from_ratio(1, 2)), 1000000, envoy, envoy_company};
    config.ability_host->neutralization_targets.push_back({envoy, f(80), true, true});
    config.ability_host->generic_hero_types = {envoy};
    config.ability_host->profiles[0].ground_activated = {gc::AbilityKind::hero_neutralization};
    return config;
}
// A source whose type authors one hero mark, both or none, as the planet's siphon or as a hero on the map. Price 80 without any curve.
struct Marks { bool named{}, generic{}; };
gc::GalacticSetup marked(const bool on_map, const Marks marks) {
    auto config = siphoned(on_map);
    config.census->types.push_back({envoy, f(1), 0});
    config.fleet_control->types.push_back({envoy, false, true, false}); config.control->types.push_back({envoy, 0, false, false});
    if (on_map) {
        config.economy_corruption->planets[0].siphon = {};
        config.fleets[0].members[0].type = envoy;
        for (auto& row : config.census->objects) if (row.id == victim(config)) row.original_type = row.current_type = envoy;
    }
    gc::GalacticAbilityProfile source; source.type = envoy; source.has_market = false; source.lifecycle_only = true; source.named = marks.named;
    config.ability_host->profiles.push_back(source);
    config.ability_host->generic_hero_types.clear();
    if (marks.generic) config.ability_host->generic_hero_types.push_back(envoy);
    auto& hunter = *config.ability_host->profiles[0].neutralize;
    hunter.base_curve.clear(); hunter.history_curve.clear(); hunter.corruption_curve.clear();
    hunter.minor_modifier = f(2); hunter.major_modifier = f(3);
    return config;
}
bool siphon_active(const eawr::campaign::GameSession& game) {
    return game.galaxy().snapshot()->economy_corruption()->planets[0].siphon.active;
}
void siphon_target(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    const auto drop = [&](const gc::GalacticSetup& config) {
        auto game = take(eawr::campaign::GameSession::create(config));
        order(game, 1, gc::DeployGroundAbility{neutralizer(config), config.planets[0].id});
        hashes.push_back(take(game.step(pool)).state_hash.get());
        return game;
    };
    {   // The siphon is the only target of the planet: the drop opens the menu, and the choice ends the siphon.
        const auto config = siphoned(); auto game = drop(config);
        const auto& menus = game.galaxy().ability_state()->preparations;
        expect(menus.size() == 1 && menus[0].open && menus[0].target_choices.size() == 1, "a planet whose only target is a siphon opens the menu");
        const auto prepared = gc::prepared_ability(menus.at(0), 0);
        // Generic source: 80 x minor 1 = 80; + 80 x 1/2 (ground base level 1, recipient controls the planet); - 80 x 1/4 (corrupted).
        expect(!prepared.target && prepared.company == envoy_company && prepared.valid && prepared.price == f(100),
            "the siphon is offered by its company with the WGCH-22 price of its source type");
        expect(prepared.absence >= f(120) && prepared.absence <= f(150) && prepared.target_absence >= f(240)
            && prepared.target_absence <= f(300), "a siphon option samples both absences like any other");
        const auto payload = gc::encode_payload(gc::ExecutePreparedAbility{prepared});
        expect(gc::decode_payload(gc::CommandLayer::galactic, gc::galactic_opcodes::special_execute, payload)
            == gc::CommandPayload{gc::ExecutePreparedAbility{prepared}}, "a command without a victim identity survives the wire");
        const auto identities = cp::game_identities(config); const auto saved = take(cp::save_game_checkpoint(game, identities));
        auto loaded = take(cp::load_game_checkpoint(saved, identities, {}, pool));
        expect(take(cp::save_game_checkpoint(loaded.session, identities)) == saved, "a save keeps the siphon's source types and the open menu");
        game = std::move(loaded.session);
        order(game, 2, gc::ExecutePreparedAbility{prepared}); hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(!siphon_active(game) && credits(game) == f(900), "neutralizing the siphon ends it for the prepared price");
        expect(!present(game, neutralizer(config)) && present(game, victim(config)) && game.return_state().heroes.size() == 1,
            "only the hunter leaves; nothing is scheduled for the siphon's source");
        const auto* state = game.galaxy().ability_state();
        expect(state->neutralization_history.size() == 1 && state->neutralization_history[0].company == envoy_company
            && state->neutralization_history[0].attacker == 2 && state->neutralization_history[0].count == 1, "history counts the siphon's company");
        expect(state->results.size() == 1 && state->results[0].outcome == gc::AbilityOutcome::purchased, "a neutralized siphon settles as a purchase");
    }
    {   // Next to a hero the siphon is the last row.
        const auto config = siphoned(true); auto game = drop(config);
        const auto& menus = game.galaxy().ability_state()->preparations;
        expect(menus.size() == 1 && menus[0].target_choices.size() == 2 && menus[0].target_choices[0].target == victim(config)
            && !menus[0].target_choices[1].target, "a hero is listed before the siphon");
    }
    {   // Permissions: a hunter that is no named hero asks the minor flag of the source type (WGCH-52).
        auto config = siphoned(); config.ability_host->profiles[0].named = false;
        config.ability_host->neutralization_targets.back().minor_allowed = false;
        auto game = drop(config);
        const auto& menus = game.galaxy().ability_state()->preparations;
        expect(menus.size() == 1 && menus[0].target_choices.size() == 1 && !menus[0].target_choices[0].valid,
            "a siphon the hunter may not neutralize stays listed and disabled");
        auto minor = siphoned(); minor.ability_host->profiles[0].named = false;
        minor.ability_host->neutralization_targets.back().major_allowed = false;
        auto hunted = drop(minor);
        const auto& open = hunted.galaxy().ability_state()->preparations;
        expect(open.size() == 1 && open[0].target_choices.size() == 1 && open[0].target_choices[0].valid, "a generic hunter reads only the minor flag");
        order(hunted, 2, gc::ExecutePreparedAbility{gc::prepared_ability(open.at(0), 0)}); hashes.push_back(take(hunted.step(pool)).state_hash.get());
        expect(!siphon_active(hunted) && credits(hunted) == f(900), "a generic hunter ends the siphon");
    }
    const auto refused = [&](const char* why, gc::GalacticRejectReason reason, auto&& adjust) {
        auto config = siphoned(); adjust(config); auto game = drop(config);
        expect(game.galaxy().ability_state()->preparations.empty() && refusal(game) == reason, why);
    };
    using Reason = gc::GalacticRejectReason;
    refused("no siphon, no hero", Reason::neutralize_no_hero, [](auto& c) { c.economy_corruption->planets[0].siphon.active = false; });
    refused("the hunter's own siphon is no target", Reason::neutralize_no_hero, [](auto& c) { c.economy_corruption->planets[0].siphon.recipient = 2; });
    refused("an ally's siphon is no target", Reason::neutralize_allied_hero, [](auto& c) {
        for (auto& row : c.control->relations) if (row.player != row.other && row.player != 3 && row.other != 3) row.allied = true; });
    refused("a siphon without a recorded source is not targetable", Reason::neutralize_not_targetable, [](auto& c) {
        c.economy_corruption->planets[0].siphon.source_type = c.economy_corruption->planets[0].siphon.company_type = 0; });
    // A siphon needs no positive cost (WGCH-20/22): the row costs the floor of 1 credit and still asks the permissions. A loaded source
    // type without a cost, or with 0, has a row with the cost 0; without any row it has no permission.
    for (const bool named_hunter : {true, false}) for (const int source : {0, 1, 2}) { // permitted, denied, no row
        auto config = siphoned(); config.ability_host->profiles[0].named = named_hunter;
        auto& targets = config.ability_host->neutralization_targets;
        if (source == 2) targets.pop_back();
        else targets.back() = {envoy, {}, named_hunter ? source == 0 : true, named_hunter ? true : source == 0}; // the other flag never matters
        const auto draws = config.economy_corruption->random_draws;
        auto game = drop(config);
        const auto& menus = game.galaxy().ability_state()->preparations;
        const bool listed = menus.size() == 1 && menus[0].target_choices.size() == 1;
        expect(listed, "a hostile siphon is listed without a price");
        if (!listed) continue;
        const auto prepared = gc::prepared_ability(menus[0], 0);
        expect(!prepared.target && prepared.price == f(1) && prepared.valid == (source == 0), "for 1 credit, disabled without the matching permission");
        expect(game.galaxy().snapshot()->economy_corruption()->random_draws == draws + 2, "an unpriced siphon draws both absences, denied or not");
        order(game, 2, gc::ExecutePreparedAbility{prepared}); hashes.push_back(take(game.step(pool)).state_hash.get());
        if (source == 0) expect(!siphon_active(game) && credits(game) == f(999) && !present(game, neutralizer(config)), "the siphon ends for 1 credit");
        else expect(siphon_active(game) && credits(game) == f(1000) && present(game, neutralizer(config))
            && refusal(game) == Reason::neutralize_not_targetable, "a disabled siphon row cannot be bought");
    }
    {   // The cost 0 belongs to the siphon alone: the same type on the map is no target.
        auto config = siphoned(true); config.ability_host->neutralization_targets.front().cost = {};
        auto game = drop(config);
        const auto& menus = game.galaxy().ability_state()->preparations;
        expect(menus.size() == 1 && menus[0].target_choices.size() == 1 && !menus[0].target_choices[0].target, "a hero without a price is not listed beside the siphon");
    }
    {   // #13400: the surcharge for earlier neutralizations is for a living named hero only (WGCH-22). A factor that is too large for this
        // price is never worked out for a siphon, so its row stays: 1000000, + 1/2 for the base, - 1/4 for the corruption.
        auto config = siphoned();
        config.ability_host->neutralization_targets.back().cost = f(1000000);
        config.ability_host->profiles[0].neutralize->history_curve = {{f(0), f(1000000)}, {f(1000), f(1000000)}};
        // The credit limit comes from the planets a player owns (WGEP-17), so the limit per planet has to allow this balance too.
        config.fiscal->credit_cap_per_planet = f(2000000);
        config.player_economy->players[1].credits = config.player_economy->players[1].credit_cap = f(2000000);
        auto game = drop(config);
        expect(credits(game) == f(2000000), "the hunter's owner can pay the extreme price");
        const auto& menus = game.galaxy().ability_state()->preparations;
        const bool listed = menus.size() == 1 && menus[0].target_choices.size() == 1;
        expect(listed, "an unused surcharge that is too large keeps the siphon listed");
        if (listed) {
            const auto prepared = gc::prepared_ability(menus[0], 0);
            expect(!prepared.target && prepared.valid && prepared.price == f(1250000), "the siphon's price has no surcharge");
            order(game, 2, gc::ExecutePreparedAbility{prepared}); hashes.push_back(take(game.step(pool)).state_hash.get());
            expect(!siphon_active(game) && credits(game) == f(750000), "the siphon with the extreme values is neutralized");
        }
    }
    {   // Too little money refuses before payment.
        auto config = siphoned(); config.player_economy->players[1].credits = f(10);
        auto game = drop(config);
        order(game, 2, gc::ExecutePreparedAbility{gc::prepared_ability(game.galaxy().ability_state()->preparations.at(0), 0)});
        hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(refusal(game) == Reason::insufficient_credits && siphon_active(game) && credits(game) == f(10) && present(game, neutralizer(config)),
            "a siphon the player cannot pay stays");
    }
    {   // WGCH-52: the hunter's current type chooses the permission. This one was built as the generic type 5000 and is the named 1000 now.
        auto config = siphoned(true);
        const auto hunter = neutralizer(config);
        config.census->types.push_back({5000, f(1), 0});
        config.fleet_control->types.push_back({5000, false, true, false}); config.control->types.push_back({5000, 0, false, false});
        config.fleets[1].members[0].type = 5000;
        for (auto& row : config.census->objects) if (row.id == hunter) row.original_type = 5000;
        gc::GalacticAbilityProfile generic; generic.type = 5000; generic.has_market = false; generic.lifecycle_only = true;
        config.ability_host->profiles.push_back(generic);
        for (auto& row : config.ability_host->neutralization_targets) row.minor_allowed = false;
        auto game = drop(config);
        const auto& menus = game.galaxy().ability_state()->preparations;
        expect(menus.size() == 1 && menus[0].target_choices.size() == 2 && menus[0].target_choices[0].target == victim(config)
            && menus[0].target_choices[0].valid && menus[0].target_choices[1].valid, "a hunter that is named now uses the major permission of a hero and of a siphon");
        if (menus.size() != 1 || menus[0].target_choices.size() != 2) return;
        order(game, 2, gc::ExecutePreparedAbility{gc::prepared_ability(menus[0], 1)}); hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(!siphon_active(game) && credits(game) == f(900), "and its choice is carried out");
    }
    {   // Two hunters with an open menu: the second finds no siphon, pays nothing and stays (WGCH-63).
        constexpr eawr::sim::EntityId second = 60001;
        auto config = siphoned(); config.fleets[1].members.push_back({second, 1000});
        config.census->objects.push_back(ability_fixture::census_actor(second, 1000, 2, config.planets[0].id, config.fleets[1].id));
        std::sort(config.census->objects.begin(), config.census->objects.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        auto game = take(eawr::campaign::GameSession::create(config));
        std::uint64_t sequence = 0;
        std::vector<gc::PreparedAbility> choices;
        for (const auto hunter : {neutralizer(config), second}) {
            order(game, ++sequence, gc::PrepareGalacticAbility{hunter, config.planets[0].id, gc::AbilityKind::hero_neutralization});
            hashes.push_back(take(game.step(pool)).state_hash.get());
            for (const auto& menu : game.galaxy().ability_state()->preparations) if (menu.actor == hunter) choices.push_back(gc::prepared_ability(menu, 0));
        }
        expect(choices.size() == 2, "both hunters have a menu");
        for (const auto& choice : choices) {
            order(game, ++sequence, gc::ExecutePreparedAbility{choice});
            hashes.push_back(take(game.step(pool)).state_hash.get());
        }
        expect(refusal(game) == Reason::neutralize_no_hero && credits(game) == f(900) && present(game, second) && !siphon_active(game),
            "a siphon that is gone refuses before payment");
    }
    {   // A computer player's hunter chooses the siphon by itself, and a computer player's siphon is a target like any other.
        auto config = siphoned();
        for (auto& row : config.economy_corruption->players) row.human = false;
        auto game = drop(config);
        expect(!siphon_active(game) && credits(game) == f(900) && !present(game, neutralizer(config)), "a computer player's hunter ends the siphon");
        auto owner = siphoned();
        for (auto& row : owner.economy_corruption->players) if (row.player == 1) row.human = false;
        expect(drop(owner).galaxy().ability_state()->preparations.size() == 1, "a computer player's siphon opens the human's menu");
    }
    {   // A planet that captures generic hunters keeps the siphon (WGCH-25).
        auto config = siphoned(); config.ability_host->profiles[0].named = false; config.ability_host->generic_hero_types = {1000, envoy};
        for (auto& row : config.ability_host->theft_planets) row.auto_capture_minor = true;
        auto game = drop(config);
        order(game, 2, gc::ExecutePreparedAbility{gc::prepared_ability(game.galaxy().ability_state()->preparations.at(0), 0)});
        hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(siphon_active(game) && credits(game) == f(1000) && !present(game, neutralizer(config)), "a captured hunter ends no siphon and pays nothing");
    }
    {   // What the local player's menu shows.
        auto config = siphoned(); ability_fixture::add_observer(config, 2, {1000});
        auto game = drop(config);
        const auto snapshot = game.galaxy().snapshot();
        const auto* menus = snapshot->hero_action_menus();
        const bool offered = menus && menus->neutralization && menus->neutralization->size() == 1;
        expect(offered, "the published menu has the siphon's row");
        if (offered) {
            const auto& row = menus->neutralization->front();
            expect(row.prepared.siphon && row.source_type == envoy && !row.named && row.affordable && row.prepared.valid && row.live_prepared
                && *row.live_prepared == gc::prepared_ability(game.galaxy().ability_state()->preparations.at(0), 0),
                "the row names the siphon's source type and carries the choice to submit");
        }
    }
    {   // Both owners read the result line. Two human observers leave no reference human, as in multiplayer.
        auto config = siphoned(); ability_fixture::add_observer(config, 2, {1000});
        config.observer->human_observers = {1, 2}; config.observer->solo_reference_human = 0;
        auto game = drop(config);
        std::vector<gc::GalacticFeedbackNotice> notices;
        game.set_feedback_notice_handler([&](const auto& notice) {
            if (notice.kind == gc::GalacticFeedbackNotice::Kind::advisor_line) notices.push_back(notice); });
        order(game, 2, gc::ExecutePreparedAbility{gc::prepared_ability(game.galaxy().ability_state()->preparations.at(0), 0)});
        hashes.push_back(take(game.step(pool)).state_hash.get());
        using Advisor = gc::GalacticFeedbackNotice::Advisor;
        expect(notices.size() == 2 && notices[0].player == 2 && notices[0].advisor == Advisor::neutralize_attacker && notices[0].target_type == envoy
            && notices[1].player == 1 && notices[1].advisor == Advisor::neutralize_victim && notices[1].target_type == envoy,
            "both owners read which siphon source was neutralized");
    }
}
// #13400 (WGCH-22/52): the target's two hero marks are checked separately. With neither, the hunter needs no capability and no class
// factor counts; the source's permission and the floor still do. With both it has the named factor and needs both capabilities.
void target_marks(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    const auto drop = [&](const gc::GalacticSetup& config) {
        auto game = take(eawr::campaign::GameSession::create(config));
        order(game, 1, gc::DeployGroundAbility{neutralizer(config), config.planets[0].id});
        hashes.push_back(take(game.step(pool)).state_hash.get());
        return game;
    };
    for (const bool on_map : {false, true}) {
        const std::string where = on_map ? " (hero on the map)" : " (siphon)";
        const auto gone = [&](const auto& game, const auto& config) { return on_map ? !present(game, victim(config)) : !siphon_active(game); };
        for (const Marks marks : {Marks{false, false}, Marks{false, true}, Marks{true, false}, Marks{true, true}})
            for (const bool minor : {false, true}) for (const bool major : {false, true}) {
                auto config = marked(on_map, marks);
                auto& hunter = *config.ability_host->profiles[0].neutralize; hunter.can_minor = minor; hunter.can_major = major;
                const auto price = marks.named ? 240 : marks.generic ? 160 : 80;
                const bool allowed = (!marks.named || major) && (!marks.generic || minor);
                auto game = drop(config);
                const auto& menus = game.galaxy().ability_state()->preparations;
                const bool listed = menus.size() == 1 && menus[0].target_choices.size() == 1;
                expect(listed, "the source is listed whatever its marks" + where);
                if (!listed) continue;
                const auto prepared = gc::prepared_ability(menus[0], 0);
                expect(prepared.target == (on_map ? victim(config) : 0) && prepared.price == f(price), "the class factor follows the mark" + where);
                expect(prepared.valid == allowed, "the capability follows the mark" + where);
                // The order after a save and load between the menu and the choice.
                const auto identities = cp::game_identities(config); const auto saved = take(cp::save_game_checkpoint(game, identities));
                auto loaded = take(cp::load_game_checkpoint(saved, identities, {}, pool));
                expect(take(cp::save_game_checkpoint(loaded.session, identities)) == saved
                    && loaded.session.galaxy().setup().ability_host == config.ability_host, "a save keeps the generic marks and the menu" + where);
                game = std::move(loaded.session);
                order(game, 2, gc::ExecutePreparedAbility{prepared}); hashes.push_back(take(game.step(pool)).state_hash.get());
                expect(gone(game, config) == allowed && credits(game) == f(allowed ? 1000 - price : 1000), "the order follows the menu" + where);
                if (!allowed) expect(refusal(game) == gc::GalacticRejectReason::neutralize_not_targetable, "a disabled row cannot be bought" + where);
            }
        for (const bool permitted : {true, false}) { // the source's permission still decides, for a named hunter the major one
            auto config = marked(on_map, {}); config.ability_host->neutralization_targets.back().major_allowed = permitted;
            const auto game = drop(config);
            const auto& menus = game.galaxy().ability_state()->preparations;
            expect(menus.size() == 1 && menus[0].target_choices.size() == 1 && menus[0].target_choices[0].valid == permitted,
                "a source without a mark still has to permit the hunter" + where);
        }
        {   // A computer player's hunter without either capability buys it.
            auto config = marked(on_map, {});
            auto& hunter = *config.ability_host->profiles[0].neutralize; hunter.can_minor = hunter.can_major = false;
            for (auto& row : config.economy_corruption->players) if (row.player == 2) row.human = false;
            const auto game = drop(config);
            expect(gone(game, config) && credits(game) == f(920), "a computer player buys a source without a mark for its plain price" + where);
        }
    }
    {   // The floor of 1 credit.
        auto config = marked(false, {}); config.ability_host->neutralization_targets.back().cost = {};
        const auto game = drop(config);
        const auto& menus = game.galaxy().ability_state()->preparations;
        expect(menus.size() == 1 && menus[0].target_choices.size() == 1 && menus[0].target_choices[0].price == f(1), "a source without a mark and a price costs 1 credit");
    }
    {   // A recording carries the marks. One with the ability set-up of an earlier build is refused by its version, not as an invalid
        // extension. The set-up is found by its tag (17), a length that fits and the current version.
        const auto replay = gc::GalacticReplay{marked(false, {false, true}), 5, {}};
        const auto bytes = take(gc::write_replay(replay));
        expect(take(gc::parse_replay(bytes)) == replay, "a recording keeps the generic marks");
        bool named = false;
        for (std::size_t at = 0; at + 10 <= bytes.size() && !named; ++at) {
            if (bytes[at] != 17 || bytes[at + 1] != 0 || bytes[at + 6] != 15 || bytes[at + 7] || bytes[at + 8] || bytes[at + 9]) continue;
            auto older = bytes; older[at + 6] = 14;
            const auto parsed = gc::parse_replay(older);
            named = !parsed && parsed.error().message.find("ability setup version 14 was written by an older build (this build reads 15 to 17)") != std::string::npos;
        }
        expect(named, "a recording with ability set-up 14 is refused as written by an older build");
    }
    for (const auto& list : {std::vector<gc::TypeId>{0}, std::vector<gc::TypeId>{envoy, envoy}, std::vector<gc::TypeId>{envoy, 1000}}) {
        auto config = marked(false, {}); config.ability_host->generic_hero_types = list;
        expect(!eawr::campaign::GameSession::create(config), "a generic-hero list that is not ascending is refused");
    }
}
// #13528 (WGCH-25): the planet captures a hunter by the generic mark alone, not by the lack of a name.
void capture_marks(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    for (const auto flag : {std::optional<bool>{}, std::optional<bool>{false}, std::optional<bool>{true}})
        for (const bool named : {false, true}) for (const bool generic : {false, true}) {
            const std::string who = std::string(named ? generic ? " (both marks" : " (named only" : generic ? " (generic only" : " (neither mark")
                + (flag ? *flag ? ", flag set)" : ", flag unset)" : ", flag absent)");
            auto config = setup();
            config.ability_host->profiles[0].named = named;
            if (generic) config.ability_host->generic_hero_types = {1000};
            for (auto& row : config.ability_host->theft_planets) row.auto_capture_minor = flag;
            auto game = take(eawr::campaign::GameSession::create(config));
            const auto prepared = prepare(game, config, pool, hashes);
            order(game, 2, gc::ExecutePreparedAbility{prepared}); hashes.push_back(take(game.step(pool)).state_hash.get());
            const bool captured = generic && flag.value_or(false);
            const auto& results = game.galaxy().ability_state()->results;
            const auto balance = take(eawr::sim::math::subtract(f(1000), prepared.price));
            expect(results.size() == 1 && results[0].outcome == (captured ? gc::AbilityOutcome::refused : gc::AbilityOutcome::purchased)
                && !present(game, neutralizer(config)), "the hunter is captured or acts" + who);
            expect(present(game, victim(config)) == captured && credits(game) == (captured ? f(1000) : balance),
                "a captured hunter removes nobody and pays nothing" + who);
        }
}
// #13514: a price that is too large for our numbers disables its row. A named hero, a generic one and a siphon with such a price stand
// beside an ordinary hero: the menu opens, the ordinary one can be bought, and every absence is the one that ordinary prices draw (WGCH-93).
void unworkable_prices(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    constexpr gc::TypeId named_type = 6000, generic_type = 7000;
    constexpr eawr::sim::EntityId named_hero = 60000, generic_hero = 60001;
    constexpr auto unpayable = std::numeric_limits<std::int64_t>::max();
    const auto crowd = [&](const std::int64_t cost) {
        auto config = siphoned(true);
        for (const auto& [id, type] : {std::pair{named_hero, named_type}, std::pair{generic_hero, generic_type}}) {
            config.census->types.push_back({type, f(1), 0});
            config.fleet_control->types.push_back({type, false, true, false}); config.control->types.push_back({type, 0, false, false});
            config.fleets[0].members.push_back({id, type});
            config.census->objects.push_back(ability_fixture::census_actor(id, type, 1, config.planets[0].id, config.fleets[0].id));
            gc::GalacticAbilityProfile source; source.type = type; source.has_market = false; source.lifecycle_only = true;
            source.named = type == named_type;
            config.ability_host->profiles.push_back(source);
            config.ability_host->neutralization_targets.push_back({type, f(cost), true, true});
        }
        std::sort(config.census->objects.begin(), config.census->objects.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        for (auto& row : config.ability_host->neutralization_targets) if (row.type == envoy) row.cost = f(cost);
        config.ability_host->generic_hero_types = {envoy, generic_type};
        return config;
    };
    const auto drop = [&](const gc::GalacticSetup& config) {
        auto game = take(eawr::campaign::GameSession::create(config));
        order(game, 1, gc::DeployGroundAbility{neutralizer(config), config.planets[0].id});
        hashes.push_back(take(game.step(pool)).state_hash.get());
        return game;
    };
    // Half as much again for the base level leaves the number range for every one of the three.
    const auto config = crowd(400'000'000'000), usual = crowd(20);
    auto game = drop(config); const auto control = drop(usual);
    const auto& menus = game.galaxy().ability_state()->preparations;
    const auto& control_menus = control.galaxy().ability_state()->preparations;
    const bool listed = menus.size() == 1 && menus[0].target_choices.size() == 4
        && control_menus.size() == 1 && control_menus[0].target_choices.size() == 4;
    expect(listed, "every target stays listed, whatever its price");
    if (!listed) return;
    std::optional<std::uint32_t> ordinary;
    for (std::uint32_t i = 0; i < 4; ++i) {
        const auto& row = menus[0].target_choices[i]; const auto& other = control_menus[0].target_choices[i];
        expect(row.target == other.target && row.absence == other.absence && row.target_absence == other.target_absence && other.valid,
            "a row without a price takes both absence draws in its place");
        if (row.target == victim(config)) { ordinary = i; expect(row.valid && row.price == f(50), "the ordinary hero keeps its price"); }
        else expect(!row.valid && row.price.raw() == unpayable, "a price that cannot be worked out disables the row");
    }
    expect(game.galaxy().snapshot()->economy_corruption()->random_draws == control.galaxy().snapshot()->economy_corruption()->random_draws,
        "no later draw moves");
    if (!ordinary) { expect(false, "the ordinary hero is listed"); return; }
    std::uint64_t sequence = 1;
    // Not the row itself, not a row made valid by the sender, and not one of a menu that a newer one replaced.
    const auto refuse = [&](const gc::PreparedAbility& choice, const gc::GalacticRejectReason why) {
        order(game, ++sequence, gc::ExecutePreparedAbility{choice}); hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(refusal(game) == why && credits(game) == f(1000) && present(game, neutralizer(config)) && siphon_active(game),
            "a row that cannot be bought changes nothing");
    };
    const auto before = menus[0];
    for (std::uint32_t i = 0; i < 4; ++i) {
        if (i == *ordinary) continue;
        auto choice = gc::prepared_ability(before, i); refuse(choice, gc::GalacticRejectReason::neutralize_not_targetable);
        choice.valid = true; refuse(choice, gc::GalacticRejectReason::unknown_value);
    }
    order(game, ++sequence, gc::PrepareGalacticAbility{neutralizer(config), config.planets[0].id, gc::AbilityKind::hero_neutralization});
    hashes.push_back(take(game.step(pool)).state_hash.get());
    for (std::uint32_t i = 0; i < 4; ++i) refuse(gc::prepared_ability(before, i), gc::GalacticRejectReason::unknown_value);
    const auto identities = cp::game_identities(config); const auto saved = take(cp::save_game_checkpoint(game, identities));
    auto loaded = take(cp::load_game_checkpoint(saved, identities, {}, pool));
    expect(take(cp::save_game_checkpoint(loaded.session, identities)) == saved, "a save keeps the disabled rows");
    game = std::move(loaded.session);
    order(game, ++sequence, gc::ExecutePreparedAbility{gc::prepared_ability(game.galaxy().ability_state()->preparations.at(0), *ordinary)});
    hashes.push_back(take(game.step(pool)).state_hash.get());
    expect(credits(game) == f(950) && !present(game, victim(config)) && present(game, named_hero) && present(game, generic_hero) && siphon_active(game),
        "the ordinary hero beside them is bought");
    {   // The surcharge for earlier neutralizations alone is too large, for a named hero without a neighbour.
        auto surcharged = setup();
        surcharged.ability_host->neutralization_targets.front().cost = f(1'000'000);
        surcharged.ability_host->profiles[0].ground_activated = {gc::AbilityKind::hero_neutralization};
        surcharged.ability_host->profiles[0].neutralize->history_curve = {{f(0), f(1'000'000)}, {f(1000), f(1'000'000)}};
        const auto played = drop(surcharged);
        const auto& alone = played.galaxy().ability_state()->preparations;
        expect(alone.size() == 1 && alone[0].target_choices.size() == 1 && !alone[0].target_choices[0].valid
            && alone[0].target_choices[0].price.raw() == unpayable, "a menu with a disabled row alone opens too");
    }
    {   // A computer player buys the only row it can.
        auto computer = crowd(400'000'000'000);
        for (auto& row : computer.economy_corruption->players) if (row.player == 2) row.human = false;
        const auto played = drop(computer);
        expect(credits(played) == f(950) && !present(played, victim(computer)) && present(played, named_hero) && siphon_active(played),
            "a computer player never picks a row without a price");
    }
    {   // What the local player's menu shows: the row, not affordable and not valid.
        auto watched = crowd(400'000'000'000); ability_fixture::add_observer(watched, 2, {1000, named_type, generic_type});
        const auto played = drop(watched);
        const auto snapshot = played.galaxy().snapshot();
        const auto* shown = snapshot->hero_action_menus();
        const bool offered = shown && shown->neutralization && shown->neutralization->size() == 4;
        expect(offered, "the published menu has every row");
        if (offered) for (const auto& row : *shown->neutralization) {
            const bool buyable = !row.prepared.siphon && row.prepared.target == victim(watched);
            expect(row.affordable == buyable && row.prepared.valid == buyable, "only the ordinary row can be chosen");
        }
    }
}
// #13514: a step that an order stops names the order and the real cause.
void failed_order_names_its_cause(const eawr::sim::PartitionExecutor& pool) {
    const auto config = setup();
    auto world = take(gc::GalacticSession::create(config));
    world.set_ability_consumption_handler([](const gc::HeroDefeat&) {
        eawr::core::Diagnostic cause; cause.code = "TEST-LOSS"; cause.message = "the loss owner refuses";
        return eawr::core::Result<void>::failure(std::move(cause)); });
    take(world.submit({{world.completed_tick(), {2}, 1},
        gc::PrepareGalacticAbility{neutralizer(config), config.planets[0].id, gc::AbilityKind::hero_neutralization}}));
    static_cast<void>(take(world.step(pool)));
    take(world.submit({{world.completed_tick(), {2}, 2},
        gc::ExecutePreparedAbility{gc::prepared_ability(world.ability_state()->preparations.at(0), 0)}}));
    const auto stopped = world.step(pool);
    expect(!stopped && stopped.error().code == "TEST-LOSS"
        && stopped.error().message == "order 2 of seat 2 could not be carried out: the loss owner refuses", "the step names the order and its cause");
}
// WGUI-187-S8 (legacy #9823): a neutralization's advisor lines. The acting owner and the neutralized hero's owner each get a line
// in the acting owner's faction colour; a generic hero the planet captures tells its owner it failed and the victim's owner that
// it was prevented.
void advisor_lines(const eawr::sim::PartitionExecutor& pool) {
    using Advisor = gc::GalacticFeedbackNotice::Advisor;
    std::vector<std::string> scratch;
    const auto lines = [](const std::vector<gc::GalacticFeedbackNotice>& notices) {
        std::vector<gc::GalacticFeedbackNotice> result;
        for (const auto& notice : notices) if (notice.kind == gc::GalacticFeedbackNotice::Kind::advisor_line) result.push_back(notice);
        return result;
    };
    for (const bool captured : {false, true}) {
        auto config = setup();
        if (captured) {
            config.ability_host->profiles[0].named = false; config.ability_host->generic_hero_types = {1000};
            for (auto& row : config.ability_host->theft_planets) row.auto_capture_minor = true;
        }
        ability_fixture::add_observer(config, 2, {1000}); config.observer->human_observers = {1, 2}; config.observer->solo_reference_human = 0;
        auto game = take(eawr::campaign::GameSession::create(config));
        std::vector<gc::GalacticFeedbackNotice> notices;
        game.set_feedback_notice_handler([&](const auto& notice) { notices.push_back(notice); });
        const auto prepared = prepare(game, config, pool, scratch);
        order(game, 2, gc::ExecutePreparedAbility{prepared}); static_cast<void>(take(game.step(pool)));
        const auto got = lines(notices);
        expect(got.size() == 2 && got[0].player == 2 && got[1].player == 1 && got[0].colour_player == 2
            && got[0].ability == gc::AbilityKind::hero_neutralization && got[0].planet == config.planets[0].id,
            "a neutralization queues one line for the acting owner and one for the victim's owner");
        if (got.size() != 2) continue;
        if (captured) expect(got[0].advisor == Advisor::vigilance_failure && got[1].advisor == Advisor::vigilance_prevented
            && got[1].colour_player == 1, "a captured generic hero: failed to its owner, prevented to the victim's owner in the victim's colour");
        else expect(got[0].advisor == Advisor::neutralize_attacker && got[1].advisor == Advisor::neutralize_victim
            && got[1].colour_player == 2 && got[0].actor_type == 1000 && got[0].target_type == 1000
            && got[1].actor_type == got[0].actor_type && got[1].target_type == got[0].target_type,
            "a neutralization names both heroes and takes the acting owner's colour for both lines");
    }
    {   // WGCH-25 (#8793): a generic neutralizer on a planet that does not author the capture flag neutralizes normally.
        auto config = setup();
        config.ability_host->profiles[0].named = false; config.ability_host->generic_hero_types = {1000};
        for (auto& row : config.ability_host->theft_planets) row.auto_capture_minor.reset();
        ability_fixture::add_observer(config, 2, {1000});
        auto game = take(eawr::campaign::GameSession::create(config));
        std::vector<gc::GalacticFeedbackNotice> notices;
        game.set_feedback_notice_handler([&](const auto& notice) { notices.push_back(notice); });
        const auto prepared = prepare(game, config, pool, scratch);
        order(game, 2, gc::ExecutePreparedAbility{prepared}); static_cast<void>(take(game.step(pool)));
        expect(lines(notices).size() == 1 && lines(notices)[0].advisor == Advisor::neutralize_attacker,
            "a generic neutralizer is not refused on a planet without the capture flag");
    }
    {   // Only the acting owner is human here: the victim's owner has no line to read.
        auto config = setup(); ability_fixture::add_observer(config, 2, {1000});
        auto game = take(eawr::campaign::GameSession::create(config));
        std::vector<gc::GalacticFeedbackNotice> notices;
        game.set_feedback_notice_handler([&](const auto& notice) { notices.push_back(notice); });
        const auto prepared = prepare(game, config, pool, scratch);
        order(game, 2, gc::ExecutePreparedAbility{prepared}); static_cast<void>(take(game.step(pool)));
        expect(lines(notices).size() == 1 && lines(notices)[0].player == 2 && lines(notices)[0].advisor == Advisor::neutralize_attacker,
            "a computer-controlled victim owner is told nothing; the human acting owner is");
    }
}
// #11418 (WGCH-223): a lone stealth unit does not discover the planet it orbits (WGUI-01), and a mod's choice popup is exactly
// that: a stealth neutralizer a script spawns and activates over a planet the player never discovered, with one hero-priced
// dummy per option. The script's menu opens, is shown and carries out the choice; the human's own order there stays refused (#7426).
void undiscovered_planet(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    auto config = setup();
    config.ability_host->profiles[0].ground_activated = {gc::AbilityKind::hero_neutralization};
    auto& observer = ability_fixture::add_observer(config, 2, {1000});
    const auto planet = config.planets[0].id;
    for (auto& record : observer.records) if (record.player == 2 && record.planet == planet) record.discovered = false;
    {
        // The bare galaxy session has no owner for lost heroes; without this handler it refuses every choice.
        std::vector<eawr::sim::EntityId> lost;
        auto world = take(gc::GalacticSession::create(config));
        world.set_ability_consumption_handler([&](const gc::HeroDefeat& defeat) {
            lost.push_back(defeat.id); return eawr::core::Result<void>::success(); });
        take(world.deploy_script_ability(2, neutralizer(config), planet));
        hashes.push_back(world.state_sha256());
        const auto shown = world.snapshot();
        const auto* menus = shown->hero_action_menus();
        const bool offered = menus && menus->player == 2 && menus->planet == planet && menus->neutralization
            && menus->neutralization->size() == 1 && menus->neutralization->front().live_prepared;
        expect(offered, "a script's neutralizer opens the human's menu at an undiscovered planet");
        if (offered) {
            take(world.submit({{world.completed_tick(), {2}, 1},
                gc::ExecutePreparedAbility{*menus->neutralization->front().live_prepared}}));
            hashes.push_back(take(world.step(pool)).state_hash.get());
            const auto after = world.snapshot();
            const auto& results = world.ability_state()->results;
            expect(lost == std::vector{victim(config), neutralizer(config)} && after->player_economy()->players[1].credits == f(950)
                && results.size() == 1 && results[0].outcome == gc::AbilityOutcome::purchased,
                "the option chosen in the script's menu is carried out");
        }
    }
    auto game = take(eawr::campaign::GameSession::create(config));
    order(game, 1, gc::PrepareGalacticAbility{neutralizer(config), planet, gc::AbilityKind::hero_neutralization});
    hashes.push_back(take(game.step(pool)).state_hash.get());
    expect(refusal(game) == gc::GalacticRejectReason::ability_target_undiscovered && game.galaxy().ability_state()->preparations.empty()
        && !game.galaxy().snapshot()->hero_action_menus(), "a human's own neutralizer at an undiscovered planet is still refused");
}
// WGCH-134 / WST-84: a successful neutralization reaches every plot as STORY_GENERIC "hero_neutralized", whoever acts. A menu
// that opens, a refused execution and a hunter the planet captures (WGCH-25) say nothing.
gc::story::EventDef heard(const char* name, const char* text) {
    gc::story::EventDef e; e.name = name; e.type = "STORY_GENERIC"; e.params[0] = {text}; e.perpetual = true;
    e.reward_type = "TRIGGER_AI"; e.reward_params[0] = {"Kill"};
    return e;
}
void story_moment(const eawr::sim::PartitionExecutor& pool) {
    namespace st = gc::story;
    const auto play = [&](gc::GalacticSetup config, const bool human) {
        auto game = take(eawr::campaign::GameSession::create(config));
        st::SubPlotDef hunter, victims;
        hunter.name = "Hunter.xml"; hunter.owner = 2;
        hunter.events = {heard("KILL", "Hero_Neutralized"), heard("OTHER", "hero_neutralised")};
        victims.name = "Victim.xml"; victims.owner = 1; victims.events = {heard("LOSS", "HERO_NEUTRALIZED")};
        take(game.install_story({}, {{1, "a.xml"}, {2, "b.xml"}}, {hunter, victims}));
        std::vector<std::string> fired;
        const auto step = [&] { for (const auto& row : take(game.step(pool)).story_triggers) fired.push_back(row.event); };
        if (human) order(game, 1, gc::PrepareGalacticAbility{neutralizer(config), config.planets[0].id, gc::AbilityKind::hero_neutralization});
        else order(game, 1, gc::DeployGroundAbility{neutralizer(config), config.planets[0].id});
        step();
        if (human) {
            expect(fired.empty(), "the neutralization menu opening is no story moment");
            order(game, 2, gc::ExecutePreparedAbility{gc::prepared_ability(game.galaxy().ability_state()->preparations.at(0), 0)});
            step();
        }
        std::sort(fired.begin(), fired.end());
        return fired;
    };
    const std::vector<std::string> both{"KILL", "LOSS"};
    expect(play(setup(), true) == both, "a human's neutralization fires hero_neutralized once in every owner's plot");
    auto ai = setup(); ai.ability_host->profiles[0].ground_activated = {gc::AbilityKind::hero_neutralization};
    for (auto& row : ai.economy_corruption->players) if (row.player == 2) row.human = false;
    expect(play(ai, false) == both, "a computer player's neutralization fires it too");
    auto poor = setup(); poor.player_economy->players[1].credits = f(10);
    expect(play(poor, true).empty(), "a neutralization the player cannot pay fires nothing");
    auto captured = setup(); captured.ability_host->profiles[0].named = false; captured.ability_host->generic_hero_types = {1000};
    for (auto& row : captured.ability_host->theft_planets) row.auto_capture_minor = true;
    expect(play(captured, true).empty(), "a hunter the planet captures neutralized nobody and fires nothing");
}
// WGCH-134 / WST-31: the same moment first reports the hunter as landed. STORY_LAND_ON names the planet and no fleet, so an
// owner filter and a list of required types are not read; STORY_DEPLOY names the hunter's type and the planet, and an event
// that leaves either list empty never fires. hero_neutralized comes last. Every active plot hears all three.
std::string story_landing(const eawr::sim::PartitionExecutor& pool) {
    namespace st = gc::story;
    using Names = std::vector<std::string>;
    const auto event = [](const char* name, const char* type, Names first = {}, Names second = {}, Names third = {}) {
        st::EventDef e; e.name = name; e.type = type; e.perpetual = true;
        e.params[0] = std::move(first); e.params[1] = std::move(second); e.params[2] = std::move(third);
        e.reward_type = "TRIGGER_AI"; e.reward_params[0] = {name};
        return e;
    };
    const auto plot = [](const char* name, const gc::PlayerId owner, std::vector<st::EventDef> events) {
        st::SubPlotDef p; p.name = name; p.owner = owner; p.events = std::move(events); return p;
    };
    std::string hashes;
    const auto play = [&](const gc::GalacticSetup& config, const std::vector<st::SubPlotDef>& plots, const bool human) {
        auto game = take(eawr::campaign::GameSession::create(config));
        const auto here = config.planets[0].id;
        game.set_story_identities({{here, "Here"}, {config.planets[1].id, "There"}}, {{1, "Alpha"}, {2, "Beta"}}, {{1000, "Hunter"}}, {});
        st::Config names; names.factions = {{"ALPHA", 1}, {"BETA", 2}};
        names.relations[{1, 2}] = names.relations[{2, 1}] = st::Config::Relation::enemy;
        take(game.install_story(names, {{1, "a.xml"}, {2, "b.xml"}}, plots));
        Names fired;
        const auto step = [&] { for (const auto& row : take(game.step(pool)).story_triggers) fired.push_back(row.event); };
        if (human) order(game, 1, gc::PrepareGalacticAbility{neutralizer(config), here, gc::AbilityKind::hero_neutralization});
        else order(game, 1, gc::DeployGroundAbility{neutralizer(config), here});
        step();
        if (human) {
            expect(fired.empty(), "the neutralization menu opening lands nobody");
            order(game, 2, gc::ExecutePreparedAbility{gc::prepared_ability(game.galaxy().ability_state()->preparations.at(0), 0)});
            step();
        }
        hashes += game.state_sha256();
        return fired;
    };
    auto ai = setup(); ai.ability_host->profiles[0].ground_activated = {gc::AbilityKind::hero_neutralization};
    for (auto& row : ai.economy_corruption->players) if (row.player == 2) row.human = false;

    const std::vector<st::SubPlotDef> ordered{plot("Order.xml", 2, {event("SAID", "STORY_GENERIC", {"hero_neutralized"}),
        event("SENT", "STORY_DEPLOY", {"hunter"}, {"here"}), event("LANDED", "STORY_LAND_ON", {"here"})})};
    const Names in_order{"LANDED", "SENT", "SAID"};
    expect(play(setup(), ordered, true) == in_order, "a human's neutralization reports land-on, then deploy, then hero_neutralized");
    expect(play(ai, ordered, false) == in_order, "and so does a computer player's");

    // Without a STORY_GENERIC event anywhere: the landing is still told, here to the victim's plot.
    const std::vector<st::SubPlotDef> matching{plot("Match.xml", 1, {event("ANYWHERE", "STORY_LAND_ON"),
        event("FRIENDS", "STORY_LAND_ON", {"Here"}, {"FILTER_FRIENDLY_ONLY"}), event("SHIPS", "STORY_LAND_ON", {"Here"}, {}, {"Nobody"}),
        event("ELSEWHERE", "STORY_LAND_ON", {"There"}), event("HUNTER", "STORY_DEPLOY", {"Someone", "Hunter"}, {"There", "Here"}),
        event("STRANGER", "STORY_DEPLOY", {"Someone"}, {"Here"}), event("AWAY", "STORY_DEPLOY", {"Hunter"}, {"There"}),
        event("NO_PLANET", "STORY_DEPLOY", {"Hunter"}), event("NO_HERO", "STORY_DEPLOY", {}, {"Here"}), event("NOTHING", "STORY_DEPLOY")})};
    auto heard_there = play(setup(), matching, true);
    std::sort(heard_there.begin(), heard_there.end());
    expect(heard_there == Names{"ANYWHERE", "FRIENDS", "HUNTER", "SHIPS"},
        "a landing without a fleet reads no owner filter and no ship list; a deploy event needs its hero and its planet");

    auto poor = setup(); poor.player_economy->players[1].credits = f(10);
    expect(play(poor, ordered, true).empty(), "a neutralization the player cannot pay lands nobody");
    auto captured = setup(); captured.ability_host->profiles[0].named = false; captured.ability_host->generic_hero_types = {1000};
    for (auto& row : captured.ability_host->theft_planets) row.auto_capture_minor = true;
    expect(play(captured, ordered, true).empty(), "a hunter the planet captures is not reported as landed");
    return hashes;
}
// The original sends the notice in the call that then removes the hunter, so a script sees both or neither. A mod's mission
// counts a kill only when the flag is up and fewer hunters are left than at its previous look (legacy #12272).
constexpr std::string_view kill_script = R"LUA(
require("KillProbe")
Kills = 0
Missed = 0
Looks = 0
function main()
    local player = Find_Player("Beta")
    local last = table.getn(Find_All_Objects_Of_Type("Hunter", player))
    while true do
        local left = table.getn(Find_All_Objects_Of_Type("Hunter", player))
        if Check_Story_Flag(player, "Kill", nil, true) then
            if left < last then Kills = Kills + 1 else Missed = Missed + 1 end
        end
        last = left
        Looks = Looks + 1
        coroutine.yield(true)
    end
end
)LUA";
std::string counted_kills(const std::size_t workers, const std::filesystem::path& root) {
    namespace st = gc::story;
    namespace auth = eawr::script::authoritative;
    namespace cpn = eawr::campaign;
    constexpr eawr::sim::EntityId second_victim = 60000, second_hunter = 60001;
    auto config = setup();
    config.fleets[0].members.push_back({second_victim, 1000}); config.fleets[1].members.push_back({second_hunter, 1000});
    config.census->objects.push_back(ability_fixture::census_actor(second_victim, 1000, 1, config.planets[0].id, config.fleets[0].id));
    config.census->objects.push_back(ability_fixture::census_actor(second_hunter, 1000, 2, config.planets[0].id, config.fleets[1].id));
    std::sort(config.census->objects.begin(), config.census->objects.end(), [](const auto& a, const auto& b) { return a.id < b.id; });

    const auto folder = root / ("w" + std::to_string(workers));
    std::filesystem::remove_all(folder);
    const auto write = [&](const std::filesystem::path& path, std::string_view body) {
        std::filesystem::create_directories(path.parent_path()); std::ofstream(path, std::ios::binary) << body; };
    write(folder / "scripts" / "library" / "killprobe.lua", "function Base_Definitions() end\nfunction Story_Event_Trigger(name) end\n");
    write(folder / "scripts" / "story" / "Kill_Script.lua", kill_script);
    eawr::vfs::MountSpec mount; mount.layer_id = "neutralize-" + std::to_string(workers); mount.data_root = folder;
    const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));

    st::SubPlotDef plot; plot.name = "S.xml"; plot.owner = 2; plot.script = "Kill_Script"; plot.events = {heard("KILL", "hero_neutralized")};
    const std::vector<st::SubPlotDef> plots{plot};
    const auto content = take(cpn::GalacticStoryScripts::load(files, plots));
    cpn::GalacticStoryPlayers players;
    players.factions = {"Alpha", "Beta"}; players.players = {{1, "Alpha"}, {2, "Beta"}}; players.types = {{"Hunter", 1000}};
    players.object_query_catalog = std::make_shared<const cpn::GalacticObjectQueryCatalog>(
        take(cpn::make_galactic_object_query_catalog(eawr::units::UnitTables{}, players.types)));
    auth::SessionConfig clock; clock.seed = config.seed; clock.galactic_clock = true; clock.tick_duration = {1, 30};
    const auto link = std::make_shared<cpn::GalacticStoryLink>();
    std::optional<cpn::GameSession> game; // the scripts read the world of the step that serves them
    auto ai = take(auth::ScriptScheduler::create(clock, {}));
    auto story = take(cpn::create_galactic_story_scheduler(*content, clock, false, players, [&game] { return game->galaxy().snapshot(); }, {}, link));
    std::vector<std::string> notes;
    take(cpn::start_galactic_story_scripts(story, *content, notes));
    expect(notes.empty(), "the counting script starts");
    st::Config names; names.factions = {{"ALPHA", 1}, {"BETA", 2}};
    game.emplace(take(cpn::GameSession::create(config)));
    take(game->install_story(names, {{2, "p.xml"}}, plots));
    take(game->install_galactic_scripts(std::move(ai), std::move(story)));
    game->bind_story_scripts(content);
    take(game->connect_story_link(link));

    const eawr::platform::ThreadWorkerAdapter pool(workers);
    const auto step = [&](const int count) {
        for (int i = 0; i < count; ++i) for (const auto& row : take(game->step(pool)).diagnostics)
            if (row.code.find("SCRIPT") != std::string::npos) std::cerr << "script diagnostic: " << row.message << '\n';
    };
    const auto read = [&](std::string_view name) {
        const auto value = take(game->galactic_scripts()->story_scheduler().read_global(content->find("S.xml")->instance, name));
        const auto* n = value ? std::get_if<eawr::script::numeric::LuaNumber>(&value->data) : nullptr;
        return n ? static_cast<std::int64_t>(static_cast<std::int32_t>(*n)) : std::int64_t{-1};
    };
    step(3);
    std::uint64_t sequence = 0; std::int64_t kills = 0;
    for (const auto hunter : {neutralizer(config), second_hunter}) {
        order(*game, ++sequence, gc::PrepareGalacticAbility{hunter, config.planets[0].id, gc::AbilityKind::hero_neutralization});
        step(1);
        const auto& menus = game->galaxy().ability_state()->preparations;
        const auto menu = std::find_if(menus.begin(), menus.end(), [&](const auto& row) { return row.actor == hunter && row.open; });
        if (menu == menus.end()) throw std::runtime_error("the hunter has no neutralization menu");
        const auto looks = read("Looks");
        order(*game, ++sequence, gc::ExecutePreparedAbility{gc::prepared_ability(*menu, 0)});
        step(1);
        expect(!present(*game, hunter) && read("Looks") == looks + 1, "the script looks once in the step that removes the hunter");
        expect(read("Kills") == ++kills, "and sees the flag and the missing hunter together");
    }
    step(3);
    expect(read("Kills") == 2 && read("Missed") == 0 && !game->story_engine()->ai_flag(2, 0, "Kill"), "two kills are counted, each once");
    return game->state_sha256();
}
} // namespace
int case_galactic_ability_neutralize_tests(int argc, char** argv) {
    ability_fixture::arm_watchdog();
    try {
        std::vector<std::string> baseline; eawr::platform::ThreadWorkerAdapter one(1); cases(one, baseline); undiscovered_planet(one, baseline); siphon_target(one, baseline); target_marks(one, baseline); capture_marks(one, baseline); unworkable_prices(one, baseline); failed_order_names_its_cause(one); advisor_lines(one);
        const auto root = argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path("ability-neutralize");
        story_moment(one); const auto landed = story_landing(one); const auto counted = counted_kills(1, root);
        for (std::size_t workers : {2U, 4U, 8U}) {
            eawr::platform::ThreadWorkerAdapter pool(workers); std::vector<std::string> hashes; cases(pool, hashes); undiscovered_planet(pool, hashes); siphon_target(pool, hashes); target_marks(pool, hashes); capture_marks(pool, hashes); unworkable_prices(pool, hashes);
            expect(hashes == baseline, "neutralization effects, draws and restore hashes equal on 1/2/4/8");
            expect(story_landing(pool) == landed, "a reported landing leaves the same state on 1/2/4/8");
            expect(counted_kills(workers, root) == counted, "the counted kills leave the same state on 1/2/4/8");
        }
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    return galactic_test::failures ? 1 : 0;
}
