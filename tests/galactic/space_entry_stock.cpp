#include "../support/env.hpp"
#include "workshop_mod_folder.hpp"
#include "eawr/sim/galactic/debug_console.hpp"
#include "eawr/sim/tactical/fighters.hpp"
#include "eawr/vfs/vfs.hpp"
#include "../support/result.hpp"
#include "../support/temp_dir.hpp"
#include "space_entry_private.hpp"
#include "../../src/campaign/story_battle.hpp"
#include "galactic_support.hpp"
#include "eawr/campaign/space_entry.hpp"
#include "eawr/core/gc_profile.hpp"
#include "eawr/campaign/conflict_policy.hpp"
#include "eawr/campaign/live_setup.hpp"
#include "eawr/campaign/live_conflict.hpp"
#include "eawr/campaign/auto_resolve_live.hpp"
#include "eawr/campaign/mp_agreement.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/campaign/planet_economy.hpp"
#include "eawr/campaign/tactical_return.hpp"
#include "eawr/checkpoint/tactical.hpp"
#include "eawr/campaign/starting_forces.hpp"
#include "eawr/assets/map.hpp"
#include "eawr/skirmish/ai.hpp"
#include "eawr/platform/model_facts.hpp"
#include "eawr/platform/sim_workers.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

using eawr::testing::take;

