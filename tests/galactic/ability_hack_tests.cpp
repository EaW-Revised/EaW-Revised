#include "ability_ruins_support.hpp"
#include "eawr/campaign/galactic_story_scripts.hpp"
#include "eawr/campaign/galactic_world_immediate_host.hpp"
#include "eawr/campaign/story_rewards_live.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/sim/galactic/observer.hpp"

// WGCH-57/66/109..112/139/148/176..181: live superweapon hacking on the ability host.
namespace {
using namespace ability_fixture;
constexpr gc::TypeId weapon_type = 4000;
eawr::sim::EntityId actor(const gc::GalacticSetup& s) { return s.fleets[1].members[0].id; }
eawr::sim::EntityId weapon(const gc::GalacticSetup& s) { return s.fleets[0].members[0].id; }
void order(eawr::campaign::GameSession& game, std::uint64_t sequence, gc::CommandPayload payload) {
    take(game.submit({{game.completed_tick(), {2}, sequence}, std::move(payload)}));
}
// The hacker is player 2's fleet member in orbit at planet 0; the matching weapon belongs to player 1's fleet.
gc::GalacticSetup hack_setup(bool human = true) {
    auto s = ruins_setup(false); auto& host = *s.ability_host; const auto planet = s.planets[0].id;
    s.fleets[0].orbit = planet; s.fleets[0].members[0].type = weapon_type;
    for (auto& row : s.census->objects) if (row.id == weapon(s)) row.original_type = row.current_type = weapon_type;
    register_type(s, weapon_type);
    host.profiles[0].hack = gc::HackAbilityProfile{"HACK", true};
    host.activated_hack_abilities = {"HACK"}; host.hack_required_type = weapon_type; host.hack_cost = f(300);
    s.economy_corruption->players[1].human = human;
    return s;
}
gc::PreparedAbility prepare(eawr::campaign::GameSession& game, const gc::GalacticSetup& config,
    const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    order(game, 1, gc::PrepareGalacticAbility{actor(config), config.planets[0].id, gc::AbilityKind::superweapon_hack});
    hashes.push_back(take(game.step(pool)).state_hash.get());
    const auto& menus = game.galaxy().ability_state()->preparations;
    expect(menus.size() == 1 && menus[0].kind == gc::AbilityKind::superweapon_hack && menus[0].offers.size() == 1
        && menus[0].offers[0].price == f(300), "hack preparation retains the authored price as one prepared choice");
    return gc::prepared_ability(menus[0], 0);
}
bool locked(const gc::GalacticSession& world, gc::PlayerId player, gc::TypeId type) {
    for (const auto& row : world.snapshot()->production()->players) if (row.player == player)
        return std::binary_search(row.locked.begin(), row.locked.end(), type);
    return false;
}
void paid(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    auto config = hack_setup(); config.control->planets[0].ground_layout = {{ground_structure, 7}};
    auto game = take(eawr::campaign::GameSession::create(config));
    const auto prepared = prepare(game, config, pool, hashes);
    const auto* menu = game.galaxy().snapshot()->hero_action_menus();
    expect(menu && menu->hack && menu->hack->live_prepared == prepared && menu->hack->prepared.prepared_price == f(300)
        && menu->hack->weapon == weapon(config) && menu->hack->affordable, "observer menu carries the exact live capability and the display-only weapon");
    expect(gc::decode_payload(gc::CommandLayer::galactic, gc::galactic_opcodes::special_execute,
        gc::encode_payload(gc::ExecutePreparedAbility{prepared})) == gc::CommandPayload{gc::ExecutePreparedAbility{prepared}},
        "hack prepared payload round trips");
    auto forged = prepared; forged.price = f(1);
    order(game, 2, gc::ExecutePreparedAbility{forged}); hashes.push_back(take(game.step(pool)).state_hash.get());
    expect(game.galaxy().snapshot()->control()->planets[0].ground_layout == std::vector<gc::GroundLayoutEntry>{{ground_structure, 7}},
        "a forged hack leaves the existing layout intact");
    expect(game.galaxy().snapshot()->player_economy()->players[1].credits == f(1000) && !locked(game.galaxy(), 1, weapon_type),
        "a forged price refuses before any debit or lock");
    order(game, 3, gc::ExecutePreparedAbility{prepared}); hashes.push_back(take(game.step(pool)).state_hash.get());
    const auto& world = game.galaxy(); const auto snapshot = world.snapshot();
    expect(snapshot->player_economy()->players[1].credits == f(700), "the human route pays the prepared price from the current actor owner");
    expect(locked(world, 1, weapon_type) && !locked(world, 2, weapon_type), "the matched weapon's current type is locked for its current owner");
    expect(!present(world, actor(config)) && !present(world, weapon(config)), "hacker and every orbital fleet member leave through canonical loss");
    expect(snapshot->fleets().empty() || std::none_of(snapshot->fleets().begin(), snapshot->fleets().end(),
        [&](const auto& fleet) { return fleet.orbit == config.planets[0].id; }), "no orbital fleet remains at the planet");
    expect(snapshot->control()->planets[0].ground_layout.empty(), "successful hack clears the layout");
    expect(snapshot->control()->planets[0].destroyed && snapshot->control()->planets[0].starbase.level == 0
        && snapshot->control()->planets[0].landed.empty(), "shared ruins, starbase clear and surface cleanup apply");
    expect(snapshot->control()->state[0].current_player == neutral_player
        && snapshot->control()->state[0].target_player == neutral_player
        && snapshot->planets()[0].owner == neutral_player, "the named Neutral player is forced as the planet owner");
    const auto& heroes = game.return_state().heroes;
    expect(heroes.size() == 1 && heroes[0].defeated == hero, "the hacker schedules no return; only the ruined landed named hero requests one");
    expect(world.ability_state()->results.at(0).outcome == gc::AbilityOutcome::purchased && world.ability_state()->results.at(0).kind == gc::AbilityKind::superweapon_hack,
        "typed purchased result");
    const auto ids = cp::game_identities(config); const auto saved = take(cp::save_game_checkpoint(game, ids));
    auto fresh = take(cp::load_game_checkpoint(saved, ids, {}, pool));
    expect(take(cp::save_game_checkpoint(fresh.session, ids)) == saved, "fresh reconstruction retains the lock, ruins and ownership once");
    for (int i = 0; i < 40; ++i) {
        hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(take(fresh.session.step(pool)).state_hash.get() == hashes.back(), "saved hack continuation equals the uninterrupted state");
    }
}
// WGP-204: a carried-out hack voices the hacker's faction's Hack_Success cue to whichever human listens, hacker (2) or victim (1).
void voiced(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    for (const gc::PlayerId local : {2U, 1U}) {
        auto config = hack_setup(); config.control->planets[0].ground_layout = {{ground_structure, 7}};
        if (config.observer) { config.observer->human_observers = {local}; config.observer->solo_reference_human = local; }
        else ability_fixture::add_observer(config, local, {1000});
        auto game = take(eawr::campaign::GameSession::create(config));
        std::vector<gc::GalacticFeedbackNotice> notices;
        game.set_feedback_notice_handler([&](const auto& notice) { notices.push_back(notice); });
        const auto prepared = prepare(game, config, pool, hashes);
        order(game, 2, gc::ExecutePreparedAbility{prepared}); hashes.push_back(take(game.step(pool)).state_hash.get());
        const auto heard = std::count_if(notices.begin(), notices.end(), [&](const auto& n) {
            return n.kind == gc::GalacticFeedbackNotice::Kind::hack_success && n.player == local && n.acting_player == 2; });
        expect(game.galaxy().ability_state()->results.at(0).outcome == gc::AbilityOutcome::purchased, "the hack was carried out");
        expect(heard == 1, "a carried-out hack voices the hacker's cue once to the hacker's owner and to the weapon's owner");
        // WGP-50 (legacy #3888): the effect of a human player's hack is not kept to the hacker's owner.
        expect(std::count_if(notices.begin(), notices.end(), [&](const auto& n) {
            return n.kind == gc::GalacticFeedbackNotice::Kind::ability_effect && n.ability == gc::AbilityKind::superweapon_hack
                && n.player == local && n.planet == config.planets[0].id; }) == 1, "a carried-out hack asks every human's map for its effect once");
    }
}
void battle_loss_layout_projection() {
    auto config = hack_setup(); config.control->planets[0].ground_layout = {{ground_structure, 7}};
    config.observer->human_observers = {1}; config.observer->solo_reference_human = 1;
    for (auto& record : config.observer->records) if (record.player == 1 && record.planet == config.planets[0].id)
        record.mask |= gc::bit(gc::Intelligence::ground_contents);
    auto world = take(gc::GalacticSession::create(config));
    const auto before = world.snapshot();
    const auto has_marker = [](const auto& snapshot) {
        return std::any_of(snapshot->observations().begin(), snapshot->observations().end(), [](const auto& row) {
            return row.player == 1 && !row.ground_layout.empty();
        });
    };
    expect(has_marker(before), "owner sees the ground marker before a battle loss");
    take(world.apply_battle_losses(std::array{ground_structure}));
    expect(!has_marker(world.snapshot()) && has_marker(before), "battle loss refreshes projection while preserving the old snapshot");
}
void refusals(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    {   // WGCH-112: unaffordable current funds fail before any debit or mutation.
        auto config = hack_setup(); config.player_economy->players[1].credits = f(299);
        auto game = take(eawr::campaign::GameSession::create(config)); const auto prepared = prepare(game, config, pool, hashes);
        expect(!game.galaxy().snapshot()->hero_action_menus()->hack->affordable, "menu affordability compares current local credits");
        order(game, 2, gc::ExecutePreparedAbility{prepared}); hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(game.galaxy().snapshot()->player_economy()->players[1].credits == f(299) && present(game.galaxy(), actor(config))
            && !locked(game.galaxy(), 1, weapon_type) && !game.galaxy().snapshot()->control()->planets[0].destroyed,
            "insufficient funds refuse with no debit, lock, removal or ruins");
    }
    {   // The weapon is re-resolved: removing it between prepare and execute refuses before payment.
        const auto config = hack_setup(); auto world = take(gc::GalacticSession::create(config)); std::vector<gc::HeroReturnRecord> returns;
        world.set_ability_consumption_handler([&](const gc::HeroDefeat& defeat) {
            auto scheduled = gc::schedule_hero_return(returns, defeat, world.clock().galactic_frame, world.snapshot()->planets());
            if (!scheduled) return eawr::core::Result<void>::failure(scheduled.error());
            std::vector<eawr::sim::EntityId> removed = scheduled.value().destroyed_companions;
            removed.insert(removed.end(), defeat.removed_objects.begin(), defeat.removed_objects.end());
            removed.push_back(defeat.id); std::sort(removed.begin(), removed.end());
            removed.erase(std::unique(removed.begin(), removed.end()), removed.end());
            return world.apply_battle_losses(removed);
        });
        take(world.submit({{0, {2}, 1}, gc::PrepareGalacticAbility{actor(config), config.planets[0].id, gc::AbilityKind::superweapon_hack}}));
        hashes.push_back(take(world.step(pool)).state_hash.get());
        const auto prepared = gc::prepared_ability(world.ability_state()->preparations.at(0), 0);
        const eawr::sim::EntityId gone = weapon(config);
        take(world.apply_battle_losses(std::span<const eawr::sim::EntityId>(&gone, 1)));
        take(world.submit({{world.completed_tick(), {2}, 2}, gc::ExecutePreparedAbility{prepared}}));
        hashes.push_back(take(world.step(pool)).state_hash.get());
        expect(world.snapshot()->player_economy()->players[1].credits == f(1000) && present(world, actor(config)) && returns.empty(),
            "a missing weapon refuses before payment, removal or ruins");
    }
    {   // No exact current-type match at preparation opens no hack menu (WGCH-139).
        auto config = hack_setup(); config.ability_host->hack_required_type = 4999;
        auto game = take(eawr::campaign::GameSession::create(config));
        order(game, 1, gc::PrepareGalacticAbility{actor(config), config.planets[0].id, gc::AbilityKind::superweapon_hack});
        hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(game.galaxy().ability_state()->preparations.empty() && !game.galaxy().snapshot()->hero_action_menus(),
            "an unmatched required type opens no menu and records no preparation");
    }
}
// The one human seat of a scene; every other seat is an AI.
void seat_one_human(gc::GalacticSetup& config, const gc::PlayerId player) {
    for (auto& seat : config.seats) {
        const bool human = seat.player == player;
        seat.kind = human ? gc::SeatKind::human : gc::SeatKind::ai;
        seat.human_side_id = human ? gc::HumanSideId{1} : gc::HumanSideId{};
    }
    // WGEP-28/50: the production and corruption rows carry the same human fact as the seats.
    for (auto& row : config.production->players) {
        row.human = row.player == player; row.uses_population_cap = true; row.pay_as_you_go = true;
    }
    for (auto& row : config.economy_corruption->players) row.human = row.player == player;
    if (config.observer) { config.observer->human_observers = {player}; config.observer->solo_reference_human = player; }
}
// The hero return handler of a world: with it (and the ability host) an owner change destroys forces.
auto losses(gc::GalacticSession& target, std::vector<gc::HeroReturnRecord>& records) {
    return [&target, &records](const gc::HeroDefeat& defeat) {
        auto scheduled = gc::schedule_hero_return(records, defeat, target.clock().galactic_frame, target.snapshot()->planets());
        if (!scheduled) return eawr::core::Result<void>::failure(scheduled.error());
        std::vector<eawr::sim::EntityId> removed = scheduled.value().destroyed_companions;
        removed.insert(removed.end(), defeat.removed_objects.begin(), defeat.removed_objects.end());
        removed.push_back(defeat.id); std::sort(removed.begin(), removed.end());
        removed.erase(std::unique(removed.begin(), removed.end()), removed.end());
        return target.apply_battle_losses(removed);
    };
}
// WST-42: a forced faction change. An AI previous owner's planet keeps only the new owner's forces: every other fleet and
// landed transport is destroyed, third parties included, and a named hero among them is scheduled to return. A human previous
// owner only sends its own forces away. `scripted` takes the story script's path: a staged batch (GA-25) that reads the
// destroyed forces as gone at once, then its ordered commit, which the journal alone must reproduce.
void faction_change(std::vector<std::string>& hashes) {
    for (const int scene : {0, 1, 2}) for (const bool scripted : {false, true}) {
        auto config = hack_setup();
        const auto planet = config.planets[0].id;
        const gc::PlayerId previous = config.planets[0].owner, other = previous == 1 ? 2 : 1;
        seat_one_human(config, scene == 2 ? previous : other);
        const gc::PlayerId taker = scene == 0 ? other : neutral_player;
        auto world = take(gc::GalacticSession::create(config)); std::vector<gc::HeroReturnRecord> returns;
        world.set_ability_consumption_handler(losses(world, returns));
        std::map<eawr::sim::EntityId, gc::PlayerId> orbiting;
        for (const auto& fleet : world.snapshot()->fleets()) if (fleet.orbit == planet)
            for (const auto& member : fleet.members) orbiting[member.id] = fleet.owner;
        if (scripted) {
            auto batch = take(world.begin_native_actions(32));
            expect(static_cast<bool>(batch.stage_script_planet_owner(planet, taker, gc::NativeEffectKind::story_reward,
                eawr::campaign::story_planet_site_journal(taker, planet),
                eawr::campaign::story_planet_departure_journal(previous, planet))), "the script change is staged");
            eawr::sim::EntityId destroyed{};
            for (const auto& [id, owner] : orbiting) {
                const bool gone = scene != 2 && owner != taker;
                expect(batch.script_removed(id) == gone, "the step reads a destroyed ship as gone, and no other");
                if (gone) destroyed = id;
            }
            // A script that removes a unit the change destroyed adds nothing a replay would refuse.
            if (destroyed) expect(static_cast<bool>(batch.stage_script_removal(destroyed)) && batch.script_journal_entries() == 2,
                "a later Despawn of a destroyed ship is silent");
            expect(static_cast<bool>(world.commit_native_actions(batch, false, true)), "the batch publishes");
            auto replay = take(gc::GalacticSession::from_replay(world.record()));
            std::vector<gc::HeroReturnRecord> replayed_returns;
            replay.set_ability_consumption_handler(losses(replay, replayed_returns));
            replay.set_native_effect_replayer(gc::NativeEffectKind::story_reward,
                [](gc::GalacticSession& target, const gc::NativeEffect& effect, const eawr::sim::PartitionExecutor&) {
                    std::uint32_t owner = 0; std::uint64_t at = 0;
                    for (unsigned i = 0; i < 4; ++i) owner |= std::uint32_t{effect.payload.at(1 + i)} << (8 * i);
                    for (unsigned i = 0; i < 8; ++i) at |= std::uint64_t{effect.payload.at(5 + i)} << (8 * i);
                    auto changed = effect.payload.at(0) == eawr::campaign::story_planet_site_journal(1, 1).at(0)
                        ? target.set_planet_site_owner(at, static_cast<gc::PlayerId>(owner))
                        : target.send_planet_forces_away(at, static_cast<gc::PlayerId>(owner));
                    return changed ? eawr::core::Result<void>::success() : eawr::core::Result<void>::failure(changed.error());
                });
            eawr::platform::ThreadWorkerAdapter replayer(1);
            expect(static_cast<bool>(replay.replay_native_barrier(replayer))
                && replay.canonical_state_bytes() == world.canonical_state_bytes() && replayed_returns.size() == returns.size(),
                "scene " + std::to_string(scene) + ": the journal replays the script's change to the same world");
        } else {
            const auto changed = take(world.set_planet_faction(planet, taker));
            expect(static_cast<bool>(changed), "the planet change is accepted");
        }
        expect(world.snapshot()->planets()[0].owner == taker, "the planet goes to the new faction");
        for (const auto& [id, owner] : orbiting) {
            const bool kept = scene == 2 ? true : owner == taker;
            expect(present(world, id) == kept, "scene " + std::to_string(scene) + ": only the new faction's orbiting ships stay alive");
        }
        const auto landed = world.snapshot()->control()->planets[0].landed;
        // The fixture's transport and hero belong to player 2.
        const bool transport_kept = scene == 2 ? previous != 2 : taker == 2;
        if (scene != 2 || previous != 2) {
            expect(present(world, transport) == transport_kept, "the landed transport follows the same rule");
            expect(returns.empty() == transport_kept, "a destroyed named hero is scheduled to return");
        }
        hashes.push_back(world.state_sha256());
    }
}
// #10974, WST-42/GA-25: in one script batch, Find_All_Objects_Of_Type and Find_First_Object no longer return what a staged
// planet owner change destroyed: the world's fleets and landed forces, and those the same batch created. Both are asked before
// the change too, so an index kept from then would show. The answers after the change are those of the published world.
void owner_change_queries(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    namespace foc = eawr::script::foc;
    using Placement = gc::GalacticSession::NativeForcePlacement;
    using Ids = std::vector<eawr::sim::EntityId>;
    constexpr gc::TypeId fleet_type = 5000;
    const auto handle = [](std::uint32_t kind, std::uint64_t id) { return auth::Value{auth::Handle{kind, id}}; };
    const auto type = [&](gc::TypeId id) { return handle(foc::handle_type, id); };
    const auto side = [&](gc::PlayerId id) { return handle(foc::handle_player, id); };
    for (const gc::PlayerId taker : {gc::PlayerId{2}, neutral_player}) for (const bool spawns : {false, true}) {
        const std::string scene = "taker " + std::to_string(taker) + (spawns ? ", after spawns: " : ", no spawns: ");
        auto config = hack_setup();
        const auto planet = config.planets[0].id;
        const auto previous = config.planets[0].owner;
        expect(previous == 1, "the planet's previous owner is the AI seat");
        seat_one_human(config, 2);
        register_type(config, fleet_type);
        add_nested_creation(config, {1000, transport_type, weapon_type, fleet_type});
        config.production->nested_creation->fleet_type = fleet_type;
        const auto old_ship = weapon(config), new_ship = actor(config);
        auto world = take(gc::GalacticSession::create(config)); std::vector<gc::HeroReturnRecord> returns;
        world.set_ability_consumption_handler(losses(world, returns));
        const auto catalog = std::make_shared<const campaign::GalacticObjectQueryCatalog>(take(campaign::make_galactic_object_query_catalog(
            eawr::units::UnitTables{}, std::vector<std::pair<std::string, gc::TypeId>>{
                {"Ship", 1000}, {"Transport", transport_type}, {"Weapon", weapon_type}, {"Fleet", fleet_type}})));
        campaign::GalacticWorldImmediateRules rules;
        // A transport lands with one passenger; any other type arrives as the one ship of a new fleet in orbit.
        rules.placement = [planet](const auto& request, const auto& view, auto first) {
            Placement made; made.next_id = first + 2; made.special_control = view.presence.special_control;
            const auto row = [&](eawr::sim::EntityId id, gc::TypeId of, eawr::sim::EntityId container) {
                made.originals.push_back(census_actor(id, of, request.player, planet, container));
            };
            if (request.type == transport_type) {
                row(first, transport_type, planet); made.originals.back().combat_role = gc::ActorCombatRole::transport;
                row(first + 1, 1000, first);
                made.landed = {{first, transport_type, request.player}}; made.contents = {{first, {{first + 1, 1000}}}};
            } else {
                row(first, fleet_type, planet); made.originals.back().combat_role = gc::ActorCombatRole::fleet;
                row(first + 1, request.type, first);
                gc::Fleet fleet; fleet.id = first; fleet.owner = request.player; fleet.orbit = planet;
                fleet.members = {{first + 1, request.type}}; made.fleets = {fleet};
            }
            return eawr::core::Result<Placement>::success(std::move(made));
        };
        campaign::add_galactic_object_world_rules(rules, catalog, pool);
        campaign::add_galactic_owner_rule(rules);
        auto host = campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
        const auto find_all = [&](const auto& batch, const auth::Value& filter) {
            Ids found;
            const auto answer = take(batch->query("galactic.object_find_all", {filter}));
            for (const auto& row : std::get<std::vector<auth::Value>>(answer.front().data))
                found.push_back(std::get<auth::Handle>(row.data).id);
            std::sort(found.begin(), found.end());
            return found;
        };
        const auto find_first = [&](const auto& batch, gc::TypeId of) {
            const auto found = take(batch->query("galactic.first_object_of_type", {type(of)}));
            return found.empty() ? eawr::sim::EntityId{} : std::get<auth::Handle>(found.front().data).id;
        };
        // The objects of the planet's scene, by the type and the side a script can name.
        const auto check = [&](const auto& batch, const std::map<eawr::sim::EntityId, std::pair<gc::TypeId, gc::PlayerId>>& here,
            const Ids& gone, const std::string& when) {
            for (const gc::TypeId of : {gc::TypeId{1000}, transport_type, weapon_type}) {
                Ids expected;
                for (const auto& [id, facts] : here) if (facts.first == of && !std::binary_search(gone.begin(), gone.end(), id)) expected.push_back(id);
                expect(find_all(batch, type(of)) == expected, scene + "find-all of type " + std::to_string(of) + " " + when);
                expect(find_first(batch, of) == (expected.empty() ? 0 : expected.back()),
                    scene + "the first object of type " + std::to_string(of) + " " + when);
            }
            for (const gc::PlayerId owner : {1U, 2U}) {
                const auto found = find_all(batch, side(owner));
                for (const auto& [id, facts] : here) if (facts.second == owner)
                    expect(std::binary_search(found.begin(), found.end(), id) != std::binary_search(gone.begin(), gone.end(), id),
                        scene + "find-all of side " + std::to_string(owner) + " " + when + ", object " + std::to_string(id));
            }
        };
        std::map<eawr::sim::EntityId, std::pair<gc::TypeId, gc::PlayerId>> here{{old_ship, {weapon_type, 1}}, {new_ship, {1000, 2}},
            {transport, {transport_type, 2}}, {hero, {1000, 2}}};
        auto step = take(host->capture());
        check(step, here, {}, "before the change");
        if (spawns) for (const gc::PlayerId owner : {2U, 1U}) for (const gc::TypeId of : {weapon_type, transport_type}) {
            const auto made = take(step->apply("galactic.spawn_unit", {side(owner), handle(foc::handle_game_object, planet), type(of)}));
            const auto born = std::get<auth::Handle>(std::get<std::vector<auth::Value>>(made.front().data).front().data).id;
            here[born] = {of, owner};
            if (of == transport_type) here[born + 1] = {1000, owner};
            check(step, here, {}, "after a spawn");
        }
        Ids gone;
        for (const auto& [id, facts] : here) if (facts.second != taker) gone.push_back(id);
        take(step->apply("galactic.story_change_owner", {handle(foc::handle_game_object, planet), side(taker)}));
        check(step, here, gone, "after the change");
        // What the script creates next is found, and brings nothing back.
        const auto made = take(step->apply("galactic.spawn_unit", {side(taker), handle(foc::handle_game_object, planet), type(weapon_type)}));
        here[std::get<auth::Handle>(std::get<std::vector<auth::Value>>(made.front().data).front().data).id] = {weapon_type, taker};
        check(step, here, gone, "after the change and a spawn");
        const auto published = host->publish(std::move(step));
        expect(static_cast<bool>(published), scene + "the batch publishes" + (published ? std::string{} : ": " + published.error().message));
        check(take(host->capture()), here, gone, "after publication");
        hashes.push_back(world.state_sha256());
    }
}
gc::GalacticSetup computer_hacker(const std::int64_t money) {
    auto config = hack_setup(false); config.player_economy->players[1].credits = f(money);
    config.ability_host->profiles[0].ground_activated = {gc::AbilityKind::superweapon_hack};
    return config;
}
void ai_route(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    for (const bool human : {true, false}) {
        auto config = human ? hack_setup() : computer_hacker(0);
        config.ability_host->activated_hack_abilities = {"OTHER"};
        auto game = take(eawr::campaign::GameSession::create(config));
        const auto target = config.planets[0].id;
        if (human) order(game, 1, gc::PrepareGalacticAbility{actor(config), target, gc::AbilityKind::superweapon_hack});
        else order(game, 1, gc::DeployGroundAbility{actor(config), target});
        hashes.push_back(take(game.step(pool)).state_hash.get());
        if (human) expect(game.galaxy().ability_state()->preparations.empty(), "an unlisted hack opens no player menu");
        else expect(locked(game.galaxy(), 1, weapon_type), "a computer player hacks on landing even when the name is unlisted");
    }
    // WGCH-110: the hacker acts in the step it lands, with no menu; the price is neither checked nor paid.
    for (const std::int64_t money : {1000, 0}) {
        auto config = computer_hacker(money);
        if (config.observer) { config.observer->human_observers = {1}; config.observer->solo_reference_human = 1; }
        else ability_fixture::add_observer(config, 1, {1000});
        auto game = take(eawr::campaign::GameSession::create(config));
        std::size_t shown = 0;
        game.set_feedback_notice_handler([&](const auto& notice) {
            shown += notice.kind == gc::GalacticFeedbackNotice::Kind::ability_effect || notice.kind == gc::GalacticFeedbackNotice::Kind::hack_success; });
        order(game, 1, gc::DeployGroundAbility{actor(config), config.planets[0].id});
        hashes.push_back(take(game.step(pool)).state_hash.get());
        const auto* state = game.galaxy().ability_state();
        expect(game.galaxy().snapshot()->player_economy()->players[1].credits == f(money) && locked(game.galaxy(), 1, weapon_type)
            && game.galaxy().snapshot()->control()->planets[0].destroyed && !present(game.galaxy(), actor(config)),
            "the direct nonhuman route pays nothing and still applies every effect");
        expect(state->results.size() == 1 && state->results[0].outcome == gc::AbilityOutcome::purchased
            && std::none_of(state->preparations.begin(), state->preparations.end(), [](const auto& row) { return row.open; }), "no menu is left open");
        expect(shown == 0, "WGCH-111: the direct nonhuman route has neither the hack's map effect nor its cue");
    }
    {   // Without the weapon in orbit it does nothing and the hacker stays.
        auto config = computer_hacker(1000); config.ability_host->hack_required_type = 4999;
        auto game = take(eawr::campaign::GameSession::create(config));
        order(game, 1, gc::DeployGroundAbility{actor(config), config.planets[0].id});
        hashes.push_back(take(game.step(pool)).state_hash.get());
        expect(present(game.galaxy(), actor(config)) && !game.galaxy().snapshot()->control()->planets[0].destroyed
            && game.galaxy().ability_state()->preparations.empty(), "a computer player's hacker needs the weapon in orbit");
    }
}
// WGCH-110 / WGCH-134: a computer player's hack tells every player's plots that the hero landed. A human's, paid through the
// menu, does not, as in the original.
void landing_story(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    for (const bool human : {false, true}) {
        const auto config = human ? hack_setup() : computer_hacker(1000); auto game = take(eawr::campaign::GameSession::create(config));
        take(ability_fixture::install_landing_story(game, config, config.planets[0].id, "BEARER"));
        if (human) order(game, 2, gc::ExecutePreparedAbility{prepare(game, config, pool, hashes)});
        else order(game, 1, gc::DeployGroundAbility{actor(config), config.planets[0].id});
        const auto stepped = take(game.step(pool)); hashes.push_back(stepped.state_hash.get());
        std::vector<std::string> fired;
        for (const auto& row : stepped.story_triggers) fired.push_back(row.event);
        expect(game.galaxy().snapshot()->control()->planets[0].destroyed, "the hack was carried out");
        if (human) expect(fired.empty(), "a human's paid hack reports no landing");
        else expect(ability_fixture::heard_landing(fired), "every player's plots hear a computer player's hacker land, then deploy");
    }
}
void spy_transfer(const eawr::sim::PartitionExecutor& pool, std::vector<std::string>& hashes) {
    for (const auto range : {0, 10000}) {
        auto config = hack_setup(); const auto planet = config.planets[0].id;
        const auto previous_owner = config.planets[0].owner;
        const auto ability = source_ability + 1;
        config.observer->planet_spies = {{planet, ability, "hacked planet network",
            gc::bit(gc::Intelligence::income_breakdown), f(-1), f(range), gc::SpyStyle::galactic_automatic, true, false}};
        config.observer->records.clear();
        take(gc::initialize_campaign_observer(config, {}));
        for (auto& record : config.observer->records) record.discovered = true;
        auto game = take(eawr::campaign::GameSession::create(config));
        const auto prepared = prepare(game, config, pool, hashes);
        order(game, 2, gc::ExecutePreparedAbility{prepared});
        hashes.push_back(take(game.step(pool)).state_hash.get());
        std::size_t old_sources{}, neutral_sources{};
        for (const auto& record : game.galaxy().snapshot()->observer()->records) for (const auto& source : record.sources)
            if (source.source == planet && source.ability == ability) {
                old_sources += record.player == previous_owner;
                neutral_sources += record.player == neutral_player;
            }
        expect(old_sources == 0 && neutral_sources == (range == 0 ? 1 : config.planets.size()),
            "hack-forced Neutral ownership transfers the planet spy across its authored local/nearby targets");
        const auto ids = cp::game_identities(config);
        const auto saved = take(cp::save_game_checkpoint(game, ids));
        auto restored = take(cp::load_game_checkpoint(saved, ids, {}, pool));
        expect(restored.session.state_sha256() == game.state_sha256(), "checkpoint retains hack-transferred planet intelligence exactly once");
    }
}
} // namespace
int case_galactic_ability_hack_tests() {
    battle_loss_layout_projection();
    try {
        std::vector<std::string> baseline; eawr::platform::ThreadWorkerAdapter one(1);
        paid(one, baseline); voiced(one, baseline); refusals(one, baseline); ai_route(one, baseline); landing_story(one, baseline); spy_transfer(one, baseline); faction_change(baseline); owner_change_queries(one, baseline);
        for (std::size_t count : {2U, 4U, 8U}) {
            eawr::platform::ThreadWorkerAdapter workers(count); std::vector<std::string> hashes;
            paid(workers, hashes); voiced(workers, hashes); refusals(workers, hashes); ai_route(workers, hashes); landing_story(workers, hashes); spy_transfer(workers, hashes); faction_change(hashes); owner_change_queries(workers, hashes);
            expect(hashes == baseline, "hack command, lock, ruins and restore hashes equal on 1/2/4/8");
        }
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    return galactic_test::failures ? 1 : 0;
}
