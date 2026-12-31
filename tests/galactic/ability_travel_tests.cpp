#include "ability_travel_fixture.hpp"
#include "galactic_support.hpp"
#include "../support/result.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/galactic/ability_host.hpp"
#include "../../apps/viewer/src/galactic/ability_drop.hpp"
#include <array>
#include <limits>
#include <optional>
#include <string>
#include <iostream>

namespace {
using namespace ability_travel_fixture;
using galactic_test::expect;
using eawr::testing::take;
namespace cp = eawr::checkpoint;
using Game = eawr::campaign::GameSession;
const gc::GalacticSession& world(const Game& game) { return game.galaxy(); }
const gc::GalacticSession& world(const gc::GalacticSession& game) { return game; }
template <class Session> void submit(Session& game, gc::CommandPayload payload, std::uint64_t sequence = 1) {
    take(game.submit({{game.completed_tick(), {2}, sequence}, std::move(payload)}));
}
template <class Session> const gc::Fleet* moving(const Session& game, gc::FleetId id) {
    const auto rows = world(game).snapshot()->fleets();
    const auto at = std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.id == id; });
    return at == rows.end() ? nullptr : &*at;
}
template <class Session> void finish(Session& game, const eawr::sim::PartitionExecutor& pool) {
    for (unsigned tick = 0; tick < 100; ++tick) {
        const auto rows = world(game).snapshot()->fleets();
        if (std::none_of(rows.begin(), rows.end(), [](const auto& row) { return row.motion.transit.has_value(); })) return;
        (void)take(game.step(pool));
    }
    expect(false, "travel terminates within fixture bound");
}
void final_and_save(const eawr::sim::PartitionExecutor& pool) {
    const auto config = setup(); auto game = take(Game::create(config));
    const auto command = move(config); submit(game, command); (void)take(game.step(pool));
    const auto* fleet = moving(game, command.fleet);
    expect(fleet && fleet->motion.transit && fleet->motion.transit->destination_actor == transport,
        "accepted movement retains supplied container, never the inner bearer");
    expect(game.galaxy().ability_state()->preparations.empty(), "no priced preparation during travel");
    const auto ids = cp::game_identities(config); const auto saved = take(cp::save_game_checkpoint(game, ids));
    auto loaded = take(cp::load_game_checkpoint(saved, ids, {}, pool));
    expect(take(cp::save_game_checkpoint(loaded.session, ids)) == saved, "save retains exact transit identity and inbox");
    galactic_test::mark_saved(game);
    for (unsigned i = 0; i < 30; ++i) {
        const auto a = take(game.step(pool)); const auto b = take(loaded.session.step(pool));
        expect(a.state_hash.get() == b.state_hash.get(), "saved continuation matches uninterrupted arrival");
    }
    const auto& menus = game.galaxy().ability_state()->preparations;
    expect(menus.size() == 1 && menus[0].actor == first && menus[0].planet == 1 && menus[0].open,
        "arrival opens live first contained actor corruption menu once");
    expect(game.galaxy().ability_state()->next_request == 2, "finished transit cannot activate twice");
}
void clear_and_stale(const eawr::sim::PartitionExecutor& pool) {
    for (unsigned scenario = 0; scenario < 9; ++scenario) {
        auto config = setup();
        if (scenario == 0) for (auto& row : config.movement->access) if (row.player == 2 && row.planet == 1) row.potential_conflict = true;
        if (scenario == 1) for (auto& row : config.movement->access) if (row.player == 2 && row.planet == 1) row.accessible = false;
        if (scenario == 6) config.ability_host->profiles[0].ground_activated.clear();
        auto game = take(gc::GalacticSession::create(config)); auto command = move(config);
        if (scenario == 7) command.destination_actor = 999999;
        submit(game, command); (void)take(game.step(pool));
        if (scenario == 2) take(game.apply_battle_losses(std::array{transport}));
        if (scenario == 3) take(game.apply_battle_losses(std::array{first}));
        if (scenario == 4) take(game.set_ability_lifecycle(first, false, true, gc::AbilityKind::corruption));
        if (scenario == 5) {
            take(game.set_ability_lifecycle(first, false, true, gc::AbilityKind::corruption));
            take(game.set_ability_lifecycle(second, false, true, gc::AbilityKind::corruption));
        }
        if (scenario == 8) take(game.apply_battle_losses(std::array{first, second}));
        if (scenario == 2 || scenario == 3 || scenario == 8) {
            const auto saved = take(game.save_checkpoint_state());
            auto loaded = take(gc::GalacticSession::create(config));
            take(loaded.load_checkpoint_state(saved));
            expect(take(loaded.save_checkpoint_state()) == saved, "stale-identity owner checkpoint restores exactly");
            game = std::move(loaded);
        }
        finish(game, pool);
        const auto& menus = game.ability_state()->preparations;
        if (scenario == 3 || scenario == 4) expect(menus.size() == 1 && menus[0].actor == second,
            "changed contents or cancelled first service resolves next live bearer on arrival");
        else expect(menus.empty(), "conflict, bounce, root loss, disabled group, unauthored group or foreign identity never activate");
        for (const auto& fleet : game.snapshot()->fleets()) expect(!fleet.motion.transit, "settled continuation clears");
    }
}
void paths_launch_merge(const eawr::sim::PartitionExecutor& pool) {
    auto config = setup(); auto game = take(Game::create(config));
    auto invalid = move(config); invalid.path = {2, 99}; submit(game, invalid); (void)take(game.step(pool));
    expect(moving(game, invalid.fleet)->orbit == 2 && !moving(game, invalid.fleet)->motion.transit,
        "rejected path retains no destination actor");
    submit(game, move(config, {2, 3, 4, 1}), 2); (void)take(game.step(pool));
    bool intermediate = false;
    for (unsigned i = 0; i < 90 && moving(game, invalid.fleet)->motion.transit; ++i) {
        const auto& transit = *moving(game, invalid.fleet)->motion.transit;
        if (transit.hop > 0) { intermediate = true; expect(game.galaxy().ability_state()->preparations.empty(), "intermediate hop never activates"); }
        (void)take(game.step(pool));
    }
    expect(intermediate && game.galaxy().ability_state()->preparations.size() == 1, "multi-hop action fires only at final destination");
    auto surface = setup(true); auto launched = take(Game::create(surface));
    submit(launched, gc::LaunchFleet{{transport}, {2, 1}, {}, transport}); (void)take(launched.step(pool));
    expect(launched.galaxy().ability_state()->preparations.empty(), "combined launch travels before preparing");
    finish(launched, pool);
    expect(launched.galaxy().ability_state()->preparations.size() == 1, "combined launch retains original transport for arrival");
    for (const bool conflict : {false, true}) {
        auto refused = setup(true);
        for (auto& access : refused.movement->access) if (access.player == 2 && access.planet == (conflict ? 2 : 1)) {
            if (conflict) access.potential_conflict = true;
            else access.accessible = false;
        }
        auto stopped = take(Game::create(refused));
        submit(stopped, gc::LaunchFleet{{transport}, {2, 1}, {}, transport}); (void)take(stopped.step(pool));
        finish(stopped, pool);
        expect(stopped.galaxy().ability_state()->preparations.empty(), "source conflict or rejected launch destination never prepares an arrival action");
    }
    auto merge_config = setup();
    // Use an existing nonempty fleet as the same-owner target, avoiding allocation prediction.
    merge_config.fleets[0].owner = 2; merge_config.fleets[0].orbit_slot = std::uint8_t{1};
    merge_config.census->objects[0].owner = 2;
    auto merged = take(Game::create(merge_config)); auto merging = move(merge_config); merging.destination_slot = std::uint8_t{1};
    submit(merged, merging); (void)take(merged.step(pool)); finish(merged, pool);
    const auto arrived = merged.galaxy().snapshot();
    expect(!moving(merged, merging.fleet) && std::any_of(arrived->actor_records().begin(), arrived->actor_records().end(),
        [&](const auto& row) { return row.id == transport && row.container == merge_config.fleets[0].id && row.planet == 1; }),
        "merge destroys old fleet shell but preserves the supplied container at its live destination");
    // WGCH-02 still refuses corruption from the now mixed fleet. Arrival must reach that shared host admission.
    expect(merged.galaxy().ability_state()->preparations.empty()
        && std::any_of(arrived->events().begin(), arrived->events().end(), [](const auto& event) {
            return event.kind == gc::GalacticEventKind::command_rejected && event.subject == first;
        }), "merged arrival dispatches the live bearer through the shared host instead of retaining a priced preparation");
}
void destruction_uses_qualified_bearer(const eawr::sim::PartitionExecutor& pool) {
    constexpr gc::TypeId second_type = 4000;
    for (unsigned scenario = 0; scenario < 4; ++scenario) {
        auto config = setup();
        auto& host = *config.ability_host;
        auto& first_profile = host.profiles[0];
        first_profile.corruption.reset();
        first_profile.destruction = gc::DestructionAbilityProfile{"MOD_DESTRUCTION", scenario != 1};
        first_profile.ground_activated = scenario == 0 ? std::vector<gc::AbilityKind>{}
            : std::vector{gc::AbilityKind::planet_destruction};
        auto second_profile = first_profile; second_profile.type = second_type;
        second_profile.destruction->initially_enabled = true;
        second_profile.ground_activated = {gc::AbilityKind::planet_destruction};
        host.profiles.push_back(second_profile); host.activated_destruction_abilities = {"MOD_DESTRUCTION"};
        config.census->types.push_back({second_type, {}, 0});
        config.fleet_control->types.push_back({second_type, false, true, false});
        config.control->types.push_back({second_type, 0, false, false});
        config.movement->types.push_back({second_type, whole(10), whole(10), 0, true, false, false, false, false});
        gc::NestedCreationType created; created.type = second_type;
        created.combat_role = gc::ActorCombatRole::ordinary; created.abilities.present = true;
        config.production->nested_creation->types.push_back(created);
        for (auto& actor : config.census->objects) {
            if (actor.id == second) actor.current_type = actor.original_type = second_type;
            if (actor.owner == 1) { actor.abilities.present = true; actor.abilities.combat_skip = true; }
        }
        auto& contents = config.movement->contents[0].children;
        contents[1].type = second_type;
        if (scenario == 2) std::reverse(contents.begin(), contents.end());
        const auto expected = scenario == 3 ? first : second;
        auto game = take(Game::create(config)); submit(game, move(config)); (void)take(game.step(pool));
        expect(game.galaxy().ability_state()->results.empty(), "destruction waits for final arrival");
        finish(game, pool);
        const auto& results = game.galaxy().ability_state()->results;
        expect(results.size() == 1 && results[0].actor == expected
            && results[0].kind == gc::AbilityKind::planet_destruction && results[0].outcome == gc::AbilityOutcome::purchased,
            "arrival binds the first enabled ground-qualified destruction child in stored order");
        expect(game.galaxy().snapshot()->control()->planets[0].destroyed,
            "an earlier unqualified or disabled destruction child cannot block the eligible arrival bearer");
        expect(game.galaxy().ability_state()->preparations.empty(), "arrival destruction retains no priced preparation");
    }
}
void consumed_spy_arrival() {
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter pool(workers);
        auto config = setup();
        auto& profile = config.ability_host->profiles[0];
        profile.corruption.reset(); profile.named = false;
        // Short synthetic duration exercises the stock finite-source contract
        // without making the equality/save/worker regression run for 1800 frames.
        profile.spy = gc::SpyAbilityProfile{"MOD_SPY", "mod scout", 7, whole(2),
            gc::bit(gc::Intelligence::fleet_contents) | gc::bit(gc::Intelligence::structures)
                | gc::bit(gc::Intelligence::ownership), true, true, true};
        profile.ground_activated = {gc::AbilityKind::system_spy};
        config.ability_host->activated_spy_abilities = {"MOD_SPY"};
        config.movement->contents[0].children.resize(1);
        std::erase_if(config.census->objects, [](const auto& actor) { return actor.id == second; });
        ability_fixture::add_observer(config, 2, {1000, 2000});
        auto game = take(Game::create(config));
        submit(game, move(config));
        std::vector<std::string> actual{take(game.step(pool)).state_hash.get()};
        expect(game.galaxy().ability_state()->results.empty(), "ground-activated spy waits for final arrival");
        const auto ids = cp::game_identities(config);
        const auto saved = take(cp::save_game_checkpoint(game, ids));
        auto loaded = take(cp::load_game_checkpoint(saved, ids, {}, pool));
        galactic_test::mark_saved(game);
        for (unsigned tick = 0; tick < 30; ++tick) {
            actual.push_back(take(game.step(pool)).state_hash.get());
            expect(take(loaded.session.step(pool)).state_hash.get() == actual.back(),
                "contained spy arrival continues identically after an in-flight save");
        }
        const auto& results = game.galaxy().ability_state()->results;
        expect(results.size() == 1 && results[0].actor == first && results[0].kind == gc::AbilityKind::system_spy
            && results[0].outcome == gc::AbilityOutcome::purchased,
            "final arrival invokes the live contained spy exactly once");
        const auto snapshot = game.galaxy().snapshot();
        expect(std::none_of(snapshot->actor_records().begin(), snapshot->actor_records().end(),
            [](const auto& actor) { return actor.id == first; }), "arrival consumes the generic spy bearer");
        expect(std::none_of(snapshot->actor_records().begin(), snapshot->actor_records().end(),
            [](const auto& actor) { return actor.id == transport; }) && !moving(game, config.fleets[1].id),
            "last-passenger spy consumption removes its empty transport and fleet");
        expect(!game.pending_conflict() && game.galaxy().clock().pause_depth == 0,
            "consumed lone spy leaves no phantom battle or campaign pause");
        const auto& observer = snapshot->observer();
        expect(observer && std::any_of(observer->records.begin(), observer->records.end(), [](const auto& row) {
            return row.player == 2 && row.planet == 1 && std::any_of(row.sources.begin(), row.sources.end(),
                [](const auto& source) { return source.source == first; });
        }), "consumed arrival spy leaves its finite intelligence source at the destination");
        if (!observer) { expect(false, "spy arrival retains its observer owner"); continue; }
        const auto record = std::find_if(observer->records.begin(), observer->records.end(), [](const auto& row) {
            return row.player == 2 && row.planet == 1;
        });
        if (record == observer->records.end()) { expect(false, "spy recipient record exists"); continue; }
        const auto source = std::find_if(record->sources.begin(), record->sources.end(), [](const auto& row) {
            return row.source == first;
        });
        if (source == record->sources.end()) { expect(false, "finite spy source exists before expiry"); continue; }
        const auto end = source->final_frame;
        const auto advance = [&] {
            actual.push_back(take(game.step(pool)).state_hash.get());
            expect(take(loaded.session.step(pool)).state_hash.get() == actual.back(),
                "saved consumed spy expiry matches uninterrupted planet service");
        };
        while (game.galaxy().clock().galactic_frame < end) advance();
        // Service reads this frame before the tail increments the published
        // clock. Observe the service at end, then at end+1 independently.
        advance();
        const auto at_end = game.galaxy().snapshot();
        const auto knows = [](const auto& state) {
            const auto rows = state->observations();
            const auto found = std::find_if(rows.begin(), rows.end(), [](const auto& row) {
                return row.player == 2 && row.planet == 1;
            });
            return found != rows.end() && found->knowledge.fleet_contents && found->knowledge.structures;
        };
        expect(knows(at_end), "finite consumed spy knowledge remains at the exact expiry frame");
        advance();
        const auto after = game.galaxy().snapshot();
        expect(after->clock().galactic_frame == end + 2, "expiry witness services exactly end+1 before the timer tail");
        const auto& after_records = after->observer()->records;
        const auto expired = std::find_if(after_records.begin(), after_records.end(), [](const auto& row) {
            return row.player == 2 && row.planet == 1;
        });
        expect(expired != after_records.end() && expired->refresh_frame == end + 1 && expired->sources.empty(),
            "planet service removes consumed finite source strictly after expiry without an explicit refresh command");
        expect(expired != after_records.end() && expired->apparent_owner == config.planets[0].owner,
            "direct expiry recomputation caches actual controller on ownership-bit loss (WGUI-99)");
        expect(!knows(after), "expiry republishes observer knowledge instead of retaining the old HUD mask");
        if (workers == 1) reference = actual;
        else expect(actual == reference, "spy arrival has canonical equality on 1/2/4/8 workers");
    }
}
// The credit-siphon trip (legacy #1143, #7963). The bearer's own type refuses an ordinary move (WGM-83/101), so the only way
// it leaves its planet is a drop onto a planet its ability may use: an enemy one (WGCH-55/103).
using Fx = eawr::sim::math::Fixed;
constexpr gc::PlanetId enemy_planet = 1, own_planet = 4;
Fx fraction(std::int64_t numerator, std::int64_t denominator) { return Fx::from_raw(numerator * Fx::scale / denominator); }
gc::GalacticSetup siphon_setup(bool free_travel, Fx low = fraction(1, 2), Fx high = fraction(1, 2)) {
    auto config = setup();
    auto& host = *config.ability_host; auto& profile = host.profiles[0];
    profile.corruption.reset();
    gc::SiphonAbilityProfile ability; ability.name = "MOD_SIPHON"; ability.text_identity = "TEXT_MOD_SIPHON";
    ability.minimum = low; ability.maximum = high; ability.cycles = 5; ability.causes_despawn = true; ability.hero = true;
    profile.siphon = ability; profile.ground_activated = {gc::AbilityKind::credit_siphon};
    host.activated_corruption_abilities.clear(); host.activated_siphon_abilities = {"MOD_SIPHON"};
    for (auto& row : config.fleet_control->types) if (row.type == 1000) row.can_hyperspace_without_ability = free_travel;
    return config;
}
std::optional<gc::CorruptionEconomyPlanet> economy_row(const gc::GalacticSession& galaxy, gc::PlanetId planet) {
    const auto snapshot = galaxy.snapshot();
    const auto* economy = snapshot->economy_corruption();
    const auto at = std::find_if(economy->planets.begin(), economy->planets.end(), [&](const auto& row) { return row.planet == planet; });
    return at == economy->planets.end() ? std::nullopt : std::optional<gc::CorruptionEconomyPlanet>(*at);
}
bool alive(const gc::GalacticSession& galaxy, eawr::sim::EntityId id) {
    const auto snapshot = galaxy.snapshot();
    const auto rows = snapshot->actor_records();
    const auto at = std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.id == id; });
    return at != rows.end() && !at->dead && !at->delete_pending;
}
void siphon_viewer_admission(const eawr::sim::PartitionExecutor& pool) {
    namespace view = eawr::viewer::galactic;
    for (const bool free_travel : {false, true}) {
        auto config = siphon_setup(free_travel);
        ability_fixture::add_observer(config, 2, {1000, 2000}); // the published service gates need the local observer
        auto game = take(Game::create(config));
        (void)take(game.step(pool));
        const auto snapshot = game.galaxy().snapshot();
        const auto order = [&](gc::PlanetId destination) {
            return gc::MoveFleet{config.fleets[1].id, destination == own_planet ? std::vector<gc::PlanetId>{2, 1, 4}
                : std::vector<gc::PlanetId>{2, 1}, {}, false, 0};
        };
        const auto enemy = view::ability_drop_candidate(*snapshot, 2, config.fleets[1].id, *config.ability_host, {}, enemy_planet);
        expect(enemy && enemy->kind == gc::AbilityKind::credit_siphon && enemy->planet == enemy_planet && enemy->supplied == transport,
            "an enabled routed siphon bearer is offered a drop on an enemy planet");
        expect(!view::ability_drop_candidate(*snapshot, 2, config.fleets[1].id, *config.ability_host, {}, own_planet),
            "an own planet is not a siphon target, so the drag has no ability drop there");
        const auto enemy_order = view::ability_move_order(*snapshot, 2, order(enemy_planet), enemy);
        const auto own_order = view::ability_move_order(*snapshot, 2, order(own_planet), std::nullopt);
        if (free_travel) {
            expect(enemy_order && !enemy_order->destination_actor && own_order && !own_order->destination_actor,
                "a bearer whose type travels freely keeps its plain move everywhere (stock smuggler)");
        } else {
            expect(enemy_order && enemy_order->destination_actor == transport,
                "a bearer that may only travel by its ability moves to the enemy planet carrying the supplied container");
            expect(!own_order, "the same bearer is refused a move to an own planet (no ability drop there)");
            expect(!view::ability_move_order(*snapshot, 2, order(enemy_planet), std::nullopt),
                "a plain move of an ability-bound bearer is refused without a drop");
        }
        auto routed_off = *config.ability_host; routed_off.activated_siphon_abilities.clear();
        expect(!view::ability_drop_candidate(*snapshot, 2, config.fleets[1].id, routed_off, {}, enemy_planet),
            "the siphon ability is offered only while the authored activated-name list routes it");
    }
}
void siphon_arrival(const eawr::sim::PartitionExecutor& pool) {
    const auto config = siphon_setup(false, fraction(1, 4), fraction(3, 4));
    auto game = take(Game::create(config)); submit(game, move(config)); (void)take(game.step(pool));
    expect(economy_row(game.galaxy(), enemy_planet) && !economy_row(game.galaxy(), enemy_planet)->siphon.active, "no siphon while in transit");
    finish(game, pool);
    const auto row = economy_row(game.galaxy(), enemy_planet);
    const auto frame = game.galaxy().clock().galactic_frame;
    expect(row && row->siphon.active && row->siphon.recipient == 2, "arrival installs the siphon for the acting player");
    expect(row && row->siphon.fraction >= fraction(1, 4) && row->siphon.fraction <= fraction(3, 4),
        "the percentage is sampled inside the authored range");
    expect(row && row->siphon.end >= 5U * 3000U && row->siphon.end - 5U * 3000U <= frame,
        "the siphon runs for the authored cycles of the fiscal cycle length from arrival");
    expect(!alive(game.galaxy(), first), "the deploying bearer is consumed on a successful deployment");
    const auto& results = game.galaxy().ability_state()->results;
    expect(results.size() == 1 && results[0].kind == gc::AbilityKind::credit_siphon && results[0].outcome == gc::AbilityOutcome::purchased,
        "a successful deployment publishes its result");
    expect(game.galaxy().snapshot()->player_economy()->players[1].credits == ability_fixture::whole(1000), "deploying a siphon costs nothing");
    for (const auto planet : {gc::PlanetId{2}, gc::PlanetId{3}, gc::PlanetId{4}})
        expect(economy_row(game.galaxy(), planet) && !economy_row(game.galaxy(), planet)->siphon.active, "only the target planet is siphoned");
    const auto ids = cp::game_identities(config); const auto saved = take(cp::save_game_checkpoint(game, ids));
    auto loaded = take(cp::load_game_checkpoint(saved, ids, {}, pool));
    expect(take(cp::save_game_checkpoint(loaded.session, ids)) == saved, "save retains the siphon record and the siphon service state");
    expect(economy_row(loaded.session.galaxy(), enemy_planet)->siphon == row->siphon, "a loaded save keeps the sampled fraction and deadline");
}
// #13514: percentages too far apart for our numbers install no siphon; the bearer stays and the campaign goes on.
void siphon_percentage_out_of_range() {
    std::optional<std::string> state;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter pool(workers);
        const auto config = siphon_setup(false, Fx::from_raw(std::numeric_limits<std::int64_t>::min()), ability_fixture::whole(1));
        auto game = take(Game::create(config)); submit(game, move(config)); (void)take(game.step(pool));
        finish(game, pool); (void)take(game.step(pool));
        expect(!economy_row(game.galaxy(), enemy_planet)->siphon.active && alive(game.galaxy(), first), "no siphon is installed and the bearer stays");
        if (!state) state = game.state_sha256();
        expect(*state == game.state_sha256(), "equal on 1/2/4/8 workers");
    }
}
// WGCH-20/105 (legacy #13344): the whole way. A siphon bearer lands on an enemy planet and is consumed; the planet's owner then
// drops a hunter there and ends the siphon, although nothing of its deployer is left at the planet.
void siphon_neutralized(const eawr::sim::PartitionExecutor& pool) {
    auto config = siphon_setup(false);
    std::erase_if(config.census->objects, [](const auto& row) { return row.id == second; }); // the bearer travels alone
    config.movement->contents = {{transport, {{first, 1000}}}};
    auto& host = *config.ability_host;
    auto& hunt = host.profiles[0].neutralize.emplace(); hunt.name = "MOD_HUNT"; hunt.initially_enabled = true;
    hunt.minor_modifier = hunt.major_modifier = whole(1); hunt.can_minor = hunt.can_major = true;
    host.profiles[0].ground_activated.push_back(gc::AbilityKind::hero_neutralization);
    host.activated_neutralize_abilities = {"MOD_HUNT"};
    host.neutralization_targets = {{1000, whole(20), true, true}};
    const auto hunter = config.fleets[0].members[0].id;
    auto game = take(Game::create(config)); submit(game, move(config)); (void)take(game.step(pool)); finish(game, pool);
    const auto row = economy_row(game.galaxy(), enemy_planet);
    expect(row && row->siphon.active && row->siphon.source_type == 1000 && row->siphon.company_type == 2000 && !alive(game.galaxy(), first),
        "the siphon keeps its source's current type and the transport's type after the source left");
    const auto order = [&](std::uint64_t sequence, gc::CommandPayload payload) {
        take(game.submit({{game.completed_tick(), {1}, sequence}, std::move(payload)})); (void)take(game.step(pool)); };
    order(1, gc::DeployGroundAbility{hunter, enemy_planet});
    const auto& menus = game.galaxy().ability_state()->preparations;
    const auto menu = std::find_if(menus.begin(), menus.end(), [&](const auto& m) { return m.actor == hunter; });
    expect(menu != menus.end() && menu->target_choices.size() == 1 && !menu->target_choices[0].target && menu->target_choices[0].valid
        && menu->target_choices[0].company == 2000 && menu->target_choices[0].price == whole(20), "the hunter's menu holds the siphon");
    if (menu == menus.end()) return;
    order(2, gc::ExecutePreparedAbility{gc::prepared_ability(*menu, 0)});
    expect(!economy_row(game.galaxy(), enemy_planet)->siphon.active && !alive(game.galaxy(), hunter)
        && game.galaxy().snapshot()->player_economy()->players[0].credits == whole(980), "the planet's owner pays and the siphon ends");
}
// WGCH-63/92/94: between the menu and the choice the prepared siphon runs out, and another one can take its place. Player 1's hero
// and player 2's transport with two heroes stand at player 1's planet, which carries a siphon of player 3 (source 3000, company 4000).
void siphon_replaced(const eawr::sim::PartitionExecutor& pool) {
    enum class Then { runs_out, own_side, ally, other_enemy };
    using Reason = gc::GalacticRejectReason;
    for (const auto then : {Then::runs_out, Then::own_side, Then::ally, Then::other_enemy}) {
        auto config = siphon_setup(false);
        config.rules.fiscal_cycle_frames = 3;
        config.fleets[1].orbit = enemy_planet;
        for (auto& row : config.census->objects) if (row.owner == 2) row.planet = enemy_planet;
        auto& host = *config.ability_host; host.profiles[0].siphon->cycles = 100000;
        auto& hunt = host.profiles[0].neutralize.emplace(); hunt.name = "MOD_HUNT"; hunt.initially_enabled = true;
        hunt.minor_modifier = hunt.major_modifier = whole(1); hunt.can_minor = hunt.can_major = true;
        host.activated_neutralize_abilities = {"MOD_HUNT"};
        // The replacing source, 1000, has another price and no permission at all: neither may reach the prepared option.
        host.neutralization_targets = {{1000, whole(20), false, false}, {3000, whole(80), true, true}};
        config.economy_corruption->planets[0].siphon = {true, 3, fraction(1, 2), 1, 3000, 4000};
        ability_fixture::add_observer(config, 2, {1000, 2000});
        config.observer->human_observers = {1, 2}; config.observer->solo_reference_human = 0;
        const gc::PlayerId side = then == Then::own_side ? 2 : 1;
        const auto hunter = side == 2 ? second : config.fleets[0].members[0].id;
        auto game = take(Game::create(config));
        std::uint64_t sequence = 0;
        const auto order = [&](gc::PlayerId player, gc::CommandPayload payload) {
            take(game.submit({{game.completed_tick(), {player}, ++sequence}, std::move(payload)})); (void)take(game.step(pool)); };
        order(side, gc::PrepareGalacticAbility{hunter, enemy_planet, gc::AbilityKind::hero_neutralization});
        std::optional<gc::PreparedAbility> choice;
        for (const auto& menu : game.galaxy().ability_state()->preparations) if (menu.actor == hunter)
            for (std::uint32_t i = 0; i < menu.target_choices.size(); ++i) if (!menu.target_choices[i].target) choice = gc::prepared_ability(menu, i);
        expect(choice && choice->valid && choice->price == whole(80) && choice->company == 4000, "the first siphon is offered by its own type");
        if (!choice) continue;
        const auto active = [&] { return economy_row(game.galaxy(), enemy_planet)->siphon.active; };
        for (unsigned tick = 0; tick < 50 && active(); ++tick) (void)take(game.step(pool));
        expect(!active(), "the prepared siphon runs out while the menu is open");
        if (then != Then::runs_out) {
            order(2, gc::DeployGroundAbility{transport, enemy_planet});
            const auto row = economy_row(game.galaxy(), enemy_planet);
            expect(row->siphon.active && row->siphon.recipient == 2 && row->siphon.source_type == 1000 && row->siphon.company_type == 2000,
                "another siphon takes its place");
        }
        if (then == Then::ally) // stands in for a story script's Make_Ally
            take(const_cast<gc::GalacticSession&>(game.galaxy()).set_player_stance(1, 2, gc::GalacticSession::PlayerStance::ally));
        std::vector<gc::GalacticFeedbackNotice> lines;
        game.set_feedback_notice_handler([&](const auto& notice) {
            if (notice.kind == gc::GalacticFeedbackNotice::Kind::advisor_line) lines.push_back(notice); });
        const auto credits = [&] { return game.galaxy().snapshot()->player_economy()->players[side - 1].credits; };
        const auto before = credits();
        order(side, gc::ExecutePreparedAbility{*choice});
        auto reason = Reason::none;
        const auto snapshot = game.galaxy().snapshot();
        for (const auto& event : snapshot->events()) if (event.kind == gc::GalacticEventKind::command_rejected) reason = event.reason;
        const auto& history = game.galaxy().ability_state()->neutralization_history;
        if (then == Then::runs_out) {
            expect(reason == Reason::neutralize_no_hero && credits() == before && alive(game.galaxy(), hunter) && history.empty() && lines.empty(),
                "a siphon that ran out refuses: no credits, no hunter, no history, no line");
            continue;
        }
        // The option is bought as it was prepared: its price, permission and company. The siphon that ends is the current one, whatever
        // side it is on by now: the side is asked only when the menu is made.
        expect(reason == Reason::none && !active() && !alive(game.galaxy(), hunter)
            && take(eawr::sim::math::subtract(before, credits())) == whole(80), "the current siphon ends for the prepared price and permission");
        expect(history.size() == 1 && history[0].company == 4000 && history[0].attacker == side && history[0].count == 1,
            "the history counts the prepared company");
        using Advisor = gc::GalacticFeedbackNotice::Advisor;
        expect(lines.size() == 2 && lines[0].player == side && lines[0].advisor == Advisor::neutralize_attacker && lines[0].target_type == 1000
            && lines[1].player == 2 && lines[1].advisor == Advisor::neutralize_victim && lines[1].target_type == 1000,
            "the result lines name the siphon that ended and go to its owner");
    }
}
// WGCH-22/94: earlier neutralizations raise the price of a living named hero, never of a siphon, though its success is counted.
// Player 1 has two hunters at its planet; the siphon of player 3 there came from the same named type and transport type as player 2's.
void siphon_history(const eawr::sim::PartitionExecutor& pool) {
    constexpr eawr::sim::EntityId other_hunter = 60010;
    auto config = siphon_setup(false);
    config.fleets[1].orbit = enemy_planet;
    for (auto& row : config.census->objects) if (row.owner == 2) row.planet = enemy_planet;
    config.fleets[0].members.push_back({other_hunter, 1000});
    config.census->objects.push_back(ability_fixture::census_actor(other_hunter, 1000, 1, enemy_planet, config.fleets[0].id));
    auto& host = *config.ability_host;
    auto& hunt = host.profiles[0].neutralize.emplace(); hunt.name = "MOD_HUNT"; hunt.initially_enabled = true;
    hunt.minor_modifier = hunt.major_modifier = whole(1); hunt.can_minor = hunt.can_major = true;
    hunt.history_curve = {{{}, {}}, {whole(1), fraction(1, 2)}};
    host.activated_neutralize_abilities = {"MOD_HUNT"};
    host.neutralization_targets = {{1000, whole(80), true, true}};
    config.economy_corruption->planets[0].siphon = {true, 3, fraction(1, 2), 1000000, 1000, 2000};
    const auto first_hunter = config.fleets[0].members[0].id;
    auto game = take(Game::create(config));
    std::uint64_t sequence = 0;
    const auto order = [&](gc::PlayerId player, gc::CommandPayload payload) {
        take(game.submit({{game.completed_tick(), {player}, ++sequence}, std::move(payload)})); (void)take(game.step(pool)); };
    struct Offers { std::optional<gc::PreparedAbility> hero, siphon; };
    const auto offers = [&](eawr::sim::EntityId hunter) {
        Offers result;
        order(1, gc::PrepareGalacticAbility{hunter, enemy_planet, gc::AbilityKind::hero_neutralization});
        for (const auto& menu : game.galaxy().ability_state()->preparations) if (menu.actor == hunter)
            for (std::uint32_t i = 0; i < menu.target_choices.size(); ++i)
                (menu.target_choices[i].target ? result.hero : result.siphon) = gc::prepared_ability(menu, i);
        return result;
    };
    const auto before = offers(first_hunter);
    expect(before.hero && before.siphon && before.hero->company == 2000 && before.siphon->company == 2000
        && before.hero->price == whole(80) && before.siphon->price == whole(80), "without a history the named hero and the named siphon cost the same");
    if (!before.siphon) return;
    order(1, gc::ExecutePreparedAbility{*before.siphon});
    const auto count = [&] {
        const auto& rows = game.galaxy().ability_state()->neutralization_history;
        return rows.size() == 1 && rows[0].company == 2000 && rows[0].attacker == 1 ? rows[0].count : 0U;
    };
    expect(!economy_row(game.galaxy(), enemy_planet)->siphon.active && count() == 1, "the siphon's end is counted for its company");
    order(2, gc::DeployGroundAbility{transport, enemy_planet});
    expect(economy_row(game.galaxy(), enemy_planet)->siphon.active, "the next siphon begins");
    const auto after = offers(other_hunter);
    expect(after.hero && after.hero->company == 2000 && after.hero->price == whole(120), "a named hero of that company pays the surcharge");
    expect(after.siphon && after.siphon->company == 2000 && after.siphon->price == whole(80), "the next siphon does not");
    if (!after.siphon) return;
    order(1, gc::ExecutePreparedAbility{*after.siphon});
    expect(count() == 2 && game.galaxy().snapshot()->player_economy()->players[0].credits == whole(840), "it is counted again and paid without a surcharge");
}
// WGCH-103 / WGCH-134: the landing of a siphoning hero reaches every player's plots, on every worker count.
void siphon_landing_story() {
    std::optional<std::string> reference;
    for (const unsigned workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter pool(workers);
        const auto config = siphon_setup(false);
        auto game = take(Game::create(config));
        take(ability_fixture::install_landing_story(game, config, enemy_planet, "Text_Mod_Siphon"));
        submit(game, move(config));
        std::vector<std::string> fired;
        for (unsigned tick = 0; tick < 100 && !economy_row(game.galaxy(), enemy_planet)->siphon.active; ++tick)
            for (const auto& row : take(game.step(pool)).story_triggers) fired.push_back(row.event);
        expect(economy_row(game.galaxy(), enemy_planet)->siphon.active && ability_fixture::heard_landing(fired),
            "every player's plots hear a siphoning hero land, then deploy");
        const auto hash = game.state_sha256();
        if (!reference) reference = hash; else expect(hash == *reference, "a told siphon landing is equal on 1/2/4/8 workers");
    }
}
void siphon_refusals(const eawr::sim::PartitionExecutor& pool) {
    const auto refused = [&](const gc::GalacticSetup& config, std::vector<gc::PlanetId> path, const char* why, unsigned variant) {
        auto game = take(Game::create(config)); submit(game, move(config, std::move(path)));
        (void)take(game.step(pool)); // the move starts on the first tick; finish() waits for transit to end
        if (variant == 1) {
            take(game.set_ability_lifecycle(first, false, true, gc::AbilityKind::credit_siphon));
            take(game.set_ability_lifecycle(second, false, true, gc::AbilityKind::credit_siphon));
        }
        finish(game, pool);
        for (const auto planet : {gc::PlanetId{1}, gc::PlanetId{2}, gc::PlanetId{3}, gc::PlanetId{4}}) {
            const auto row = economy_row(game.galaxy(), planet);
            const bool kept = variant == 2 && planet == enemy_planet;
            expect(row && row->siphon.active == kept && (!kept || row->siphon.recipient == 1), why);
        }
        expect(alive(game.galaxy(), first) && alive(game.galaxy(), second) && game.return_state().heroes.empty()
            && game.galaxy().ability_state()->results.empty(), why);
    };
    refused(siphon_setup(false), {2, 1, 4}, "an own planet is refused: nothing installed, nothing consumed", 0);
    refused(siphon_setup(false), {2, 1}, "a cancelled siphon service refuses on arrival without consuming", 1);
    auto taken = siphon_setup(false);
    taken.economy_corruption->planets[0].siphon = {true, 1, fraction(1, 2), 1000000};
    refused(taken, {2, 1}, "a planet that already carries a siphon refuses a new one before any draw", 2);
    auto neutral_current = siphon_setup(false);
    for (auto& row : neutral_current.economy_corruption->players) if (row.player == 1) row.playable = false;
    refused(neutral_current, {2, 1}, "a planet whose current allegiance has no playable faction is not a siphon target", 3);
}
void siphon_generic_capture(const eawr::sim::PartitionExecutor& pool) {
    // WGCH-39: a generic actor on a planet that captures minor heroes is captured instead of siphoning.
    auto config = siphon_setup(false); config.ability_host->profiles[0].named = false; config.ability_host->generic_hero_types = {1000};
    config.ability_host->theft_planets.push_back({enemy_planet, ability_fixture::whole(1), ability_fixture::whole(1), {}, true});
    auto game = take(Game::create(config)); submit(game, move(config)); (void)take(game.step(pool)); finish(game, pool);
    expect(!economy_row(game.galaxy(), enemy_planet)->siphon.active && !alive(game.galaxy(), first),
        "an auto-capturing planet removes a generic siphon bearer without installing a siphon");
    expect(game.galaxy().ability_state()->results.size() == 1
        && game.galaxy().ability_state()->results[0].outcome == gc::AbilityOutcome::refused, "the capture is a refused deployment");
    auto named = siphon_setup(false);
    named.ability_host->theft_planets.push_back({enemy_planet, ability_fixture::whole(1), ability_fixture::whole(1), {}, true});
    auto kept = take(Game::create(named)); submit(kept, move(named)); (void)take(kept.step(pool)); finish(kept, pool);
    expect(economy_row(kept.galaxy(), enemy_planet)->siphon.active, "a named hero is not captured by that planet flag");
}
// #13587 (WGCH-39/103): a special structure of a preventing type, on the ground or in space, refuses a generic hero's siphon.
gc::GalacticSetup prevented_setup(gc::ProductionDomain domain, bool named = false, bool generic = true) {
    auto config = siphon_setup(false); auto& host = *config.ability_host;
    host.profiles[0].named = named; if (generic) host.generic_hero_types = {1000};
    host.siphon_preventing_types = {4000};
    for (const gc::TypeId type : {4000U, 4001U}) config.census->types.push_back({type, {}, 0});
    config.production->planets[0].objects = {{9001, 4000, 1, {}, domain, gc::ProductionKind::structure}};
    return config;
}
void siphon_prevention() {
    using Domain = gc::ProductionDomain;
    std::vector<std::string> baseline;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter pool(workers); std::vector<std::string> states;
        const auto play = [&](const gc::GalacticSetup& config, bool siphons, const std::string& why) {
            auto game = take(Game::create(config)); submit(game, move(config)); (void)take(game.step(pool));
            // A save in flight: the loaded game decides the same on arrival.
            const auto ids = cp::game_identities(config); const auto saved = take(cp::save_game_checkpoint(game, ids));
            auto loaded = take(cp::load_game_checkpoint(saved, ids, {}, pool)); galactic_test::mark_saved(game);
            for (auto* played : {&game, &loaded.session}) {
                finish(*played, pool);
                const auto row = economy_row(played->galaxy(), enemy_planet);
                expect(row && row->siphon.active == siphons, why);
                expect(alive(played->galaxy(), first) == !siphons && alive(played->galaxy(), second), "a refused hero stays: " + why);
                expect(played->galaxy().ability_state()->results.empty() == !siphons, "a refusal settles nothing: " + why);
                expect(played->galaxy().snapshot()->economy_corruption()->random_draws == (siphons ? 1U : 0U), "a refusal takes no draw: " + why);
                states.push_back(take(played->step(pool)).state_hash.get());
            }
            expect(states.back() == states[states.size() - 2], "a loaded game ends as the one that went on: " + why);
        };
        for (const bool human : {true, false}) {
            const auto seat = [&](gc::GalacticSetup config) { config.economy_corruption->players[1].human = human; return config; };
            for (const auto domain : {Domain::ground, Domain::space}) {
                const std::string where = domain == Domain::ground ? "ground structure" : "space structure";
                play(seat(prevented_setup(domain)), false, where + " stops a generic hero");
                play(seat(prevented_setup(domain, true)), false, where + " stops a hero with both marks");
                play(seat(prevented_setup(domain, true, false)), true, where + " does not stop a named hero");
                play(seat(prevented_setup(domain, false, false)), true, where + " does not stop a hero with neither mark");
            }
            auto other = seat(prevented_setup(Domain::ground)); other.production->planets[0].objects[0].type = 4001;
            play(other, true, "a structure of another type stops nobody");
            auto base = seat(prevented_setup(Domain::ground)); base.production->planets[0].objects.clear();
            base.production->planets[1].objects = {{9001, 4000, 2, {}, Domain::ground, gc::ProductionKind::structure}};
            play(base, true, "a structure on another planet stops nobody");
            // The structure falls while the hero is on its way: what stands on arrival counts.
            for (const bool destroyed : {false, true}) {
                const auto config = seat(prevented_setup(Domain::ground)); auto session = take(gc::GalacticSession::create(config));
                session.set_ability_consumption_handler([](const gc::HeroDefeat&) { return eawr::core::Result<void>::success(); });
                submit(session, move(config)); (void)take(session.step(pool));
                if (destroyed) take(session.sabotage_script_structure(enemy_planet, 9001));
                finish(session, pool);
                const auto row = economy_row(session, enemy_planet);
                expect(row && row->siphon.active == destroyed, "a destroyed structure no longer stops the hero");
                states.push_back(take(session.step(pool)).state_hash.get());
            }
        }
        if (baseline.empty()) baseline = states;
        expect(states == baseline, "siphon prevention is identical on 1/2/4/8 workers");
    }
}
// #13528 (WGCH-39): the planet captures a siphon bearer by the generic mark alone, not by the lack of a name.
void siphon_capture_marks() {
    std::vector<std::string> baseline;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter pool(workers); std::vector<std::string> states;
        for (const auto flag : {std::optional<bool>{}, std::optional<bool>{false}, std::optional<bool>{true}})
            for (const bool named : {false, true}) for (const bool generic : {false, true}) {
                const std::string who = std::string(named ? generic ? " (both marks" : " (named only" : generic ? " (generic only" : " (neither mark")
                    + (flag ? *flag ? ", flag set)" : ", flag unset)" : ", flag absent)");
                auto config = siphon_setup(false);
                config.ability_host->profiles[0].named = named;
                if (generic) config.ability_host->generic_hero_types = {1000};
                config.ability_host->theft_planets.push_back({enemy_planet, ability_fixture::whole(1), ability_fixture::whole(1), {}, flag});
                auto game = take(Game::create(config)); submit(game, move(config)); (void)take(game.step(pool)); finish(game, pool);
                const bool captured = generic && flag.value_or(false);
                const auto& results = game.galaxy().ability_state()->results;
                expect(results.size() == 1 && results[0].outcome == (captured ? gc::AbilityOutcome::refused : gc::AbilityOutcome::purchased)
                    && !alive(game.galaxy(), first), "the bearer is captured or acts" + who);
                expect(economy_row(game.galaxy(), enemy_planet)->siphon.active == !captured, "a captured bearer installs no siphon" + who);
                states.push_back(game.state_sha256());
            }
        if (baseline.empty()) baseline = states;
        expect(states == baseline, "captured or not, equal on 1/2/4/8 workers");
    }
}
// WGUI-187-S8 (legacy #9823): the siphon's advisor lines. A begun siphon tells the acting owner, in the colour of the planet's
// owner; a generic hero the planet captures tells its owner it failed and the planet's allegiance player it was prevented.
void siphon_advisor(const eawr::sim::PartitionExecutor& pool) {
    using Advisor = gc::GalacticFeedbackNotice::Advisor;
    for (const bool captured : {false, true}) {
        auto config = siphon_setup(false);
        if (captured) {
            config.ability_host->profiles[0].named = false; config.ability_host->generic_hero_types = {1000};
            config.ability_host->theft_planets.push_back({enemy_planet, ability_fixture::whole(1), ability_fixture::whole(1), {}, true});
        }
        ability_fixture::add_observer(config, 2, {1000, 2000}); config.observer->human_observers = {1, 2}; config.observer->solo_reference_human = 0;
        auto game = take(Game::create(config));
        std::vector<gc::GalacticFeedbackNotice> notices;
        game.set_feedback_notice_handler([&](const auto& notice) {
            if (notice.kind == gc::GalacticFeedbackNotice::Kind::advisor_line) notices.push_back(notice);
        });
        submit(game, move(config)); (void)take(game.step(pool)); finish(game, pool);
        if (!captured) {
            expect(notices.size() == 1 && notices[0].advisor == Advisor::siphon_begin && notices[0].player == 2
                && notices[0].planet == enemy_planet && notices[0].colour_player == 1 && notices[0].ability == gc::AbilityKind::credit_siphon,
                "a begun siphon tells the acting owner, in the colour of the planet's owner");
        } else {
            expect(notices.size() == 2 && notices[0].advisor == Advisor::vigilance_failure && notices[0].player == 2
                && notices[0].colour_player == 2 && notices[1].advisor == Advisor::vigilance_prevented && notices[1].player == 1
                && notices[1].colour_player == 1 && notices[1].planet == enemy_planet, "a captured generic siphon bearer: failed to its owner, prevented to the planet's allegiance player");
        }
    }
}
// WGCH-207 (#13120): a begun siphon publishes the bearer's activation once for every human player, whoever acts, and the text line
// only for a human acting owner. The bearer is player 2's; with humans {1, 3} player 2 is a computer player. A refusal, a capture
// and the later income and end publish nothing.
void siphon_activation(const eawr::sim::PartitionExecutor& pool) {
    using Notice = gc::GalacticFeedbackNotice;
    enum class Case { begun, captured, refused };
    for (const auto which : {Case::begun, Case::captured, Case::refused})
        for (const std::vector<gc::PlayerId>& humans : {std::vector<gc::PlayerId>{1, 2, 3}, std::vector<gc::PlayerId>{1, 3}}) {
            auto config = siphon_setup(false);
            config.rules.fiscal_cycle_frames = 50; config.ability_host->profiles[0].siphon->cycles = 1;
            if (which == Case::captured) {
                config.ability_host->profiles[0].named = false; config.ability_host->generic_hero_types = {1000};
                config.ability_host->theft_planets.push_back({enemy_planet, ability_fixture::whole(1), ability_fixture::whole(1), {}, true});
            }
            if (which == Case::refused) config.economy_corruption->planets[0].siphon = {true, 1, fraction(1, 2), 1000000};
            auto& observer = ability_fixture::add_observer(config, 2, {1000, 2000});
            observer.human_observers = humans; observer.solo_reference_human = 0;
            for (auto& player : observer.players) player.ai = std::find(humans.begin(), humans.end(), player.player) == humans.end();
            const auto type = config.ability_host->profiles[0].type;
            auto game = take(Game::create(config));
            std::vector<gc::PlayerId> heard; unsigned lines{};
            game.set_feedback_notice_handler([&](const auto& notice) {
                if (notice.kind == Notice::Kind::advisor_line && notice.advisor == Notice::Advisor::siphon_begin) {
                    ++lines; expect(notice.player == 2, "only the acting owner gets the text line");
                }
                if (notice.kind != Notice::Kind::ability_effect) return;
                expect(notice.ability == gc::AbilityKind::credit_siphon && notice.planet == enemy_planet && notice.actor_type == type
                    && notice.acting_player == 2, "the activation names the consumed bearer's type and owner and the planet");
                heard.push_back(notice.player);
            });
            submit(game, move(config)); (void)take(game.step(pool)); finish(game, pool);
            const bool begun = which == Case::begun, human = humans.size() == 3;
            const auto row = economy_row(game.galaxy(), enemy_planet);
            expect(row && row->siphon.active == (which != Case::captured), "the fixture reaches the intended outcome");
            expect(heard == (begun ? humans : std::vector<gc::PlayerId>{}), begun
                ? "every human player is asked for the activation exactly once" : "a refused or captured siphon plays nothing");
            expect(lines == (begun && human ? 1U : 0U), "a text line only for a human player's begun siphon");
            if (!begun) continue;
            const auto before = heard.size(); // the siphon lasts one short fiscal cycle; a collection after its end removes it
            for (unsigned tick = 0; tick < 200 && economy_row(game.galaxy(), enemy_planet)->siphon.active; ++tick) (void)take(game.step(pool));
            expect(!economy_row(game.galaxy(), enemy_planet)->siphon.active && heard.size() == before, "income and the end of a siphon play nothing");
        }
}
// Counts every command refusal the seat is told about while the fleet is still travelling and on its arrival step.
template <class Session> unsigned refusals_until_arrival(Session& game, const eawr::sim::PartitionExecutor& pool) {
    unsigned count{};
    const auto tally = [&] {
        for (const auto& event : world(game).snapshot()->events()) if (event.kind == gc::GalacticEventKind::command_rejected) ++count;
    };
    tally();
    for (unsigned tick = 0; tick < 100; ++tick) {
        const auto rows = world(game).snapshot()->fleets();
        if (std::none_of(rows.begin(), rows.end(), [](const auto& row) { return row.motion.transit.has_value(); })) return count;
        (void)take(game.step(pool)); tally();
    }
    expect(false, "travel terminates within fixture bound");
    return count;
}
// #8102: a hero that authors a corruption removal next to its siphon (both ground-activated, removal listed first) is refused
// by the removal on an uncorrupted enemy planet before the siphon goes through. The seat must not be told about that
// sibling refusal when the drop worked; a drop where nothing goes through still says so.
void siphon_sibling_refusal(const eawr::sim::PartitionExecutor& pool) {
    const auto with_removal = [](gc::GalacticSetup config) {
        auto& profile = config.ability_host->profiles[0];
        gc::RemovalAbilityProfile removal; removal.name = "MOD_REMOVAL"; removal.text_identity = "TEXT_MOD_REMOVAL"; removal.hero = true;
        profile.removal = removal;
        profile.ground_activated = {gc::AbilityKind::remove_corruption, gc::AbilityKind::credit_siphon};
        config.ability_host->activated_removal_abilities = {"MOD_REMOVAL"};
        return config;
    };
    for (const bool sibling : {false, true}) {
        auto config = sibling ? with_removal(siphon_setup(false)) : siphon_setup(false);
        if (!sibling) config.ability_host->profiles[0].named = false; // the vanilla smuggler company: a generic, siphon only
        auto game = take(Game::create(config)); submit(game, move(config)); (void)take(game.step(pool));
        const auto refusals = refusals_until_arrival(game, pool);
        const auto row = economy_row(game.galaxy(), enemy_planet);
        expect(row && row->siphon.active && row->siphon.recipient == 2 && !alive(game.galaxy(), first),
            sibling ? "a hero with a sibling removal still deploys its siphon" : "the vanilla siphon company deploys and is consumed");
        expect(refusals == 0, sibling ? "no refusal reaches the seat once the siphon went through (hero with a sibling removal)"
            : "the vanilla siphon company is never refused");
    }
    auto taken = with_removal(siphon_setup(false));
    taken.economy_corruption->planets[0].siphon = {true, 1, fraction(1, 2), 1000000};
    auto refused = take(Game::create(taken)); submit(refused, move(taken)); (void)take(refused.step(pool));
    expect(refusals_until_arrival(refused, pool) > 0 && alive(refused.galaxy(), first),
        "a drop where no ability goes through is still refused to the seat");
}
// #8102 / WGCH-70/40: the consumed bearer is scheduled with the siphon's own authored absence; an unauthored (or nonpositive)
// pair selects the default hero absence. The return is forced (WGCH-210): the second bearer in the carrier stays alive and
// does not block it.
void siphon_authored_respawn(const eawr::sim::PartitionExecutor& pool) {
    struct Case { Fx low, high; };
    const auto frames = [](Fx seconds) { return static_cast<std::uint64_t>(seconds.trunc_to_integer()) * 30U; };
    const auto whole = [](std::int64_t seconds) { return ability_fixture::whole(seconds); };
    // The last pair draws a time that is zero or less but for one draw in a hundred thousand.
    for (const auto& c : {Case{whole(300), whole(300)}, Case{}, Case{whole(0), whole(300)}, Case{whole(100), whole(200)}, Case{whole(-5), whole(-1)},
        Case{whole(-100000), whole(1)}}) {
        auto config = siphon_setup(false);
        auto& ability = *config.ability_host->profiles[0].siphon; ability.respawn_minimum = c.low; ability.respawn_maximum = c.high;
        auto game = take(Game::create(config)); submit(game, move(config)); (void)take(game.step(pool)); finish(game, pool);
        const auto& heroes = game.return_state().heroes;
        expect(heroes.size() == 1 && heroes[0].defeated == first && !alive(game.galaxy(), first) && alive(game.galaxy(), second),
            "a consumed siphon bearer is scheduled to return although its companion lives on");
        if (heroes.size() != 1) continue;
        const auto delay = heroes[0].deadline - heroes[0].start_frame;
        expect(game.galaxy().snapshot()->economy_corruption()->random_draws == (c.low != c.high && c.high.raw() > 0 ? 2U : 1U),
            "the percentage takes a draw, and a wider pair with a maximum above zero a second one");
        if (c.high.raw() <= 0 || c.low.raw() < 0) expect(delay == frames(ability_fixture::whole(360)), "an unauthored absence, or one of zero or less, selects the default hero absence");
        else if (c.low == c.high) expect(delay == frames(c.low), "an authored fixed absence schedules the return after exactly that time");
        else expect(delay >= frames(c.low) && delay <= frames(c.high), "an authored range samples the absence inside it");
    }
    // Leave and return: a short authored absence ends, the creation seam is asked for the hero, and the record is gone.
    auto config = siphon_setup(false);
    auto& ability = *config.ability_host->profiles[0].siphon; ability.respawn_minimum = ability.respawn_maximum = ability_fixture::whole(1);
    auto game = take(Game::create(config));
    unsigned placed = 0; eawr::sim::EntityId placed_hero{};
    game.set_hero_placement([&](const auto& record, auto) { ++placed; placed_hero = record.defeated; return eawr::core::Result<bool>::success(true); });
    submit(game, move(config)); (void)take(game.step(pool)); finish(game, pool);
    expect(game.return_state().heroes.size() == 1 && placed == 0, "the consumed bearer waits out its absence");
    for (unsigned tick = 0; tick < 200 && !game.return_state().heroes.empty(); ++tick) (void)take(game.step(pool));
    expect(placed == 1 && placed_hero == first && game.return_state().heroes.empty(), "the bearer is returned when its absence ends");
    // The wider pair draws a second synchronized value: identical on 1/2/4/8 workers, for a human and a computer player.
    for (const bool human : {true, false}) for (const auto& c : {Case{whole(100), whole(200)}, Case{whole(0), whole(300)}}) {
        std::vector<std::pair<std::uint64_t, std::string>> seen;
        for (const unsigned workers : {1U, 2U, 4U, 8U}) {
            eawr::platform::ThreadWorkerAdapter threads(workers);
            auto wide = siphon_setup(false); wide.economy_corruption->players[1].human = human;
            auto& range = *wide.ability_host->profiles[0].siphon; range.respawn_minimum = c.low; range.respawn_maximum = c.high;
            auto again = take(Game::create(wide)); submit(again, move(wide)); (void)take(again.step(threads)); finish(again, threads);
            const auto& heroes = again.return_state().heroes;
            expect(heroes.size() == 1 && heroes[0].deadline - heroes[0].start_frame <= frames(c.high)
                && heroes[0].deadline - heroes[0].start_frame >= frames(c.low), "a sampled absence lies inside its pair for every player");
            seen.emplace_back(heroes.empty() ? 0 : heroes[0].deadline, again.state_sha256());
        }
        expect(std::all_of(seen.begin(), seen.end(), [&](const auto& value) { return value == seen.front(); }),
            "a sampled absence is identical on 1/2/4/8 workers");
    }
}
void siphon_workers_and_validation() {
    const auto low = fraction(1, 4), high = fraction(3, 4);
    const auto config = siphon_setup(false, low, high);
    std::vector<std::string> states;
    for (const unsigned workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter pool(workers);
        auto game = take(Game::create(config)); submit(game, move(config));
        (void)take(game.step(pool)); finish(game, pool);
        states.push_back(take(game.step(pool)).state_hash.get());
    }
    expect(std::all_of(states.begin(), states.end(), [&](const auto& state) { return state == states.front(); }),
        "siphon arrival state is identical on 1/2/4/8 workers");
    expect(!Game::create(siphon_setup(false, high, low)), "an inverted siphon percentage range is refused at setup");
    expect(bool(Game::create(siphon_setup(false, ability_fixture::whole(5), ability_fixture::whole(20)))),
        "a siphon percentage above 1 is accepted at setup, as the original loads it (WGEP-115)");
    auto unnamed = siphon_setup(false); unnamed.ability_host->profiles[0].siphon->name.clear();
    expect(!Game::create(unnamed), "an unnamed siphon ability is refused at setup");
}
void codecs() {
    const auto config = setup();
    for (const gc::CommandPayload& payload : {gc::CommandPayload{move(config)}, gc::CommandPayload{gc::LaunchFleet{{transport}, {2, 1}, {}, transport}}}) {
        const auto bytes = gc::encode_payload(payload);
        expect(gc::decode_payload(gc::layer_of(payload), gc::opcode_of(payload), bytes) == payload, "destination command fields round trip");
        auto truncated = bytes; truncated.pop_back();
        expect(!gc::decode_payload(gc::layer_of(payload), gc::opcode_of(payload), truncated), "truncated destination identity refuses");
    }
}
}
int case_galactic_ability_travel_tests() {
    try {
        ability_fixture::arm_watchdog(); codecs();
        eawr::platform::ThreadWorkerAdapter pool(1);
        final_and_save(pool); clear_and_stale(pool); paths_launch_merge(pool); destruction_uses_qualified_bearer(pool);
        consumed_spy_arrival();
        siphon_viewer_admission(pool); siphon_arrival(pool); siphon_percentage_out_of_range(); siphon_neutralized(pool); siphon_replaced(pool); siphon_history(pool); siphon_landing_story(); siphon_advisor(pool); siphon_activation(pool); siphon_refusals(pool); siphon_generic_capture(pool); siphon_capture_marks(); siphon_prevention();
        siphon_sibling_refusal(pool); siphon_authored_respawn(pool);
        siphon_workers_and_validation();
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    return galactic_test::failures ? 1 : 0;
}
