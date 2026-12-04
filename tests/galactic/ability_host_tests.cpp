#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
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

#include <exception>
#include <utility>
using eawr::testing::take;

namespace {
namespace gc = eawr::sim::galactic;
namespace cp = eawr::checkpoint;
using galactic_test::expect;
using eawr::sim::math::Fixed;

Fixed f(std::int64_t n) { return take(Fixed::from_integer(n)); }
gc::GalacticSetup setup(bool consumes = true) { return ability_fixture::base_setup(consumes); }
eawr::sim::EntityId buyer(const gc::GalacticSetup& s) { return s.fleets[1].members[0].id; }
void order(eawr::campaign::GameSession& game, std::uint64_t sequence, gc::CommandPayload payload) {
    take(game.submit({{game.completed_tick(), {2}, sequence}, std::move(payload)}));
}
void contracts(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>* hashes) {
    const auto config = setup(); const auto actor = buyer(config);
    auto game = take(eawr::campaign::GameSession::create(config));
    const auto step = [&] {
        auto tick = take(game.step(pool));
        if (hashes) hashes->push_back(tick.state_hash.get());
        return tick;
    };
    expect(game.galaxy().economy_corruption()->buyers.size() == 2, "live buyers come from canonical actors, not setup-only stubs");
    order(game, 1, gc::PrepareGalacticAbility{actor, config.planets[0].id}); (void)step();
    expect(game.galaxy().ability_state()->preparations.size() == 1, "typed preparation installs retained facts");
    const auto prepared = gc::prepared_ability(game.galaxy().ability_state()->preparations[0], 0);
    expect(prepared.item == 91 && prepared.price == f(100) && prepared.absence == f(2), "independent item and buyer-tech absence operands");
    expect(gc::decode_payload(gc::CommandLayer::galactic, gc::galactic_opcodes::special_execute,
        gc::encode_payload(gc::ExecutePreparedAbility{prepared})) == gc::CommandPayload{gc::ExecutePreparedAbility{prepared}}, "typed prepared bytes round trip");
    auto forged = prepared; forged.price = {};
    order(game, 2, gc::ExecutePreparedAbility{forged}); (void)step();
    expect(game.galaxy().snapshot()->player_economy()->players[1].credits == f(1000)
        && game.return_state().heroes.empty(), "forged discount cannot debit, grant or schedule");
    const auto identities = cp::game_identities(config);
    auto saved = take(cp::save_game_checkpoint(game, identities));
    auto restored = take(cp::load_game_checkpoint(saved, identities, {}, pool));
    expect(take(cp::save_game_checkpoint(restored.session, identities)) == saved, "fresh host retains preparation without repricing/redraw");
    game = std::move(restored.session);
    order(game, 3, gc::ExecutePreparedAbility{prepared}); (void)step();
    expect(game.galaxy().snapshot()->player_economy()->players[1].credits == f(900)
        && game.galaxy().economy_corruption()->players[1].unlocks.contains(91), "purchase changes actual shared account and acquired ledger");
    expect(game.return_state().heroes.size() == 1 && game.return_state().heroes[0].deadline == 62,
        "WGCH-70 schedules in the existing saved return owner before removal");
    expect(std::none_of(game.galaxy().snapshot()->actor_records().begin(), game.galaxy().snapshot()->actor_records().end(),
        [actor](const auto& row) { return row.id == actor; }), "successful purchase removes the actual canonical actor");
    order(game, 4, gc::ExecutePreparedAbility{prepared}); (void)step();
    expect(game.galaxy().snapshot()->player_economy()->players[1].credits == f(900)
        && game.return_state().heroes.size() == 1, "stale absent actor cannot purchase/schedule twice");
    saved = take(cp::save_game_checkpoint(game, identities)); restored = take(cp::load_game_checkpoint(saved, identities, {}, pool));
    expect(take(cp::save_game_checkpoint(restored.session, identities)) == saved, "post-purchase restore does not repeat reward or absence");
    game = std::move(restored.session);
    order(game, 5, gc::PauseGalaxy{}); (void)step(); const auto frame = game.galaxy().clock().galactic_frame;
    for (unsigned i = 0; i < 3; ++i) (void)step();
    expect(game.galaxy().clock().galactic_frame == frame && game.return_state().heroes[0].deadline == 62,
        "nested galaxy pause does not charge wall time to ability absence");
}
// #9365: a hero bought away on the black market while he is the only passenger of his transport leaves nothing of his
// team behind (no empty carrier or fleet shell), while a carrier with another passenger stays.
void consumed_contained_buyer(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    for (const bool escort : {false, true}) {
        auto config = setup(); const auto actor = buyer(config), target = config.planets[0].id;
        constexpr eawr::sim::EntityId companion = 53001;
        config.fleets[1].members[0].type = 2000;
        auto& root = config.census->objects[1]; root.current_type = root.original_type = 2000;
        root.combat_role = gc::ActorCombatRole::transport;
        const auto carrier = actor;
        constexpr eawr::sim::EntityId hero = 53000;
        config.census->objects.push_back(ability_fixture::census_actor(hero, 1000, 2, target, carrier));
        config.census->types.push_back({2000, {}, 0}); config.fleet_control->types.push_back({2000, true, true, false});
        auto& movement = ability_fixture::add_movement(config); movement.types.back().transport = true;
        movement.contents = {{carrier, {{hero, 1000}}}};
        if (escort) {
            config.census->objects.push_back(ability_fixture::census_actor(companion, 1000, 2, target, carrier));
            movement.contents[0].children.push_back({companion, 1000});
        }
        auto game = take(eawr::campaign::GameSession::create(config));
        order(game, 1, gc::PrepareGalacticAbility{hero, target}); hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(game.galaxy().ability_state()->preparations.size() == 1, "contained hero opens the black market");
        const auto prepared = gc::prepared_ability(game.galaxy().ability_state()->preparations[0], 0);
        order(game, 2, gc::ExecutePreparedAbility{prepared}); hashes.push_back(take(game.step(pool)).state_hash.get());
        const auto records = game.galaxy().snapshot()->actor_records();
        const auto has = [&](const eawr::sim::EntityId id) {
            return std::any_of(records.begin(), records.end(), [&](const auto& r) { return r.id == id; });
        };
        // WGM-79: a living passenger of the same transport holds the return back, as for a lost hero.
        expect(game.return_state().heroes.size() == (escort ? 0U : 1U), "the purchase starts the hero's respawn timer unless a companion still lives");
        expect(!has(hero), "the bought-away hero object is removed");
        expect(has(carrier) == escort, "an emptied carrier goes with its last passenger; an occupied one stays");
        const auto& fleets = game.galaxy().snapshot()->fleets();
        expect(std::any_of(fleets.begin(), fleets.end(), [&](const auto& fleet) { return fleet.id == config.fleets[1].id; }) == escort,
            "no empty fleet shell stays on the map after the purchase");
    }
}
void cancellation_and_stale() {
    eawr::sim::InlineExecutor pool; const auto config = setup(false); const auto actor = buyer(config);
    auto game = take(eawr::campaign::GameSession::create(config));
    order(game, 1, gc::PrepareGalacticAbility{actor, config.planets[0].id}); (void)take(game.step(pool));
    const auto first = gc::prepared_ability(game.galaxy().ability_state()->preparations[0], 0);
    order(game, 2, gc::PrepareGalacticAbility{actor, config.planets[0].id}); (void)take(game.step(pool));
    const auto current = gc::prepared_ability(game.galaxy().ability_state()->preparations[0], 0);
    order(game, 3, gc::ExecutePreparedAbility{first}); (void)take(game.step(pool));
    expect(game.galaxy().snapshot()->player_economy()->players[1].credits == f(1000), "superseded identity never reinterprets a queued index");
    order(game, 4, gc::CancelGalacticAbility{actor, current.preparation}); (void)take(game.step(pool));
    expect(!game.galaxy().ability_state()->preparations[0].open && game.return_state().heroes.empty(), "menu cancellation has no invented consumption/refund");
    // WGEP-80: explicit helper execution does not repeat the local menu-open gate.
    order(game, 5, gc::ExecutePreparedAbility{current}); (void)take(game.step(pool));
    order(game, 6, gc::ExecutePreparedAbility{current}); (void)take(game.step(pool));
    expect(game.galaxy().snapshot()->player_economy()->players[1].credits == f(800), "live unconsumed helper allows explicit repeated owned purchase");
    auto bytes = gc::encode_payload(gc::ExecutePreparedAbility{current}); bytes.push_back(0);
    expect(!gc::decode_payload(gc::CommandLayer::galactic, gc::galactic_opcodes::special_execute, bytes), "trailing prepared payload bytes refuse");
}
void lifecycle() {
    eawr::sim::InlineExecutor pool; const auto config = setup(false); const auto actor = buyer(config);
    auto game = take(eawr::campaign::GameSession::create(config));
    order(game, 1, gc::PrepareGalacticAbility{actor, config.planets[0].id}); (void)take(game.step(pool));
    const auto prepared = gc::prepared_ability(game.galaxy().ability_state()->preparations[0], 0);
    take(game.set_ability_lifecycle(actor, false, false));
    order(game, 2, gc::ExecutePreparedAbility{prepared}); (void)take(game.step(pool));
    expect(game.galaxy().snapshot()->player_economy()->players[1].credits == f(1000), "disabled service refuses retained activation");
    take(game.set_ability_lifecycle(actor, true, true));
    order(game, 3, gc::ExecutePreparedAbility{prepared}); (void)take(game.step(pool));
    expect(game.galaxy().snapshot()->player_economy()->players[1].credits == f(1000), "cancelled service refuses without an invented refund/debit");
    const auto identities = cp::game_identities(config);
    const auto saved = take(cp::save_game_checkpoint(game, identities));
    auto restored = take(cp::load_game_checkpoint(saved, identities, {}, pool));
    expect(take(cp::save_game_checkpoint(restored.session, identities)) == saved, "native lifecycle flags reconstruct in the saved host");
    game = std::move(restored.session);
    take(game.set_ability_lifecycle(actor, true, false));
    order(game, 4, gc::ExecutePreparedAbility{prepared}); (void)take(game.step(pool));
    expect(game.galaxy().snapshot()->player_economy()->players[1].credits == f(900), "rebound service executes the original retained price");
    expect(game.galaxy().snapshot()->ability_results().empty(), "no observer binding publishes no ability receipts");
}

void unrelated_actor_write() {
    eawr::sim::InlineExecutor pool; const auto config = setup(false); const auto actor = buyer(config);
    auto world = take(gc::GalacticSession::create(config));
    take(world.submit({{0, {2}, 1}, gc::PrepareGalacticAbility{actor, config.planets[0].id}})); (void)take(world.step(pool));
    const auto prepared = gc::prepared_ability(world.ability_state()->preparations[0], 0);
    take(world.submit({{1, {2}, 2}, gc::ExecutePreparedAbility{prepared}})); (void)take(world.step(pool));
    const auto lookup = [&]() -> const gc::BlackMarketBuyer& {
        return *std::find_if(world.economy_corruption()->buyers.begin(), world.economy_corruption()->buyers.end(),
            [actor](const auto& row) { return row.buyer == actor; });
    };
    const auto before = lookup(); expect(before.prepared_absence == prepared.absence, "successful helper retains its prepared absence marker");
    take(world.set_actor_garrison(actor, true));
    expect(lookup() == before, "unrelated sparse actor facts do not reset retained buyer pricing/lifetime facts");
}

void multiplayer_service_views(const eawr::sim::PartitionExecutor& pool) {
    auto config = setup(false);
    auto& observer = ability_fixture::add_observer(config, 1, {1000});
    observer.human_observers = {1, 2}; observer.solo_reference_human = 0;
    config.seats[1].kind = gc::SeatKind::human; config.seats[1].human_side_id = 2;
    auto game = take(eawr::campaign::GameSession::create(config));
    const auto first_actor = config.fleets[0].members[0].id;
    const auto second_actor = config.fleets[1].members[0].id;
    const auto canonical = game.galaxy().snapshot()->canonical_bytes();
    const auto first = game.galaxy().view_snapshot({1});
    const auto second = game.galaxy().view_snapshot({2});
    expect(first && second && first->ability_services().size() == 1 && second->ability_services().size() == 1,
        "each MP observer receives its own ability service row");
    if (!first || !second || first->ability_services().size() != 1 || second->ability_services().size() != 1) return;
    expect(first->ability_services()[0].actor == first_actor && second->ability_services()[0].actor == second_actor,
        "private ability service facts follow the requested human, not the last publication");
    for (const auto player : {1U, 2U, 1U, 2U}) {
        const auto view = game.galaxy().view_snapshot({player});
        const auto& previous = player == 1 ? first : second;
        expect(view->ability_services().data() == previous->ability_services().data(),
            "a cached view reuses its own immutable ability services after a seat switch");
    }
    expect(game.galaxy().snapshot()->canonical_bytes() == canonical,
        "private service publications do not change canonical state");
    take(game.set_ability_lifecycle(second_actor, false, true));
    (void)take(game.step(pool));
    const auto updated_first = game.galaxy().view_snapshot({1});
    const auto updated_second = game.galaxy().view_snapshot({2});
    expect(updated_first->ability_services().size() == 1 && updated_first->ability_services()[0].enabled
        && updated_second->ability_services().size() == 1 && !updated_second->ability_services()[0].enabled
        && updated_second->ability_services()[0].cancelled,
        "ability producer invalidation rebuilds each owner's service gates independently");
    expect(first->ability_services()[0].enabled && second->ability_services()[0].enabled,
        "older private service publications stay immutable after lifecycle changes");
}

void representations(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    for (const auto& [initial, target] : {std::pair<gc::TypeId, gc::TypeId>{1000, 1001}, {1001, 1000}, {1000, 1002}}) {
        auto config = setup(false); const auto actor = buyer(config);
        config.census->types.push_back({1001, f(1), 0}); config.census->types.push_back({1002, f(1), 0});
        for (auto& row : config.census->objects) if (row.id == actor) row.current_type = initial;
        auto variant = config.ability_host->profiles[0]; variant.type = 1002;
        variant.market.price_modifier = f(2); variant.initially_enabled = false;
        variant.market.absence_min = variant.market.absence_max = {f(3), f(3), f(3), f(3), f(3)};
        config.ability_host->profiles.push_back(variant);
        const auto identities = cp::game_identities(config);
        // Existing qualified representation writes may be the only activity at this barrier.
        auto zero = take(eawr::campaign::GameSession::create(config));
        take(zero.change_actor_current_type(actor, target));
        if (target != 1001) take(zero.set_ability_lifecycle(actor, false, true));
        auto saved = take(cp::save_game_checkpoint(zero, identities));
        auto fresh = take(cp::load_game_checkpoint(saved, identities, {}, pool));
        expect(take(cp::save_game_checkpoint(fresh.session, identities)) == saved,
            "zero-tick market/nonmarket/different-profile representation restores its exact host and buyer");
        hashes.push_back(fresh.session.state_sha256());
        auto game = take(eawr::campaign::GameSession::create(config));
        if (initial != 1000) take(game.change_actor_current_type(actor, 1000));
        order(game, 1, gc::PrepareGalacticAbility{actor, config.planets[0].id}); (void)take(game.step(pool));
        const auto prepared = gc::prepared_ability(game.galaxy().ability_state()->preparations[0], 0);
        expect(prepared.price == f(100) && prepared.absence == f(2), "original prepared facts precede the representation change");
        take(game.set_ability_lifecycle(actor, false, true));
        take(game.change_actor_current_type(actor, target));
        if (target != 1001) take(game.set_ability_lifecycle(actor, false, true));
        saved = take(cp::save_game_checkpoint(game, identities));
        fresh = take(cp::load_game_checkpoint(saved, identities, {}, pool));
        expect(take(cp::save_game_checkpoint(fresh.session, identities)) == saved,
            "representation restoration retains canonical preparation, service flags and exact old pricing");
        expect(gc::prepared_ability(fresh.session.galaxy().ability_state()->preparations[0], 0) == prepared,
            "hydration does not redraw or reprice an existing preparation");
        hashes.push_back(fresh.session.state_sha256());
        game = std::move(fresh.session);
        if (target != 1001) {
            const auto& actors = game.galaxy().ability_state()->actors;
            const auto state = std::find_if(actors.begin(), actors.end(), [actor](const auto& a) { return a.actor == actor; });
            expect(state != actors.end() && state->type == target && !state->enabled && state->cancelled,
                "saved current-profile service flags survive reconstruction before activation");
            take(game.set_ability_lifecycle(actor, true, false));
        }
        order(game, 2, gc::ExecutePreparedAbility{prepared}); const auto tick = take(game.step(pool));
        expect(game.galaxy().snapshot()->player_economy()->players[1].credits == f(target == 1001 ? 1000 : 900),
            "restored nonmarket refuses; restored market uses its retained price, not its new profile price");
        hashes.push_back(tick.state_hash.get());
    }
}

// #8157: a human's drop of a market hero onto its own planet opens the black market (the market ability is not
// ground-activated in stock data, so only the drop dispatch's explicit-use rule reaches it), an AI seat's drop does not, and
// every refusal of a market preparation names its own cause instead of a generic one.
std::optional<gc::GalacticRejectReason> refusal_reason(eawr::campaign::GameSession& game) {
    const auto snapshot = game.galaxy().snapshot();
    for (const auto& event : snapshot->events())
        if (event.kind == gc::GalacticEventKind::command_rejected) return event.reason;
    return std::nullopt;
}
void market_drop_and_refusals(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    const auto step = [&](eawr::campaign::GameSession& game) { hashes.push_back(take(game.step(pool)).state_hash.get()); };
    {
        const auto config = setup(false);
        auto game = take(eawr::campaign::GameSession::create(config));
        order(game, 1, gc::DeployGroundAbility{buyer(config), config.planets[0].id}); step(game);
        expect(!refusal_reason(game) && game.galaxy().ability_state()->preparations.size() == 1
            && game.galaxy().ability_state()->preparations[0].kind == gc::AbilityKind::black_market,
            "a human's drop of a market hero onto its planet opens the black market");
    }
    {
        auto config = setup(false);
        config.economy_corruption->players[1].human = false;
        auto game = take(eawr::campaign::GameSession::create(config));
        order(game, 1, gc::DeployGroundAbility{buyer(config), config.planets[0].id}); step(game);
        expect(game.galaxy().ability_state()->preparations.empty()
            && refusal_reason(game) == gc::GalacticRejectReason::ability_not_usable_here,
            "an AI seat's drop does not open the market and is refused for the seat with its own reason");
    }
    // The owner's drag (kit 5): the hero's drop onto a planet that carries another corruption or none reaches the market and
    // is refused there, with the cause, not with the generic line.
    for (const auto corruption : {gc::corruption_fixture::Type::none, gc::corruption_fixture::Type::racketeering}) {
        auto config = setup(false);
        config.economy_corruption->planets[0].corruption = corruption;
        auto game = take(eawr::campaign::GameSession::create(config));
        order(game, 1, gc::DeployGroundAbility{buyer(config), config.planets[0].id}); step(game);
        expect(refusal_reason(game) == gc::GalacticRejectReason::market_cannot_host && game.galaxy().ability_state()->preparations.empty(),
            "a market hero's drop onto a planet without the market corruption is refused with its cause");
    }
    const auto prepare = [](const gc::GalacticSetup& config, gc::AbilityKind kind) {
        return gc::PrepareGalacticAbility{buyer(config), config.planets[0].id, kind};
    };
    for (const bool cancelled : {false, true}) {
        const auto config = setup(false);
        auto game = take(eawr::campaign::GameSession::create(config));
        take(game.set_ability_lifecycle(buyer(config), false, cancelled));
        order(game, 1, prepare(config, gc::AbilityKind::black_market)); step(game);
        expect(refusal_reason(game) == gc::GalacticRejectReason::ability_disabled && game.galaxy().ability_state()->preparations.empty(),
            cancelled ? "a cancelled market ability refuses as switched off" : "a disabled market ability refuses as switched off");
    }
    {
        const auto config = setup(false);
        auto game = take(eawr::campaign::GameSession::create(config));
        order(game, 1, prepare(config, gc::AbilityKind::corruption)); step(game);
        expect(refusal_reason(game) == gc::GalacticRejectReason::ability_unavailable,
            "a hero without that ability refuses as having no such ability");
    }
    {
        const auto config = setup(false);
        auto game = take(eawr::campaign::GameSession::create(config));
        take(game.submit({{game.completed_tick(), {1}, 1}, prepare(config, gc::AbilityKind::black_market)})); step(game);
        expect(refusal_reason(game) == gc::GalacticRejectReason::not_authorized, "another seat's hero refuses as not its to command");
        auto missing = prepare(config, gc::AbilityKind::black_market); missing.actor = 987654321;
        order(game, 2, missing); step(game);
        expect(refusal_reason(game) == gc::GalacticRejectReason::unknown_subject, "a vanished hero refuses as no longer there");
    }
}
}
int case_galactic_ability_host_tests() {
    try {
        std::vector<std::string> baseline;
        eawr::platform::ThreadWorkerAdapter one(1); contracts(one, &baseline); representations(one, baseline); multiplayer_service_views(one); market_drop_and_refusals(one, baseline); consumed_contained_buyer(one, baseline);
        for (std::size_t workers : {2U, 4U, 8U}) {
            eawr::platform::ThreadWorkerAdapter pool(workers); std::vector<std::string> hashes;
            contracts(pool, &hashes); representations(pool, hashes); multiplayer_service_views(pool); market_drop_and_refusals(pool, hashes); consumed_contained_buyer(pool, hashes); expect(hashes == baseline, "market/restore hashes equal on 1/2/4/8 workers");
        }
        cancellation_and_stale(); lifecycle(); unrelated_actor_write();
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    return galactic_test::failures ? 1 : 0;
}