namespace space_entry_test {
using galactic_test::expect;

campaign::CampaignSetupPlan gateway_plan(const vfs::Vfs& files,
    const data::galactic::GalacticData& authored, const units::GalacticTypeTable& types) {
    const auto* source = authored.campaign("Sandbox_Gateways_Rebel");
    if (!source) throw std::runtime_error("stock Gateway campaign is absent");
    campaign::CampaignSetupOptions options; options.seed = 17;
    for (const auto& faction : authored.factions) {
        const auto id = static_cast<gc::PlayerId>(options.players.size() + 1);
        options.players.push_back({{id, id, 0}, faction.name, true});
        const bool local = faction.name == source->starting_active_player;
        if (local) options.solo_reference_human = id;
        if (!faction.is_neutral.value_or(false)) options.seats.push_back({gc::SeatId{id}, id,
            local ? gc::SeatKind::human : gc::SeatKind::ai, id - 1, true, local ? id : 0});
    }
    for (const auto& type : types.types) options.types.push_back({assets::object_type_crc(type.name), type.name});
    std::sort(options.types.begin(), options.types.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    return take(campaign::plan_live_campaign_setup(files, authored, types, source->name, options, "Normal_Default"));
}

// Empire mission 4's Pirates use the campaign None profile until the plot hands them to Human.
// Isolate that reward from the mission timeline, reading both adjustments from mounted data.
void pirates_to_human(const vfs::Vfs& files) {
    namespace st = gc::story;
    namespace foc = script::foc;
    using Real = script::numeric::LuaNumber;
    const auto table = skirmish::load_difficulty_table(files);
    if (!table) throw std::runtime_error("missing stock difficulty table");
    for (const auto level : {tt::AiLevel::easy, tt::AiLevel::hard}) {
        const auto d = campaign::campaign_battle_scales(table->resolve("None", level));
        expect(d.damage != tt::StoryDifficulty::one, "Pirates begin with a non-neutral stock damage factor");
        tt::TacticalSetup setup;
        setup.story.emplace();
        setup.players = {{1, 1, 1, tt::player_flag_commandable}, {2, 2, 2, tt::player_flag_commandable}};
        setup.units = {{1, 100, 2}};
        tt::TacticalContent content;
        content.durability.difficulty = {{2, d.hull, d.shields, d.damage}};
        tt::DurabilityProfile ship;
        ship.type_id = 100;
        ship.max_hull = sim::math::Fixed::from_integer(100).value();
        ship.max_shields = sim::math::Fixed::from_integer(80).value();
        ship.hardpoints = {{tt::HardpointRole::weapon, true, sim::math::Fixed::from_integer(20).value(), {}, {}}};
        content.durability.profiles = {ship};
        content.economy.players = {{1, {}, 10, false, {}}, {2, {}, 10, true, {}}};
        content.economy.players.back().credit_multiplier = d.credits;
        content.economy.players.back().ai_build_time_multiplier = d.build_time;
        campaign::StoryBattleRuntime::Spec spec;
        spec.owner = 1;
        spec.plot = "CONTROL.XML";
        spec.config.factions = {{"EMPIRE", 1}, {"PIRATES", 2}};
        st::EventDef event;
        event.name = "HANDOVER"; event.type = "STORY_ELAPSED"; event.params[0] = {"0"};
        event.reward_type = "SWITCH_CONTROL"; event.reward_params[0] = {"Pirates"}; event.reward_params[1] = {"Human"};
        st::SubPlotDef plot;
        plot.name = spec.plot; plot.active = true; plot.events = {event};
        spec.subplots = {plot};
        auto story = take(campaign::StoryBattleRuntime::create(std::move(spec)));
        foc::AiSetup host;
        host.players = {{1, "EMPIRE", false, false, ""}, {2, "PIRATES", false, true, "NONE", false, level}};
        foc::AiType type; type.name = "SHIP"; type.type_id = 100;
        host.content.types = {type};
        host.bounds = foc::AiBounds{-Real(1000), Real(1000), Real(1000), -Real(1000)};
        host.xml = {{"data/xml/gameconstants.xml", "<Root><AI_SpaceEvaluatorRegionSize>1000</AI_SpaceEvaluatorRegionSize></Root>"},
            {"data/xml/ai/players/none.xml", "<AIPlayerType><Name>None</Name><SpaceFreeStoreScript>Idle</SpaceFreeStoreScript></AIPlayerType>"}};
        host.switches_control = story->switches_control();
        host.story_plots = story->link();
        host.wrap_engine = [story](auto& child, auto inner) { return story->wrap(child, std::move(inner)); };
        auto prepared = take(foc::prepare_session(host, {
            {"Data/Scripts/Library/PGAICommands.lua", "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end"},
            {"Data/Scripts/FreeStore/Idle.lua", "function Base_Definitions() ServiceRate=0 end function main() end"}}));
        auto child = take(script::authoritative::ScriptedTacticalSession::create(
            take(tt::TacticalSession::create(setup, content)), std::move(prepared.scripts)));
        check(prepared.bind(child));
        const auto before = child.world().durability_state(1).value();
        const sim::InlineExecutor executor;
        for (int frame = 0; frame < 5; ++frame) (void)take(child.step(executor));
        const auto& account = child.world().economy().players.back();
        const auto after = child.world().durability_state(1).value();
        expect(!child.world().durability().difficulty_of(2) && after.hull == std::min(before.hull, ship.max_hull)
            && after.shields == std::min(before.shields, ship.max_shields)
            && after.hardpoints.front() == std::min(before.hardpoints.front(), ship.hardpoints.front().max_health)
            && !account.ai && account.credit_multiplier == tt::StoryDifficulty::one
            && account.ai_build_time_multiplier == tt::StoryDifficulty::one,
            "Empire mission 4: Human Pirates lose all five AI factors and keep their points up to the new maxima");
    }
}

void gateway_route(const vfs::Vfs& files, const data::Catalog& catalog,
    const data::galactic::GalacticData& authored, const units::GalacticTypeTable& types) {
    const auto plan = gateway_plan(files, authored, types);
    auto root = take(campaign::CampaignRoot::create(plan,
        take(campaign::prepare_live_campaign_services(files, catalog, authored, types, plan, "Normal_Default"))));
    const auto provider = take(campaign::prepare_stock_space_entry(files, catalog, authored, types, plan, "Hard_Default"));
    check(campaign::configure_live_campaign_conflicts(root, files, catalog, authored, types, provider));
    auto& game = *root.game();
    const auto planet = [&](std::string_view name) {
        for (const auto& row : plan.locations()) if (row.original_type == name && row.planet) return row.planet->id;
        throw std::runtime_error("Gateway planet binding is absent");
    };
    const auto player = [&](std::string_view faction) {
        for (const auto& row : plan.player_bindings()) if (row.faction == faction) return row.player.player_id;
        throw std::runtime_error("Gateway player binding is absent");
    };
    const auto type = [&](std::string_view name) {
        for (const auto& row : plan.type_bindings()) if (row.original_type == name) return row.id;
        throw std::runtime_error("Gateway unit binding is absent");
    };
    const auto bespin = planet("Bespin"), byss = planet("Byss");
    const auto rebel = player("Rebel"), empire = player("Empire");
    const auto before = game.galaxy().snapshot();
    expect(before->production() && std::any_of(before->production()->planets.begin(), before->production()->planets.end(), [&](const auto& p) {
        return p.planet == byss && std::any_of(p.objects.begin(), p.objects.end(), [&](const auto& object) {
            return object.kind == gc::ProductionKind::structure && object.type == type("E_Ground_Light_Vehicle_Factory");
        });
    }), "Gateway includes a ground factory without requiring its ground combat prototype in space");
    sim::EntityId attacking{};
    for (const auto& fleet : before->fleets()) if (fleet.owner == rebel && fleet.orbit == bespin
        && std::any_of(fleet.members.begin(), fleet.members.end(), [&](const auto& member) { return member.type == type("Rebel_X-Wing_Squadron"); })) attacking = fleet.id;
    expect(attacking != 0, "qualified Gateway route starts with a Rebel X-wing fleet at Bespin");
    expect(std::any_of(before->fleets().begin(), before->fleets().end(), [&](const auto& fleet) {
        return fleet.owner == empire && fleet.orbit == byss && std::any_of(fleet.members.begin(), fleet.members.end(),
            [&](const auto& member) { return member.type == type("Tartan_Patrol_Cruiser"); });
    }), "qualified Gateway route has the Empire Tartan defender at Byss");
    if (!attacking) return;
    const platform::ThreadWorkerAdapter executor(1);
    check(game.submit({{game.completed_tick(), {rebel}, 1}, gc::MoveFleet{attacking, {bespin, byss}, {}}}));
    while (!game.pending_conflict() && game.completed_tick() < 6000) (void)take(game.step(executor));
    auto pending = game.pending_conflict_view();
    expect(pending && pending->conflict.planet == byss && pending->conflict.invader == rebel
        && pending->conflict.defender == empire && pending->arbitration.route == campaign::ConflictRoute::pending_tactical,
        "Bespin to Byss reaches tactical admission instead of immediate autoresolve");
    if (!pending) return;
    while (!pending->choice_ready && game.completed_tick() < 6000) {
        (void)take(game.step(executor)); pending = game.pending_conflict_view();
        if (!pending) throw std::runtime_error("Gateway announcement disappeared before Fight");
    }
    expect(pending->choice_ready && provider->available(pending->conflict), "Gateway Fight is enabled with supported reachable content");
    const auto initial = take(provider->resolve(pending->conflict, *game.galaxy().snapshot(), game.galaxy().next_entity_id()));
    expect(initial.content.durability.difficulty_of(empire), "Gateway defender starts with a Hard adjustment");
    game.set_battle_ai_types([empire] { return campaign::GameSession::BattleAiTypes{{empire, "HUMAN"}}; });
    check(game.submit({{game.completed_tick(), {rebel}, 2}, gc::BattleChoice{pending->conflict.id, true}}));
    const auto selected = take(game.step(executor));
    if (!selected.diagnostics.empty()) {
        const auto& diagnostic = selected.diagnostics.front();
        throw std::runtime_error("Gateway Fight: " + diagnostic.code + ": " + diagnostic.message);
    }
    expect(game.battle() && game.conflict(), "Gateway Fight stages the real stock tactical child");
    expect(game.battle() && !game.battle()->durability().difficulty_of(empire),
        "the live entry service reads a controller changed after configuration and drops the AI scales");
    if (game.battle()) (void)take(game.step(executor));
}

// CGS-28 (#10203): a mod's planet names a space map no layer holds. The campaign starts with one load note, and the battle
// there is never fought: the prompt keeps Auto-Resolve, and a campaign that forbids it is auto-resolved instead.
void absent_planet_map_route(const vfs::Vfs& files, const data::Catalog& catalog,
    const data::galactic::GalacticData& stock, const units::GalacticTypeTable& types, const bool forced) {
    auto authored = stock;
    const std::string absent = "_Space_Planet_Absent_10203.ted";
    for (auto& row : authored.planets) if (row.name == "Byss") row.space_tactical_map = absent;
    if (forced) for (auto& row : authored.campaigns) if (row.name == "Sandbox_Gateways_Rebel") row.is_autoresolve_allowed = false;
    const auto plan = gateway_plan(files, authored, types);
    auto root = take(campaign::CampaignRoot::create(plan,
        take(campaign::prepare_live_campaign_services(files, catalog, authored, types, plan, "Normal_Default"))));
    const auto provider = take(campaign::prepare_stock_space_entry(files, catalog, authored, types, plan));
    const auto notes = provider->load_notes();
    expect(std::count_if(notes.begin(), notes.end(), [&](const auto& note) {
        return note.code == "campaign_planet_map_missing" && note.message.find("Byss") != std::string::npos
            && note.message.find("Space_Tactical_Map") != std::string::npos
            && note.message.find("10203.ted") != std::string::npos;
    }) == 1, "an absent planet space map leaves one load note naming the planet, tag and path");
    check(campaign::configure_live_campaign_conflicts(root, files, catalog, authored, types, provider));
    auto& game = *root.game();
    gc::PlanetId bespin{}, byss{};
    for (const auto& row : plan.locations()) if (row.planet) {
        if (row.original_type == "Bespin") bespin = row.planet->id;
        if (row.original_type == "Byss") byss = row.planet->id;
    }
    gc::PlayerId rebel{};
    for (const auto& row : plan.player_bindings()) if (row.faction == "Rebel") rebel = row.player.player_id;
    sim::EntityId attacking{};
    for (const auto& fleet : game.galaxy().snapshot()->fleets()) if (fleet.owner == rebel && fleet.orbit == bespin
        && !fleet.members.empty()) attacking = fleet.id;
    expect(attacking != 0, "the Gateway route has a Rebel fleet at Bespin");
    if (!attacking) return;
    const platform::ThreadWorkerAdapter executor(1);
    check(game.submit({{game.completed_tick(), {rebel}, 1}, gc::MoveFleet{attacking, {bespin, byss}, {}}}));
    while (!game.pending_conflict() && game.completed_tick() < 6000) (void)take(game.step(executor));
    auto pending = game.pending_conflict_view();
    expect(pending && pending->conflict.planet == byss, "the fleet's arrival at the planet admits a conflict");
    if (!pending) return;
    const auto conflict = pending->conflict;
    const auto admitted = provider->availability(conflict);
    expect(provider->map_absent(conflict) && !admitted && admitted.error().code == vfs::diagnostic_codes::not_found,
        "the battle is refused for its absent map, by name");
    if (!forced) {
        while (pending && !pending->choice_ready && game.completed_tick() < 6000) {
            (void)take(game.step(executor)); pending = game.pending_conflict_view();
        }
        expect(pending && pending->choice_ready && !pending->arbitration.forced_tactical,
            "the prompt waits for the player, with Auto-Resolve");
        if (!pending) return;
        check(game.submit({{game.completed_tick(), {rebel}, 2}, gc::BattleChoice{conflict.id, true}}));
        const auto refused = take(game.step(executor));
        expect(!refused.diagnostics.empty() && game.pending_conflict() && !game.battle(),
            "Fight is refused and the battle stays pending");
        check(game.submit({{game.completed_tick(), {rebel}, 3}, gc::BattleChoice{conflict.id, false}}));
    }
    const auto limit = game.completed_tick() + 20000;
    bool fought{};
    while (game.pending_conflict() && game.completed_tick() < limit) {
        (void)take(game.step(executor)); fought = fought || game.battle() != nullptr;
    }
    expect(!game.pending_conflict() && !fought, forced
        ? "a battle that forbids auto-resolve is still auto-resolved, never left pending"
        : "Auto-Resolve settles the battle at the planet with the absent map");
}

void installed_reserve_order(const std::shared_ptr<const campaign::StockSpaceEntry>& provider,
    const std::shared_ptr<const campaign::StockSpaceEntry>& provider_without_console,
    const campaign::CampaignSetupPlan& plan, const data::galactic::GalacticData& authored) {
    const auto type = [&](std::string_view name) {
        for (const auto& binding : plan.type_bindings()) if (binding.original_type == name) return binding.id;
        throw std::runtime_error("stock reserve-order type missing");
    };
    gc::GalacticSetup setup; setup.seed = plan.galaxy().seed; setup.content_identity = plan.galaxy().content_identity;
    setup.players = plan.galaxy().players; setup.seats = plan.galaxy().seats; setup.planets = plan.galaxy().planets;
    setup.planets.front().owner = 2;
    setup.fleets = {{10,1,setup.planets.front().id,{}}, {11,2,setup.planets.front().id,{{200,type("Tartan_Patrol_Cruiser")}}},
        {12,1,setup.planets.front().id,{}}};
    setup.rules.maximum_fleet_movement_distance = whole(10000);
    setup.fleet_control.emplace(); setup.movement.emplace(); setup.movement->mode_modifier = whole(1);
    for (const auto name : {"Rebel_X-Wing_Squadron", "Tartan_Patrol_Cruiser"}) {
        const auto id = type(name);
        setup.fleet_control->types.push_back({id, false, true, false});
        setup.movement->types.push_back({id, whole(1), {}, 0, true, false, false, false, false});
    }
    std::sort(setup.fleet_control->types.begin(), setup.fleet_control->types.end(), [](const auto& a, const auto& b) { return a.type < b.type; });
    std::sort(setup.movement->types.begin(), setup.movement->types.end(), [](const auto& a, const auto& b) { return a.type < b.type; });
    for (const auto& player : setup.players) {
        setup.movement->players.push_back({player.player_id, whole(1), {}, false});
        for (const auto& planet : setup.planets) setup.movement->access.push_back({player.player_id, planet.id, true, false});
    }
    for (const auto& planet : setup.planets) setup.movement->planets.push_back({planet.id, {}, false});
    for (sim::EntityId id = 100; id < 140; ++id) setup.fleets.front().members.push_back({id,type("Rebel_X-Wing_Squadron")});
    for (sim::EntityId id = 50; id < 90; ++id) setup.fleets.back().members.push_back({id,type("Rebel_X-Wing_Squadron")});
    setup.player_economy = gc::PlayerEconomySetup{{{1,whole(10000),whole(100000),0,5},{2,whole(10000),whole(100000),0,5},
        {3,{},whole(100000),0,5},{4,{},whole(100000),0,5}}};
    setup.fiscal.emplace();
    setup.rules.fiscal_cycle_frames = 300;
    setup.fiscal->credit_cap_per_planet = whole(100000);
    auto& market = setup.economy_corruption.emplace();
    for (const auto& player : setup.players) {
        setup.fiscal->players.push_back({player.player_id, true, whole(1)});
        gc::CorruptionEconomyPlayer entry;
        entry.player = player.player_id;
        entry.faction = player.player_id;
        if (entry.player == 1) entry.unlocks.insert(10);
        market.players.push_back(entry);
    }
    for (const auto& planet : setup.planets) {
        setup.fiscal->planets.push_back({planet.id, {}});
        gc::CorruptionEconomyPlanet entry;
        entry.planet = planet.id;
        market.planets.push_back(entry);
    }
    gc::corruption_fixture::MarketItem offer;
    offer.id = 10; offer.faction = 1; offer.ability_names = {"Test_Cloak", "Test_Salvo"};
    market.items.push_back(offer);
    market.planets.front().corruption = gc::corruption_fixture::Type::racketeering;
    auto galaxy = take(gc::GalacticSession::create(setup));
    expect(galaxy.snapshot()->fleets().front().motion.orbit_entry > 0
        && galaxy.snapshot()->fleets().front().motion.orbit_entry < galaxy.snapshot()->fleets().back().motion.orbit_entry,
        "stock fleet order is assigned by the live campaign session");
    campaign::ConflictRecord record; record.id = 900; record.planet = setup.planets.front().id;
    record.invader = 1; record.defender = 2; record.seats = {{{1},1},{{2},2}};
    for (const auto& location : plan.locations()) if (location.planet && location.planet->id == record.planet)
        record.map_identity = authored.planet(location.original_type)->space_tactical_map;
    for (const auto& fleet : setup.fleets) for (const auto& member : fleet.members)
        record.forces.push_back({member.id,member.type,fleet.owner,fleet.id});
    std::sort(record.forces.begin(),record.forces.end(),[](const auto& a,const auto& b){return a.id < b.id;});
    const auto resolved = take(provider->resolve(record,*galaxy.snapshot(),901));
    expect(resolved.conflict.tactical.campaign->corrupted,
        "WGCH-204: installed child entry copies authoritative planet corruption");
    const auto& policy = resolved.conflict.tactical.campaign->market_abilities;
    expect(policy && policy->items.size() == 1 && policy->items[0].abilities == offer.ability_names
        && policy->owners.size() == setup.players.size() && policy->owners[0].purchased == std::vector<std::uint32_t>{10}
        && policy->owners[1].purchased.empty(), "GC battle entry carries ordered market identities and per-owner purchases");
    std::vector<sim::EntityId> expected;
    for (sim::EntityId id = 100; id < 140; ++id) expected.push_back(id);
    for (sim::EntityId id = 50; id < 65; ++id) expected.push_back(id);
    expect(resolved.conflict.tactical.campaign->reserve_order == expected,
        "stock multiple-fleet entry keeps orbit-source reserve order after deploying the last 25 squadrons");
    expect(resolved.conflict.tactical.campaign->reserves.front().id == 50,
        "stock reserve identity manifest stays sorted independently of source order");
    // A battle that permits debug commands (this single-human campaign does) binds the campaign's other types as lookup-only content
    // too, so the console's spawn is not limited to what this battle's fleets and menus reach (the galactic tech level's units).
    if (gc::debug_console_permitted(plan.galaxy())) {
        expect(resolved.conflict.tactical.debug_permitted && resolved.conflict.tactical.native_scene,
            "a debug-permitted stock battle records its permission and its native scene");
        const auto view = take(provider->presentation(resolved.conflict, resolved.content));
        const auto closure = resolved.conflict.tactical.native_scene ? resolved.conflict.tactical.native_scene->battle_types.size() : 0U;
        // rc2 fallback (wants_debug_types is off): the battle binds no extra debug types, as in v0.3.13; the all-types binding returns on main.
        expect(closure > 0, "a debug-permitted stock battle still resolves its closure");
        std::cout << "debug spawn types: closure " << closure << ", lookup-only " << view->tables.script_named.size()
                  << ", tables " << view->tables.units.size() << "\n";
        // The same battle of a local game with the console switched off keeps the plain tables (closure only): the 948 extra
        // types cost battle entry time and memory a game without a console has no use for.
        const auto plain = take(provider_without_console->resolve(record, *galaxy.snapshot(), 901));
        expect(plain.conflict.tactical.debug_permitted, "a game without the console still agrees the battle permits debug commands");
        expect(plain.conflict.tactical.content_identity == resolved.conflict.tactical.content_identity,
            "with no extra debug types bound the console switch does not change the content identity");
        const auto plain_view = take(provider_without_console->presentation(plain.conflict, plain.content));
        expect(plain_view->tables.units.size() == view->tables.units.size() && plain_view->tables.script_named.size() == view->tables.script_named.size(),
            "a local battle with and without the console binds the same closure and script lookups");
        std::cout << "console off: tables " << plain_view->tables.units.size() << ", lookup-only " << plain_view->tables.script_named.size() << "\n";
    }
    std::vector<std::string> reference;
    for (const auto workers : {1U,2U,4U,8U}) {
        const platform::ThreadWorkerAdapter executor(workers);
        auto battle = take(tt::TacticalSession::create(resolved.conflict.tactical,resolved.content));
        expect(battle.ledgers().front().pool_tokens == expected,"stock battle ledger starts with the oldest fleet's first reserve");
        const auto identity = checkpoint::tactical_identities(resolved.conflict.tactical.content_identity);
        const auto saved = take(checkpoint::save_tactical_checkpoint(battle,battle.pending_commands(),checkpoint::default_seats(resolved.conflict.tactical),identity));
        checkpoint::TacticalSessionFactory factory = [&](const tt::TacticalReplay& replay) {
            auto recorded = resolved.conflict; recorded.tactical = replay.setup;
            return tt::TacticalSession::from_replay(replay,take(provider->content(recorded)));
        };
        auto restored = take(checkpoint::load_tactical_checkpoint(saved,identity,factory,executor));
        expect(restored.session.ledgers().front().pool_tokens == expected,"stock checkpoint rebind retains the recorded reserve order");
        std::vector<std::string> hashes;
        for (unsigned tick = 0; tick < 2; ++tick) {
            const auto step = take(battle.step(executor)); hashes.push_back(step.state_sha256);
            expect(take(restored.session.step(executor)).state_sha256 == step.state_sha256,"stock reserve-order restore continues exactly");
        }
        if (workers == 1) reference = hashes;
        else expect(reference == hashes,"stock multiple-fleet reserve order is deterministic on 1/2/4/8 workers");
    }
}

// A real campaign entry observes the buyer's unlocks. This uses only the public
// pre-existing campaign/session interfaces so the same test can run on the base.
void installed_market_entitlement(const std::shared_ptr<const campaign::StockSpaceEntry>& provider,
    const campaign::CampaignSetupPlan& plan, const data::galactic::GalacticData& authored,
    const vfs::Vfs& files, const data::Catalog& catalog) {
    const auto type = [&] {
        for (const auto& binding : plan.type_bindings())
            if (binding.original_type == "Interceptor4_Frigate") return binding.id;
        throw std::runtime_error("market entitlement fixture type missing");
    }();
    gc::GalacticSetup setup;
    setup.seed = plan.galaxy().seed; setup.content_identity = plan.galaxy().content_identity;
    setup.players = plan.galaxy().players; setup.seats = plan.galaxy().seats; setup.planets = plan.galaxy().planets;
    setup.planets.front().owner = 2;
    setup.fleets = {{10, 1, setup.planets.front().id, {{100, type}}},
        {11, 2, setup.planets.front().id, {{200, type}}}};
    setup.player_economy = gc::PlayerEconomySetup{{{1,whole(10000),whole(100000),0,5}, {2,whole(10000),whole(100000),0,5},
        {3,{},whole(100000),0,5}, {4,{},whole(100000),0,5}}};
    setup.rules.fiscal_cycle_frames = 300;
    setup.fiscal.emplace(); setup.fiscal->credit_cap_per_planet = whole(100000);
    for (const auto& player : setup.players) setup.fiscal->players.push_back({player.player_id, true, whole(1)});
    for (const auto& planet : setup.planets) setup.fiscal->planets.push_back({planet.id, {}});
    setup.economy_corruption = take(campaign::prepare_corruption_economy(files, catalog, plan, setup));
    // Stock Full Salvo item is the fourth registered item in the installed fixture.
    setup.economy_corruption->players[0].unlocks.insert(4);
    auto galaxy = take(gc::GalacticSession::create(setup));
    campaign::ConflictRecord record; record.id = 900; record.planet = setup.planets.front().id;
    record.invader = 1; record.defender = 2; record.seats = {{{1},1},{{2},2}};
    for (const auto& location : plan.locations()) if (location.planet && location.planet->id == record.planet)
        record.map_identity = authored.planet(location.original_type)->space_tactical_map;
    record.forces = {{100, type, 1, 10}, {200, type, 2, 11}};
    auto resolved = take(provider->resolve(record, *galaxy.snapshot(), 901));
    auto battle = take(tt::TacticalSession::create(resolved.conflict.tactical, resolved.content));
    const platform::ThreadWorkerAdapter executor(1);
    const auto step = take(battle.step(executor));
    const auto ready = [&](sim::EntityId id) {
        const auto& units = step.snapshot->instances();
        const auto unit = std::find_if(units.begin(), units.end(), [id](const auto& row) { return row.entity_id == id; });
        if (unit == units.end()) return false;
        const auto ability = std::find_if(unit->abilities.begin(), unit->abilities.end(), [](const auto& row) {
            return row.kind == tt::AbilityKind::full_salvo;
        });
        return ability != unit->abilities.end() && ability->ready;
    };
    expect(ready(100), "purchased Full Salvo is available in the campaign battle");
    expect(!ready(200), "unbought Full Salvo is unavailable for the other campaign owner");
}

void installed_garrison(const std::shared_ptr<const campaign::StockSpaceEntry>& provider,
    const campaign::CampaignSetupPlan& plan, const data::galactic::GalacticData& authored,
    const vfs::Vfs& files, const data::Catalog& catalog) {
    const auto binding = [&](std::string_view name) {
        const auto at = std::find_if(plan.type_bindings().begin(), plan.type_bindings().end(),
            [&](const auto& row) { return row.original_type == name; });
        if (at == plan.type_bindings().end()) throw std::runtime_error("garrison fixture type missing");
        return at->id;
    };
    gc::GalacticSetup setup; setup.seed = plan.galaxy().seed; setup.content_identity = plan.galaxy().content_identity;
    setup.players = plan.galaxy().players; setup.seats = plan.galaxy().seats; setup.planets = plan.galaxy().planets;
    setup.planets.front().owner = 2;
    setup.fleets = {{10, 1, setup.planets.front().id, {{100, binding("Nebulon_B_Frigate")}}},
        {11, 2, setup.planets.front().id, {{200, binding("Tartan_Patrol_Cruiser")}}}};
    setup.rules.maximum_fleet_movement_distance = whole(10000);
    setup.fleet_control.emplace(); setup.movement.emplace(); setup.movement->mode_modifier = whole(1);
    setup.fleet_control->types = {take(plan.resolve_fleet_type(binding("Nebulon_B_Frigate"))),
        take(plan.resolve_fleet_type(binding("Tartan_Patrol_Cruiser")))};
    std::sort(setup.fleet_control->types.begin(), setup.fleet_control->types.end(),
        [](const auto& a, const auto& b) { return a.type < b.type; });
    for (const auto name : {"Nebulon_B_Frigate", "Tartan_Patrol_Cruiser"})
        setup.movement->types.push_back({binding(name), whole(1), {}, 0, true, false, false, false, false});
    std::sort(setup.movement->types.begin(), setup.movement->types.end(), [](const auto& a, const auto& b) { return a.type < b.type; });
    for (const auto& player : setup.players) {
        setup.movement->players.push_back({player.player_id, whole(1), {}, false});
        for (const auto& p : setup.planets) setup.movement->access.push_back({player.player_id, p.id, true, false});
    }
    for (const auto& p : setup.planets) setup.movement->planets.push_back({p.id, {}, false});
    setup.player_economy = gc::PlayerEconomySetup{{{1, whole(10000), whole(100000), 0, 5}, {2, whole(10000), whole(100000), 0, 5},
        {3, whole(75000), whole(100000), 0, 5}, {4, {}, whole(100000), 0, 5}}};
    auto galaxy = take(gc::GalacticSession::create(setup));
    campaign::ConflictRecord record; record.id = 900; record.planet = setup.planets.front().id;
    record.invader = 1; record.defender = 2; record.station_level = 2;
    const auto planet = std::find_if(plan.locations().begin(), plan.locations().end(),
        [&](const auto& p) { return p.planet && p.planet->id == record.planet; });
    record.map_identity = authored.planet(planet->original_type)->space_tactical_map;
    record.seats = {{{1}, 1}, {{2}, 2}};
    record.forces = {{100, binding("Nebulon_B_Frigate"), 1, 10}, {200, binding("Tartan_Patrol_Cruiser"), 2, 11}};
    auto entry = take(provider->resolve(record, *galaxy.snapshot(), 901));
    const auto station = std::find_if(entry.conflict.tactical.units.begin(), entry.conflict.tactical.units.end(),
        [&](const auto& unit) { return unit.entity_id == entry.conflict.station; });
    expect(station != entry.conflict.tactical.units.end(), "GC engagement fixture has an authored station");
    if (station == entry.conflict.tactical.units.end()) return;
    const auto station_position = station->position;
    // AI-24, WGT-33: exercise the authored frigate/capital station-defence trigger.
    // Coordinates and frame bound are test inputs, not runtime policy.
    for (auto& unit : entry.conflict.tactical.units) {
        if (unit.entity_id != 100 && unit.entity_id != 200) continue;
        unit.position = station_position;
        unit.position.x = take(sim::math::add(unit.position.x, whole(unit.owner == 1 ? -4100 : 1000)));
    }
    auto destination = station_position;
    destination.x = take(sim::math::add(destination.x, whole(-1500)));
    // Use the same battle-command envelope as the campaign session contracts.
    tt::TacticalReplay command_replay; command_replay.setup.players = entry.conflict.tactical.players;
    command_replay.final_tick_count = 1;
    command_replay.commands.push_back({{0, 1, 0}, {100}, tt::MovePayload{destination}});
    const auto command_bytes = take(tt::write_replay(command_replay));
    const auto command_header = static_cast<std::size_t>(command_bytes[10]) | (static_cast<std::size_t>(command_bytes[11]) << 8U);
    const auto command_start = command_header + command_replay.setup.players.size() * 24 + 4;
    const gc::TacticalLayerCommand approach{entry.conflict.id, command_bytes[command_start + 20],
        std::vector<std::uint8_t>(command_bytes.begin() + static_cast<std::ptrdiff_t>(command_start), command_bytes.end())};
    const auto view = take(provider->presentation(entry.conflict, entry.content));
    if (!view->start) throw std::runtime_error("garrison fixture has no prepared start");
    auto control_start = *view->start; control_start.setup = entry.conflict.tactical;
    skirmish::Fixture control_fixture; control_fixture.map = entry.conflict.tactical.skirmish->map;
    control_fixture.slots = {{1, "Rebel", 0, true, {}}, {2, "Empire", 1, false, {}}};
    const auto inputs = take(skirmish::read_start_inputs(control_fixture, files, catalog, view->tables));
    {
        // WGT-17/18: the resolved sides face their force markers: the defender its first defender marker, also when it starts
        // with no ship of its own (only the station), and the invader (it brings a starting force) the attacker marker
        // nearest that one.
        const auto complete = [](const auto& p) { return p.marker && p.position && p.orientation_degrees; };
        const skirmish::MapPlacement* defend{}; const skirmish::MapPlacement* attack{}; double nearest{};
        for (const auto& p : inputs.placements) if (complete(p) && p.type == "Defending Forces Position") { defend = &p; break; }
        for (const auto& p : inputs.placements) if (defend && complete(p) && p.type == "Attacker Entry Position") {
            const auto dx = static_cast<double>(p.position->x.raw() - defend->position->x.raw()), dy = static_cast<double>(p.position->y.raw() - defend->position->y.raw());
            if (!attack || dx * dx + dy * dy < nearest) { attack = &p; nearest = dx * dx + dy * dy; }
        }
        const auto yaw = [](const campaign::ResolvedConflictEntry& resolved, gc::PlayerId owner) -> std::optional<Fixed> {
            for (const auto& row : resolved.conflict.tactical.campaign->players) if (row.player == owner) return row.reinforcement_yaw;
            return std::nullopt;
        };
        expect(defend && attack && defend->orientation_degrees->z != Fixed{} && yaw(entry, 2) == defend->orientation_degrees->z
            && yaw(entry, 1) == attack->orientation_degrees->z, "WGT-17/18: the resolved defender and invader face their force markers");
        auto stationed = record; stationed.forces = {{100, binding("Nebulon_B_Frigate"), 1, 10}};
        const auto bare = take(provider->resolve(stationed, *galaxy.snapshot(), 901));
        expect(defend && yaw(bare, 2) == defend->orientation_degrees->z && yaw(bare, 1) == attack->orientation_degrees->z,
            "WGT-17: a defender without starting ships still faces its first defender marker");
    }
    auto control = skirmish::ai_setup(control_start, inputs, view->tables);
    check(skirmish::enable_goal_system(files, control));
    const auto modules = take(skirmish::ai_modules(files, control, true));
    for (const auto& type : control.content.types) std::cout << "GARRISON_TYPE " << type.name
        << " targeting=" << type.targeting << " unit_ai=" << type.unit_ai << '\n';
    std::vector<std::string> reference;
    std::vector<std::string> defence_reference;
    // AI-21/22: compare AI context on the same resolved actors, map and ledger.
    // This control changes the AI inputs, not the campaign world's economy.
    for (const bool campaign_context : {true, false}) {
        reference.clear();
        for (const auto worker_count : {1U, 2U, 4U, 8U, 0U}) {
            const auto workers = worker_count == 0 ? 1U : worker_count;
            auto journal = worker_count == 0 ? std::shared_ptr<script::foc::AiJournal>{}
                : std::make_shared<script::foc::AiJournal>();
            auto staging = take(campaign::GameSession::create(setup));
            if (campaign_context) {
                auto ai = campaign::space_entry_script_services(provider, {}, journal);
                staging.set_child_configurator(std::move(ai.bind));
                check(staging.stage_battle(entry.conflict, entry.content, take(ai.scripts(entry.conflict))));
            } else {
                auto control_setup = control; control_setup.journal = journal;
                auto prepared = take(script::foc::prepare_session(control_setup, modules));
                staging.set_child_configurator(std::move(prepared.bind));
                check(staging.stage_battle(entry.conflict, entry.content, std::move(prepared.scripts)));
            }
            const platform::ThreadWorkerAdapter executor(workers);
            std::set<sim::EntityId> garrison_ids;
            const auto remember_garrison = [&](const tt::TacticalSession& battle) {
                for (const auto& squadron : battle.squadrons()) {
                    const auto origin = battle.squadron_state(squadron.container);
                    // WU-37, FL-07: runtime hangar launches retain their actual spawner.
                    // Produce_Force may select existing units; a high id is not provenance.
                    if (!origin || !origin->garrison_unit || origin->spawner != entry.conflict.station) continue;
                    garrison_ids.insert(squadron.container);
                    garrison_ids.insert(squadron.members.begin(), squadron.members.end());
                }
            };
            const auto entering = take(staging.step(executor));
            expect(entering.diagnostics.empty() && staging.battle(), "stock sequence stages the campaign child without diagnostics");
            if (staging.battle()) remember_garrison(*staging.battle());
            std::vector<std::string> hashes;
            bool fleet_attacked = false, spawned_attacked = false, defence_started = false, scout_took_fleet = false;
            sim::EntityId engaged_garrison{};
            std::uint64_t fleet_attack_tick{}, garrison_attack_tick{};
            for (unsigned frame = 0; frame < 1800; ++frame) {
                if (frame == 180) check(staging.submit({{staging.completed_tick(), {1}, 1}, approach}));
                const auto tick = take(staging.step(executor));
                expect(tick.diagnostics.empty(), "GC defender and admitted approach have no diagnostics");
                for (const auto& diagnostic : tick.diagnostics) std::cout << "GARRISON_DIAGNOSTIC frame=" << frame << " workers=" << workers << " "
                    << diagnostic.code << ": " << diagnostic.message << std::endl;
                hashes.push_back(tick.state_hash.get());
                const auto* battle = staging.battle();
                if (!battle) break;
                remember_garrison(*battle);
                for (const auto& unit : battle->units()) {
                    const bool attacking = unit.order.kind == tt::OrderKind::attack || unit.order.kind == tt::OrderKind::attack_move;
                    if (unit.owner != 2 || !attacking || unit.order.target != 100) continue;
                    if (!fleet_attacked && unit.entity_id == 200) {
                        fleet_attacked = true; fleet_attack_tick = battle->completed_tick();
                    }
                    if (!spawned_attacked && garrison_ids.contains(unit.entity_id)) {
                        spawned_attacked = true; engaged_garrison = unit.entity_id;
                        garrison_attack_tick = battle->completed_tick();
                    }
                }
            }
            if (!journal) {
                expect(reference == hashes, "station-defence diagnostics do not change any campaign/script state hash");
                continue;
            }
            std::vector<std::string> defence_trace;
            std::size_t defence_rejections{};
            for (const auto& event : journal->plans) {
                if (event.player == 2 && event.goal == "DEFEND_SPACE_STATION" && event.event == "started") defence_started = true;
                if (event.player == 2 && event.goal == "SPACE_SCOUT" && event.event == "order"
                    && event.detail.find("[200]") != std::string::npos) scout_took_fleet = true;
                if (event.player == 2 && event.goal == "DEFEND_SPACE_STATION") {
                    defence_trace.push_back(std::to_string(event.tick) + " " + event.target + " " + event.event + " " + event.detail);
                    if (event.event == "rejected" && event.detail.starts_with("nonpositive authored desire")) {
                        ++defence_rejections;
                        expect(event.detail.find("DISTANCETONEARESTENEMY") != std::string::npos
                            && event.detail.find("FUNCTION_SHOULD_BURN_UNITS_SPACE.EVALUATE") != std::string::npos
                            && event.detail.find(" raw=") != std::string::npos && event.detail.find(" adjusted=") != std::string::npos,
                            "station-defence rejection records actual distance, burn and proposal values");
                    }
                }
                if (workers == 1) std::cout << "GARRISON_TRACE campaign=" << campaign_context << ' '
                    << event.tick << ' ' << event.player << ' '
                    << event.goal << ' ' << event.target << ' ' << event.plan << ' ' << event.event << ' ' << event.detail << '\n';
            }
            std::cout << "GARRISON_RESULT campaign=" << campaign_context << " workers=" << workers << " defence=" << defence_started
                << " fleet_attack=" << fleet_attacked << " spawned_attack=" << spawned_attacked
                << " fleet_tick=" << fleet_attack_tick << " spawned_id=" << engaged_garrison
                << " spawned_tick=" << garrison_attack_tick << " garrison_ids=" << garrison_ids.size() << '\n';
            // WAS-10, GS-04: absent resource types must not poison the burn
            // equation and block the authored station-defence proposal.
            // PE-25: the skirmish context fogs the AI's unseen cells, so the stock scouting goal takes the lone
            // free cruiser at once and it is away scouting, not behind its station. The GC run journals no
            // scouting goal, so the fleet stays and defends; the station-spawned garrison defends in both.
            if (campaign_context) expect(fleet_attacked, "fleet behind its station receives an attack within 1800 frames");
            else expect(scout_took_fleet, "skirmish context: the scouting goal journals an order for the fleet");
            if (campaign_context) expect(spawned_attacked, "station-spawned GC garrison receives an attack within 1800 frames");
            expect(defence_started, "stock GC and skirmish contexts start their authored station-defence plan");
            expect(defence_rejections > 0, "stock station-defence fixture journals its nonpositive authored desire");
            if (workers == 1) { reference = std::move(hashes); defence_reference = std::move(defence_trace); }
            else {
                expect(reference == hashes, "GC garrison engagement is deterministic on 1/2/4/8 workers");
                expect(defence_reference == defence_trace, "station-defence proposal diagnostics are deterministic on 1/2/4/8 workers");
            }
        }
    }
}

void stock_scene_relation_graphs(const data::galactic::GalacticData& data, const vfs::Vfs& files, const data::Catalog& catalog) {
    auto tables = tables_for_entry();
    auto modifier = tables.units.front(); modifier.id = "SyntheticSceneOwnerModifier";
    modifier.production.upgrade_object = true;
    std::vector<campaign::CampaignPlayerBinding> bindings;
    auto input = entry_inputs(tables); input.structures.clear(); input.riders.clear(); input.types[0].escorts.clear(); input.sides.clear();
    for (const auto& faction : data.factions) {
        const auto id = static_cast<gc::PlayerId>(bindings.size() + 1);
        bindings.push_back({{id, id, 0}, faction.name, true});
        input.sides.push_back({id, faction.name, whole(1), false});
        if (faction.benefits_from_corruption.value_or(false)) {
            if (!modifier.affiliation.empty()) modifier.affiliation += ',';
            modifier.affiliation += faction.name;
            input.upgrade_players.push_back({id, faction.name, true, {id}, {}, {modifier.id}, {}});
        }
    }
    tables.units.push_back(modifier);
    const auto relationships = take(campaign::prepare_initial_campaign_relations(data, bindings));
    for (std::size_t i = 0; i < relationships.control.size(); ++i) {
        const auto& r = relationships.control[i]; input.relations.push_back({r.player, r.other, r.allied, relationships.placement[i].enemy});
    }
    std::map<std::string, skirmish::StartInputs> maps;
    std::set<std::tuple<std::string, std::uint32_t, gc::PlayerId, gc::PlayerId>> covered;
    std::size_t references{}, refusals{}, generic_locations{}, asymmetric_cases{}, placements{};
    for (const auto& campaign_data : data.campaigns) for (const auto& location : campaign_data.planets) {
        const auto* planet = data.planet(location);
        if (!planet || planet->space_tactical_map.empty()) { ++generic_locations; continue; } // WGT-55/56 producer seam
        auto name = planet->space_tactical_map;
        if (!std::string_view(name).starts_with("Data/Art/Maps/") && !std::string_view(name).starts_with("data/art/maps/")) name = "Data/Art/Maps/" + name;
        const auto path = take(vfs::canonicalize(name));
        if (!maps.contains(path)) {
            skirmish::Fixture fixture; fixture.map = path;
            auto map = take(skirmish::read_start_inputs(fixture, files, catalog, tables));
            placements += map.placements.size(); maps.emplace(path, std::move(map));
        }
        input.map = maps.at(path);
        const auto maximum = planet->max_space_base.value_or(0);
        if (maximum < 0 || maximum > std::numeric_limits<std::uint32_t>::max()) throw std::runtime_error("invalid authored space base bound in census");
        for (std::int64_t level = 0; level <= maximum; ++level) for (const auto& invader : bindings) for (const auto& defender : bindings) {
            if (invader.player.player_id == defender.player.player_id || data.faction(invader.faction)->is_neutral.value_or(false)
                || data.faction(defender.faction)->is_neutral.value_or(false)) continue;
            ++references;
            const auto state = std::tuple{path, static_cast<std::uint32_t>(level), invader.player.player_id, defender.player.player_id};
            if (!covered.insert(state).second) continue;
            campaign::ConflictRecord record; record.id = 90; record.map_identity = input.map.map;
            record.invader = invader.player.player_id; record.defender = defender.player.player_id; record.station_level = static_cast<std::uint32_t>(level);
            const auto enemy = [&](gc::PlayerId a, gc::PlayerId b) {
                const auto at = std::find_if(input.relations.begin(), input.relations.end(), [&](const auto& r) { return r.player == a && r.other == b; });
                return at != input.relations.end() && at->enemy;
            };
            asymmetric_cases += enemy(record.invader, record.defender) != enemy(record.defender, record.invader);
            const auto projected = campaign::prepare_space_entry(record, input, 100, 17);
            if (!projected) ++refusals;
            expect(static_cast<bool>(projected), "stock map relationship admission: " + campaign_data.name + " " + path
                + " " + invader.faction + " versus " + defender.faction + " level=" + std::to_string(level)
                + (projected ? "" : " " + projected.error().message));
        }
    }
    expect(!covered.empty() && placements > 0 && asymmetric_cases > 0 && refusals == 0,
        "stock admission census includes real placements, NPC/asymmetric pairs and zero refusals");
    std::cout << "WGT-123 stock admission cases=" << covered.size() << " references=" << references << " campaigns=" << data.campaigns.size()
        << " maps=" << maps.size() << " placements=" << placements << " asymmetric=" << asymmetric_cases
        << " generic_locations=" << generic_locations << " refusals=" << refusals << '\n';
}

void installed_commanders(const campaign::CampaignSetupPlan& plan, const units::GalacticTypeTable& types,
    const data::galactic::GalacticData& authored, const std::shared_ptr<const campaign::StockSpaceEntry>& provider) {
    const auto id = [&](std::string_view name) {
        for (const auto& binding : plan.type_bindings()) if (binding.original_type == name) return binding.id;
        throw std::runtime_error("missing commander fixture binding");
    };
    campaign::StartingForceInputs creation;
    creation.types = types; creation.bindings.assign(plan.type_bindings().begin(), plan.type_bindings().end());
    creation.relations = take(campaign::prepare_initial_campaign_relations(authored,plan.player_bindings())).placement;
    for (const auto& binding : creation.bindings) {
        const auto source = take(units::resolve_initial_galactic_type(types, binding.original_type));
        creation.runtime_types.push_back({binding.id, false, source.always_spawn_in_orbit.value_or(false), {}});
        if (std::find(source.behavior.begin(), source.behavior.end(), "FLEET") != source.behavior.end()) creation.fleet_type = binding.id;
        if (std::find(source.behavior.begin(), source.behavior.end(), "SQUADRON") != source.behavior.end()) creation.squadron_type = binding.id;
    }
    const auto nested = take(campaign::prepare_nested_creation(creation));
    std::vector<std::string> reference;
    for (const auto workers : {1U,2U,4U,8U}) {
        const platform::ThreadWorkerAdapter executor(workers);
        gc::GalacticSetup setup; setup.seed = 17; setup.content_identity = plan.galaxy().content_identity;
        setup.players = plan.galaxy().players; setup.seats = plan.galaxy().seats; setup.planets = plan.galaxy().planets;
        setup.planets.front().owner = 2;
        const auto planet_id = setup.planets.front().id;
        setup.fleets = {{10,1,planet_id,{{100,id("Corellian_Corvette")},{101,id("Nebulon_B_Frigate")}}}};
        setup.movement.emplace(); setup.movement->mode_modifier = whole(1); setup.fleet_control.emplace();
        gc::PoliticalControlSetup control; control.max_ground_forces = 10;
        gc::ControlPlanet presence; presence.planet = planet_id; presence.surface_accessible = true; control.planets.push_back(presence);
        std::vector<sim::EntityId> commanders;
        sim::EntityId next = 300;
        for (unsigned count = 0; count < 2; ++count) {
            // This is the exact nested-company allocator called by GC production completion.
            const auto made = take(gc::place_nested_force(nested,id("Fleet_Com_Rebel_Team"),1,planet_id,next,
                setup.fleets,*setup.movement,control));
            expect(made.fleets.size()==1 && made.landed.empty() && made.contents.size()==1,
                "stock commander production creates an orbital company transport");
            commanders.push_back(made.contents.front().children.front().id);
            setup.fleets.insert(setup.fleets.end(),made.fleets.begin(),made.fleets.end());
            setup.movement->contents.insert(setup.movement->contents.end(),made.contents.begin(),made.contents.end()); next=made.next_id;
        }
        // Production creates the companies in their own orbit before the opposing
        // fleet is introduced for the tactical admission fixture.
        setup.fleets.push_back({11,2,planet_id,{{200,id("Tartan_Patrol_Cruiser")}}});
        std::sort(setup.fleets.begin(),setup.fleets.end(),[](const auto&a,const auto&b){return a.id<b.id;});
        for (const auto& type : nested.types) {
            const bool transport=type.role==gc::NestedCreationRole::transport;
            setup.fleet_control->types.push_back({type.type,transport,true,false});
            setup.movement->types.push_back({type.type,whole(1),{},0,true,false,false,false,transport});
        }
        for(const auto& player:setup.players) {
            setup.movement->players.push_back({player.player_id,whole(1),{},false});
            for(const auto& planet:setup.planets) setup.movement->access.push_back({player.player_id,planet.id,true,false});
        }
        for(const auto& planet:setup.planets) setup.movement->planets.push_back({planet.id,{},false});
        setup.rules.maximum_fleet_movement_distance=whole(10000);
        setup.player_economy=gc::PlayerEconomySetup{{{1,whole(10000),whole(100000),0,5},{2,whole(10000),whole(100000),0,5},
            {3,whole(10000),whole(100000),0,5},{4,{},whole(100000),0,5}}};
        auto galaxy=take(gc::GalacticSession::create(setup));
        campaign::ConflictRecord record; record.id=900; record.planet=planet_id; record.invader=1; record.defender=2;
        record.seats={{{1},1},{{2},2}};
        for(const auto& location:plan.locations()) if(location.planet && location.planet->id==planet_id)
            record.map_identity=authored.planet(location.original_type)->space_tactical_map;
        for(const auto& fleet:setup.fleets) for(const auto& member:fleet.members) record.forces.push_back({member.id,member.type,fleet.owner,fleet.id});
        std::sort(record.forces.begin(),record.forces.end(),[](const auto&a,const auto&b){return a.id<b.id;});
        auto resolved=take(provider->resolve(record,*galaxy.snapshot(),901));
        for(const auto commander:commanders) {
            const auto force=std::find_if(resolved.conflict.forces.begin(),resolved.conflict.forces.end(),[&](const auto& row){return row.id==commander;});
            expect(force!=resolved.conflict.forces.end() && force->role==campaign::ForceRole::rider && force->carrier==101,
                "company-created stock commanders both attach to the largest initial source ship");
        }
        resolved.content.victory={}; resolved.content.motion.squadrons={};
        auto live=take(tt::TacticalSession::create(resolved.conflict.tactical,resolved.content));
        const auto live_units = live.units();
        for(const auto ship:{100U,101U}) {
            const auto unit=std::find_if(live_units.begin(),live_units.end(),[&](const auto& row){return row.entity_id==ship;});
            const auto sensor=std::find_if(resolved.content.sensors.begin(),resolved.content.sensors.end(),[&](const auto& row){return row.type_id==unit->type_id;});
            const auto instance=std::find_if(live.snapshot()->instances().begin(),live.snapshot()->instances().end(),[&](const auto& row){return row.entity_id==ship;});
            expect(instance->reveal_range==take(sim::math::multiply(sensor->reveal_range,Fixed::from_ratio(3,2).value())),
                "two stock commanders activate one authored reveal multiplier across their fleet");
            if(ship==101) expect(instance->contained.size()==2,"snapshot retains both hidden commander identities on the visible flagship");
        }
        const auto commander_type = skirmish::type_id("Generic_Fleet_Commander_Rebel");
        expect(std::any_of(resolved.content.economy.command_bonuses.begin(),resolved.content.economy.command_bonuses.end(),
            [&](const auto& profile){return profile.type==commander_type && profile.battlefield && !profile.all_allies
                && profile.bonus.percentages[4]==Fixed::from_ratio(1,4).value() && profile.bonus.stacking_category==0;}),
            "stock commander XML binds the owner-only automatic defence source in category zero");
        const auto saved=take(live.save_checkpoint_state()); auto restored=take(tt::TacticalSession::create(resolved.conflict.tactical,resolved.content));
        check(restored.load_checkpoint_state(saved));
        const auto hashes=std::vector<std::string>{take(live.step(executor)).state_sha256,take(restored.step(executor)).state_sha256};
        expect(hashes[0]==hashes[1],"stock commander sources and presentation identities restore without reattachment");
        if(reference.empty()) reference=hashes; else expect(reference==hashes,"stock company-to-battle commander path agrees on 1/2/4/8 workers");
    }
}

void installed_layer_services(const vfs::Vfs& files, const data::Catalog& catalog,
    data::galactic::GalacticData authored, const units::GalacticTypeTable& types,
    campaign::CampaignSetupOptions options, const bool multiplayer_difficulty) {
    auto source = *authored.campaign("Sandbox_Equal_Footing_Empire");
    source.name = "LayerServicesFixture";
    source.locations = source.planets = {"Shola", "Kamino"};
    source.trade_routes.clear();
    source.home_locations = {{"Rebel", "Shola"}, {"Empire", "Kamino"}};
    source.starting_active_player = "Rebel";
    source.starting_forces = {{"Rebel", "Shola", "R_Ground_Barracks"}, {"Empire", "Kamino", "E_Ground_Barracks"},
        {"Rebel", "Shola", "Corellian_Corvette"}, {"Empire", "Shola", "Tartan_Patrol_Cruiser"}};
    source.special_case_production.clear(); source.corruption_level_overrides.clear();
    authored.campaigns.push_back(std::move(source));
    options.seats.push_back({gc::SeatId{3}, 3, multiplayer_difficulty ? gc::SeatKind::human : gc::SeatKind::ai, 2, true,
        multiplayer_difficulty ? 3U : 0U});
    if (multiplayer_difficulty) {
        options.mode = campaign::CampaignSetupMode::multiplayer; options.solo_reference_human.reset();
        for (auto& faction : authored.factions) {
            faction.multiplayer_campaign_heroes.clear();
            if (faction.name == "Rebel") faction.basic_ai.clear();
        }
        // An explicitly human faction needs no tactical AI declaration to enter MP.
    }
    const auto difficulty = multiplayer_difficulty ? "Hard_Default" : "Normal_Default";
    const auto plan = take(campaign::plan_live_campaign_setup(files, authored, types, "LayerServicesFixture", options, difficulty));
    const auto services = take(campaign::prepare_live_campaign_services(files, catalog, authored, types, plan, difficulty));
    const auto provider = take(campaign::prepare_stock_space_entry(files, catalog, authored, types, plan, difficulty));
    const auto location = std::find_if(plan.locations().begin(), plan.locations().end(), [](const auto& row) {
        return row.original_type == "Shola" && row.planet;
    });
    if (location == plan.locations().end()) throw std::runtime_error("stock layer fixture has no battle location");
    for (const auto& [layer, ai_parent_queries] : std::array{
        std::pair{campaign::BattleLayer::space, false},
        std::pair{campaign::BattleLayer::land, false},
        std::pair{campaign::BattleLayer::space, true}}) {
        auto root = take(campaign::CampaignRoot::create(plan, services));
        check(campaign::configure_live_campaign_conflicts(root, files, catalog, authored, types, provider));
        auto& game = *root.game();
        const auto snapshot = game.galaxy().snapshot();
        campaign::ConflictRecord record;
        record.id = game.galaxy().next_entity_id(); record.planet = location->planet->id;
        record.invader = 1; record.defender = 2; record.seats = {{{1}, 1}, {{2}, 2}};
        record.map_identity = authored.planet("Shola")->space_tactical_map;
        for (const auto& fleet : snapshot->fleets()) if (fleet.orbit == record.planet && (fleet.owner == 1 || fleet.owner == 2))
            for (const auto& member : fleet.members) record.forces.push_back({member.id, member.type, fleet.owner, fleet.id});
        std::sort(record.forces.begin(), record.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        expect(record.forces.size() == 2, "stock layer fixture retains both authored forces");
        auto entry = take(provider->resolve(record, *snapshot, record.id + 1));
        if (!multiplayer_difficulty)
            expect(entry.conflict.tactical.campaign && entry.conflict.tactical.campaign->difficulty.empty(),
                "WGT-128: a Normal campaign's AI side is not scaled (its adjustment is neutral)");
        if (multiplayer_difficulty) {
            const auto& slots = entry.conflict.tactical.skirmish->slots;
            const auto ai = std::find_if(slots.begin(), slots.end(), [](const auto& slot) { return slot.player == 2; });
            expect(ai != slots.end() && !ai->human && ai->difficulty == tt::AiLevel::hard,
                "D10 agreed authored campaign difficulty is frozen in the AI conflict replay slot");
            // WGT-128: the AI side fights at that level: the record carries its Hard scales and the battle content binds them.
            const auto& scales = entry.conflict.tactical.campaign->difficulty;
            const auto near = [](const eawr::sim::math::Fixed value, const std::int64_t numerator, const std::int64_t denominator) {
                return std::llabs(value.raw() - eawr::sim::math::Fixed::scale * numerator / denominator) <= 1;
            };
            const auto hard = std::find_if(scales.begin(), scales.end(), [](const auto& row) { return row.player == 2; });
            expect(hard != scales.end() && near(hard->health, 3, 4) && near(hard->shield, 1, 2) && near(hard->damage, 9, 5),
                "WGT-128: the AI side's Hard health, shield and damage scales are recorded");
            expect(entry.content.durability.difficulty == scales, "WGT-128: the battle content binds the recorded scales");
            {
                // #12688: the AI of a battle just entered takes the entry's own unit tables and their identity. Deriving and
                // hashing them again cost a second and compared two results of one computation, which refused the battle.
                const bool profiled = gc_profile::enabled.exchange(true, std::memory_order_relaxed);
                const auto before = gc_profile::snapshot();
                const auto prepared = provider->prepare_ai(entry.conflict);
                const auto work = gc_profile::difference(before, gc_profile::snapshot());
                gc_profile::enabled.store(profiled, std::memory_order_relaxed);
                expect(static_cast<bool>(prepared), "a battle just entered prepares its AI");
                expect(work[static_cast<std::size_t>(gc_profile::Phase::id_encode)].calls == 0,
                    "a battle just entered prepares its AI without hashing its unit tables again");
            }
            const auto view = take(provider->presentation(entry.conflict, entry.content));
            const auto prepared_ai = std::find_if(view->start->players.begin(), view->start->players.end(),
                [](const auto& player) { return player.player.player_id == 2; });
            expect(prepared_ai != view->start->players.end() && !prepared_ai->human && prepared_ai->difficulty == tt::AiLevel::hard,
                "D10 presentation and restored AI setup read the recorded difficulty");
            // D9 / WGM-47: the vote deadline is the mounted XML constant converted at 30 Hz, never a hardcoded 450.
            expect(game.recording().multiplayer_vote_timeout == std::optional<std::uint64_t>{450},
                "stock Battle_Pending_Timeout_Seconds (15 s) configures the 450-tick multiplayer vote of a setup without a lobby value");
            auto modded = authored;
            for (auto& constant : modded.constants) if (constant.tag == "Battle_Pending_Timeout_Seconds") constant.text = "7";
            auto modded_root = take(campaign::CampaignRoot::create(plan, services));
            check(campaign::configure_live_campaign_conflicts(modded_root, files, catalog, modded, types, provider));
            expect(modded_root.game()->recording().multiplayer_vote_timeout == std::optional<std::uint64_t>{210},
                "a mod's Battle_Pending_Timeout_Seconds retunes the multiplayer vote deadline of a setup without a lobby value");
            return;
        }
        // Relabeling a retained space entry must not supply a land provider.
        entry.conflict.layer = layer;
        std::size_t parent_preparations{};
        if (ai_parent_queries) {
            check(game.add_conflict_parent_queries(campaign::BattleLayer::space,
                [&parent_preparations, id = entry.conflict.id](const campaign::ConflictRecord& context) {
                    ++parent_preparations;
                    expect(context.id == id && context.layer == campaign::BattleLayer::space,
                        "AI-on parent queries receive the stock space conflict identity");
                    return campaign::GalacticParentQuery([](std::string_view, tt::PlayerId)
                        -> std::optional<script::numeric::LuaNumber> { return {}; });
                }));
            expect(game.has_conflict_parent_queries(campaign::BattleLayer::space)
                && !game.has_conflict_parent_queries(campaign::BattleLayer::land),
                "AI-on stock fixture binds the space parent-query slot");
        }
        auto staged = game.stage_battle(entry.conflict, entry.content);
        if (layer == campaign::BattleLayer::land) {
            expect(!staged && staged.error().code == campaign::unavailable_conflict_tactical
                && staged.error().message == "land tactical provider is unavailable",
                "stock land child requests receive the dispatcher's named refusal");
            expect(!game.battle() && parent_preparations == 0, "land refusal never constructs a space child host");
            continue;
        }
        check(std::move(staged));
        if (ai_parent_queries) expect(parent_preparations == 1,
            "AI-on stock space staging reaches the bound parent-query factory exactly once");
        expect(!game.battle(), "space layer stages its retained script host before activation");
    }
}

// #10368: a seat leaves a multiplayer campaign, its faction goes to the AI, and another human attacks or is attacked by it.
// The human gets the ordinary Fight / Auto-resolve prompt and Fight stages the battle: nothing sends the conflict to the solver.
struct DepartureCase {
    const char* name;
    std::uint32_t leaver; // the seat that leaves
    std::uint32_t voter;  // the human seat that answers Fight
    gc::PlayerId invader, defender;
};

void installed_departed_faction(const vfs::Vfs& files, const data::Catalog& catalog,
    data::galactic::GalacticData authored, const units::GalacticTypeTable& types, campaign::CampaignSetupOptions options) {
    auto source = *authored.campaign("Sandbox_Equal_Footing_Empire");
    source.name = "DepartedFactionFixture";
    source.locations = source.planets = {"Shola", "Kamino"};
    source.trade_routes.clear();
    source.home_locations = {{"Rebel", "Shola"}, {"Empire", "Kamino"}};
    source.starting_active_player = "Rebel";
    source.starting_forces = {{"Rebel", "Shola", "Corellian_Corvette"}, {"Empire", "Shola", "Tartan_Patrol_Cruiser"}};
    source.special_case_production.clear(); source.corruption_level_overrides.clear();
    authored.campaigns.push_back(std::move(source));
    for (auto& faction : authored.factions) faction.multiplayer_campaign_heroes.clear();
    options.mode = campaign::CampaignSetupMode::multiplayer; options.solo_reference_human.reset();
    // Three human factions and a co-op mate of the first, as a lobby seats them: a held faction has no AI seat.
    options.seats = {{{1}, 1, gc::SeatKind::human, 0, true, 1}, {{2}, 2, gc::SeatKind::human, 1, true, 2},
        {{3}, 3, gc::SeatKind::human, 2, true, 3}, {{4}, 1, gc::SeatKind::human, 3, true, 1}};
    sim::galactic::SeatControlSetup control;
    control.teams = {{1, {1}, false}, {2, {2}, false}, {3, {3}, false}};
    for (gc::PlayerId player = 1; player <= 4; ++player) {
        gc::FactionController row; row.player = player;
        row.kind = player <= 3 ? gc::FactionControl::human : gc::FactionControl::ai;
        control.controllers.push_back(row);
    }
    options.seat_control = std::move(control);
    const auto difficulty = "Normal_Default";
    const auto plan = take(campaign::plan_live_campaign_setup(files, authored, types, "DepartedFactionFixture", options, difficulty));
    const auto services = take(campaign::prepare_live_campaign_services(files, catalog, authored, types, plan, difficulty));
    const auto provider = take(campaign::prepare_stock_space_entry(files, catalog, authored, types, plan, difficulty));
    const auto location = std::find_if(plan.locations().begin(), plan.locations().end(), [](const auto& row) {
        return row.original_type == "Shola" && row.planet;
    });
    if (location == plan.locations().end()) throw std::runtime_error("departed faction fixture has no battle location");
    const eawr::sim::InlineExecutor executor;
    for (const DepartureCase& test : {DepartureCase{"the departed faction defends", 2, 1, 1, 2},
             DepartureCase{"the departed faction attacks", 2, 1, 2, 1},
             DepartureCase{"the voter's co-op mate departed", 1, 4, 1, 2},
             DepartureCase{"the enemy departed, co-op voter", 2, 4, 1, 2}}) {
        const std::string label = std::string("#10368 ") + test.name + ": ";
        auto root = take(campaign::CampaignRoot::create(plan, services));
        check(campaign::configure_live_campaign_conflicts(root, files, catalog, authored, types, provider));
        auto& game = *root.game();
        std::uint64_t sequence{};
        const auto order = [&](const std::uint32_t seat, gc::CommandPayload payload) {
            check(game.submit({{game.galaxy().snapshot()->completed_tick(), {seat}, ++sequence}, std::move(payload)}));
        };
        std::string diagnostics;
        const auto step = [&] {
            const auto tick = take(game.step(executor));
            for (const auto& note : tick.diagnostics) diagnostics += note.code + ": " + note.message + "\n";
        };
        step();
        order(test.leaver, gc::SeatLeave{});
        step();
        const auto snapshot = game.galaxy().snapshot();
        campaign::ConflictRecord record;
        record.id = game.galaxy().next_entity_id(); record.planet = location->planet->id;
        record.invader = test.invader; record.defender = test.defender;
        record.map_identity = authored.planet("Shola")->space_tactical_map;
        record.tactical.content_identity = plan.galaxy().content_identity;
        record.tactical.first_free_entity_id = record.id + 1;
        for (const auto& seat : snapshot->seats()) if (seat.active)
            record.seats.push_back({seat.seat_id, seat.player == test.invader || seat.player == test.defender ? seat.player : 0});
        for (const auto& fleet : snapshot->fleets()) if (fleet.orbit == record.planet)
            for (const auto& member : fleet.members) record.forces.push_back({member.id, member.type, fleet.owner, fleet.id});
        std::sort(record.forces.begin(), record.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        check(game.queue_conflict(record, {campaign::ConflictRoute::vote, false}));
        for (int i = 0; i < 5; ++i) step();
        const auto prompt = game.pending_conflict_view(gc::SeatId{test.voter});
        expect(prompt && prompt->arbitration.route == campaign::ConflictRoute::vote, label + "the human gets the battle prompt");
        order(test.voter, gc::BattleChoice{record.id, true});
        for (int i = 0; i < 40; ++i) step();
        expect(bool(game.battle()), label + "Fight stages the battle");
        std::cout << label << "battle " << bool(game.battle()) << '\n' << diagnostics;
    }
}

// #10600: a player drops while a battle runs. The AI takes the side over as it does a side that was AI from the start, both
// games (1 and 4 workers) agree every tick, a co-op mate keeps the side without AI, a saved game continues the same way and a
// rejoin does no harm: the AI keeps the battle and the player has the faction back after it.
struct DropCase {
    const char* name;
    bool coop;                // seat 4 is a second Rebel player
    std::uint32_t leaver;     // the seat that drops
    bool empire_invades;      // else the Empire defends with its starbase
    bool rejoin;
    bool third{};  // #10601: seat 3 is a third human who stays out of the battle and watches
    bool stays{};  // #10601: nobody drops; the battle is fought out and its play is written down
    bool passive{}; // #10602: the side's rule leaves a departed faction passive
    bool finish{};  // #10602: after drop, rejoin and drop again the battle is fought out and the player rejoins after it
};

// #10601: what a battle did, without the seat bookkeeping (controllers, command origin): units, hulls and shields, ledgers, orders.
struct PlayDigest {
    std::uint64_t value{14695981039346656037ULL};
    void put(const std::uint64_t word) {
        for (int i = 0; i < 8; ++i) { value ^= (word >> (i * 8)) & 0xffU; value *= 1099511628211ULL; }
    }
    void put(const sim::math::Fixed number) { put(static_cast<std::uint64_t>(number.raw())); }
    void frame(const tt::TacticalSession& battle) {
        put(battle.completed_tick());
        for (const auto& unit : battle.snapshot()->instances()) {
            put(unit.entity_id); put(unit.type_id); put(unit.owner);
            for (const auto& row : unit.fixed_transform.rows) for (const auto cell : row) put(cell);
            if (unit.durability) { put(unit.durability->hull); put(unit.durability->shields.value_or(sim::math::Fixed{})); }
        }
        for (const auto& row : battle.ledgers()) {
            put(row.player); put(row.credits);
            for (const auto type : row.pool) put(type);
            for (const auto& queue : row.queues) for (const auto& entry : queue) { put(entry.type); put(entry.complete_frame); }
        }
    }
    void orders(const tt::TacticalSession& battle) {
        for (const auto& command : battle.executed_commands()) {
            put(command.key.tick); put(command.key.player_id); put(command.payload.index());
            for (const auto unit : command.units) put(unit);
        }
    }
};

void installed_drop_in_battle(const vfs::Vfs& files, const data::Catalog& catalog,
    const data::galactic::GalacticData& authored_in, const units::GalacticTypeTable& types, const campaign::CampaignSetupOptions& base,
    const DropCase& test) {
    auto authored = authored_in;
    auto source = *authored.campaign("Sandbox_Equal_Footing_Empire");
    source.name = "DropInBattleFixture";
    source.locations = source.planets = {"Shola", "Kamino"};
    source.trade_routes.clear();
    source.home_locations = {{"Rebel", "Kamino"}, {"Empire", "Shola"}};
    source.starting_active_player = "Rebel";
    // The starbase is the defender's.
    source.starting_forces = {test.empire_invades ? std::decay_t<decltype(source.starting_forces.front())>{"Rebel", "Shola", "Rebel_Star_Base_1"}
                                                  : std::decay_t<decltype(source.starting_forces.front())>{"Empire", "Shola", "Empire_Star_Base_1"}};
    for (int i = 0; i < 8; ++i) source.starting_forces.push_back({"Empire", "Shola", "Victory_Destroyer"});
    for (int i = 0; i < 3; ++i) source.starting_forces.push_back({"Rebel", "Shola", "Alliance_Assault_Frigate"});
    source.special_case_production.clear(); source.corruption_level_overrides.clear();
    authored.campaigns.push_back(std::move(source));
    for (auto& faction : authored.factions) faction.multiplayer_campaign_heroes.clear();
    auto options = base;
    options.mode = campaign::CampaignSetupMode::multiplayer; options.solo_reference_human.reset();
    options.seats = {{{1}, 1, gc::SeatKind::human, 0, true, 1}, {{2}, 2, gc::SeatKind::human, 1, true, 2},
        {{3}, 3, test.third ? gc::SeatKind::human : gc::SeatKind::ai, 2, true, test.third ? 3U : 0U}};
    if (test.coop) options.seats.push_back({{4}, 1, gc::SeatKind::human, 3, true, 1});
    sim::galactic::SeatControlSetup control;
    control.teams = {{1, {1}, false}, {2, {2}, false}};
    if (test.third) control.teams.push_back({3, {3}, false});
    for (gc::PlayerId player = 1; player <= 4; ++player) {
        gc::FactionController row; row.player = player;
        row.kind = player <= (test.third ? 3U : 2U) ? gc::FactionControl::human : gc::FactionControl::ai;
        if (test.passive && player == (test.leaver == 2 ? 2U : 1U)) row.dropout = gc::FactionControl::passive;
        control.controllers.push_back(row);
    }
    options.seat_control = std::move(control);
    const auto difficulty = "Normal_Default";
    const auto plan = take(campaign::plan_live_campaign_setup(files, authored, types, "DropInBattleFixture", options, difficulty));
    const auto services = take(campaign::prepare_live_campaign_services(files, catalog, authored, types, plan, difficulty));
    const auto provider = take(campaign::prepare_stock_space_entry(files, catalog, authored, types, plan, difficulty));
    const auto adapters = take(campaign::make_stock_auto_resolver(files, catalog, authored, types, plan));
    const auto location = std::find_if(plan.locations().begin(), plan.locations().end(), [](const auto& row) {
        return row.original_type == "Shola" && row.planet;
    });
    if (location == plan.locations().end()) throw std::runtime_error("drop fixture has no battle location");
    const std::string label = std::string("#10600 ") + test.name + ": ";
    auto one = take(campaign::CampaignRoot::create(plan, services));
    auto four = take(campaign::CampaignRoot::create(plan, services));
    for (auto* root : {&one, &four}) check(campaign::configure_live_campaign_conflicts(*root, files, catalog, authored, types, provider));
    const platform::ThreadWorkerAdapter single(1), parallel(4);
    std::vector<campaign::GameSession*> games{one.game(), four.game()};
    std::uint64_t sequence{};
    const auto order = [&](const std::uint32_t seat, const gc::CommandPayload& payload) {
        ++sequence;
        for (auto* game : games) check(game->submit({{game->completed_tick(), {seat}, sequence}, payload}));
    };
    std::string diagnostics;
    bool diverged{};
    const auto step = [&] {
        const auto a = take(games[0]->step(single));
        for (const auto& note : a.diagnostics) diagnostics += note.code + ": " + note.message + "\n";
        for (std::size_t i = 1; i < games.size(); ++i) {
            const auto b = take(games[i]->step(parallel));
            diverged = diverged || a.state_hash.get() != b.state_hash.get();
        }
    };
    step();
    const auto snapshot = games[0]->galaxy().snapshot();
    const gc::PlayerId invader = test.empire_invades ? 2 : 1;
    const auto fleet = std::find_if(snapshot->fleets().begin(), snapshot->fleets().end(), [&](const auto& row) {
        return row.owner == invader && row.orbit == location->planet->id;
    });
    if (fleet == snapshot->fleets().end()) throw std::runtime_error("drop fixture has no invading fleet");
    const gc::GalacticEvent event{snapshot->completed_tick(), gc::GalacticEventKind::movement_conflict, {}, fleet->id, 0,
        location->planet->id};
    const auto admitted = take(adapters.admission(*snapshot, event, games[0]->galaxy().next_entity_id()));
    if (!admitted) throw std::runtime_error("drop fixture admits no conflict");
    const auto id = admitted->conflict.id;
    for (auto* game : games) check(game->queue_conflict(admitted->conflict, admitted->arbitration));
    for (int i = 0; i < 5; ++i) step();
    order(1, gc::BattleChoice{id, true});
    step();
    if (games[0]->pending_conflict()) order(2, gc::BattleChoice{id, true});
    for (int i = 0; i < 5; ++i) step();
    if (!games[0]->battle()) { expect(false, label + "the battle opens"); std::cout << diagnostics; return; }
    if (test.third) order(3, gc::JoinBattleSide{id, gc::BattleJoinSide::spectate});
    order(1, gc::BattleViewReady{id}); order(2, gc::BattleViewReady{id});
    if (test.coop) order(4, gc::BattleViewReady{id});
    for (int i = 0; i < 60; ++i) step();
    // The player that is about to drop has an order, a purchase (with a starbase) and a reinforcement (with a pool) running.
    const auto battle_tick = [&] { return games[0]->battle()->completed_tick(); };
    const auto child_order = [&](const std::uint32_t seat, const tt::PlayerId player, std::vector<sim::EntityId> units,
                                 tt::CommandPayload payload) {
        const auto& conflict = *games[0]->conflict();
        tt::PlayerCommand command{{battle_tick(), player, 0}, std::move(units), std::move(payload)};
        if (conflict.tactical.controllers) { command.origin = tt::CommandOrigin::seat; command.issuing_seat = {seat}; }
        const auto body = take(tt::encode_command_body(command, conflict.tactical));
        order(seat, gc::TacticalLayerCommand{id, tt::command_body_opcode(command), body});
    };
    const tt::PlayerId side = test.leaver == 2 ? 2 : test.leaver == 3 ? 3 : 1;
    const auto ledger = [&]() -> const tt::PlayerEconomy* {
        for (const auto& row : games[0]->battle()->ledgers()) if (row.player == side) return &row;
        return nullptr;
    };
    std::vector<sim::EntityId> own;
    for (const auto& unit : games[0]->battle()->snapshot()->instances()) {
        if (unit.owner != side || unit.control != tt::UnitControl::mobile) continue;
        if (unit.controller_seat.value == test.leaver || !games[0]->conflict()->tactical.controllers) own.push_back(unit.entity_id);
    }
    if (!own.empty()) child_order(test.leaver, side, {own.front()}, tt::MovePayload{});
    bool bought{};
    for (const auto& unit : games[0]->battle()->snapshot()->instances()) {
        if (bought || unit.owner != side) continue;
        for (const auto& menu : games[0]->battle()->economy().menus) {
            if (menu.station != unit.type_id || bought) continue;
            for (const auto& option : menu.options) if (games[0]->battle()->build_allowed(side, unit.entity_id, option.type)) {
                child_order(test.leaver, side, {unit.entity_id}, tt::BuyPayload{option.type});
                bought = true; break;
            }
        }
    }
    bool called{};
    if (const auto* row = ledger(); row && !row->pool.empty()) {
        const auto type = row->pool.front();
        const auto token = row->pool_tokens.empty() ? std::uint64_t{} : row->pool_tokens.front();
        for (const auto& unit : games[0]->battle()->snapshot()->instances()) {
            if (called || unit.owner != side) continue;
            for (const int offset : {600, -600, 1200, -1200}) {
                const auto& rows = unit.fixed_transform.rows;
                sim::math::Vec3 point{rows[0][3], rows[1][3], rows[2][3]};
                point.x = sim::math::Fixed::from_raw(point.x.raw() + offset * sim::math::Fixed::scale);
                const auto valid = games[0]->battle()->reinforcement_point(side, type, point);
                if (!valid || !valid.value()) continue;
                child_order(test.leaver, side, {}, tt::ReinforcePayload{type, point, token, {}});
                called = true; break;
            }
        }
    }
    for (int i = 0; i < 3; ++i) step();
    const auto queued = [&] {
        std::size_t count{};
        if (const auto* row = ledger()) for (const auto& queue : row->queues) count += queue.size();
        return count;
    };
    const auto pooled = [&] { const auto* row = ledger(); return row ? row->pool.size() : std::size_t{}; };
    if (test.stays) {
        PlayDigest play;
        for (int i = 0; i < 9000 && games[0]->battle(); ++i) {
            if (i % 900 == 0) for (const std::uint32_t seat : {1U, 2U}) {
                std::vector<sim::EntityId> units;
                std::optional<sim::math::Vec3> target;
                for (const auto& unit : games[0]->battle()->snapshot()->instances()) {
                    const auto& menus = games[0]->battle()->economy().menus;
                    const bool station = std::any_of(menus.begin(), menus.end(), [&](const auto& menu) { return menu.station == unit.type_id; });
                    if (unit.owner == seat && !station) units.push_back(unit.entity_id);
                    if (unit.owner == 3 - seat && !target) {
                        const auto& at = unit.fixed_transform.rows;
                        target = sim::math::Vec3{at[0][3], at[1][3], at[2][3]};
                    }
                }
                if (!units.empty() && target) child_order(seat, seat, std::move(units), tt::AttackMovePayload{*target, {}});
            }
            step();
            if (i % 30 == 0 && games[0]->battle()) play.frame(*games[0]->battle());
            if (i % 900 == 899 && games[0]->battle()) {
                PlayDigest orders = play; orders.orders(*games[0]->battle());
                std::cout << label << "PLAY tick " << battle_tick() << " units " << play.value << " orders " << orders.value
                          << " state " << games[0]->state_sha256() << '\n';
            }
        }
        PlayDigest result = play;
        const auto galaxy = games[0]->galaxy().snapshot();
        for (const auto& fleet : galaxy->fleets()) {
            result.put(fleet.owner); result.put(fleet.orbit);
            for (const auto& member : fleet.members) { result.put(member.id); result.put(member.type); }
        }
        if (const auto* outcome = games[0]->latest_tactical_result()) {
            result.put(outcome->winner);
            for (const auto& force : outcome->forces) { result.put(force.id); result.put(static_cast<std::uint64_t>(force.disposition)); }
        }
        std::cout << label << "PLAY result " << result.value << " running " << bool(games[0]->battle()) << " winner "
                  << (games[0]->latest_tactical_result() ? games[0]->latest_tactical_result()->winner : 0U) << '\n';
        expect(!diverged, label + "1 and 4 workers agree every tick");
        std::cout << diagnostics;
        return;
    }
    // #10670: a save of this battle loaded with the player left out (`leaves`: it held the seat when saved) or back in it.
    const auto load_seating = [&](const bool leaves) {
        const std::string what = label + (leaves ? "loaded without the player: " : "loaded with the player back: ");
        const auto identities = checkpoint::game_identities(plan.galaxy());
        const auto saved = take(checkpoint::save_game_checkpoint(*games[0], identities));
        checkpoint::GameLoadOptions load;
        load.content = [&](const auto& record) { return provider->content(record); };
        load.configure_session = [&](campaign::GameSession& restored) {
            return campaign::configure_live_campaign_conflicts(restored, files, catalog, authored, types, plan, provider);
        };
        const campaign::MpExtraSeat seating{side, {test.leaver}, !leaves, leaves};
        auto first = take(checkpoint::load_game_checkpoint(saved, identities, load, single));
        auto second = take(checkpoint::load_game_checkpoint(saved, identities, load, parallel));
        for (auto* game : {&first.session, &second.session}) check(campaign::admit_mp_extra_seats(*game, std::span(&seating, 1)));
        if (!first.session.battle()) { expect(false, what + "the battle runs at the load"); return; }
        const auto loaded_at = first.session.battle()->completed_tick();
        bool differ{};
        for (int i = 0; i < 900 && first.session.battle(); ++i) {
            const auto a = take(first.session.step(single));
            const auto b = take(second.session.step(parallel));
            differ = differ || a.state_hash.get() != b.state_hash.get();
        }
        expect(!differ, what + "1 and 4 workers agree every tick");
        const auto* battle = first.session.battle();
        if (!battle) { expect(false, what + "the battle still runs"); return; }
        const auto policy = battle->controller_policy();
        const bool active = policy && std::any_of(policy->seats.begin(), policy->seats.end(), [&](const auto& row) {
            return row.seat.value == test.leaver && row.active;
        });
        expect(active == (!leaves && side != 3), what + "the seat's battle row follows the seating");
        if (side == 3) return; // a watcher holds nothing
        const bool mate = test.coop && side == 1;
        const auto controller = first.session.battle_controller(side);
        expect(controller == (!leaves || mate ? gc::FactionControl::human
            : test.passive ? gc::FactionControl::passive : gc::FactionControl::ai), what + "the side's controller");
        std::size_t ai{}, mine{};
        for (const auto& command : battle->executed_commands())
            if (command.key.player_id == side && command.issuing_seat.value == 0 && command.key.tick > loaded_at
                && !std::holds_alternative<tt::BattleControlPayload>(command.payload)) ++ai;
        for (const auto& unit : battle->snapshot()->instances())
            if (unit.owner == side && unit.control == tt::UnitControl::mobile && unit.controller_seat.value == test.leaver) ++mine;
        expect((ai > 0) == (leaves && !mate && !test.passive), what + "AI orders " + std::to_string(ai));
        if (!test.passive) expect((mine > 0) == !leaves, what + "units held " + std::to_string(mine));
    };
    load_seating(true);
    const auto queued_before = queued(), pooled_before = pooled();
    const auto dropped_at = battle_tick();
    order(test.leaver, gc::SeatLeave{});
    for (int i = 0; i < 3; ++i) step();
    const auto queued_after = queued();
    expect(queued_after >= queued_before, label + "the running purchase survives the drop");
    const bool mate_left = test.coop && side == 1;
    std::size_t ai_orders{}, ai_buys{}, ai_reinforcements{};
    std::uint64_t ai_since = dropped_at;
    const auto count_ai = [&] {
        ai_orders = ai_buys = ai_reinforcements = 0;
        if (!games[0]->battle()) return;
        for (const auto& command : games[0]->battle()->executed_commands()) {
            if (command.key.player_id != side || command.issuing_seat.value != 0 || command.key.tick <= ai_since
                || std::holds_alternative<tt::BattleControlPayload>(command.payload)) continue;
            ++ai_orders;
            ai_buys += std::holds_alternative<tt::BuyPayload>(command.payload) ? 1U : 0U;
            ai_reinforcements += std::holds_alternative<tt::ReinforcePayload>(command.payload) ? 1U : 0U;
        }
    };
    // Save and reload: the restored game continues exactly as the uninterrupted one.
    const auto reload = [&](const std::string& when) {
        const auto identities = checkpoint::game_identities(plan.galaxy());
        const auto saved = take(checkpoint::save_game_checkpoint(*games[0], identities));
        checkpoint::GameLoadOptions load;
        load.content = [&](const auto& record) { return provider->content(record); };
        load.configure_session = [&](campaign::GameSession& restored) {
            return campaign::configure_live_campaign_conflicts(restored, files, catalog, authored, types, plan, provider);
        };
        auto restored = take(checkpoint::load_game_checkpoint(saved, identities, load, parallel));
        games.push_back(&restored.session);
        expect(restored.session.state_sha256() == games[0]->state_sha256(), label + "the game loaded " + when + " equals the saved one");
        for (int i = 0; i < 90 && games[0]->battle(); ++i) step();
        expect(!diverged, label + "the game loaded " + when + " continues as the uninterrupted one");
        games.pop_back();
    };
    if (test.rejoin) {
        // #10602: the player rejoins while the battle runs and takes the side back from the AI.
        for (int i = 0; i < 300; ++i) step();
        order(test.leaver, gc::SeatRejoin{});
        for (int i = 0; i < 3; ++i) step();
        if (!games[0]->battle()) { expect(false, label + "the battle still runs at the rejoin"); std::cout << diagnostics; return; }
        ai_since = battle_tick();
        if (side == 3) { // the watcher has no side to take back
            const auto watching = games[0]->battle()->controller_policy();
            expect(!watching || std::none_of(watching->seats.begin(), watching->seats.end(), [&](const auto& row) {
                return row.seat.value == test.leaver && row.active;
            }), label + "a returned watcher commands nothing");
            expect(!diverged, label + "1 and 4 workers agree every tick");
            std::cout << diagnostics;
            return;
        }
        std::vector<sim::EntityId> mine;
        std::size_t mates{};
        for (const auto& unit : games[0]->battle()->snapshot()->instances()) {
            if (unit.owner != side || unit.control != tt::UnitControl::mobile) continue;
            if (unit.controller_seat.value == test.leaver) mine.push_back(unit.entity_id);
            else ++mates;
        }
        const auto policy = games[0]->battle()->controller_policy();
        expect(policy && std::any_of(policy->seats.begin(), policy->seats.end(), [&](const auto& row) {
            return row.seat.value == test.leaver && row.active;
        }), label + "the rejoined seat has its battle row back");
        expect(games[0]->battle_controller(side) == gc::FactionControl::human, label + "the side is human again");
        expect(!mine.empty() && (mate_left ? mates > 0 : mates == 0), label + "the rejoined seat commands units again, "
            + std::to_string(mine.size()) + " against " + std::to_string(mates));
        const auto moved_at = battle_tick();
        if (!mine.empty()) child_order(test.leaver, side, {mine.front()}, tt::MovePayload{});
        for (int i = 0; i < 900 && games[0]->battle(); ++i) step();
        const auto& executed = games[0]->battle()->executed_commands();
        expect(std::any_of(executed.begin(), executed.end(), [&](const auto& command) {
            return command.issuing_seat.value == test.leaver && command.key.tick >= moved_at;
        }), label + "the rejoined seat's order is taken");
        count_ai();
        expect(ai_orders == 0, label + "the AI gives no more orders for the side, " + std::to_string(ai_orders));
        std::cout << label << "rejoined units " << mine.size() << " mates " << mates << " ai_orders " << ai_orders << '\n';
        reload("after the give-back");
        // And drops again.
        order(test.leaver, gc::SeatLeave{});
        for (int i = 0; i < 3; ++i) step();
        ai_since = battle_tick();
    }
    for (int i = 0; i < 900 && games[0]->battle(); ++i) step();
    count_ai();
    const bool running = games[0]->battle() != nullptr;
    const auto controller = games[0]->battle_controller(side);
    std::cout << label << "controller " << static_cast<int>(controller) << " running " << running << " ai_orders " << ai_orders
              << " ai_buys " << ai_buys << " ai_reinforcements " << ai_reinforcements << " pool " << pooled_before << "->" << pooled()
              << " queued " << queued_before << "->" << queued_after << " moved_units " << own.size() << " bought " << bought << " called " << called << " dropped_at " << dropped_at << '\n';
    expect(dropped_at > 0, label + "the battle was running at the drop");
    expect(!diverged, label + "1 and 4 workers agree every tick");
    expect(test.passive || diagnostics.find("stays passive") == std::string::npos, label + "no side is left passive");
    if (test.passive) {
        expect(!running || (controller == gc::FactionControl::passive && ai_orders == 0), label + "the side stays passive, no AI");
    } else if (side == 3) {
        expect(ai_orders == 0 && games[0]->battle_controller(1) == gc::FactionControl::human
            && games[0]->battle_controller(2) == gc::FactionControl::human, label + "a watcher's drop changes no side of the battle");
    } else if (mate_left) {
        expect(controller == gc::FactionControl::human && ai_orders == 0, label + "the co-op mate keeps the side, no AI");
    } else if (running) {
        expect(controller == gc::FactionControl::ai && ai_orders > 0, label + "the AI takes the side over and gives orders");
    }
    if (running && !test.rejoin) {
        reload("after the drop");
        load_seating(false);
    }
    if (test.finish) {
        // The co-op pair attacks, so that the battle ends; the AI keeps playing the rejoined player's side through it.
        std::optional<sim::math::Vec3> target;
        for (const auto& unit : games[0]->battle()->snapshot()->instances()) if (unit.owner == side) {
            const auto& at = unit.fixed_transform.rows;
            target = sim::math::Vec3{at[0][3], at[1][3], at[2][3]};
            break;
        }
        std::size_t buys{}, reinforcements{};
        for (int i = 0; i < 12000 && games[0]->battle(); ++i) {
            if (i % 900 == 0 && target) for (const std::uint32_t seat : {1U, 4U}) {
                std::vector<sim::EntityId> units;
                for (const auto& unit : games[0]->battle()->snapshot()->instances())
                    if (unit.control == tt::UnitControl::mobile && unit.controller_seat.value == seat) units.push_back(unit.entity_id);
                if (!units.empty()) child_order(seat, 1, std::move(units), tt::AttackMovePayload{*target, {}});
            }
            step();
            if (i % 300 == 0 && games[0]->battle()) {
                count_ai();
                buys = ai_buys; reinforcements = ai_reinforcements;
            }
        }
        std::cout << label << "AI while the battle ran: buys " << buys << " reinforcements " << reinforcements << '\n';
        order(test.leaver, gc::SeatRejoin{}); // back again after the battle
        for (int i = 0; i < 5; ++i) step();
        const auto galaxy = games[0]->galaxy().snapshot();
        const auto& rows = galaxy->seat_control()->control.controllers;
        const auto row = std::find_if(rows.begin(), rows.end(), [&](const auto& value) { return value.player == side; });
        std::cout << label << "after the battle: running " << bool(games[0]->battle()) << " galaxy controller "
                  << static_cast<int>(row->kind) << '\n';
        expect(!diverged && !games[0]->battle() && row->kind == gc::FactionControl::human, label + "the rejoined player has the faction after the battle");
    }
    std::cout << diagnostics;
}

void installed_drops_in_battle(const vfs::Vfs& files, const data::Catalog& catalog,
    const data::galactic::GalacticData& authored, const units::GalacticTypeTable& types, const campaign::CampaignSetupOptions& base) {
    for (const DropCase& test : {DropCase{"the defender drops", true, 2, false, false},
             DropCase{"the invader drops", true, 2, true, false},
             DropCase{"a co-op mate drops", true, 4, false, false},
             DropCase{"the host seat drops and its mate stays", true, 1, false, false},
             DropCase{"the defender drops and rejoins", true, 2, false, true, false, false, false, true},
             DropCase{"a co-op mate drops and rejoins", true, 4, false, true},
             DropCase{"the host seat drops and rejoins", true, 1, true, true}}) {
        try { installed_drop_in_battle(files, catalog, authored, types, base, test); }
        catch (const std::exception& error) { expect(false, std::string("#10600 ") + test.name + ": " + error.what()); }
    }
}

// #10601: no co-op side. A player drops in a 1 against 1 or among three players, and a fought-out battle without a drop.
void installed_one_on_one(const vfs::Vfs& files, const data::Catalog& catalog,
    const data::galactic::GalacticData& authored, const units::GalacticTypeTable& types, const campaign::CampaignSetupOptions& base) {
    for (const DropCase& test : {DropCase{"1 against 1, the defender drops", false, 2, false, false},
             DropCase{"1 against 1, the invader drops", false, 2, true, false},
             DropCase{"1 against 1, the host drops", false, 1, false, false},
             DropCase{"one of three drops, the third watching", false, 2, false, false, true},
             DropCase{"the watching third drops", false, 3, false, false, true},
             DropCase{"1 against 1, the guest drops and rejoins", false, 2, true, true},
             DropCase{"the watching third drops and rejoins", false, 3, false, true, true},
             DropCase{"1 against 1, the host drops and rejoins", false, 1, false, true},
             DropCase{"1 against 1, a passive side drops and rejoins", false, 2, false, true, false, false, true},
             DropCase{"1 against 1 without a drop", false, 0, false, false, false, true}}) {
        try { installed_drop_in_battle(files, catalog, authored, types, base, test); }
        catch (const std::exception& error) { expect(false, std::string("#10601 ") + test.name + ": " + error.what()); }
    }
}

// #4563: a passenger whose transport is not in the conflict (the authored data keeps some transports out of space
// battles) is left out of the entry with a note; Begin still stages the battle.
void installed_orphan_rider(const std::shared_ptr<const campaign::StockSpaceEntry>& provider,
    const campaign::CampaignSetupPlan& plan, const data::galactic::GalacticData& authored,
    const units::GalacticTypeTable& types, const campaign::CampaignSetupOptions& options) {
    const auto id = [&](std::string_view name) {
        for (const auto& binding : plan.type_bindings()) if (binding.original_type == name) return binding.id;
        throw std::runtime_error("orphan rider fixture type missing: " + std::string(name));
    };
    const units::GalacticType* silent = nullptr;
    for (const auto& binding : plan.type_bindings()) {
        const auto* type = types.find(binding.original_type);
        if (type && type->can_participate_in_space == false
            && std::find(type->behavior.begin(), type->behavior.end(), "TRANSPORT") != type->behavior.end()) { silent = type; break; }
    }
    if (!silent) { std::cout << "ORPHAN_RIDER no bound transport is kept out of space battles; fixture skipped\n"; return; }
    std::cout << "ORPHAN_RIDER silent transport type: " << silent->name << '\n';
    gc::GalacticSetup setup; setup.seed = options.seed; setup.content_identity = plan.galaxy().content_identity;
    setup.players = plan.galaxy().players; setup.seats = options.seats; setup.planets = plan.galaxy().planets;
    setup.planets.front().owner = 2;
    setup.fleets = {{10, 1, setup.planets.front().id, {{100, id("Corellian_Corvette")}}},
        {11, 2, setup.planets.front().id, {{200, id("Star_Destroyer")}, {201, id(silent->name)}}}};
    setup.rules.maximum_fleet_movement_distance = whole(10000);
    setup.fleet_control.emplace(); setup.movement.emplace(); setup.movement->mode_modifier = whole(1);
    for (const auto& name : {std::string("Corellian_Corvette"), std::string("Star_Destroyer"), silent->name, std::string("Generic_Fleet_Commander_Rebel")}) {
        const bool transport = name == silent->name;
        setup.fleet_control->types.push_back({id(name), transport, true, false});
        setup.movement->types.push_back({id(name), whole(1), {}, 0, true, false, false, false, transport});
    }
    std::sort(setup.fleet_control->types.begin(), setup.fleet_control->types.end(), [](const auto& a, const auto& b) { return a.type < b.type; });
    std::sort(setup.movement->types.begin(), setup.movement->types.end(), [](const auto& a, const auto& b) { return a.type < b.type; });
    for (const auto& player : setup.players) {
        setup.movement->players.push_back({player.player_id, whole(1), {}, false});
        for (const auto& p : setup.planets) setup.movement->access.push_back({player.player_id, p.id, true, false});
    }
    for (const auto& p : setup.planets) setup.movement->planets.push_back({p.id, {}, false});
    setup.movement->contents.push_back({201, {{250, id("Generic_Fleet_Commander_Rebel")}}});
    setup.player_economy = gc::PlayerEconomySetup{{{1, whole(10000), whole(100000), 0, 5}, {2, whole(10000), whole(100000), 0, 5},
        {3, whole(10000), whole(100000), 0, 5}, {4, {}, whole(100000), 0, 5}}};
    auto galaxy = take(gc::GalacticSession::create(setup));
    campaign::ConflictRecord record; record.id = 900; record.planet = setup.planets.front().id;
    record.invader = 1; record.defender = 2; record.seats = {{{1}, 1}, {{2}, 2}};
    const auto location = std::find_if(plan.locations().begin(), plan.locations().end(), [&](const auto& row) {
        return row.planet && row.planet->id == record.planet;
    });
    record.map_identity = authored.planet(location->original_type)->space_tactical_map;
    // The live conflict manifest leaves out members that cannot take part in space battles; their passengers stay behind.
    for (const auto& fleet : setup.fleets) for (const auto& member : fleet.members) if (member.id != 201)
        record.forces.push_back({member.id, member.type, fleet.owner, fleet.id});
    std::sort(record.forces.begin(), record.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    const auto resolved = provider->resolve(record, *galaxy.snapshot(), 901);
    expect(bool(resolved), "a passenger whose transport is kept out of the conflict does not block the space entry: "
        + (resolved ? std::string() : resolved.error().message));
    if (!resolved) return;
    expect(resolved.value().notes.size() == 1 && resolved.value().notes.front().find("250") != std::string::npos
        && std::none_of(resolved.value().conflict.forces.begin(), resolved.value().conflict.forces.end(), [](const auto& f) { return f.id == 250; }),
        "the left-out passenger is named in the entry notes and absent from the conflict forces");
    std::cout << "ORPHAN_RIDER note: " << (resolved.value().notes.empty() ? std::string("none") : resolved.value().notes.front()) << '\n';
}

// The same check over a stock campaign's start fleets: every fleet that carries passengers is entered as a defender
// (its non-space members left out, as the live conflict manifest does); an orphan passenger is named on stdout.
void orphan_rider_scan(const vfs::Vfs& files, const data::Catalog& catalog, const data::galactic::GalacticData& authored,
    const units::GalacticTypeTable& types, const std::string& campaign_name, std::string_view human_faction) {
    const auto* source = authored.campaign(campaign_name);
    if (!source) { std::cout << "ORPHAN_SCAN campaign " << campaign_name << " is absent; skipped\n"; return; }
    campaign::CampaignSetupOptions options; options.seed = 17;
    for (const auto& faction : authored.factions) {
        const auto player = static_cast<gc::PlayerId>(options.players.size() + 1);
        options.players.push_back({{player, player, 0}, faction.name, true});
        const bool local = faction.name == human_faction;
        if (local) options.solo_reference_human = player;
        if (!faction.is_neutral.value_or(false)) options.seats.push_back({gc::SeatId{player}, player,
            local ? gc::SeatKind::human : gc::SeatKind::ai, player - 1, true, local ? player : 0});
    }
    for (const auto& type : types.types) options.types.push_back({assets::object_type_crc(type.name), type.name});
    std::sort(options.types.begin(), options.types.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    const auto plan = take(campaign::plan_live_campaign_setup(files, authored, types, source->name, options, "Normal_Default"));
    auto root = take(campaign::CampaignRoot::create(plan,
        take(campaign::prepare_live_campaign_services(files, catalog, authored, types, plan, "Normal_Default"))));
    const auto provider = take(campaign::prepare_stock_space_entry(files, catalog, authored, types, plan));
    check(campaign::configure_live_campaign_conflicts(root, files, catalog, authored, types, provider));
    auto& game = *root.game();
    const auto snapshot = game.galaxy().snapshot();
    const auto name_of = [&](gc::TypeId type) -> std::string {
        for (const auto& row : plan.type_bindings()) if (row.id == type) return row.original_type;
        return "?";
    };
    std::size_t scanned = 0, entered = 0, refused = 0, noted = 0;
    for (const auto& fleet : snapshot->fleets()) {
        if (!snapshot->movement()) break;
        const auto carries = std::any_of(fleet.members.begin(), fleet.members.end(), [&](const auto& member) {
            return std::any_of(snapshot->movement()->contents.begin(), snapshot->movement()->contents.end(),
                [&](const auto& row) { return row.container == member.id && !row.children.empty(); });
        });
        if (!carries) continue;
        ++scanned;
        const auto location = std::find_if(plan.locations().begin(), plan.locations().end(), [&](const auto& row) {
            return row.planet && row.planet->id == fleet.orbit;
        });
        const auto* planet = location == plan.locations().end() ? nullptr : authored.planet(location->original_type);
        if (!planet) continue;
        gc::PlayerId invader{};
        for (const auto& player : plan.player_bindings()) if (player.player.player_id != fleet.owner && player.player.player_id != 0) { invader = player.player.player_id; break; }
        if (!invader) continue;
        campaign::ConflictRecord record; record.id = game.galaxy().next_entity_id(); record.planet = fleet.orbit;
        record.invader = invader; record.defender = fleet.owner;
        record.seats = {{gc::SeatId{invader}, invader}, {gc::SeatId{fleet.owner}, fleet.owner}};
        record.map_identity = planet->space_tactical_map;
        for (const auto& member : fleet.members) {
            const auto* type = types.find(name_of(member.type));
            if (type && !type->can_participate_in_space.value_or(true)) continue;
            record.forces.push_back({member.id, member.type, fleet.owner, fleet.id});
        }
        std::sort(record.forces.begin(), record.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        const auto resolved = provider->resolve(record, *snapshot, record.id + 1);
        if (!resolved) {
            ++refused;
            std::cout << "ORPHAN_SCAN fleet " << fleet.id << " at " << location->original_type << " owner " << fleet.owner
                << " did not enter: " << resolved.error().message << '\n';
            continue;
        }
        ++entered;
        for (const auto& note : resolved.value().notes) {
            ++noted;
            std::cout << "ORPHAN_SCAN fleet " << fleet.id << " at " << location->original_type << " owner " << fleet.owner << ": " << note << '\n';
            for (const auto& member : fleet.members) {
                const auto contents = std::find_if(snapshot->movement()->contents.begin(), snapshot->movement()->contents.end(),
                    [&](const auto& row) { return row.container == member.id; });
                if (contents == snapshot->movement()->contents.end()) continue;
                std::cout << "  carrier " << member.id << ' ' << name_of(member.type) << " carries";
                for (const auto& child : contents->children) std::cout << ' ' << child.id << ' ' << name_of(child.type);
                std::cout << '\n';
            }
        }
    }
    std::cout << "ORPHAN_SCAN " << campaign_name << ": carrying fleets=" << scanned << " entered=" << entered << " notes=" << noted
        << " refused=" << refused << '\n';
    expect(noted == 0, "no stock start fleet leaves a passenger out of its space entry");
    expect(refused == 0, "no stock start fleet that carries passengers is refused");
}

// G1 slice 2: the model facts store on the GC Start path may only save work. The prepared closure (unit tables, maps, AI
// sources) must be identical with no store, with an empty store (misses write) and with the store the first Start wrote
// (hits, read from disk by a new store object); a multiplayer plan never touches the store.
struct FactsFolder final {
    std::filesystem::path path;
    FactsFolder() {
        path = std::filesystem::temp_directory_path() / ("eawr-gc-facts-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(path);
    }
    ~FactsFolder() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
};
struct Prepared final {
    std::array<std::uint8_t, 32> digest{};
    std::vector<std::string> notes;
};
Prepared prepared_closure(const vfs::Vfs& files, const data::Catalog& catalog, const data::galactic::GalacticData& authored,
    const units::GalacticTypeTable& types, const campaign::CampaignSetupPlan& plan) {
    const auto provider = take(campaign::prepare_stock_space_entry(files, catalog, authored, types, plan));
    Prepared result;
    result.digest = provider->prepared_identity(files).digest;
    for (const auto& note : provider->load_notes()) result.notes.push_back(note.code + "|" + note.message + "|" + note.effective_value);
    return result;
}
void installed_facts(const vfs::Vfs& files, const data::Catalog& catalog, const data::galactic::GalacticData& authored,
    const units::GalacticTypeTable& types, const campaign::CampaignSetupPlan& plan, const campaign::CampaignSetupOptions& options) {
    platform::shutdown_model_facts_cache();
    const auto off = prepared_closure(files, catalog, authored, types, plan);
    FactsFolder folder;
    platform::configure_model_facts_cache(folder.path.generic_string());
    const auto first_store = platform::model_facts_store();
    expect(first_store != nullptr, "the facts store is configured for the test");
    if (!first_store) return;
    const auto cold = prepared_closure(files, catalog, authored, types, plan);
    first_store->flush();
    const auto cold_stats = first_store->stats();
    expect(cold.digest == off.digest && cold.notes == off.notes, "an empty store gives the prepared closure of no store");
    expect(cold_stats.puts > 0 && cold_stats.hits == 0, "the first Start records its models and reads none");
    // A new store object over the same folder is a new process: the warm Start reads the records from disk.
    platform::configure_model_facts_cache(folder.path.generic_string());
    const auto warm_store = platform::model_facts_store();
    const auto warm = prepared_closure(files, catalog, authored, types, plan);
    const auto warm_stats = warm_store ? warm_store->stats() : platform::DerivedStoreStats{};
    expect(warm.digest == off.digest && warm.notes == off.notes, "a warm store gives the prepared closure of no store");
    // Every lookup of the warm Start is a hit and it writes nothing: a model it did not take from a record would be decoded and
    // recorded again. The cold Start may also have written file-hash records for models it decoded while loading (models the
    // first, storeless Start left in the shared model cache need no decode, the rest do), which a warm Start never reads: a
    // facts hit skips the decode and its hash.
    expect(warm_stats.hits > 0 && warm_stats.hits == warm_stats.lookups && warm_stats.hits <= cold_stats.puts && warm_stats.puts == 0,
        "the second Start hits every recorded model and writes none");
    // A multiplayer plan decodes from verified bytes: it neither reads nor writes the store.
    FactsFolder other;
    platform::configure_model_facts_cache(other.path.generic_string());
    installed_layer_services(files, catalog, authored, types, options, true);
    const auto mp_stats = platform::model_facts_store()->stats();
    expect(mp_stats.lookups == 0 && mp_stats.puts == 0 && mp_stats.hits == 0, "a multiplayer Start never reads or writes the facts store");
    platform::shutdown_model_facts_cache();
}

// #12192: exercise both the campaign's map type closure and the saved battle view on the reported map.
void installed_map_spawn(const std::string& id) {
    const auto root = eawr::testing::game_root();
    if (!root) { std::cout << "SKIPPED: set EAWR_EAW_GAME_ROOT\n"; return; }
    const std::filesystem::path game(*root);
    const auto folder = galactic_test::workshop_mod_folder(id, game);
    if (folder.empty()) { std::cout << "SKIPPED: missing workshop item " << id << '\n'; return; }
    auto layers = vfs::mod_chain_roots(folder);
    layers.emplace_back("expansion", game / "corruption" / "Data");
    layers.emplace_back("base", game / "GameData" / "Data");
    std::vector<vfs::MountSpec> mounts;
    for (auto& layer : take(vfs::resolve_manifest_chain(layers))) mounts.push_back(std::move(layer.mount));
    const auto files = take(vfs::Vfs::mount(mounts));
    const auto catalog = take(data::load_catalog(files, data::Profile::remake));
    auto authored = take(data::galactic::load_galactic_data(files, catalog.catalog));
    const auto types = units::galactic_type_table(catalog.catalog);
    data::galactic::Campaign fixture; fixture.name = "MapSpawnFixture";
    fixture.locations = {"Christophsis_Big", "Ryloth_Big"}; fixture.planets = fixture.locations;
    fixture.starting_active_player = "Underworld";
    fixture.starting_tech_levels = {{"Underworld", 0}, {"Empire", 0}};
    fixture.max_tech_levels = {{"Underworld", 5}, {"Empire", 5}};
    authored.campaigns.push_back(fixture);
    campaign::CampaignSetupOptions options; options.seed = 17; options.solo_reference_human = 1;
    options.players = {{{1, 1, 0}, "Underworld", true}, {{2, 2, 0}, "Empire", true}, {{3, 3, 0}, "Neutral", true}};
    options.seats = {{{1}, 1, gc::SeatKind::human, 0, true, 1}, {{2}, 2, gc::SeatKind::ai, 1, true, 0}};
    for (const auto& type : types.types) options.types.push_back({assets::object_type_crc(type.name), type.name});
    std::sort(options.types.begin(), options.types.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    const auto plan = take(campaign::plan_campaign_setup(authored, types, fixture.name, options));
    const auto provider = take(campaign::prepare_stock_space_entry(files, catalog.catalog, authored, types, plan));
    gc::GalacticSetup initial; initial.seed = options.seed; initial.content_identity = plan.galaxy().content_identity;
    initial.players = plan.galaxy().players; initial.seats = options.seats; initial.planets = plan.galaxy().planets;
    const auto location = std::find_if(plan.locations().begin(), plan.locations().end(),
        [](const auto& row) { return row.planet && row.original_type == "Christophsis_Big"; });
    if (location == plan.locations().end()) throw std::runtime_error("missing campaign planet");
    const auto planet = location->planet->id;
    for (auto& row : initial.planets) if (row.id == planet) row.owner = 1;
    initial.fleets = {{10, 1, planet, {{100, assets::object_type_crc("U_Kandosii_Dreadnaught")}}},
        {11, 2, planet, {{200, assets::object_type_crc("E_Victory_Star_Destroyer_1")}}}};
    initial.player_economy = gc::PlayerEconomySetup{{{1, whole(10000), whole(100000), 0, 5},
        {2, whole(10000), whole(100000), 0, 5}, {3, {}, whole(100000), 0, 5}}};
    auto galaxy = take(gc::GalacticSession::create(initial));
    campaign::ConflictRecord conflict; conflict.id = 900; conflict.planet = planet;
    conflict.invader = 2; conflict.defender = 1; conflict.seats = {{{1}, 1}, {{2}, 2}};
    conflict.map_identity = authored.planet(location->original_type)->space_tactical_map;
    for (const auto& fleet : initial.fleets) for (const auto& member : fleet.members)
        conflict.forces.push_back({member.id, member.type, fleet.owner, fleet.id});
    const auto entry = take(provider->resolve(conflict, *galaxy.snapshot(), 901));
    const auto view = take(provider->presentation(entry.conflict, entry.content));
    skirmish::Fixture control; control.map = entry.conflict.tactical.skirmish->map;
    control.slots = {{1, "Underworld", 0, true, {}}, {2, "Empire", 1, false, {}}};
    const auto inputs = take(skirmish::read_start_inputs(control, files, catalog.catalog, view->tables));
    const auto restored = take(campaign::space_entry_presentation_start(entry.conflict, inputs));
    int markers{};
    for (const auto& p : inputs.placements) {
        if (p.type != "Marker_Event_Trade_Station" && p.type != "Marker_Event_Sensor_Gravity_Well") continue;
        ++markers;
        for (const auto* start : {&*view->start, &restored}) {
            expect(std::none_of(start->units.begin(), start->units.end(), [&](const auto& u) {
                return u.type == p.type;
            }), "no original event marker remains in the battle");
            expect(std::any_of(start->units.begin(), start->units.end(), [&](const auto& u) {
                if (u.record != p.record) return false;
                const auto* type = view->tables.find(u.type);
                if (!type) return false;
                if (p.type == "Marker_Event_Trade_Station" && u.type.starts_with("Secondary_Hostile_Trade_Station_")) return true;
                return u.type.starts_with("Secondary_Captureable_") && type->capture_point;
            }), "a live station owns the event marker's map record");
        }
    }
    std::cout << "Campaign map " << control.map << " checked " << markers << " station markers\n";
    expect(markers > 0, "the campaign map has station markers");
}

// #13462 (WGT-20): the Super category is a mod's to give, and its maps need no Death Star marker. Every ship type of that
// category fights as an attacker and as a defender of one ship over the mod's Lantea, and so does the reported city ship,
// whatever category the mod's version gives it.
void installed_super_ships(const std::string& id) {
    const auto root = eawr::testing::game_root();
    if (!root) { std::cout << "SKIPPED: set EAWR_EAW_GAME_ROOT\n"; return; }
    const std::filesystem::path game(*root);
    const auto folder = galactic_test::workshop_mod_folder(id, game);
    if (folder.empty()) { std::cout << "SKIPPED: missing workshop item " << id << '\n'; return; }
    auto layers = vfs::mod_chain_roots(folder);
    layers.emplace_back("expansion", game / "corruption" / "Data");
    layers.emplace_back("base", game / "GameData" / "Data");
    std::vector<vfs::MountSpec> mounts;
    for (auto& layer : take(vfs::resolve_manifest_chain(layers))) mounts.push_back(std::move(layer.mount));
    const auto files = take(vfs::Vfs::mount(mounts));
    const auto catalog = take(data::load_catalog(files, data::Profile::remake));
    auto authored = take(data::galactic::load_galactic_data(files, catalog.catalog));
    const auto types = units::galactic_type_table(catalog.catalog);
    data::galactic::Campaign fixture; fixture.name = "SuperShipFixture";
    fixture.locations = {"Universe_L_Lantea", "Universe_L_Earth"}; fixture.planets = fixture.locations;
    fixture.starting_active_player = "Underworld";
    fixture.starting_tech_levels = {{"Underworld", 0}, {"Empire", 0}};
    fixture.max_tech_levels = {{"Underworld", 5}, {"Empire", 5}};
    authored.campaigns.push_back(fixture);
    campaign::CampaignSetupOptions options; options.seed = 17; options.solo_reference_human = 1;
    options.players = {{{1, 1, 0}, "Underworld", true}, {{2, 2, 0}, "Empire", true}, {{3, 3, 0}, "Neutral", true}};
    options.seats = {{{1}, 1, gc::SeatKind::human, 0, true, 1}, {{2}, 2, gc::SeatKind::ai, 1, true, 0}};
    for (const auto& type : types.types) options.types.push_back({assets::object_type_crc(type.name), type.name});
    std::sort(options.types.begin(), options.types.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    const auto plan = take(campaign::plan_campaign_setup(authored, types, fixture.name, options));
    const auto provider = take(campaign::prepare_stock_space_entry(files, catalog.catalog, authored, types, plan));
    const auto location = std::find_if(plan.locations().begin(), plan.locations().end(),
        [](const auto& row) { return row.planet && row.original_type == "Universe_L_Lantea"; });
    if (location == plan.locations().end()) throw std::runtime_error("missing campaign planet");
    const auto planet = location->planet->id;
    const std::string reported = "Tauri_Hero_Atlantis";
    const auto listed = [](const std::vector<std::string>& values, const std::string_view wanted) {
        return std::any_of(values.begin(), values.end(), [&](const std::string& value) {
            return std::equal(value.begin(), value.end(), wanted.begin(), wanted.end(), [](const char a, const char b) {
                return std::toupper(static_cast<unsigned char>(a)) == b;
            });
        });
    };
    std::vector<std::string> ships{reported};
    for (const auto& type : types.types)
        if (type.name != reported && listed(type.category_mask, "SUPER")
            && (listed(type.behavior, "DUMMY_STARSHIP") || listed(type.space_behavior, "DUMMY_STARSHIP"))) ships.push_back(type.name);
    for (const auto& name : ships) {
        gc::GalacticSetup initial; initial.seed = options.seed; initial.content_identity = plan.galaxy().content_identity;
        initial.players = plan.galaxy().players; initial.seats = options.seats; initial.planets = plan.galaxy().planets;
        for (auto& row : initial.planets) if (row.id == planet) row.owner = 1;
        const auto ship = assets::object_type_crc(name);
        initial.fleets = {{10, 1, planet, {{100, ship}}}, {11, 2, planet, {{200, ship}}}};
        initial.player_economy = gc::PlayerEconomySetup{{{1, whole(10000), whole(100000), 0, 5},
            {2, whole(10000), whole(100000), 0, 5}, {3, {}, whole(100000), 0, 5}}};
        auto galaxy = take(gc::GalacticSession::create(initial));
        campaign::ConflictRecord conflict; conflict.id = 900; conflict.planet = planet;
        conflict.invader = 2; conflict.defender = 1; conflict.seats = {{{1}, 1}, {{2}, 2}};
        conflict.map_identity = authored.planet(location->original_type)->space_tactical_map;
        for (const auto& fleet : initial.fleets) for (const auto& member : fleet.members)
            conflict.forces.push_back({member.id, member.type, fleet.owner, fleet.id});
        const auto entry = provider->resolve(conflict, *galaxy.snapshot(), 901);
        if (!entry) {
            std::cout << "SUPER_SHIP " << name << " refused: " << entry.error().message << '\n';
            expect(false, name + " starts a battle");
            continue;
        }
        const auto& units = entry.value().conflict.tactical.units;
        const auto present = [&](const sim::EntityId wanted) {
            return std::any_of(units.begin(), units.end(), [&](const auto& unit) { return unit.entity_id == wanted; });
        };
        const auto binding = std::find_if(types.types.begin(), types.types.end(), [&](const auto& type) { return type.name == name; });
        const bool transport = listed(binding->behavior, "TRANSPORT") || listed(binding->space_behavior, "TRANSPORT");
        std::cout << "SUPER_SHIP " << name << (transport ? " transport" : "") << " defender=" << present(100) << " attacker=" << present(200) << '\n';
        if (transport) continue; // a hero's transport without its hero is taken out of the battle (WGT-21), which still starts
        expect(present(100) && present(200), name + " is in the battle on both sides");
        // WR-43: the retreat follows the superweapon behaviour, not the Super category: the city ship may leave, a Death Star may not.
        const bool weapon = listed(binding->behavior, "TACTICAL_SUPER_WEAPON") || listed(binding->space_behavior, "TACTICAL_SUPER_WEAPON");
        if (name == reported) expect(!weapon, name + " has no superweapon behaviour");
        const auto& ban = entry.value().content.retreat->superweapons;
        for (const auto ship_id : {sim::EntityId{100}, sim::EntityId{200}})
            expect(std::count(ban.begin(), ban.end(), ship_id) == (weapon ? 1 : 0),
                name + (weapon ? " forbids its owner's retreat" : " leaves its owner's retreat free"));
        std::cout << "SUPER_SHIP_RETREAT " << name << " forbidden=" << weapon << '\n';
        const auto view = take(provider->presentation(entry.value().conflict, entry.value().content));
        for (const auto wanted : {sim::EntityId{100}, sim::EntityId{200}})
            expect(std::any_of(view->start->units.begin(), view->start->units.end(), [&](const auto& unit) {
                return unit.state.entity_id == wanted && unit.type == name;
            }), name + " is drawn on both sides");
    }
}

// #11248 (CGS-28): a mod's campaign with 200 planets, each naming its own space map, and one planet with a space corruption
// mission. The original opens no planet map at campaign start, so the number of maps never refuses the campaign, and the
// mission map after them is prepared as well.
void installed_many_maps() {
    const auto root = eawr::testing::game_root(eawr::testing::EmptyEnvironment::present);
    if (!root || root->empty()) { std::cout << "SKIPPED: stock entry needs EAWR_EAW_GAME_ROOT\n"; return; }
    std::vector<vfs::MountSpec> mounts;
    for (const auto& [layer, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
        mounts.push_back(take(vfs::resolve_manifest_mount(layer, std::filesystem::path(*root) / folder / "Data")).mount);
    struct Folder {
        std::filesystem::path path;
        ~Folder() { eawr::testing::remove_temp_directory(path); }
    } const folder{std::filesystem::current_path()
        / ("many-maps-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))};
    std::filesystem::create_directories(folder.path / "xml");
    std::filesystem::create_directories(folder.path / "art" / "maps");
    const auto write = [&](const std::filesystem::path& name, const std::string& bytes) {
        std::ofstream out(folder.path / name, std::ios::binary);
        out << bytes;
        if (!out) throw std::runtime_error("overlay write failed: " + name.string());
    };
    constexpr std::size_t planet_count = 200;
    data::galactic::Campaign fixture; fixture.name = "ManyMapsFixture";
    fixture.locations = {"Corellia"};
    {
        const auto stock = take(vfs::Vfs::mount(mounts));
        const auto text = [&](std::string_view path) {
            const auto bytes = take(stock.open(path));
            return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        };
        auto files = text("data/xml/gameobjectfiles.xml");
        const std::string planets_row = "<File>Planets.xml</File>";
        const auto at = files.find(planets_row);
        if (at == std::string::npos) throw std::runtime_error("the stock object file list names no Planets.xml");
        files.insert(at + planets_row.size(), "\n\t<File>Many_Maps_Planets.xml</File>");
        write(std::filesystem::path("xml") / "gameobjectfiles.xml", files);
        const auto map = text("data/art/maps/_space_planet_byss_01.ted");
        std::string planets = "<?xml version=\"1.0\" ?>\n<Planets>\n";
        for (std::size_t i = 0; i < planet_count; ++i) {
            const auto number = std::to_string(i);
            planets += "\t<Planet Name=\"Many_Maps_" + number + "\">\n"
                "\t\t<Variant_Of_Existing_Type>Byss</Variant_Of_Existing_Type>\n"
                "\t\t<Galactic_Position>" + std::to_string(20 * (i % 20)) + ".0, " + std::to_string(20 * (i / 20)) + ".0, 10.0</Galactic_Position>\n"
                "\t\t<Space_Tactical_Map>_space_many_maps_" + number + ".ted</Space_Tactical_Map>\n\t</Planet>\n";
            write(std::filesystem::path("art") / "maps" / ("_space_many_maps_" + number + ".ted"), map);
            fixture.locations.push_back("Many_Maps_" + number);
        }
        write(std::filesystem::path("xml") / "many_maps_planets.xml", planets + "</Planets>\n");
    }
    mounts.insert(mounts.begin(), {"many-maps", folder.path, "data", {}});
    const auto files = take(vfs::Vfs::mount(mounts));
    const auto catalog = take(data::load_catalog(files, data::Profile::foc));
    auto authored = take(data::galactic::load_galactic_data(files, catalog.catalog));
    const auto types = units::galactic_type_table(catalog.catalog);
    fixture.planets = fixture.locations; fixture.starting_active_player = "Underworld";
    fixture.starting_tech_levels = {{"Underworld", 0}, {"Empire", 0}}; fixture.max_tech_levels = {{"Underworld", 5}, {"Empire", 5}};
    fixture.ai_player_control = {{"Empire", "BasicEmpire"}};
    authored.campaigns.push_back(fixture);
    campaign::CampaignSetupOptions options; options.seed = 17; options.solo_reference_human = 3;
    options.players = {{{1, 1, 0}, "Rebel", true}, {{2, 2, 0}, "Empire", true}, {{3, 3, 0}, "Underworld", true},
        {{4, 4, 0}, "Neutral", true}};
    options.seats = {{{2}, 2, gc::SeatKind::ai, 1, true, 0}, {{3}, 3, gc::SeatKind::human, 0, true, 3}};
    for (const auto& type : types.types) options.types.push_back({assets::object_type_crc(type.name), type.name});
    std::sort(options.types.begin(), options.types.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    const auto plan = take(campaign::plan_campaign_setup(authored, types, fixture.name, options));
    const auto started = std::chrono::steady_clock::now();
    const auto provider = take(campaign::prepare_stock_space_entry(files, catalog.catalog, authored, types, plan));
    std::cout << "MANY_MAPS prepared in " << std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started).count() << " ms\n";
    std::set<std::string> prepared;
    for (const auto& location : plan.locations()) if (location.planet) {
        campaign::ConflictRecord record; record.id = 900; record.planet = location.planet->id;
        record.invader = 3; record.defender = 2; record.seats = {{{2}, 2}, {{3}, 3}};
        record.map_identity = authored.planet(location.original_type)->space_tactical_map;
        const auto admitted = provider->availability(record);
        expect(static_cast<bool>(admitted), location.original_type + ": its own space map is prepared"
            + (admitted ? std::string{} : ": " + admitted.error().message));
        if (admitted) prepared.insert(record.map_identity);
    }
    expect(prepared.size() == planet_count + 1, "every planet's own space map is prepared, past 128: " + std::to_string(prepared.size()));
    const auto notes = provider->load_notes();
    expect(std::none_of(notes.begin(), notes.end(), [](const auto& note) {
        return note.code == "campaign_corruption_mission_map_skipped" || note.code == "campaign_planet_map_missing";
    }), "no map is left out, the corruption mission's own map included");
}

void installed(bool garrison_only, bool population_only, bool commander_only, bool superweapon_only, bool layers_only, bool multiplayer_difficulty, bool orphan_only, bool facts_only, int departed_only) {
    std::optional<std::string> root = eawr::testing::game_root(eawr::testing::EmptyEnvironment::present);
    if (!root || root->empty()) { std::cout << "SKIPPED: stock entry needs EAWR_EAW_GAME_ROOT\n"; return; }
    std::vector<vfs::MountSpec> mounts;
    for (const auto& [layer, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
        mounts.push_back(take(vfs::resolve_manifest_mount(layer, std::filesystem::path(*root) / folder / "Data")).mount);
    const auto files = take(vfs::Vfs::mount(mounts));
    const auto catalog = take(data::load_catalog(files, data::Profile::foc));
    auto authored = take(data::galactic::load_galactic_data(files, catalog.catalog));
    if (!garrison_only && !population_only && !commander_only && !layers_only && !multiplayer_difficulty && !facts_only && !departed_only) stock_scene_relation_graphs(authored, files, catalog.catalog);
    const auto types = units::galactic_type_table(catalog.catalog);
    data::galactic::Campaign fixture; fixture.name = "SpaceEntryFixture";
    fixture.locations = {superweapon_only ? "NalHutta" : "Shola", "Kamino"}; fixture.planets = fixture.locations; fixture.starting_active_player = "Rebel";
    fixture.starting_tech_levels = {{"Rebel", 0}, {"Empire", 0}}; fixture.max_tech_levels = {{"Rebel", 5}, {"Empire", 5}};
    // WGT-124: the AI side fights with its galactic player's AI type, so the fixture assigns the Empire one as the stock
    // conquest campaigns do.
    fixture.ai_player_control = {{"Empire", "BasicEmpire"}};
    authored.campaigns.push_back(fixture);
    campaign::CampaignSetupOptions options; options.seed = 17; options.solo_reference_human = 1;
    options.debug_spawn_types = true; // the local console is on (the viewer's default)
    options.players = {{{1, 1, 0}, "Rebel", true}, {{2, 2, 0}, "Empire", true}, {{3, 3, 0}, "Underworld", true},
        {{4, 4, 0}, "Neutral", true}};
    options.seats = {{{1}, 1, gc::SeatKind::human, 0, true, 1}, {{2}, 2, gc::SeatKind::ai, 1, true, 0}};
    for (const auto& type : types.types) options.types.push_back({assets::object_type_crc(type.name), type.name});
    std::sort(options.types.begin(), options.types.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    if (departed_only == 2) { installed_one_on_one(files, catalog.catalog, authored, types, options); return; }
    if (departed_only) {
        installed_departed_faction(files, catalog.catalog, authored, types, options);
        installed_drops_in_battle(files, catalog.catalog, authored, types, options);
        return;
    }
    if (layers_only) { installed_layer_services(files, catalog.catalog, authored, types, options); return; }
    if (multiplayer_difficulty) { installed_layer_services(files, catalog.catalog, authored, types, options, true); return; }
    const auto plan = take(campaign::plan_campaign_setup(authored, types, fixture.name, options));
    if (facts_only) { installed_facts(files, catalog.catalog, authored, types, plan, options); return; }
    const auto provider = take(campaign::prepare_stock_space_entry(files, catalog.catalog, authored, types, plan));
    if (commander_only) { installed_commanders(plan,types,authored,provider); return; }
    if (garrison_only) { installed_garrison(provider, plan, authored, files, catalog.catalog); return; }
    if (orphan_only) {
        installed_orphan_rider(provider, plan, authored, types, options);
        orphan_rider_scan(files, catalog.catalog, authored, types, "Sandbox_Rim_Worlds_Underworld", "Underworld");
        return;
    }
    auto options_without_console = options; options_without_console.debug_spawn_types = false;
    const auto plan_without_console = take(campaign::plan_campaign_setup(authored, types, fixture.name, options_without_console));
    const auto provider_without_console = take(campaign::prepare_stock_space_entry(files, catalog.catalog, authored, types, plan_without_console));
    installed_reserve_order(provider, provider_without_console, plan, authored);
    installed_market_entitlement(provider, plan, authored, files, catalog.catalog);
    const auto type_id = [&](std::string_view name) {
        const auto at = std::find_if(plan.type_bindings().begin(), plan.type_bindings().end(), [&](const auto& row) { return row.original_type == name; });
        if (at == plan.type_bindings().end()) throw std::runtime_error("stock fixture missing binding");
        return at->id;
    };
    if (superweapon_only) {
        // #3935: a Death Star in the attacking fleet is deployed at the map's Death_Star_Position marker and keeps
        // its superweapon identity; the same battle without one deploys none.
        const auto super_name = std::string_view{"Death_Star_II"};
        // WGT-100: the planet's superweapon gate is read from its type; stock authors No on exactly three planets.
        for (const auto* name : {"Alderaan", "The_Maw", "VergessoAsteroids"}) {
            const auto* planet = authored.planet(name);
            expect(planet && planet->planet_is_destroyable_by_tsw == std::optional<bool>{false}, std::string("WGT-100: ") + name + " is not destroyable by the superweapon");
        }
        {
            const auto* nal_hutta = authored.planet("NalHutta");
            expect(nal_hutta && !nal_hutta->planet_is_destroyable_by_tsw, "WGT-100: an unauthored planet carries no value");
        }
        for (const bool with_super : {true, false}) {
            gc::GalacticSetup initial; initial.seed = options.seed; initial.content_identity = plan.galaxy().content_identity;
            initial.players = plan.galaxy().players; initial.seats = options.seats; initial.planets = plan.galaxy().planets;
            initial.planets.front().owner = 1;
            initial.fleets = {{10, 1, initial.planets.front().id, {{100, type_id("Corellian_Corvette")}}},
                {11, 2, initial.planets.front().id, {{200, type_id("Star_Destroyer")}}}};
            if (with_super) initial.fleets.back().members.push_back({201, type_id(super_name)});
            initial.player_economy = gc::PlayerEconomySetup{{{1, whole(10000), whole(100000), 0, 5},
                {2, whole(10000), whole(100000), 0, 5}, {3, whole(10000), whole(100000), 0, 5}, {4, {}, whole(100000), 0, 5}}};
            auto galaxy = take(gc::GalacticSession::create(initial));
            campaign::ConflictRecord conflict; conflict.id = 900; conflict.planet = initial.planets.front().id;
            conflict.invader = 2; conflict.defender = 1; conflict.seats = {{{1}, 1}, {{2}, 2}};
            const auto location = std::find_if(plan.locations().begin(), plan.locations().end(), [&](const auto& row) {
                return row.planet && row.planet->id == conflict.planet;
            });
            conflict.map_identity = authored.planet(location->original_type)->space_tactical_map;
            for (const auto& fleet : initial.fleets) for (const auto& member : fleet.members)
                conflict.forces.push_back({member.id, member.type, fleet.owner, fleet.id});
            std::sort(conflict.forces.begin(), conflict.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
            const auto resolved = take(provider->resolve(conflict, *galaxy.snapshot(), 901));
            const auto& units = resolved.conflict.tactical.units;
            for (const auto& unit : units) std::cout << "SUPERWEAPON_UNIT with=" << with_super << " id=" << unit.entity_id
                << " type=" << unit.type_id << " owner=" << unit.owner
                << " x=" << unit.position.x.raw() / sim::math::Fixed::scale << " y=" << unit.position.y.raw() / sim::math::Fixed::scale
                << " z=" << unit.position.z.raw() / sim::math::Fixed::scale << "\n";
            const auto super_units = std::count_if(units.begin(), units.end(), [&](const auto& unit) {
                return unit.type_id == skirmish::type_id(super_name);
            });
            expect(super_units == (with_super ? 1 : 0), with_super ? "the attacking Death Star is a battle unit" : "no Death Star in the fleet, none in the battle");
            if (with_super) {
                // TSW-01: form_space_entry repositions it from the map's planet backdrop: below the ship plane (the
                // backdrop's authored height plus the type's 1200; the installed run puts it at z -2800 on this map) and
                // facing the battlefield centre, wherever the formation put it. The rule's arithmetic is pinned by
                // skirmish_start_contracts; this proves the campaign path applies it.
                const auto unit = std::find_if(units.begin(), units.end(), [&](const auto& row) { return row.type_id == skirmish::type_id(super_name); });
                const auto scale = static_cast<double>(sim::math::Fixed::scale);
                const auto x = static_cast<double>(unit->position.x.raw()) / scale, y = static_cast<double>(unit->position.y.raw()) / scale;
                expect(unit->position.z == whole(-2800), "TSW-01: the Death Star stands at the backdrop's height plus 1200");
                const auto yaw = 2.0 * std::atan2(static_cast<double>(unit->rotation.z.raw()), static_cast<double>(unit->rotation.w.raw()));
                const auto toward_centre = std::atan2(-y, -x);
                auto turn = std::fabs(yaw - toward_centre); if (turn > 3.14159265358979) turn = 6.28318530717959 - turn;
                expect((x != 0.0 || y != 0.0) && turn < 0.01, "TSW-01: the Death Star faces the battlefield centre");
            }

            expect(resolved.conflict.superweapon == (with_super ? 201U : 0U), "the conflict names the superweapon force");
            // WR-43: its behaviour forbids its owner's retreat from the battle.
            expect(resolved.content.retreat && resolved.content.retreat->superweapons
                    == (with_super ? std::vector<sim::EntityId>{201} : std::vector<sim::EntityId>{}),
                "WR-43: the battle's retreat ban names the Death Star");
            expect(resolved.conflict.planet_destroyable_by_tsw && !resolved.conflict.planet_destroyed,
                "WGT-100: the conflict carries the planet's gate facts (destroyable, not yet destroyed)");
            if (with_super) {
                const auto& tsw = resolved.conflict.tactical.tsw;
                expect(tsw && tsw->conflict && tsw->conflict->planet_destroyable == resolved.conflict.planet_destroyable_by_tsw
                        && tsw->conflict->planet_destroyed == resolved.conflict.planet_destroyed,
                    "WGT-100: the super weapon's gate reads the conflict record's planet facts");
            }
        }
        return;
    }
    if (population_only) {
        for (const auto name : {std::string_view{"Executor_Super_Star_Destroyer"}, std::string_view{"Slave_I"}}) {
            const bool executor = name == "Executor_Super_Star_Destroyer";
            const auto count = executor ? 7U : 1U;
            const auto type = type_id(name);
            gc::GalacticSetup initial; initial.seed = options.seed; initial.content_identity = plan.galaxy().content_identity;
            initial.players = plan.galaxy().players; initial.seats = options.seats; initial.planets = plan.galaxy().planets;
            initial.planets.front().owner = 1;
            initial.fleets = {{10, 1, initial.planets.front().id, {{100, type_id("Corellian_Corvette")}}},
                {11, 2, initial.planets.front().id, {}}};
            for (sim::EntityId id = 200; id < 200 + count; ++id) initial.fleets.back().members.push_back({id, type});
            if (!executor) {
                // WGT-21: the hero remains in its authored ship transport;
                // an empty galactic transport is faithfully removed at entry.
                initial.rules.maximum_fleet_movement_distance = whole(10000);
                initial.fleet_control.emplace(); initial.movement.emplace(); initial.movement->mode_modifier = whole(1);
                for (const auto member_name : {std::string_view{"Corellian_Corvette"}, std::string_view{"Slave_I"}, std::string_view{"Boba_Fett"}}) {
                    const auto member_type = type_id(member_name);
                    const bool transport = member_name == "Slave_I";
                    initial.fleet_control->types.push_back({member_type, transport, true, false});
                    initial.movement->types.push_back({member_type, whole(1), {}, 0, true, false, false, false, transport});
                }
                std::sort(initial.fleet_control->types.begin(), initial.fleet_control->types.end(), [](const auto& a, const auto& b) { return a.type < b.type; });
                std::sort(initial.movement->types.begin(), initial.movement->types.end(), [](const auto& a, const auto& b) { return a.type < b.type; });
                for (const auto& player : initial.players) {
                    initial.movement->players.push_back({player.player_id, whole(1), {}, false});
                    for (const auto& planet : initial.planets) initial.movement->access.push_back({player.player_id, planet.id, true, false});
                }
                for (const auto& planet : initial.planets) initial.movement->planets.push_back({planet.id, {}, false});
                initial.movement->contents.push_back({200, {{250, type_id("Boba_Fett")}}});
            }
            initial.player_economy = gc::PlayerEconomySetup{{{1, whole(10000), whole(100000), 0, 5},
                {2, whole(10000), whole(100000), 0, 5}, {3, whole(10000), whole(100000), 0, 5}, {4, {}, whole(100000), 0, 5}}};
            auto galaxy = take(gc::GalacticSession::create(initial));
            campaign::ConflictRecord conflict; conflict.id = 900; conflict.planet = initial.planets.front().id;
            conflict.invader = 2; conflict.defender = 1; conflict.seats = {{{1}, 1}, {{2}, 2}};
            const auto location = std::find_if(plan.locations().begin(), plan.locations().end(), [&](const auto& row) {
                return row.planet && row.planet->id == conflict.planet;
            });
            conflict.map_identity = authored.planet(location->original_type)->space_tactical_map;
            for (const auto& fleet : initial.fleets) for (const auto& member : fleet.members)
                conflict.forces.push_back({member.id, member.type, fleet.owner, fleet.id});
            std::sort(conflict.forces.begin(), conflict.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
            const auto resolved = take(provider->resolve(conflict, *galaxy.snapshot(), 901));
            const auto deployed = std::count_if(resolved.conflict.tactical.units.begin(), resolved.conflict.tactical.units.end(), [&](const auto& unit) {
                return unit.type_id == skirmish::type_id(name) && unit.owner == 2;
            });
            expect(deployed == (executor ? 6 : 1), "installed space population admits six cost-3 Executors at cap 20 and the cost-1 hero");
            if (!executor) expect(std::any_of(resolved.conflict.tactical.units.begin(), resolved.conflict.tactical.units.end(), [&](const auto& unit) {
                return unit.entity_id == 200 && unit.type_id == skirmish::type_id(name)
                    && std::any_of(unit.contained.begin(), unit.contained.end(), [](const auto& rider) { return rider.entity_id == 250; });
            }), "Boba Fett enters battle in the occupied Slave I transport used by the population contract");
            if (!executor) {
                const auto& registered = resolved.conflict.tactical.campaign->population_registered;
                expect(!std::binary_search(registered.begin(), registered.end(), sim::EntityId{200}),
                    "WGT-19: the occupied Slave I transport registers no population");
            }
            const auto& reserves = resolved.conflict.tactical.campaign->reserves;
            expect(reserves.size() == (executor ? 1U : 0U), "only the Executor surplus becomes a persistent reserve");
            if (executor) expect(reserves.size() == 1 && reserves.front().id == 200,
                "same-type GC split deploys from the back and retains the first roster identity");
            std::vector<std::string> reference;
            for (const unsigned workers : {1U, 2U, 4U, 8U}) {
                auto content = resolved.content;
                // The admission contract isolates population from combat and fog.
                content.combat = {}; content.fog.reset(); content.victory = {};
                auto battle = take(tt::TacticalSession::create(resolved.conflict.tactical, content));
                const platform::ThreadWorkerAdapter pool(workers);
                const auto view = [&]() -> const tt::EconomyView& {
                    const auto rows = battle.snapshot()->economy();
                    return *std::find_if(rows.begin(), rows.end(), [](const auto& row) { return row.player == 2; });
                };
                expect(view().population == (executor ? 18U : 0U) && view().population_cap == 20,
                    "campaign initial accounting uses space cost, excludes spawned garrisons and counts nothing for an occupied transport (WGT-19)");
                if (executor && reserves.size() == 1) {
                    const auto first = std::find_if(resolved.conflict.tactical.units.begin(), resolved.conflict.tactical.units.end(),
                        [&](const auto& unit) { return unit.type_id == skirmish::type_id(name) && unit.owner == 2; });
                    expect(first != resolved.conflict.tactical.units.end(), "installed Executor is deployed");
                    if (first == resolved.conflict.tactical.units.end()) return;
                    const auto type_crc = skirmish::type_id(name);
                    check(battle.submit({{0, 2, 0}, {}, tt::ReinforcePayload{type_crc, first->position, reserves.front().id}}));
                    static_cast<void>(take(battle.step(pool)));
                    expect(battle.ledgers()[1].pool.size() == 1 && view().population == 18,
                        "cost-3 reserve cannot consume the two remaining cap points");
                    check(battle.submit({{1, 2, 0}, {first->entity_id}, tt::DamagePayload{whole(1000000000)}}));
                    static_cast<void>(take(battle.step(pool)));
                    expect(view().population == 15, "destroyed initial Executor releases its cost-3 share");
                    std::optional<sim::math::Vec3> drop;
                    for (std::uint32_t attempt = 0; attempt < 101 && !drop; ++attempt) {
                        const auto candidate = tt::reinforcement_search_candidate(first->position, attempt, {}, content.economy.bounds);
                        if (candidate && take(battle.reinforcement_point(2, type_crc, *candidate))) drop = candidate;
                    }
                    expect(drop.has_value(), "installed reserve has a valid drop point after loss");
                    if (!drop) return;
                    check(battle.submit({{2, 2, 0}, {}, tt::ReinforcePayload{type_crc, *drop, reserves.front().id}}));
                    static_cast<void>(take(battle.step(pool)));
                    expect(battle.ledgers()[1].pool.empty() && view().population == 18,
                        "initial reserve is callable after population frees and charges the same space cost");
                } else static_cast<void>(take(battle.step(pool)));
                const auto saved = take(battle.save_checkpoint_state());
                auto restored = take(tt::TacticalSession::create(resolved.conflict.tactical, content));
                // Use the sealed executed command stream for checkpoint cursor validation.
                for (const auto& command : battle.record().commands) check(restored.submit(command));
                check(restored.load_checkpoint_state(saved));
                expect(restored.state_sha256() == battle.state_sha256(), "space population and reserves survive checkpoint restore");
                const std::vector<std::string> hashes{battle.state_sha256(), battle.snapshot()->sha256()};
                if (reference.empty()) reference = hashes;
                else expect(reference == hashes, "space population admission and recall agree on 1/2/4/8 workers");
            }
            if (executor) {
                // Source-baseline witness: BASE's loader omitted this field entirely.
                auto baseline_types = types;
                const_cast<units::GalacticType*>(baseline_types.find(name))->space_override_population_value.reset();
                const auto baseline = take(campaign::prepare_stock_space_entry(files, catalog.catalog, authored, baseline_types, plan));
                const auto before = take(baseline->resolve(conflict, *galaxy.snapshot(), 901));
                expect(std::count_if(before.conflict.forces.begin(), before.conflict.forces.end(), [&](const auto& force) {
                    return force.type == type && force.role == campaign::ForceRole::deployed;
                }) == 7, "BASE population binding deploys all seven Executors by treating the type as cost zero");
                std::cout << "SPACE_POPULATION_BASELINE Executor deployed=7 actual_population=21 cap=20; fixed deployed=6 reserve=1 population=18\n";
            }
        }
        return;
    }
    gc::GalacticSetup setup; setup.seed = options.seed; setup.content_identity = plan.galaxy().content_identity;
    setup.players = plan.galaxy().players; setup.seats = options.seats; setup.planets = plan.galaxy().planets;
    setup.planets.front().owner = 2;
    setup.fleets = {{10, 1, setup.planets.front().id, {}}, {11, 2, setup.planets.front().id, {{200, type_id("Tartan_Patrol_Cruiser")}}}};
    for (sim::EntityId id = 100; id < 140; ++id) setup.fleets.front().members.push_back({id, type_id("Rebel_X-Wing_Squadron")});
    setup.rules.maximum_fleet_movement_distance = whole(10000);
    setup.fleet_control.emplace(); setup.movement.emplace(); setup.movement->mode_modifier = whole(1);
    for (const auto name : {"Rebel_X-Wing_Squadron", "Tartan_Patrol_Cruiser", "Gallofree_Transport", "Generic_Fleet_Commander_Rebel", "Imperial_Landing_Craft", "Darth_Vader"}) {
        const auto id = type_id(name); const bool transport = std::string_view(name) == "Gallofree_Transport" || std::string_view(name) == "Imperial_Landing_Craft";
        setup.fleet_control->types.push_back({id, transport, true, false});
        setup.movement->types.push_back({id, whole(1), {}, 0, true, false, false, false, transport});
    }
    std::sort(setup.fleet_control->types.begin(), setup.fleet_control->types.end(), [](const auto& a, const auto& b) { return a.type < b.type; });
    std::sort(setup.movement->types.begin(), setup.movement->types.end(), [](const auto& a, const auto& b) { return a.type < b.type; });
    for (const auto& player : setup.players) {
        setup.movement->players.push_back({player.player_id, whole(1), {}, false});
        for (const auto& p : setup.planets) setup.movement->access.push_back({player.player_id, p.id, true, false});
    }
    for (const auto& p : setup.planets) setup.movement->planets.push_back({p.id, {}, false});
    setup.fleets.back().members.push_back({250, type_id("Imperial_Landing_Craft")});
    setup.movement->contents.push_back({250, {{450, type_id("Darth_Vader")}}});
    for (sim::EntityId id = 300; id < 330; ++id) {
        setup.fleets.front().members.push_back({id, type_id("Gallofree_Transport")});
        setup.movement->contents.push_back({id, {{id + 100, type_id("Generic_Fleet_Commander_Rebel")}}});
    }
    // WGT-122: two authored scout companies supply eight walkers. The
    // company's XML chooses its transport and constituents, on either side.
    const auto* ground_company = types.find("Imperial_Heavy_Scout_Squad");
    expect(ground_company && !ground_company->company_units.empty() && !ground_company->company_transport.empty(),
        "installed ground-company fixture has authored transport and constituents");
    if (!ground_company) throw std::runtime_error("installed ground company is absent");
    sim::EntityId ground_id = 500;
    for (const auto owner : {1U, 2U}) for (unsigned company = 0; company < 2; ++company) {
        const sim::EntityId transport = (owner == 1 ? 330U : 251U) + company;
        setup.fleets[owner == 1 ? 0 : 1].members.push_back({transport, type_id(ground_company->company_transport)});
        gc::MovementContents contents; contents.container = transport;
        for (const auto& name : ground_company->company_units) {
            const auto id = type_id(name); contents.children.push_back({ground_id++, id});
            if (std::none_of(setup.movement->types.begin(), setup.movement->types.end(), [id](const auto& row) { return row.type == id; })) {
                setup.fleet_control->types.push_back({id, false, true, false});
                setup.movement->types.push_back({id, whole(1), {}, 0, true});
            }
        }
        setup.movement->contents.push_back(std::move(contents));
    }
    std::sort(setup.fleet_control->types.begin(), setup.fleet_control->types.end(), [](const auto& a, const auto& b) { return a.type < b.type; });
    std::sort(setup.movement->types.begin(), setup.movement->types.end(), [](const auto& a, const auto& b) { return a.type < b.type; });
    std::sort(setup.movement->contents.begin(), setup.movement->contents.end(), [](const auto& a, const auto& b) { return a.container < b.container; });
    setup.player_economy = gc::PlayerEconomySetup{{{1, whole(10000), whole(100000), 0, 5}, {2, whole(10000), whole(100000), 0, 5},
        {3, whole(75000), whole(100000), 0, 5}, {4, {}, whole(100000), 0, 5}}};
    auto galaxy = take(gc::GalacticSession::create(setup));
    campaign::ConflictRecord record; record.id = 900; record.planet = setup.planets.front().id;
    record.invader = 1; record.defender = 2; record.station_level = 2;
    const auto planet = std::find_if(plan.locations().begin(), plan.locations().end(), [&](const auto& p) { return p.planet && p.planet->id == record.planet; });
    record.map_identity = authored.planet(planet->original_type)->space_tactical_map;
    record.seats = {{{1}, 1}, {{2}, 2}};
    for (const auto& fleet : setup.fleets) for (const auto& member : fleet.members) record.forces.push_back({member.id, member.type, fleet.owner, fleet.id});
    std::sort(record.forces.begin(), record.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    expect(provider->available(record), "an unreachable story rocket prototype does not alter supported battles");
    auto seeded = record;
    seeded.forces.push_back({800, type_id("UM06_EclipseDefensePad"), 2, 11});
    expect(provider->available(seeded), "RFL-03: a reachable stock seeded rocket profile is now available in GC");
    auto resolved = take(provider->resolve(record, *galaxy.snapshot(), 901));
    expect(std::count_if(resolved.conflict.forces.begin(), resolved.conflict.forces.end(), [](const auto& force) {
        return force.id >= 500 && force.id < 516 && force.role == campaign::ForceRole::rider;
    }) == 8, "stock defender's eight ground constituents enter inside two XML transports");
    {
        // WGT-19: a transport enters as itself with its passengers inside and registers no population.
        std::vector<sim::EntityId> transports;
        for (const auto& force : resolved.conflict.forces)
            if (force.id >= 500 && force.id < 516 && force.role == campaign::ForceRole::rider) transports.push_back(force.carrier);
        std::sort(transports.begin(), transports.end());
        transports.erase(std::unique(transports.begin(), transports.end()), transports.end());
        const auto& registered = resolved.conflict.tactical.campaign->population_registered;
        expect(transports.size() == 2 && std::none_of(transports.begin(), transports.end(), [&](const sim::EntityId id) {
            return std::binary_search(registered.begin(), registered.end(), id);
        }), "WGT-19: the two occupied XML transports register no population");
    }
    expect(std::count_if(resolved.conflict.forces.begin(), resolved.conflict.forces.end(), [](const auto& force) {
        return force.id >= 500 && force.id < 516 && force.role == campaign::ForceRole::reinforcement && force.carrier;
    }) == 8, "stock over-cap ground companies preserve eight contained reserve identities");
    const auto ground_view = take(provider->presentation(resolved.conflict, resolved.content));
    for (const auto& name : ground_company->company_units)
        expect(!ground_view->tables.find(name), "ordinary ground members do not load spatial combat profiles");
    const auto commander = std::find_if(resolved.conflict.forces.begin(), resolved.conflict.forces.end(), [](const auto& force) { return force.id == 400; });
    expect(commander != resolved.conflict.forces.end() && commander->carrier == 300,
        "WGT-119: squadrons never rate, so a side of squadrons and transports has no flagship and the commander stays in its transport");
    expect(std::none_of(resolved.conflict.forces.begin(), resolved.conflict.forces.end(), [&](const auto& rider) {
        return rider.carrier && std::any_of(resolved.conflict.forces.begin(), resolved.conflict.forces.end(), [&](const auto& carrier) {
            return carrier.id == rider.carrier && carrier.type == type_id("Rebel_X-Wing_Squadron");
        });
    }), "WGT-119: no rider rides a fighter squadron");
    expect(resolved.conflict.tactical.skirmish && resolved.conflict.station && resolved.conflict.station_level == 2,
        "stock authored planet map creates current faction station");
    {
        // #10319: the station chain is data. Re-level the defender's level-2 station to 7: a level 7 planet station
        // registers its type and the battle enters with it (no hard-coded level 5 in the station table).
        auto tall_types = types;
        const auto defender_faction = std::find_if(plan.player_bindings().begin(), plan.player_bindings().end(),
            [&](const auto& b) { return b.player.player_id == record.defender; });
        expect(defender_faction != plan.player_bindings().end(), "level 7 station fixture finds the defender faction");
        std::string tall_name;
        if (defender_faction != plan.player_bindings().end())
            for (const auto& type : tall_types.types) {
                if (type.base_level != 2 || std::find(type.behavior.begin(), type.behavior.end(), "DUMMY_STAR_BASE") == type.behavior.end()) continue;
                if (std::any_of(type.affiliation.begin(), type.affiliation.end(), [&](const auto& f) {
                    return std::equal(f.begin(), f.end(), defender_faction->faction.begin(), defender_faction->faction.end(),
                        [](char x, char y) { return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y)); }); })) { tall_name = type.name; break; }
            }
        expect(!tall_name.empty(), "level 7 station fixture finds the defender's level 2 station type");
        if (!tall_name.empty()) {
            const_cast<units::GalacticType*>(tall_types.find(tall_name))->base_level = 7;
            const auto tall_provider = take(campaign::prepare_stock_space_entry(files, catalog.catalog, authored, tall_types, plan));
            auto tall = record; tall.station_level = 7;
            const auto tall_resolved = take(tall_provider->resolve(tall, *galaxy.snapshot(), 902));
            expect(tall_resolved.conflict.station && tall_resolved.conflict.station_level == 7,
                "a level 7 planet station enters battle with its data-driven station type");
        }
    }
    expect(std::any_of(resolved.conflict.forces.begin(), resolved.conflict.forces.end(), [](const auto& f) { return f.role == campaign::ForceRole::reinforcement; }),
        "stock faction cap leaves over-cap persistent reserves");
    expect(resolved.conflict.tactical.campaign && std::any_of(resolved.conflict.tactical.campaign->reserves.begin(), resolved.conflict.tactical.campaign->reserves.end(), [](const auto& r) {
        return !r.contained.empty() && r.contained.front().entity_id == r.id + 100 && r.contained.front().parent == r.id;
    }), "stock over-cap transport preserves its exact passenger tree in the reserve binding");
    const auto unique_rider = std::find_if(resolved.conflict.forces.begin(), resolved.conflict.forces.end(), [](const auto& force) { return force.id == 450; });
    expect(unique_rider != resolved.conflict.forces.end() && unique_rider->role == campaign::ForceRole::rider
        && std::binary_search(resolved.conflict.tactical.campaign->population_registered.begin(),
            resolved.conflict.tactical.campaign->population_registered.end(), unique_rider->carrier),
        "stock unique passenger ship registers population with its temporary identity");
    const auto companion_view = take(provider->presentation(resolved.conflict, resolved.content));
    const auto companion = std::find_if(resolved.conflict.tactical.units.begin(), resolved.conflict.tactical.units.end(), [&](const auto& unit) {
        return unique_rider != resolved.conflict.forces.end() && unit.entity_id == unique_rider->carrier;
    });
    const auto carrier = std::find_if(companion_view->tables.units.begin(), companion_view->tables.units.end(), [&](const auto& type) {
        return companion != resolved.conflict.tactical.units.end() && skirmish::type_id(type.id) == companion->type_id;
    });
    const auto* vader_team = carrier == companion_view->tables.units.end() ? nullptr
        : companion_view->tables.find(carrier->replenish_team);
    expect(vader_team && vader_team->lua_script == "ObjectScript_VaderTIESquadron",
        "stock Rebel entry retains the scripted team Vader's carrier can create: "
            + (carrier == companion_view->tables.units.end() ? std::string("missing carrier") : carrier->id + "/" + carrier->replenish_team));
    if (vader_team && !vader_team->lua_script.empty()) {
        auto manifest_proof = take(provider->prepare_ai(resolved.conflict));
        check(manifest_proof.scripts.create_instance(42, "Data/Scripts/GameObject/" + vader_team->lua_script + ".lua"));
    }
    installed_layer_services(files, catalog.catalog, authored, types, options);
    auto staging = take(campaign::GameSession::create(setup));
    auto ai = campaign::space_entry_script_services(provider);
    staging.set_child_configurator(std::move(ai.bind));
    check(staging.stage_battle(resolved.conflict, resolved.content, take(ai.scripts(resolved.conflict))));
    const platform::ThreadWorkerAdapter executor(1);
    const auto first_tick = take(staging.step(executor));
    expect(first_tick.diagnostics.empty(), "stock Rebel entry against an Empire fleet carrying Vader stages and steps without script diagnostics");
    const auto reference_hash = first_tick.state_hash.get();
    expect(take(provider->content(resolved.conflict)).durability == resolved.content.durability,
        "stock recorded child rebinds exact content");
    const auto hash_before_presentation = staging.state_sha256();
    auto diagnostic_content = resolved.content;
    core::LoadNote diagnostic_note;
    diagnostic_note.code = "EAWR-LOAD-0001"; diagnostic_note.object = "synthetic-presentation-note";
    diagnostic_note.message = "preserve startup diagnostics";
    diagnostic_content.load_notes.push_back(diagnostic_note);
    const auto view = take(provider->presentation(resolved.conflict, diagnostic_content));
    expect(view->content.load_notes.size() == diagnostic_content.load_notes.size()
        && view->content.load_notes.back().object == diagnostic_note.object
        && view->content.load_notes.back().message == diagnostic_note.message,
        "prepared stock presentation retains startup load notes");
    expect(view->setup == resolved.conflict.tactical, "presentation receives exact immutable resolved setup");
    expect(view->start && view->start->setup == resolved.conflict.tactical && !view->start->markers.empty(),
        "first presentation copies already prepared native start metadata");
    {
        // BA-72: a battle the story links (a plot, no corruption mission) has no tactical intro speech; an ordinary battle keeps it.
        const auto enabled = [](const auto& briefings) {
            return std::count_if(briefings.begin(), briefings.end(), [](const auto& row) { return row.enabled; });
        };
        auto linked_record = record; linked_record.id = 950; linked_record.story_plot = "STORY_LINKED_TEST_PLOT";
        auto linked = take(provider->resolve(linked_record, *galaxy.snapshot(), 951));
        const auto linked_view = take(provider->presentation(linked.conflict, linked.content));
        expect(!view->briefings.empty()
            && enabled(view->briefings) == static_cast<std::ptrdiff_t>(view->briefings.size())
            && linked_view->briefings.size() == view->briefings.size() && enabled(linked_view->briefings) == 0,
            "BA-72: a story-linked battle has no tactical intro speech; an ordinary battle keeps it");
    }
    const auto fresh_provider = take(campaign::prepare_stock_space_entry(files, catalog.catalog, authored, types, plan));
    const auto fresh_view = take(fresh_provider->presentation(resolved.conflict, resolved.content));
    expect(fresh_view->start && fresh_view->start->setup == resolved.conflict.tactical
        && fresh_view->start->markers.empty() && fresh_view->start->units.size() == resolved.conflict.tactical.units.size(),
        "fresh provider projects exact retained actors without inventing unsaved fleet markers");
    expect(staging.state_sha256() == hash_before_presentation,
        "presentation metadata creation leaves the authoritative state hash unchanged");
    // A battle that permits debug commands binds the campaign's other types as lookup-only content (debug spawn types):
    // the rocket may be there, but never as a roster, victory or rule type.
    expect(!view->tables.find("UM06_EclipseDefensePad") || view->tables.is_script_named("UM06_EclipseDefensePad"),
        "unreachable story rocket is absent from this battle's closure");
    // The campaign subset keeps a type's retreat self-destruct explosion with the type (star bases author one).
    for (const auto& type : view->tables.units) {
        if (type.retreat_self_destruct.empty()) continue;
        expect(type.retreat_self_destruct_index < view->tables.projectiles.size()
            && view->tables.projectiles[type.retreat_self_destruct_index].id == type.retreat_self_destruct,
            "campaign battle table resolves " + type.id + " retreat self-destruct explosion");
    }
    const auto* squadron = view->tables.find("Rebel_X-Wing_Squadron");
    expect(view->tables.find("Tartan_Patrol_Cruiser") && squadron && !squadron->members.empty()
        && std::all_of(squadron->members.begin(), squadron->members.end(), [&](const auto& member) { return view->tables.find(member.craft); }),
        "battle closure retains the participating cruiser and transitively spawned squadron craft");
    if (view->start) {
        skirmish::StartInputs ai_inputs; ai_inputs.tables = &view->tables;
        const auto ai_table = skirmish::ai_setup(*view->start, ai_inputs, view->tables);
        const auto ship = std::find_if(ai_table.content.types.begin(), ai_table.content.types.end(),
            [](const auto& type) { return type.name == "TARTAN_PATROL_CRUISER"; });
        const auto* tactical_ship = view->tables.find("Tartan_Patrol_Cruiser");
        expect(tactical_ship && tactical_ship->unit_ai && tactical_ship->targeting
            && ship != ai_table.content.types.end() && ship->unit_ai && ship->targeting,
            "stock GC tactical battle table retains UnitAI tracking and targeting for its cruiser");
    }
    for (const auto workers : {2U, 4U, 8U}) {
        const auto repeated = take(provider->resolve(record, *galaxy.snapshot(), 901));
        const auto repeated_view = take(provider->presentation(repeated.conflict, repeated.content));
        expect(repeated.conflict == resolved.conflict
            && units::canonical_encoding(repeated_view->tables) == units::canonical_encoding(view->tables),
            "the same record produces identical projected indices and canonical content");
        auto replay_stage = take(campaign::GameSession::create(setup));
        auto scripts = campaign::space_entry_script_services(provider);
        replay_stage.set_child_configurator(std::move(scripts.bind));
        check(replay_stage.stage_battle(repeated.conflict, repeated.content, take(scripts.scripts(repeated.conflict))));
        expect(take(replay_stage.step(platform::ThreadWorkerAdapter(workers))).state_hash.get() == reference_hash,
            "stock projected content stages and steps identically on 1/2/4/8 workers");
    }
    auto plain_record = record;
    plain_record.forces.erase(std::remove_if(plain_record.forces.begin(), plain_record.forces.end(),
        [](const auto& force) { return force.id == 250; }), plain_record.forces.end());
    auto plain_setup = setup;
    auto& plain_defenders = plain_setup.fleets.back().members;
    plain_defenders.erase(std::remove_if(plain_defenders.begin(), plain_defenders.end(),
        [](const auto& member) { return member.id == 250; }), plain_defenders.end());
    auto& plain_contents = plain_setup.movement->contents;
    plain_contents.erase(std::remove_if(plain_contents.begin(), plain_contents.end(),
        [](const auto& contents) { return contents.container == 250; }), plain_contents.end());
    const auto plain_galaxy = take(gc::GalacticSession::create(plain_setup));
    auto plain_entry = take(provider->resolve(plain_record, *plain_galaxy.snapshot(), 902));
    auto plain_stage = take(campaign::GameSession::create(plain_setup));
    auto plain_scripts = campaign::space_entry_script_services(provider);
    plain_stage.set_child_configurator(std::move(plain_scripts.bind));
    check(plain_stage.stage_battle(plain_entry.conflict, plain_entry.content, take(plain_scripts.scripts(plain_entry.conflict))));
    const auto plain_tick = take(plain_stage.step(platform::ThreadWorkerAdapter(1)));
    expect(plain_tick.diagnostics.empty(), "stock Rebel entry on a plain planet stages and steps without attachment diagnostics");
    // WGP-188: three separate planet entitlements, including a noncombatant owner.
    auto corrupted = record;
    corrupted.upgrades = {{type_id("Generic_Racketeering_Corruption_Upgrade"), record.planet, 1},
        {type_id("Generic_Racketeering_Corruption_Upgrade"), record.planet, 2},
        {type_id("Underworld_Racketeering_Corruption_Upgrade"), record.planet, 3}};
    auto corrupted_entry = take(provider->resolve(corrupted, *galaxy.snapshot(), 901));
    const auto third_owner = std::find_if(corrupted_entry.conflict.tactical.players.begin(), corrupted_entry.conflict.tactical.players.end(),
        [](const auto& p) { return p.player_id == 3; });
    expect(third_owner != corrupted_entry.conflict.tactical.players.end() && third_owner->team_id == 2 && !third_owner->commandable(),
        "WGT-123: stock nonparticipant corruption owner uses the third hostile relation class and no command seat");
    expect(corrupted_entry.conflict.upgrades == corrupted.upgrades && corrupted_entry.conflict.tactical.campaign
        && corrupted_entry.conflict.tactical.campaign->upgrades.size() == resolved.conflict.tactical.campaign->upgrades.size() + 3,
        "stock corrupted planet creates every owner's separate tactical corruption object");
    for (const auto& upgrade : corrupted_entry.conflict.tactical.campaign->upgrades) {
        if (upgrade.type != type_id("Generic_Racketeering_Corruption_Upgrade")
            && upgrade.type != type_id("Underworld_Racketeering_Corruption_Upgrade")) continue;
        const auto object = std::find_if(corrupted_entry.conflict.tactical.units.begin(), corrupted_entry.conflict.tactical.units.end(),
            [&](const auto& unit) { return unit.entity_id == upgrade.holder; });
        expect(object != corrupted_entry.conflict.tactical.units.end() && object->owner == upgrade.owner
            && object->type_id == upgrade.type && object->position == sim::math::Vec3{}
            && object->rotation == sim::math::identity_quat(),
            "corruption objects use their authored type, owning player and the origin");
        expect(std::none_of(corrupted_entry.conflict.forces.begin(), corrupted_entry.conflict.forces.end(),
            [&](const auto& force) { return force.id == upgrade.holder; }), "planet modifier objects never become fleet forces");
    }
    const auto* salvage = corrupted_entry.content.economy.upgrade(type_id("Underworld_Racketeering_Corruption_Upgrade"));
    expect(salvage && salvage->bounties.size() == 1 && salvage->bounties.front().percentage == whole(1),
        "stock salvage ability is loaded with its authored percentage");
    std::vector<tt::FactionId> salvage_targets;
    for (const auto name : {"Empire", "Rebel", "Hutts", "Pirates"}) salvage_targets.push_back(skirmish::faction_id(name));
    std::sort(salvage_targets.begin(), salvage_targets.end());
    expect(salvage && salvage->bounties.size() == 1 && salvage->bounties.front().factions == salvage_targets
        && !salvage->bounties.front().all_allies, "stock salvage parses its target factions and disabled allied propagation");
    const auto corruption_view = take(provider->presentation(corrupted_entry.conflict, corrupted_entry.content));
    auto authored_bounty = corruption_view->tables;
    authored_bounty.units.front().category_bits = 3;
    authored_bounty.units.front().bounty_sp = whole(0);
    authored_bounty.units.front().bounty_mp = whole(-1);
    authored_bounty.constants.bounty_sp = {{1, whole(7)}, {2, whole(11)}};
    authored_bounty.constants.bounty_mp = {{1, whole(23)}, {2, whole(19)}};
    auto bounty_inputs = synthetic_inputs(authored_bounty);
    const auto bounty_type = skirmish::type_id(authored_bounty.units.front().id);
    const auto bounty_amount = [&](const auto& rules) {
        const auto row = std::find_if(rules.bounty_values.begin(), rules.bounty_values.end(),
            [&](const auto& value) { return value.first == bounty_type; });
        if (row == rules.bounty_values.end()) throw std::runtime_error("bounty type missing");
        return row->second;
    };
    expect(bounty_amount(take(skirmish::economy_rules(*corruption_view->start, bounty_inputs, authored_bounty, true))) == whole(0),
        "zero single-player override wins over authored category defaults");
    authored_bounty.units.front().bounty_sp = whole(-1);
    expect(bounty_amount(take(skirmish::economy_rules(*corruption_view->start, bounty_inputs, authored_bounty, true))) == whole(11),
        "negative single-player override selects the maximum applicable authored single-player category");
    authored_bounty.campaign_multiplayer = true;
    expect(bounty_amount(take(skirmish::economy_rules(*corruption_view->start, bounty_inputs, authored_bounty, true))) == whole(23),
        "negative multiplayer override selects the maximum applicable authored multiplayer category");
    std::string corruption_hash;
    for (const unsigned workers : {1U, 2U, 4U, 8U}) {
        auto corrupted_stage = take(campaign::GameSession::create(setup));
        auto corrupted_ai = campaign::space_entry_script_services(provider);
        corrupted_stage.set_child_configurator(std::move(corrupted_ai.bind));
        check(corrupted_stage.stage_battle(corrupted_entry.conflict, corrupted_entry.content, take(corrupted_ai.scripts(corrupted_entry.conflict))));
        const auto corrupt_tick = take(corrupted_stage.step(platform::ThreadWorkerAdapter(workers)));
        expect(corrupt_tick.diagnostics.empty(), "corrupted stock space battle stages and steps without script diagnostics");
        if (corruption_hash.empty()) corruption_hash = corrupt_tick.state_hash.get();
        else expect(corruption_hash == corrupt_tick.state_hash.get(), "installed corruption objects are deterministic on 1/2/4/8 workers");
    }
    auto corruption_battle = take(tt::TacticalSession::create(corrupted_entry.conflict.tactical, corrupted_entry.content));
    campaign::BattleResult corruption_return;
    check(provider->decorate_result(corrupted_entry.conflict, corruption_battle, corruption_return));
    expect(corruption_return.upgrades == corrupted.upgrades, "child return preserves planet entitlements without recording temporary modifier holders");
    const auto background = std::find_if(corruption_return.credits.begin(), corruption_return.credits.end(), [](const auto& row) { return row.player == 3; });
    expect(background != corruption_return.credits.end() && background->credits == whole(75000), "nonparticipant modifier owner retains its real treasury above the combatant cap");
    // Retain the full owner-reported regression: all nine authored types, for all
    // three owners. Inapplicable entries survive once without a temporary holder.
    auto all_corruption = record;
    std::set<tt::TypeId> corruption_types;
    for (const auto name : {"Underworld_Racketeering_Corruption_Upgrade", "Generic_Racketeering_Corruption_Upgrade",
        "Generic_Intimidation_Corruption_Upgrade", "Generic_Piracy_Corruption_Upgrade", "Generic_Kidnapping_Corruption_Upgrade",
        "Generic_Corrupt_Militia_Corruption_Upgrade", "Generic_Bribery_Corruption_Upgrade", "Generic_Black_Market_Corruption_Upgrade",
        "Generic_Bonded_Citizens_Corruption_Upgrade"}) {
        const auto type = type_id(name); corruption_types.insert(type);
        for (const gc::PlayerId owner : {1U, 2U, 3U}) all_corruption.upgrades.push_back({type, record.planet, owner});
    }
    std::sort(all_corruption.upgrades.begin(), all_corruption.upgrades.end(), [](const auto& a, const auto& b) {
        return std::tuple{a.owner, a.holder, a.type} < std::tuple{b.owner, b.holder, b.type};
    });
    const auto all_entry = take(provider->resolve(all_corruption, *galaxy.snapshot(), 901));
    const auto all_view = take(provider->presentation(all_entry.conflict, all_entry.content));
    using OriginCounts = std::map<std::pair<gc::PlayerId, tt::TypeId>, unsigned>;
    OriginCounts expected_origins;
    const std::array<std::string_view, 4> affiliations{"", "Rebel", "Empire", "Underworld"};
    for (const auto& upgrade : all_corruption.upgrades) {
        const auto type = std::find_if(all_view->tables.units.begin(), all_view->tables.units.end(), [&](const auto& row) {
            return skirmish::type_id(row.id) == upgrade.type;
        });
        if (type == all_view->tables.units.end() || !type->production.upgrade_object) continue;
        auto names = type->affiliation; std::replace(names.begin(), names.end(), ',', ' ');
        std::istringstream stream(names); std::string name;
        while (stream >> name) if (name == affiliations.at(upgrade.owner)) { ++expected_origins[{upgrade.owner, upgrade.type}]; break; }
    }
    const auto origin_counts = [&](const auto& entry) {
        OriginCounts counts;
        for (const auto& upgrade : entry.conflict.tactical.campaign->upgrades) if (corruption_types.contains(upgrade.type)) {
            const auto object = std::find_if(entry.conflict.tactical.units.begin(), entry.conflict.tactical.units.end(), [&](const auto& unit) {
                return unit.entity_id == upgrade.holder && unit.type_id == upgrade.type && unit.owner == upgrade.owner;
            });
            if (object != entry.conflict.tactical.units.end()) ++counts[{upgrade.owner, upgrade.type}];
        }
        return counts;
    };
    expect(!expected_origins.empty() && origin_counts(all_entry) == expected_origins,
        "nine-type corruption regression creates one origin object per affiliated upgrade entry");
    auto all_battle = take(tt::TacticalSession::create(all_entry.conflict.tactical, all_entry.content));
    campaign::BattleResult all_return; check(provider->decorate_result(all_entry.conflict, all_battle, all_return));
    expect(all_return.upgrades == all_corruption.upgrades, "all nine types survive return exactly once, including uninstantiated entries");
    auto repeated_record = record; repeated_record.upgrades = all_return.upgrades;
    const auto repeated_entry = take(provider->resolve(repeated_record, *galaxy.snapshot(), *all_entry.conflict.tactical.first_free_entity_id));
    auto repeated_battle = take(tt::TacticalSession::create(repeated_entry.conflict.tactical, repeated_entry.content));
    campaign::BattleResult repeated_return; check(provider->decorate_result(repeated_entry.conflict, repeated_battle, repeated_return));
    expect(repeated_return.upgrades == all_return.upgrades && origin_counts(repeated_entry) == expected_origins,
        "resolve/return/reentry/return never grows the planet list or duplicates origin objects");
    // WGT-84 (#12262): satellites built in one battle at the planet stand on the same pads in the next one.
    {
        const auto pad_type = skirmish::type_id("Defense_Satellite_Laser_Pad");
        const auto pads_of = [&](const tt::TacticalSetup& scene) {
            std::vector<tt::UnitState> pads;
            for (const auto& unit : scene.units) if (unit.type_id == pad_type) pads.push_back(unit);
            return pads;
        };
        auto built_in = take(provider->resolve(record, *galaxy.snapshot(), 901));
        const auto pads = pads_of(built_in.conflict.tactical);
        expect(pads.size() >= 3, "the stock planet map has at least three satellite pads");
        if (pads.size() < 3) return;
        const auto neutral = [](const auto& pad) { return pad.owner != 1 && pad.owner != 2; };
        expect(std::all_of(pads.begin(), pads.end(), neutral), "the stock planet map gives its satellite pads to neither side");
        // The third pad for the Rebels, and the fourth for the Empire when the map has one; the first two stay empty.
        struct Built { std::size_t pad; std::uint32_t owner; tt::BuildOption option; };
        std::vector<Built> sites;
        for (const auto& [at, owner, faction] : {std::tuple<std::size_t, std::uint32_t, const char*>{2, 1, "Rebel"}, {3, 2, "Empire"}}) {
            if (at >= pads.size()) continue;
            const auto* menu = built_in.content.economy.menu(pad_type, skirmish::faction_id(faction));
            if (!menu || menu->options.empty()) throw std::runtime_error("the stock pad has no campaign menu");
            sites.push_back({at, owner, menu->options.front()});
            for (auto& unit : built_in.conflict.tactical.units) // each side holds its pad: capture has its own tests
                if (unit.entity_id == pads[at].entity_id) unit.owner = owner;
        }
        const platform::ThreadWorkerAdapter four(4);
        auto building = take(tt::TacticalSession::create(built_in.conflict.tactical, built_in.content));
        for (const auto& site : sites) check(building.submit({{0, site.owner, 1}, {pads[site.pad].entity_id}, tt::PadBuildPayload{site.option.type}}));
        const auto done = [&] { return std::all_of(sites.begin(), sites.end(), [&](const auto& site) { return building.pads().at(pads[site.pad].entity_id).constructed != 0; }); };
        // The provider reads every step, as the campaign does.
        const auto step = [&](const campaign::ConflictRecord& conflict, tt::TacticalSession& fight, const sim::PartitionExecutor& executor,
            campaign::TacticalBuiltChanges& changes) {
            const auto before = fight.pad_children();
            const auto ticked = take(fight.step(executor));
            const auto now = take(provider->built_changes(conflict, fight, before, ticked.deaths));
            changes.removed.insert(changes.removed.end(), now.removed.begin(), now.removed.end());
            changes.built.insert(changes.built.end(), now.built.begin(), now.built.end());
            return ticked.state_hash.get();
        };
        campaign::TacticalBuiltChanges built;
        for (int tick = 0; tick < 3000 && !done(); ++tick) (void)step(built_in.conflict, building, four, built);
        expect(done(), "the stock satellites are finished");
        expect(built.removed.empty() && built.built.size() == sites.size(), "the stock battle records each side's satellite");
        campaign::BattleResult built_return; check(provider->decorate_result(built_in.conflict, building, built_return));
        const auto finished = [&](const Built& site) { return built_in.content.economy.pads.child(site.option.type)->constructed; };
        expect(std::none_of(built_return.upgrades.begin(), built_return.upgrades.end(), [&](const auto& row) {
            return std::any_of(sites.begin(), sites.end(), [&](const auto& site) { return row.type == finished(site); });
        }), "a satellite is no purchased upgrade");
        // The same galaxy with the planet's records.
        auto kept_setup = setup;
        kept_setup.control.emplace(); auto& control = *kept_setup.control;
        control.change_seconds = whole(7); control.max_ground_forces = 10;
        for (const auto& player : kept_setup.players) {
            control.players.push_back({player.player_id, player.player_id != 1 && player.player_id != 2, player.player_id == 1 || player.player_id == 2, player.faction_id});
            for (const auto& other : kept_setup.players)
                control.relations.push_back({player.player_id, other.player_id, player.player_id == other.player_id});
        }
        for (const auto& row : kept_setup.movement->types) control.types.push_back({row.type, 1, false, false});
        for (const auto& planet : kept_setup.planets) {
            gc::ControlPlanet row; row.planet = planet.id; row.type = planet.id + 100; row.special_control = {whole(1)};
            if (planet.id == record.planet) row.built_structures = built.built;
            control.planets.push_back(std::move(row));
        }
        const auto kept_galaxy = take(gc::GalacticSession::create(kept_setup));
        const auto next_entry = take(provider->resolve(record, *kept_galaxy.snapshot(), 901));
        const auto stood = pads_of(next_entry.conflict.tactical);
        expect(stood.size() == pads.size() && std::all_of(stood.begin(), stood.end(), neutral), "every stock pad stays neutral in the next battle");
        std::string satellites_hash;
        for (const unsigned workers : {1U, 2U, 4U, 8U}) {
            // The provider's own content for the record is what a loaded campaign binds.
            const auto content = take(provider->content(next_entry.conflict));
            auto next_battle = take(tt::TacticalSession::create(next_entry.conflict.tactical, content));
            const auto units = next_battle.units();
            for (std::size_t at = 0; at < stood.size(); ++at) {
                const auto id = next_battle.pads().at(stood[at].entity_id).constructed;
                const auto site = std::find_if(sites.begin(), sites.end(), [&](const auto& row) { return row.pad == at; });
                if (site == sites.end()) { expect(id == 0, "a stock pad nobody built on stays empty"); continue; }
                const auto child = std::find_if(units.begin(), units.end(), [&](const auto& unit) { return unit.entity_id == id; });
                expect(child != units.end() && child->owner == site->owner && child->type_id == finished(*site)
                    && child->position == take(tt::pad_attachment_position(*content.economy.pads.point(pad_type), stood[at].position, stood[at].rotation)),
                    "a stock satellite stands on its own pad for its owner in the next battle");
            }
            const platform::ThreadWorkerAdapter executor(workers);
            std::string hash;
            campaign::TacticalBuiltChanges unchanged;
            for (int tick = 0; tick < 30; ++tick) hash = step(next_entry.conflict, next_battle, executor, unchanged);
            if (satellites_hash.empty()) satellites_hash = hash;
            else expect(satellites_hash == hash, "kept stock satellites are deterministic on 1/2/4/8 workers");
            expect(unchanged.removed.empty() && unchanged.built.empty(), "untouched stock satellites change no record");
        }
        const auto next_view = take(provider->presentation(next_entry.conflict, next_entry.content));
        expect(next_view->start && next_view->start->units.size() == next_entry.conflict.tactical.units.size(), "the viewer gets the kept satellites");
        // The last pad of a battle and its restored satellite are both killed, so no pad is left to read: the record goes all the same.
        auto last = next_entry.conflict;
        const auto kept_pad = stood[2].entity_id;
        {
            const auto whole_battle = take(tt::TacticalSession::create(last.tactical, next_entry.content));
            std::vector<sim::EntityId> dropped;
            for (const auto& pad : stood) if (pad.entity_id != kept_pad) dropped.push_back(pad.entity_id);
            for (const auto& row : whole_battle.pad_children()) if (row.pad != kept_pad) dropped.push_back(row.child.entity_id);
            for (const auto& [pad, state] : whole_battle.pads()) if (pad != kept_pad && std::find(dropped.begin(), dropped.end(), pad) == dropped.end()) dropped.push_back(pad);
            std::erase_if(last.tactical.units, [&](const auto& unit) { return std::find(dropped.begin(), dropped.end(), unit.entity_id) != dropped.end(); });
        }
        for (const bool pad_only : {false, true}) for (const unsigned workers : {1U, 2U, 4U, 8U}) {
            const platform::ThreadWorkerAdapter executor(workers);
            auto fight = take(tt::TacticalSession::create(last.tactical, next_entry.content));
            const auto children = fight.pad_children();
            expect(fight.pads().size() == 1 && children.size() == 1, "one stock pad is left, with its restored satellite");
            if (children.size() != 1) return;
            check(fight.submit({{0, 2, 1}, {kept_pad}, tt::DamagePayload{whole(1000000)}}));
            if (!pad_only) check(fight.submit({{0, 2, 2}, {children.front().child.entity_id}, tt::DamagePayload{whole(1000000)}}));
            campaign::TacticalBuiltChanges lost;
            for (int tick = 0; tick < 3; ++tick) (void)step(last, fight, executor, lost);
            expect(fight.pads().empty() && lost.built.empty() && lost.removed.size() == 1 && lost.removed.front().type == children.front().child.type_id,
                "a stock satellite that dies with the last pad loses its record");
        }
    }
    pirates_to_human(files);
    gateway_route(files, catalog.catalog, authored, types);
    for (const bool forced : {false, true}) absent_planet_map_route(files, catalog.catalog, authored, types, forced);
}
} // namespace space_entry_test
