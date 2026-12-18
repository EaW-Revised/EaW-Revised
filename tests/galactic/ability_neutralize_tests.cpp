#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>
#include "../support/result.hpp"
#include "galactic_support.hpp"
#include "ability_fixture.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/galactic/ability_host.hpp"

#include <exception>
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
            config.ability_host->profiles[0].named = false;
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
        config.ability_host->profiles[0].named = false;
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
} // namespace
int case_galactic_ability_neutralize_tests() {
    ability_fixture::arm_watchdog();
    try {
        std::vector<std::string> baseline; eawr::platform::ThreadWorkerAdapter one(1); cases(one, baseline); advisor_lines(one);
        for (std::size_t workers : {2U, 4U, 8U}) {
            eawr::platform::ThreadWorkerAdapter pool(workers); std::vector<std::string> hashes; cases(pool, hashes);
            expect(hashes == baseline, "neutralization effects, draws and restore hashes equal on 1/2/4/8");
        }
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    return galactic_test::failures ? 1 : 0;
}
