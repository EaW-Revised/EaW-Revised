#include "galactic_support.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/checkpoint/game.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace {
using namespace eawr;
using galactic_test::expect;
namespace gc = sim::galactic;
namespace tt = sim::tactical;
using Game = campaign::GameSession;
using Layer = campaign::BattleLayer;

template<class T> T take(core::Result<T> result) {
    if (!result) throw std::runtime_error(result.error().message);
    return std::move(result).value();
}
void check(core::Result<void> result) {
    if (!result) throw std::runtime_error(result.error().message);
}
// #9636 follow-up: Begin drops an admitted force whose fleet is no longer in orbit at the conflict planet (the live gather lists only
// those), so a fixture that admits a conflict at the first planet keeps every fleet there.
gc::GalacticSetup conflict_galaxy(const gc::SyntheticGalaxyOptions& options) {
    auto setup = gc::synthetic_galaxy(options);
    for (auto& fleet : setup.fleets) fleet.orbit = setup.planets.front().id;
    return setup;
}
campaign::ConflictRecord conflict(const gc::GalacticSetup& setup, Layer layer) {
    campaign::ConflictRecord out;
    out.id = take(gc::GalacticSession::create(setup)).next_entity_id();
    out.planet = setup.planets.front().id; out.invader = 1; out.defender = 2; out.layer = layer;
    out.tactical.content_identity = setup.content_identity;
    out.tactical.first_free_entity_id = out.id + 1;
    out.tactical.players = {{1, 1, 1, 1}, {2, 2, 2, 1}};
    for (const auto& fleet : setup.fleets) {
        const auto& member = fleet.members.front();
        out.forces.push_back({member.id, member.type, fleet.owner, fleet.id});
        tt::UnitState unit; unit.entity_id = member.id; unit.type_id = member.type; unit.owner = fleet.owner;
        out.tactical.units.push_back(unit);
    }
    std::sort(out.forces.begin(), out.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    std::sort(out.tactical.units.begin(), out.tactical.units.end(), [](const auto& a, const auto& b) { return a.entity_id < b.entity_id; });
    for (const auto& seat : setup.seats) out.seats.push_back({seat.seat_id, seat.player});
    return out;
}
tt::TacticalContent content(const campaign::ConflictRecord& record) {
    tt::TacticalContent out;
    for (const auto& force : record.forces) {
        if (std::any_of(out.durability.profiles.begin(), out.durability.profiles.end(),
            [&](const auto& row) { return row.type_id == force.type; })) continue;
        tt::DurabilityProfile row; row.type_id = force.type; row.max_hull = sim::math::Fixed::from_integer(100).value();
        out.durability.profiles.push_back(row);
    }
    std::sort(out.durability.profiles.begin(), out.durability.profiles.end(), [](const auto& a, const auto& b) { return a.type_id < b.type_id; });
    out.victory.condition = tt::VictoryCondition::all_enemy_units_destroyed;
    out.victory.contenders = out.victory.controlled_players = {1, 2};
    out.victory.humans = {1}; out.victory.countdown_frames = 2;
    for (const auto& row : out.durability.profiles) out.victory.relevant_types.push_back(row.type_id);
    return out;
}
struct Calls {
    unsigned entry{}, content{}, scripts{}, configure{}, decorate{}, apply{};
    friend bool operator==(const Calls&, const Calls&) = default;
};
Game::ConflictLayerServices provider(Layer layer, Calls& calls) {
    Game::ConflictLayerServices out;
    out.admission = [](const auto&, const auto&, auto) {
        return core::Result<std::optional<campaign::RecordedAdmission>>::success({});
    };
    out.entry = [&, layer](const auto& record, const auto&, auto) {
        expect(record.layer == layer, "entry uses its registered layer"); ++calls.entry;
        return core::Result<campaign::ResolvedConflictEntry>::success({record, content(record)});
    };
    out.content = [&, layer](const auto& record) {
        expect(record.layer == layer, "content uses its registered layer"); ++calls.content;
        return core::Result<tt::TacticalContent>::success(content(record));
    };
    out.scripts = [&, layer](const auto& record) {
        expect(record.layer == layer, "scripts use their registered layer"); ++calls.scripts;
        script::authoritative::SessionConfig config; config.seed = campaign::child_seed(7, record.id);
        return script::authoritative::ScriptScheduler::create(config, {});
    };
    out.configure = [&](auto&) { ++calls.configure; return core::Result<void>::success(); };
    out.decorate = [&, layer](const auto& record, const auto&, auto&) {
        expect(record.layer == layer, "decorator uses its registered layer"); ++calls.decorate;
        return core::Result<void>::success();
    };
    out.apply = [&, layer](auto&, const auto& record, const auto& result) {
        expect(record.layer == layer && record.planet && record.id == result.conflict,
            "applier receives its registered layer and matching conflict/planet context"); ++calls.apply;
        return core::Result<void>::success();
    };
    return out;
}
void install(Game& game, std::array<Calls, 2>& calls, bool reverse) {
    const std::array<Layer, 2> layers{Layer::space, Layer::land};
    for (unsigned i = 0; i < layers.size(); ++i) {
        const auto index = reverse ? 1 - i : i;
        check(game.install_conflict_layer(layers[index], provider(layers[index], calls[index])));
    }
}
gc::TacticalLayerCommand quit(const campaign::ConflictRecord& record) {
    tt::TacticalReplay replay; replay.setup.players = record.tactical.players; replay.final_tick_count = 1;
    replay.commands.push_back({{0, 2, 1}, {}, tt::QuitPayload{}});
    const auto bytes = take(tt::write_replay(replay));
    const auto header = static_cast<std::size_t>(bytes[10]) | (static_cast<std::size_t>(bytes[11]) << 8U);
    const auto start = header + replay.setup.players.size() * 24 + 4;
    return {record.id, bytes[start + 20], {bytes.begin() + static_cast<std::ptrdiff_t>(start), bytes.end()}};
}
gc::GalacticSetup persistence_setup() {
    auto setup = conflict_galaxy({7, 2, 2, 1, 1, false});
    setup.players.push_back({3, 3, 0});
    setup.control.emplace(); auto& control = *setup.control;
    control.change_seconds = sim::math::Fixed::from_integer(7).value(); control.max_ground_forces = 10;
    for (const auto& player : setup.players) {
        control.players.push_back({player.player_id, player.player_id == 3, player.player_id != 3, player.faction_id});
        for (const auto& other : setup.players)
            control.relations.push_back({player.player_id, other.player_id, player.player_id == other.player_id});
    }
    for (const auto& fleet : setup.fleets) for (const auto& member : fleet.members)
        if (std::none_of(control.types.begin(), control.types.end(), [&](const auto& row) { return row.type == member.type; }))
            control.types.push_back({member.type, 1, false, false});
    std::sort(control.types.begin(), control.types.end(), [](const auto& a, const auto& b) { return a.type < b.type; });
    for (const auto& route : setup.routes) control.routes.push_back({route.id, sim::math::Fixed::from_integer(1).value()});
    for (const auto& planet : setup.planets) {
        gc::ControlPlanet row; row.planet = planet.id; row.type = planet.id + 100;
        row.ground_base = {planet.owner, 1};
        row.special_control = {sim::math::Fixed::from_integer(1).value()};
        // Deliberately unregistered mod types; persistence does not instantiate actors.
        for (const auto owner : {2U, 1U, 3U, 1U, 2U, 3U}) {
            gc::TacticalBuiltStructure built; built.type = 700 + row.built_structures.size();
            built.position = {sim::math::Fixed::from_raw(111 + static_cast<std::int64_t>(built.type)),
                sim::math::Fixed::from_raw(-333), sim::math::Fixed::from_raw(777)};
            built.enable_level = static_cast<std::uint32_t>(row.built_structures.size()); built.owner = owner;
            row.built_structures.push_back(built);
        }
        control.planets.push_back(std::move(row));
    }
    return setup;
}
void automatic_persistence() {
    const sim::InlineExecutor executor;
    for (const auto layer : {Layer::land, Layer::space}) for (const auto winner : {1U, 2U}) {
        auto setup = persistence_setup();
        setup.control->planets.front().landed.push_back({5000, setup.control->types.front().type, 3});
        auto game = take(Game::create(setup));
        unsigned space_calls{};
        const auto configure = [&](Game& owner) {
            // Stock layer installation supplies admission/refusal but no return override.
            owner.set_result_applier([&](auto&, const auto&) { ++space_calls; return core::Result<void>::success(); });
            check(owner.install_conflict_layer(Layer::land, {}));
            campaign::AutoResolveOutcomeServices services;
            services.control = [](auto&, const auto&) { return core::Result<void>::success(); };
            owner.set_auto_resolve_outcome_services(std::move(services));
            return core::Result<void>::success();
        };
        check(configure(game));
        campaign::AutoResolveOutcomeApplication application;
        application.planet = setup.planets.front().id; application.planet_type = "ModPlanet";
        application.invader = 1; application.defender = 2; application.land = layer == Layer::land;
        application.result.conflict = game.galaxy().next_entity_id(); application.result.winner = winner;
        // No legacy fix flag or control filter: this specifically exercises the layer writer.
        check(game.stage_auto_resolve_outcome(application));
        const auto identities = checkpoint::game_identities(setup);
        const auto saved = take(checkpoint::save_game_checkpoint(game, identities));
        checkpoint::GameLoadOptions options; options.configure_session = configure;
        auto restored = take(checkpoint::load_game_checkpoint(saved, identities, options, executor)).session;
        expect(restored.galaxy().snapshot()->control()->planets == game.galaxy().snapshot()->control()->planets,
            "pending automatic return checkpoint retains complete mixed-owner records");
        auto expected = setup.control->planets.front().built_structures;
        if (layer == Layer::land) std::erase_if(expected, [&](const auto& row) { return row.owner != winner; });
        for (auto* owner : {&game, &restored}) {
            const auto returned = take(owner->step(executor));
            expect(returned.result && returned.result->winner == winner, "staged automatic return completed");
            const auto& planets = returned.galaxy->control()->planets;
            expect(planets.front().built_structures == expected,
                "land dispatcher keeps only winner records intact in retained order; space keeps every record");
            expect(planets.back().built_structures == setup.control->planets.back().built_structures,
                "return filters only its conflict planet");
            expect(planets.front().special_control == setup.control->planets.front().special_control
                && planets.front().landed == setup.control->planets.front().landed
                && returned.galaxy->fleets().size() == setup.fleets.size(),
                "tactical persistence remains separate from specials and galactic forces");
        }
        expect(space_calls == 0, "automatic land/space results never borrow the legacy space child applier");
        expect(game.galaxy().state_sha256() == restored.galaxy().state_sha256(),
            "fresh restored automatic return equals uninterrupted world state");
    }
}
void child_persistence() {
    const sim::InlineExecutor executor;
    const auto setup = persistence_setup();
    for (const auto layer : {Layer::land, Layer::space}) {
        auto game = take(Game::create(setup));
        Calls calls, restored_calls;
        const auto configure = [&](Game& owner, Calls& count) {
            auto services = provider(layer, count);
            services.apply = {}; // Preserve the session's stateless default land writer.
            check(owner.install_conflict_layer(layer, std::move(services)));
        };
        configure(game, calls);
        const auto record = conflict(setup, layer);
        check(game.queue_conflict(record, {campaign::ConflictRoute::tactical, false}));
        for (unsigned i = 0; i < 4 && !game.battle(); ++i) take(game.step(executor));
        expect(game.battle() != nullptr, "synthetic future land provider enters with persistence records");
        const auto identities = checkpoint::game_identities(setup);
        const auto saved = take(checkpoint::save_game_checkpoint(game, identities));
        checkpoint::GameLoadOptions options;
        options.content = [](const auto& context) { return core::Result<tt::TacticalContent>::success(content(context)); };
        options.configure_session = [&](Game& owner) {
            configure(owner, restored_calls); return core::Result<void>::success();
        };
        auto restored = take(checkpoint::load_game_checkpoint(saved, identities, options, executor)).session;
        auto expected = setup.control->planets.front().built_structures;
        if (layer == Layer::land) std::erase_if(expected, [](const auto& row) { return row.owner != 1; });
        for (auto* owner : {&game, &restored}) {
            check(owner->submit({{owner->completed_tick(), {2}, 1}, quit(record)}));
            for (unsigned i = 0; i < 10 && owner->battle(); ++i) take(owner->step(executor));
            expect(!owner->battle(), "child with tactical-built records returns");
            expect(owner->galaxy().snapshot()->control()->planets.front().built_structures == expected,
                "child return and restore preserve winner values without converting losing or neutral records");
        }
        expect(game.galaxy().state_sha256() == restored.galaxy().state_sha256(),
            "fresh restored child return equals uninterrupted world state");
    }
}
void layer_hooks() {
    const sim::InlineExecutor executor;
    const auto setup = conflict_galaxy({7, 2, 2, 1, 1, false});
    for (const auto layer : {Layer::space, Layer::land}) for (const bool reverse : {false, true}) {
        auto game = take(Game::create(setup));
        std::array<Calls, 2> calls{}, restored_calls{};
        install(game, calls, reverse);
        const auto record = conflict(setup, layer);
        check(game.queue_conflict(record, {campaign::ConflictRoute::tactical, false}));
        for (unsigned i = 0; i < 4 && !game.battle(); ++i) take(game.step(executor));
        expect(game.battle() != nullptr, "registered synthetic provider enters a child");
        if (!game.battle()) return;
        const auto index = layer == Layer::land ? 1U : 0U, other = 1U - index;
        expect(calls[index] == Calls{1, 0, 1, 1, 0, 0} && calls[other] == Calls{},
            "entry, factory and configurator dispatch once without touching the other layer");
        const auto build = checkpoint::game_identities(setup);
        const auto saved = take(checkpoint::save_game_checkpoint(game, build));
        if (layer == Layer::land) {
            unsigned borrowed_space_content{};
            checkpoint::GameLoadOptions absent;
            absent.content = [&](const auto& context) {
                ++borrowed_space_content; return core::Result<tt::TacticalContent>::success(content(context));
            };
            auto refused = checkpoint::load_game_checkpoint(saved, build, absent, executor);
            expect(!refused && refused.error().message.find("land tactical provider is unavailable") != std::string::npos
                && borrowed_space_content == 0, "a land child restore cannot borrow the space content resolver");
            auto replay = take(Game::from_recording(game.recording(), absent.content));
            bool replay_refused{};
            for (unsigned i = 0; i < 4 && !replay_refused; ++i) {
                auto stepped = replay.step(executor);
                replay_refused = !stepped && stepped.error().code == campaign::unavailable_conflict_tactical;
            }
            expect(replay_refused && borrowed_space_content == 0, "recorded land child selection requires its provider on replay");
        }
        checkpoint::GameLoadOptions options;
        options.content = [](const auto& context) { return core::Result<tt::TacticalContent>::success(content(context)); };
        options.configure_session = [&](Game& restored) {
            install(restored, restored_calls, !reverse); return core::Result<void>::success();
        };
        auto restored = take(checkpoint::load_game_checkpoint(saved, build, options, executor)).session;
        expect(restored.state_sha256() == game.state_sha256(), "direct restore preserves child state for either provider layer");
        expect(restored_calls[index] == Calls{0, 1, 1, 1, 0, 0} && restored_calls[other] == Calls{},
            "restoration dispatches content, scripts and configuration only to the saved layer");
        const auto end = [&](Game& owner) {
            check(owner.submit({{owner.completed_tick(), {2}, 1}, quit(record)}));
            for (unsigned i = 0; i < 10 && owner.battle(); ++i) take(owner.step(executor));
            expect(!owner.battle(), "synthetic child returns through its layer");
        };
        end(game); end(restored);
        expect(calls[index].decorate == 1 && calls[index].apply == 1 && calls[other] == Calls{},
            "decorator and applier dispatch exactly once to the child layer");
        expect(restored_calls[index].decorate == 1 && restored_calls[index].apply == 1 && restored_calls[other] == Calls{},
            "restored child retains its own result consumers");
    }
}
void land_fallback() {
    const sim::InlineExecutor executor;
    auto setup = conflict_galaxy({7, 2, 2, 1, 1, false});
    setup.seats[1].kind = gc::SeatKind::ai;
    for (const bool two_humans : {false, true}) for (const bool vote : {false, true}) for (const bool forced : {false, true}) {
        setup.seats[1].kind = two_humans ? gc::SeatKind::human : gc::SeatKind::ai;
        setup.seats[1].human_side_id = two_humans ? 2 : 0;
        auto game = take(Game::create(setup));
        game.set_vote_progress([](const auto&, const auto&) { return core::Result<std::optional<bool>>::success(true); });
        Calls space_calls;
        check(game.install_conflict_layer(Layer::space, provider(Layer::space, space_calls)));
        Game::ConflictLayerServices land;
        land.tactical_refusal = "land tactical provider is unavailable";
        check(game.install_conflict_layer(Layer::land, std::move(land)));
        const auto record = conflict(setup, Layer::land);
        unsigned resolved{};
        game.set_auto_resolver([&](const auto& context, const auto&, const auto&, const auto&) {
            expect(context.layer == Layer::land, "ordinary land request reaches the shared auto-resolver");
            ++resolved;
            return core::Result<std::optional<campaign::AutoResolveOutcomeApplication>>::success({});
        });
        check(game.queue_conflict(record, {vote ? campaign::ConflictRoute::pending_tactical : campaign::ConflictRoute::tactical, forced}));
        take(game.step(executor));
        // Guards must not abort matches: a refused land fight settles through the shared auto-resolver, forced or not.
        // The stub resolver returns no outcome, so the conflict stays admitted and is offered again: count 'reached it'.
        auto selected = game.step(executor);
        if (vote) selected = game.step(executor);
        expect(static_cast<bool>(selected), "a refused land fight never fails the match, forcing gate or not");
        expect(resolved >= 1, "a refused land fight reaches the shared auto-resolver, forcing gate or not");
        expect(!game.battle() && space_calls == Calls{}, "land selection never calls a space child hook");
    }
    auto direct = take(Game::create(setup));
    unsigned space_scripts{};
    check(direct.set_child_script_services(Layer::space, [&](const auto&) {
        ++space_scripts; return script::authoritative::ScriptScheduler::create({}, {});
    }, [](auto&) { return core::Result<void>::success(); }));
    const auto land = conflict(setup, Layer::land);
    const auto refused = direct.stage_battle(land, content(land));
    expect(!refused && refused.error().code == campaign::unavailable_conflict_tactical && space_scripts == 0,
        "space script assembly cannot supply a missing land provider");
    auto scripts = take(script::authoritative::ScriptScheduler::create({}, {}));
    const auto explicit_refused = direct.stage_battle(land, content(land), std::move(scripts));
    expect(!explicit_refused && explicit_refused.error().code == campaign::unavailable_conflict_tactical,
        "an explicit scheduler cannot bypass the layer capability");
}
// #9324: an auto-resolve runs the campaign owner's registry reset once per conflict, when the solver initiates it (its progress
// says so; a solver still waiting out a delay does not); a child battle never does.
void auto_resolve_registry_reset() {
    const sim::InlineExecutor executor;
    auto setup = conflict_galaxy({7, 2, 2, 1, 1, false});
    setup.seats[1].kind = gc::SeatKind::ai;
    setup.seats[1].human_side_id = 0;
    for (const bool refused_reset : {false, true}) {
        auto game = take(Game::create(setup));
        game.set_vote_progress([](const auto&, const auto&) { return core::Result<std::optional<bool>>::success(true); });
        Calls space_calls;
        check(game.install_conflict_layer(Layer::space, provider(Layer::space, space_calls)));
        Game::ConflictLayerServices land;
        land.tactical_refusal = "land tactical provider is unavailable";
        check(game.install_conflict_layer(Layer::land, std::move(land)));
        unsigned resets{}, resolved{}, resolved_at_reset{}, resets_before_initiation{};
        campaign::AutoResolveProgress progress;
        game.set_auto_resolve_progress_reader([&] { return progress.initiated ? std::optional(progress) : std::nullopt; });
        game.set_auto_resolve_registry_reset([&]() -> core::Result<void> {
            ++resets; resolved_at_reset = resolved;
            if (!refused_reset) return core::Result<void>::success();
            core::Diagnostic refusal; refusal.code = "EAWR-TEST-RESET"; refusal.message = "the registry refuses the reset";
            return core::Result<void>::failure(std::move(refusal));
        });
        game.set_auto_resolver([&](const auto& record, const auto&, const auto&, const auto&) {
            // The first solver call waits out a delay (no initiation); the second initiates; later ones go on.
            if (!progress.initiated) resets_before_initiation += resets;
            if (++resolved >= 2) { progress.conflict = record.id; progress.initiated = true; }
            return core::Result<std::optional<campaign::AutoResolveOutcomeApplication>>::success({});
        });
        check(game.queue_conflict(conflict(setup, Layer::land), {campaign::ConflictRoute::tactical, false}));
        bool failed = false;
        for (int step = 0; step < 10; ++step) if (!game.step(executor)) failed = true;
        if (refused_reset) {
            expect(failed && resets == 1 && resolved_at_reset == 2, "a refused reset fails the service that initiated the auto-resolve");
            continue;
        }
        expect(!failed && resolved >= 3 && resets_before_initiation == 0, "a solver call that has not initiated the conflict runs no reset");
        expect(resets == 1 && resolved_at_reset == 2, "the registry reset runs once, at initiation, however many services follow");
        expect(!game.battle() && space_calls == Calls{}, "an auto-resolve never enters a child battle");
    }
}
// #4546 item 2: with no land provider and nothing to auto-resolve, a land request is refused by name at admission.
void land_admission_refusal() {
    const auto setup = conflict_galaxy({7, 2, 2, 1, 1, false});
    const auto record = conflict(setup, Layer::land);
    {
        auto game = take(Game::create(setup));
        game.set_conflict_service([](const auto&, const auto&, auto) {
            return core::Result<std::optional<campaign::RecordedAdmission>>::success({});
        }, [](const auto& value) { return core::Result<tt::TacticalContent>::success(content(value)); }, {},
            campaign::ScriptRequirement::none);
        auto queued = game.queue_conflict(record, {campaign::ConflictRoute::tactical, false});
        expect(!queued && queued.error().code == campaign::unavailable_conflict_tactical,
            "a land request without a land provider or auto-resolver is refused by name, not left pending");
        expect(!game.battle() && !game.has_pending_conflict_for_admission(), "the refused land request leaves nothing pending");
    }
    {
        auto game = take(Game::create(setup));
        Calls space_calls;
        check(game.install_conflict_layer(Layer::space, provider(Layer::space, space_calls)));
        game.set_auto_resolver([](const auto&, const auto&, const auto&, const auto&) {
            return core::Result<std::optional<campaign::AutoResolveOutcomeApplication>>::success({});
        });
        check(game.queue_conflict(record, {campaign::ConflictRoute::tactical, false}));
    }
    {
        auto game = take(Game::create(setup));
        Calls space_calls, land_calls;
        check(game.install_conflict_layer(Layer::space, provider(Layer::space, space_calls)));
        check(game.install_conflict_layer(Layer::land, provider(Layer::land, land_calls)));
        check(game.queue_conflict(record, {campaign::ConflictRoute::tactical, false}));
    }
}
// #4546 item 1: a recorded land child is rebuilt through the land layer's own dispatcher services.
void land_recording() {
    const sim::InlineExecutor executor;
    const auto setup = conflict_galaxy({7, 2, 2, 1, 1, false});
    auto game = take(Game::create(setup));
    std::array<Calls, 2> calls{};
    install(game, calls, false);
    const auto record = conflict(setup, Layer::land);
    check(game.queue_conflict(record, {campaign::ConflictRoute::tactical, false}));
    for (unsigned i = 0; i < 4 && !game.battle(); ++i) take(game.step(executor));
    expect(game.battle() != nullptr, "land child enters through the dispatcher");
    if (!game.battle()) return;
    check(game.submit({{game.completed_tick(), {2}, 1}, quit(record)}));
    for (unsigned i = 0; i < 10 && game.battle(); ++i) take(game.step(executor));
    expect(!game.battle(), "recorded land child returns");
    const auto recording = game.recording();
    unsigned borrowed_space_content{};
    std::array<Calls, 2> replay_calls{};
    auto replay = take(Game::from_recording(recording, [&](const auto& value) {
        ++borrowed_space_content; return core::Result<tt::TacticalContent>::success(content(value));
    }, {}, campaign::ScriptRequirement::required, [&](Game& owner) {
        install(owner, replay_calls, false); return core::Result<void>::success();
    }));
    while (replay.completed_tick() < recording.commands.final_tick_count) take(replay.step(executor));
    expect(borrowed_space_content == 0 && replay_calls[1].content + replay_calls[1].entry >= 1 && replay_calls[1].scripts == 1
            && replay_calls[1].configure == 1 && replay_calls[0] == Calls{},
        "replayed land child is built by the land layer only");
    expect(replay_calls[1].decorate == calls[1].decorate && replay_calls[1].apply == calls[1].apply,
        "replayed land child returns through the same land result consumers");
    expect(replay.state_sha256() == game.state_sha256(), "land recording replay reproduces the live state");
}
// #4546 item 3: the multiplayer vote path asks the dispatcher whether a land conflict may be fought.
void land_vote_route() {
    const sim::InlineExecutor executor;
    auto setup = conflict_galaxy({7, 2, 2, 1, 1, false});
    setup.networked_transport = true;
    setup.seats[1].kind = gc::SeatKind::human; setup.seats[1].human_side_id = 2;
    const auto record = conflict(setup, Layer::land);
    for (const bool provider_installed : {false, true}) {
        auto game = take(Game::create(setup));
        check(game.configure_multiplayer_votes(30));
        Calls space_calls, land_calls;
        check(game.install_conflict_layer(Layer::space, provider(Layer::space, space_calls)));
        Game::ConflictLayerServices land;
        if (provider_installed) land = provider(Layer::land, land_calls);
        else land.tactical_refusal = "land tactical provider is unavailable";
        check(game.install_conflict_layer(Layer::land, std::move(land)));
        unsigned resolved{};
        game.set_auto_resolver([&](const auto&, const auto&, const auto&, const auto&) {
            ++resolved; return core::Result<std::optional<campaign::AutoResolveOutcomeApplication>>::success({});
        });
        // WAR-01: multiplayer non-human combat resolves even when a tactical gate is set.
        // An unavailable land provider also cannot terminate a networked match.
        check(game.queue_conflict(record, {campaign::ConflictRoute::pending_tactical, !provider_installed}));
        for (unsigned i = 0; i < 4; ++i) take(game.step(executor));
        // The stub resolver returns no outcome, so the pending conflict stays admitted and every later step offers it again:
        // count 'reached the resolver', not exactly one call.
        expect(provider_installed ? resolved == 0 : resolved >= 1,
            "the vote path takes its land route from the dispatcher: auto-resolve without a land provider, a vote with one");
        expect(land_calls.entry == 0 && land_calls.content == 0 && !game.battle(), "no land child starts before the vote ends");
    }
}
// #8171: a multiplayer battle whose entry fails (an AI player type, content or staging refusal) is reported and settles through
// the auto-resolver on every peer; the galactic game keeps stepping. A solo game keeps its refusal.
core::Diagnostic refusal(std::string code, std::string message) {
    core::Diagnostic out; out.code = std::move(code); out.message = std::move(message);
    return out;
}
void entry_failure_falls_back() {
    const sim::InlineExecutor executor;
    for (const bool multiplayer : {true, false}) for (const bool staging_failure : {false, true}) {
        auto setup = conflict_galaxy({7, 2, 2, 1, 1, false});
        // Multiplayer: two human sides vote, as in a lobby game; solo: the second side is the AI.
        setup.seats[1].kind = multiplayer ? gc::SeatKind::human : gc::SeatKind::ai;
        setup.seats[1].human_side_id = multiplayer ? 2 : 0;
        setup.networked_transport = multiplayer;
        std::array<std::string, 2> hashes;
        std::array<unsigned, 2> resolved{};
        std::array<bool, 2> kept_running{};
        std::array<std::string, 2> notes;
        std::array<unsigned, 2> note_lines{}, entry_calls{};
        for (unsigned peer = 0; peer < 2; ++peer) {
            auto game = take(Game::create(setup));
            // The canonical lobby policy: the humans' missing votes default to Begin after the 30-tick timeout.
            if (multiplayer) check(game.configure_multiplayer_votes(30));
            Calls calls;
            auto layer = provider(Layer::space, calls);
            if (staging_failure) layer.scripts = [](const auto&) {
                return core::Result<script::authoritative::ScriptScheduler>::failure(refusal("EAWR-TEST-0001", "scripts are unavailable"));
            };
            else layer.entry = [&](const auto&, const auto&, auto) {
                ++calls.entry;
                return core::Result<campaign::ResolvedConflictEntry>::failure(refusal("EAWR-TEST-0002", "missing MP tactical AI difficulty"));
            };
            check(game.install_conflict_layer(Layer::space, std::move(layer)));
            game.set_auto_resolver([&, peer](const auto&, const auto&, const auto&, const auto&) {
                ++resolved[peer];
                return core::Result<std::optional<campaign::AutoResolveOutcomeApplication>>::success({});
            });
            check(game.queue_conflict(conflict(setup, Layer::space),
                {multiplayer ? campaign::ConflictRoute::pending_tactical : campaign::ConflictRoute::tactical, false}));
            bool failed = false;
            for (unsigned i = 0; i < 70; ++i) {
                auto stepped = game.step(executor);
                if (!stepped) { failed = true; break; }
                for (const auto& line : stepped.value().diagnostics)
                    if (line.code == "EAWR-ENTRY-0001") { notes[peer] = line.message; ++note_lines[peer]; }
            }
            kept_running[peer] = !failed;
            expect(!game.battle(), "a refused battle entry never opens a child");
            hashes[peer] = game.state_sha256();
            entry_calls[peer] = calls.entry;
        }
        if (multiplayer) {
            expect(kept_running[0] && kept_running[1] && resolved[0] >= 1 && resolved[1] >= 1,
                "a multiplayer entry failure settles through the auto-resolver and the game keeps stepping");
            expect(notes[0].find("could not be entered") != std::string::npos && notes[0] == notes[1],
                "the entry failure is reported once per peer with the same text");
            expect(hashes[0] == hashes[1], "every peer takes the same fallback and reaches the same state");
            // The vote route is recomputed every tick while the (stub) solver stays in progress: the entry is attempted once,
            // the failure reported once.
            expect(note_lines[0] == 1 && note_lines[1] == 1 && (staging_failure || (entry_calls[0] == 1 && entry_calls[1] == 1)),
                "the fallback is latched: one entry attempt and one report across every tick of the auto-resolve");
        } else {
            expect(!kept_running[0] && resolved[0] == 0, "a solo entry failure keeps its refusal and never reaches the resolver");
        }
    }
}
// #8171: a checkpoint taken while the refused battle is being auto-resolved keeps the fallback and the solver's state; the
// restored game resumes it identically and never re-enters the battle.
void entry_failure_checkpoint(const bool churn) {
    const sim::InlineExecutor executor;
    auto setup = conflict_galaxy({7, 2, 2, 1, 1, false});
    setup.seats[1].kind = gc::SeatKind::human; setup.seats[1].human_side_id = 2;
    setup.networked_transport = true;
    if (churn) {
        // Two human sides with seat control, so the seats can leave and rejoin.
        setup.seats[0].human_side_id = 1; setup.seats[1].human_side_id = 2;
        setup.seat_control.emplace();
        setup.seat_control->teams.push_back({1, {1}, false});
        setup.seat_control->teams.push_back({2, {2}, false});
        for (std::uint32_t player = 1; player <= 2; ++player)
            setup.seat_control->controllers.push_back({player, gc::FactionControl::human, gc::FactionControl::ai, {}, {}});
    }
    struct Peer { Calls calls; std::uint32_t solves{}; };
    const auto configure = [](Game& game, Peer& peer) {
        auto layer = provider(Layer::space, peer.calls);
        layer.entry = [&peer](const auto&, const auto&, auto) {
            ++peer.calls.entry;
            return core::Result<campaign::ResolvedConflictEntry>::failure(refusal("EAWR-TEST-0002", "missing MP tactical AI difficulty"));
        };
        check(game.install_conflict_layer(Layer::space, std::move(layer)));
        game.set_auto_resolver([&peer](const auto&, const auto&, const auto&, const auto&) {
            ++peer.solves;
            return core::Result<std::optional<campaign::AutoResolveOutcomeApplication>>::success({});
        });
        // The solver's own state: how many ticks it has run.
        game.set_auto_resolve_checkpoint_services([&peer] {
            std::vector<std::uint8_t> bytes;
            for (unsigned i = 0; i < 4; ++i) bytes.push_back(static_cast<std::uint8_t>(peer.solves >> (i * 8U)));
            return core::Result<std::vector<std::uint8_t>>::success(std::move(bytes));
        }, [&peer](std::span<const std::uint8_t> bytes, const auto&, const auto&) {
            if (bytes.size() != 4) return core::Result<void>::failure(refusal("EAWR-TEST-0003", "bad solver state"));
            peer.solves = 0;
            for (unsigned i = 0; i < 4; ++i) peer.solves |= static_cast<std::uint32_t>(bytes[i]) << (i * 8U);
            return core::Result<void>::success();
        });
    };
    Peer straight, resumed;
    auto game = take(Game::create(setup));
    check(game.configure_multiplayer_votes(30)); // the canonical policy: missing votes default to Begin after 30 ticks
    configure(game, straight);
    std::uint64_t sequence[3]{};
    const auto seat_command = [&](Game& owner, const std::uint32_t seat, gc::CommandPayload payload) {
        check(owner.submit({{owner.completed_tick(), {seat}, ++sequence[seat]}, std::move(payload)}));
    };
    if (churn) { // the second human side is away before the entry is refused
        take(game.step(executor));
        seat_command(game, 2, gc::SeatLeave{});
        take(game.step(executor));
    }
    check(game.queue_conflict(conflict(setup, Layer::space), {campaign::ConflictRoute::pending_tactical, false}));
    for (unsigned i = 0; i < 80 && straight.solves < (churn ? 1U : 3U); ++i) take(game.step(executor));
    if (churn) { // the present side leaves, then the absent side comes back, while the solve runs
        seat_command(game, 1, gc::SeatLeave{});
        take(game.step(executor));
        seat_command(game, 2, gc::SeatRejoin{});
        for (unsigned i = 0; i < 3; ++i) take(game.step(executor));
    }
    expect(straight.solves >= 1 && straight.calls.entry == 1, "the refused entry went to the solver after one attempt");
    const auto view = game.pending_conflict_view(gc::SeatId{1});
    expect(view && view->arbitration.route == campaign::ConflictRoute::instant_auto,
        "the fallback is the conflict's saved route, not a recomputed battle route");
    const auto identities = checkpoint::game_identities(setup);
    const auto saved = take(checkpoint::save_game_checkpoint(game, identities));
    checkpoint::GameLoadOptions options;
    options.content = [](const auto& record) { return core::Result<tt::TacticalContent>::success(content(record)); };
    options.configure_session = [&](Game& restored) { configure(restored, resumed); return core::Result<void>::success(); };
    auto restored = take(checkpoint::load_game_checkpoint(saved, identities, options, executor)).session;
    expect(resumed.calls.entry == 0, "restoring never calls the refused entry");
    expect(resumed.solves == straight.solves, "the checkpoint saved the solver's state");
    const auto restored_view = restored.pending_conflict_view(gc::SeatId{1});
    expect(restored_view && restored_view->arbitration.route == campaign::ConflictRoute::instant_auto,
        "the restored conflict resumes on the auto-resolve route");
    expect(restored.state_sha256() == game.state_sha256(), "the restored game equals the saved one");
    for (unsigned i = 0; i < 4; ++i) {
        take(game.step(executor)); take(restored.step(executor));
        expect(game.state_sha256() == restored.state_sha256(), "the resumed solve stays equal to the uninterrupted one");
    }
    expect(resumed.solves == straight.solves && resumed.calls.entry == 0 && straight.calls.entry == 1,
        "the resumed solve runs on, and neither game re-enters the refused battle");
}
// Owner decision 2026-12-14 (#10367, replaces #9083's default): a vote that times out chooses Begin whatever
// AutoResolveVoteDefaultToTactical says, and AlwaysBypassAutoResolve shows the single-button alert.
void vote_tag_defaults() {
    const sim::InlineExecutor executor;
    struct Case { bool default_to_tactical, bypass; };
    for (const auto [default_to_tactical, bypass] : {Case{false, false}, Case{true, false}, Case{false, true}, Case{true, true}}) {
        auto setup = conflict_galaxy({7, 2, 2, 1, 1, false});
        setup.networked_transport = true;
        setup.seats[1].kind = gc::SeatKind::human; setup.seats[1].human_side_id = 2;
        auto game = take(Game::create(setup));
        check(game.configure_multiplayer_votes(30));
        game.set_auto_resolve_tags(default_to_tactical, bypass);
        Calls calls;
        check(game.install_conflict_layer(Layer::space, provider(Layer::space, calls)));
        unsigned resolved{};
        game.set_auto_resolver([&](const auto&, const auto&, const auto&, const auto&) {
            ++resolved; return core::Result<std::optional<campaign::AutoResolveOutcomeApplication>>::success({});
        });
        check(game.queue_conflict(conflict(setup, Layer::space), {campaign::ConflictRoute::pending_tactical, false}));
        for (unsigned i = 0; i < 3; ++i) take(game.step(executor));
        const auto early = game.pending_conflict_view(gc::SeatId{1});
        expect(early && early->alert && early->alert->single_button == bypass && early->alert->resolve_admitted == !bypass,
            "AlwaysBypassAutoResolve decides whether the alert offers the auto-resolve button");
        expect(!resolved, "no side is resolved before the vote deadline");
        for (unsigned i = 0; i < 70; ++i) take(game.step(executor));
        (void)default_to_tactical;
        expect(resolved == 0, "the timed-out vote chooses Begin whatever AutoResolveVoteDefaultToTactical says (#10367)");
    }
}
// A networked SP-rules campaign must override solo instant-auto admission for a human side.
void coop_vote_route() {
    const sim::InlineExecutor executor;
    auto setup = conflict_galaxy({7, 2, 2, 1, 1, true});
    setup.networked_transport = true;
    const auto record = conflict(setup, Layer::land);
    auto game = take(Game::create(setup));
    check(game.configure_multiplayer_votes(30));
    Calls calls;
    check(game.install_conflict_layer(Layer::land, provider(Layer::land, calls)));
    unsigned resolved{};
    game.set_auto_resolver([&](const auto&, const auto&, const auto&, const auto&) {
        ++resolved; return core::Result<std::optional<campaign::AutoResolveOutcomeApplication>>::success({});
    });
    check(game.queue_conflict(record, {campaign::ConflictRoute::instant_auto, false}));
    for (unsigned i = 0; i < 4; ++i) take(game.step(executor));
    expect(resolved == 0 && !game.battle(), "networked human versus AI waits for a vote even when solo admission says auto");
}
// #8300 (owner rule 2026-11-23): in a multiplayer galactic game only the humans whose factions are in the fight vote.
// One human against an AI/neutral side (pirates) decides alone: the second human, who is not in the fight, does nothing,
// is never asked, and can never block the vote. Auto-resolve resolves; the idle human's own choice is refused.
void uninvolved_human_never_blocks_vote(const bool retreat_rule = false) {
    const sim::InlineExecutor executor;
    for (const bool idle_human_clicks : {false, true}) {
        auto setup = conflict_galaxy({7, 3, 3, 1, 1, false}); // players 1 and 2 are human sides, player 3 is AI
        setup.networked_transport = true;
        setup.pending_retreat_allowed = retreat_rule; // DEV-43: a room that allows retreat still never waits for a side that is not in the fight
        auto record = conflict(setup, Layer::space);
        record.invader = 1; record.defender = 3; // human 1 fights the AI side; human 2 is not in this fight
        record.tactical.players = {{1, 1, 1, 1}, {3, 3, 3, 1}};
        std::erase_if(record.forces, [](const auto& force) { return force.owner == 2; });
        std::erase_if(record.tactical.units, [](const auto& unit) { return unit.owner == 2; });
        auto game = take(Game::create(setup));
        check(game.configure_multiplayer_votes(30));
        Calls calls;
        check(game.install_conflict_layer(Layer::space, provider(Layer::space, calls)));
        unsigned resolved{};
        game.set_auto_resolver([&](const auto&, const auto&, const auto&, const auto&) {
            ++resolved; return core::Result<std::optional<campaign::AutoResolveOutcomeApplication>>::success({});
        });
        check(game.queue_conflict(record, {campaign::ConflictRoute::pending_tactical, false}));
        for (unsigned i = 0; i < 6; ++i) {
            const auto view = game.pending_conflict_view(gc::SeatId{1});
            if (view && view->choice_ready) break;
            take(game.step(executor));
        }
        const auto prompt = game.pending_conflict_view(gc::SeatId{1});
        expect(prompt && prompt->choice_ready && prompt->arbitration.route == campaign::ConflictRoute::vote,
            "a human against an AI side gets the vote");
        // The player who is not in the fight has no alert of its own and cannot vote.
        const auto idle_view = game.pending_conflict_view(gc::SeatId{2});
        // #8353: it gets a read-only alert (same timer and shell) so its client can show the passive prompt, and the alert
        // admits no answer.
        expect(idle_view && idle_view->alert && idle_view->alert->local == 2 && !idle_view->alert->begin_admitted
                && !idle_view->alert->resolve_admitted && !idle_view->alert->timeout_due,
            "a human who is not in the fight gets a passive battle alert that admits no answer");
        std::uint64_t idle_sequence{}, fighter_sequence{};
        if (idle_human_clicks) {
            check(game.submit({{game.completed_tick(), {2}, ++idle_sequence}, gc::BattleChoice{record.id, true}}));
            const auto refused = take(game.step(executor));
            expect(!refused.diagnostics.empty() && !game.battle() && resolved == 0,
                "a choice from a human who is not in the fight is refused and starts nothing");
        }
        check(game.submit({{game.completed_tick(), {1}, ++fighter_sequence}, gc::BattleChoice{record.id, false}}));
        for (unsigned i = 0; i < 3 && resolved == 0; ++i) take(game.step(executor));
        const auto after = game.pending_conflict_view(gc::SeatId{1});
        expect(resolved >= 1 && !game.battle() && calls.entry == 0 && calls.content == 0
                && after && after->arbitration.route == campaign::ConflictRoute::instant_auto,
            "the fighting human's Auto-resolve decides alone: the idle human never blocks and no battle starts");
    }
}
// #8353: three human sides, two of them fight. The third sees the same alert (so its client shows the passive prompt), cannot
// vote, and the fight resolves from the two fighting votes alone, whichever way they go. Peers stay equal.
void third_human_sees_passive_alert_and_cannot_vote(const bool retreat_rule = false) {
    const sim::InlineExecutor executor;
    // Owner rule 2026-11-28 (Fight trumps Auto-Resolve): any Begin starts the battle, only two Auto-resolves resolve it.
    for (const auto& votes : {std::pair{true, true}, std::pair{true, false}, std::pair{false, true}, std::pair{false, false}}) {
        std::array<std::string, 2> hashes;
        for (unsigned peer = 0; peer < 2; ++peer) {
            auto setup = conflict_galaxy({.seed = 7, .planets = 3, .players = 3, .fleets_per_player = 1,
                .members_per_fleet = 1, .debug_commands = false, .human_sides = 3});
            setup.networked_transport = true;
            setup.pending_retreat_allowed = retreat_rule; // DEV-43: the spectating third human is never waited for either
            auto record = conflict(setup, Layer::space); // player 1 attacks player 2; player 3 is a human bystander
            record.tactical.players = {{1, 1, 1, 1}, {2, 2, 2, 1}};
            std::erase_if(record.forces, [](const auto& force) { return force.owner == 3; });
            std::erase_if(record.tactical.units, [](const auto& unit) { return unit.owner == 3; });
            auto game = take(Game::create(setup));
            check(game.configure_multiplayer_votes(30));
            Calls calls;
            check(game.install_conflict_layer(Layer::space, provider(Layer::space, calls)));
            unsigned resolved{};
            game.set_auto_resolver([&](const auto&, const auto&, const auto&, const auto&) {
                ++resolved; return core::Result<std::optional<campaign::AutoResolveOutcomeApplication>>::success({});
            });
            check(game.queue_conflict(record, {campaign::ConflictRoute::pending_tactical, false}));
            for (unsigned i = 0; i < 6; ++i) {
                const auto view = game.pending_conflict_view(gc::SeatId{1});
                if (view && view->choice_ready) break;
                take(game.step(executor));
            }
            const auto fighter = game.pending_conflict_view(gc::SeatId{1});
            const auto bystander = game.pending_conflict_view(gc::SeatId{3});
            expect(fighter && fighter->alert && bystander && bystander->alert && bystander->choice_ready,
                "the fighting side and the third human both get the pending alert");
            if (!fighter || !fighter->alert || !bystander || !bystander->alert) return;
            expect(bystander->alert->local == 3 && bystander->conflict.id == fighter->conflict.id
                    && bystander->alert->visible == fighter->alert->visible
                    && bystander->alert->single_button == fighter->alert->single_button
                    && bystander->alert->timeout_ms == fighter->alert->timeout_ms
                    && bystander->alert->elapsed_wall_ms == fighter->alert->elapsed_wall_ms
                    && bystander->alert->untimed == fighter->alert->untimed,
                "the third human sees the same conflict, timer and shell as the fighting side");
            expect(fighter->alert->begin_admitted && !bystander->alert->begin_admitted && !bystander->alert->resolve_admitted
                    && !bystander->alert->timeout_due && !bystander->alert->waiting_for_opponent,
                "only the fighting side may answer; the third human's alert admits nothing and never times out");
            // The third human's own choice is refused, in either direction, and starts or resolves nothing.
            std::uint64_t sequence[4]{};
            for (const bool choice : {true, false}) {
                check(game.submit({{game.completed_tick(), {3}, ++sequence[3]}, gc::BattleChoice{record.id, choice}}));
                const auto refused = take(game.step(executor));
                expect(!refused.diagnostics.empty() && !game.battle() && resolved == 0 && calls.entry == 0,
                    "a choice from the third human is refused and counts as no vote");
            }
            // The two fighting humans decide: any Begin starts the battle, only two Auto-resolves resolve it.
            check(game.submit({{game.completed_tick(), {1}, ++sequence[1]}, gc::BattleChoice{record.id, votes.first}}));
            check(game.submit({{game.completed_tick(), {2}, ++sequence[2]}, gc::BattleChoice{record.id, votes.second}}));
            for (unsigned i = 0; i < 6 && !game.battle() && resolved == 0; ++i) take(game.step(executor));
            if (votes.first || votes.second) expect(game.battle() != nullptr && resolved == 0,
                "a Begin vote starts the battle with the third human idle, whatever the other fighting human chose");
            else expect(resolved >= 1 && !game.battle() && calls.entry == 0, "two Auto-resolves of the two fighting humans resolve it");
            hashes[peer] = game.state_sha256();
        }
        expect(hashes[0] == hashes[1], "both peers reach the same state");
    }
}
// #14112: under the modern rules a land conflict of a human side waits like a space conflict, with Auto-Resolve and, for the
// invader, "Call off the attack". It has no Begin.
gc::GalacticSetup land_prompt_setup(const bool invader_human, const bool defender_human, const bool modern = true) {
    auto setup = persistence_setup();
    setup.seats[0].kind = invader_human ? gc::SeatKind::human : gc::SeatKind::ai;
    setup.seats[0].human_side_id = invader_human ? 1 : 0;
    setup.seats[1].kind = defender_human ? gc::SeatKind::human : gc::SeatKind::ai;
    setup.seats[1].human_side_id = defender_human ? 2 : 0;
    if (modern) setup.auto_resolve_selection.solver = gc::AutoResolveSolverId::modern;
    return setup;
}
template<class T> std::vector<T> copied(const std::span<const T> rows) { return {rows.begin(), rows.end()}; }
// The stock land layer (no provider) and a solver that lets the defender win without a loss.
void land_prompt_layer(Game& game, unsigned& resolved, const bool always = false) {
    Game::ConflictLayerServices land; land.tactical_refusal = "land tactical provider is unavailable";
    land.auto_resolve_always = always;
    // An admission service makes the session take conflicts; the tests queue theirs themselves.
    land.admission = [](const auto&, const auto&, auto) {
        return core::Result<std::optional<campaign::RecordedAdmission>>::success({});
    };
    check(game.install_conflict_layer(Layer::land, std::move(land)));
    campaign::AutoResolveOutcomeServices services;
    services.control = [](auto&, const auto&) { return core::Result<void>::success(); };
    game.set_auto_resolve_outcome_services(std::move(services));
    game.set_auto_resolver([&resolved](const campaign::ConflictRecord& record, const auto&, const auto&, const auto&) {
        ++resolved;
        campaign::AutoResolveOutcomeApplication out;
        out.planet = record.planet; out.planet_type = "ModPlanet"; out.land = true;
        out.invader = record.invader; out.defender = record.defender;
        out.result.conflict = record.id; out.result.winner = record.defender;
        for (const auto& force : record.forces) { campaign::ForceResult row; row.id = force.id; out.result.forces.push_back(row); }
        return core::Result<std::optional<campaign::AutoResolveOutcomeApplication>>::success(std::move(out));
    });
}
campaign::Arbitration land_arbitration(const bool waits = true) {
    campaign::Arbitration out{campaign::ConflictRoute::tactical, false, campaign::OverrunLoser::none};
    out.land_prompt = waits; return out;
}
campaign::ConflictRecord land_conflict(const Game& game, const gc::GalacticSetup& setup) {
    auto record = conflict(setup, Layer::land);
    record.id = game.galaxy().next_entity_id(); record.tactical.first_free_entity_id = record.id + 1;
    return record;
}
bool wait_for_land_prompt(Game& game, const std::uint32_t seat) {
    const sim::InlineExecutor executor;
    for (unsigned i = 0; i < 6; ++i) {
        const auto view = game.pending_conflict_view(gc::SeatId{seat});
        if (view && view->choice_ready) return true;
        take(game.step(executor));
    }
    return false;
}
void land_prompt_choices() {
    const sim::InlineExecutor executor;
    // The human invades, or an AI attacks the human.
    for (const bool attacker : {true, false}) for (const bool call_off : {true, false}) {
        const std::uint32_t seat = attacker ? 1 : 2;
        const auto setup = land_prompt_setup(attacker, !attacker);
        auto game = take(Game::create(setup));
        unsigned resolved{}; land_prompt_layer(game, resolved);
        const auto fleets = copied(game.galaxy().snapshot()->fleets());
        const auto planets = copied(game.galaxy().snapshot()->planets());
        const auto surface = game.galaxy().snapshot()->control()->planets;
        const auto record = land_conflict(game, setup);
        check(game.queue_conflict(record, land_arbitration()));
        expect(wait_for_land_prompt(game, seat), "a land conflict of a human side waits under the modern rules");
        for (unsigned i = 0; i < 5; ++i) take(game.step(executor));
        const auto view = game.pending_conflict_view(gc::SeatId{seat});
        expect(view && view->choice_ready && resolved == 0 && game.galaxy().clock().pause_depth == 1,
            "it holds the galaxy like a space prompt and nothing resolves unseen");
        if (!view) return;
        expect(view->conflict.layer == Layer::land && view->land == campaign::PendingLandChoices{true, true, attacker}
                && view->retreat.offered == attacker,
            "the view names a land prompt: Auto-Resolve for both sides, calling off for the invader only");
        std::uint64_t sequence{};
        check(game.submit({{game.completed_tick(), {seat}, ++sequence}, gc::BattleChoice{record.id, true}}));
        expect(!take(game.step(executor)).diagnostics.empty() && game.pending_conflict() && resolved == 0 && !game.battle(),
            "a land prompt has no Begin");
        if (call_off) check(game.submit({{game.completed_tick(), {seat}, ++sequence}, gc::PendingBattleRetreat{record.id}}));
        else check(game.submit({{game.completed_tick(), {seat}, ++sequence}, gc::BattleChoice{record.id, false}}));
        const auto chosen = take(game.step(executor));
        if (call_off && !attacker) {
            expect(!chosen.diagnostics.empty() && game.pending_conflict() && resolved == 0, "a defender cannot call the attack off");
            continue;
        }
        expect(!game.pending_conflict() && game.galaxy().clock().pause_depth == 0 && resolved == (call_off ? 0U : 1U),
            "either choice closes the prompt and releases its pause");
        if (!call_off) { expect(chosen.result && chosen.result->conflict == record.id, "Auto-Resolve returns the battle's result"); continue; }
        const auto after = game.galaxy().snapshot();
        expect(!chosen.result && !game.latest_tactical_result() && copied(after->fleets()) == fleets && copied(after->planets()) == planets
                && after->control()->planets == surface,
            "a called off attack has no result, loses nobody and changes no fleet, owner or surface");
        const auto again = land_conflict(game, setup);
        check(game.queue_conflict(again, land_arbitration()));
        expect(wait_for_land_prompt(game, seat), "the same invasion can be ordered again");
    }
}
void land_prompt_exceptions() {
    const sim::InlineExecutor executor;
    struct Case { const char* name; bool human, modern, waits; const char* plot; };
    for (const auto& row : {Case{"AI against AI", false, true, true, ""}, Case{"Always auto-resolve", true, true, false, ""},
             Case{"the original rules", true, false, true, ""}, Case{"a story battle", true, true, true, "Mission.xml"}}) {
        const auto setup = land_prompt_setup(row.human, false, row.modern);
        std::array<std::string, 2> hashes;
        for (const bool answered : {true, false}) {
            auto game = take(Game::create(setup));
            unsigned resolved{}; land_prompt_layer(game, resolved);
            auto record = land_conflict(game, setup); record.story_plot = row.plot;
            check(game.queue_conflict(record, answered ? land_arbitration(row.waits)
                : campaign::Arbitration{campaign::ConflictRoute::tactical, false, campaign::OverrunLoser::none}));
            for (unsigned i = 0; i < 4; ++i) {
                const auto view = game.pending_conflict_view(gc::SeatId{1});
                expect(!view || (!view->choice_ready && !view->land.active), std::string(row.name) + " opens no land prompt");
                take(game.step(executor));
            }
            expect(resolved == 1 && !game.pending_conflict(), std::string(row.name) + " resolves at once");
            hashes[answered ? 1 : 0] = game.state_sha256();
        }
        expect(hashes[0] == hashes[1], std::string(row.name) + " reaches the state it reached before");
    }
}
// The waiting state survives a save, and a recording repeats either choice.
void land_prompt_checkpoint_and_replay() {
    const sim::InlineExecutor executor;
    for (const bool call_off : {true, false}) {
        const auto setup = land_prompt_setup(true, false);
        auto game = take(Game::create(setup));
        unsigned resolved{}, restored_resolved{}, replay_resolved{};
        land_prompt_layer(game, resolved);
        const auto record = land_conflict(game, setup);
        check(game.queue_conflict(record, land_arbitration()));
        expect(wait_for_land_prompt(game, 1), "the prompt waits before the save");
        const auto identities = checkpoint::game_identities(setup);
        const auto saved = take(checkpoint::save_game_checkpoint(game, identities));
        checkpoint::GameLoadOptions options;
        options.content = [](const auto& context) { return core::Result<tt::TacticalContent>::success(content(context)); };
        options.configure_session = [&](Game& owner) { land_prompt_layer(owner, restored_resolved); return core::Result<void>::success(); };
        auto restored = take(checkpoint::load_game_checkpoint(saved, identities, options, executor)).session;
        const auto before = game.pending_conflict_view(gc::SeatId{1}), after = restored.pending_conflict_view(gc::SeatId{1});
        expect(before && after && after->choice_ready && after->land == before->land && after->conflict == before->conflict
                && restored.state_sha256() == game.state_sha256(), "a save made while waiting restores the same open prompt");
        for (auto* owner : {&game, &restored}) {
            if (call_off) check(owner->submit({{owner->completed_tick(), {1}, 1}, gc::PendingBattleRetreat{record.id}}));
            else check(owner->submit({{owner->completed_tick(), {1}, 1}, gc::BattleChoice{record.id, false}}));
            for (unsigned i = 0; i < 4; ++i) take(owner->step(executor));
        }
        expect(!game.pending_conflict() && !restored.pending_conflict() && resolved == restored_resolved
                && restored.state_sha256() == game.state_sha256(), "the restored game takes the choice exactly as the saved one");
        // A save starts a new recording window, so the replay takes a game that was never saved.
        auto played = take(Game::create(setup));
        unsigned played_resolved{}; land_prompt_layer(played, played_resolved);
        const auto order = land_conflict(played, setup);
        check(played.queue_conflict(order, land_arbitration()));
        expect(wait_for_land_prompt(played, 1), "the recorded prompt waits");
        if (call_off) check(played.submit({{played.completed_tick(), {1}, 1}, gc::PendingBattleRetreat{order.id}}));
        else check(played.submit({{played.completed_tick(), {1}, 1}, gc::BattleChoice{order.id, false}}));
        for (unsigned i = 0; i < 4; ++i) take(played.step(executor));
        const auto recording = played.recording();
        auto replay = take(Game::from_recording(recording, options.content, {}, campaign::ScriptRequirement::required, [&](Game& owner) {
            land_prompt_layer(owner, replay_resolved); return core::Result<void>::success();
        }));
        while (replay.completed_tick() < recording.commands.final_tick_count) take(replay.step(executor));
        expect(!replay.pending_conflict() && replay_resolved == played_resolved && replay.state_sha256() == played.state_sha256(),
            call_off ? "a replay repeats the called off attack" : "a replay repeats the auto-resolve choice");
    }
}
// GCMP-06: the votes and the time limit of the space prompt; a missing vote is Auto-Resolve.
void land_prompt_votes() {
    const sim::InlineExecutor executor;
    enum class Play { both_auto, timeout, defender_auto_then_call_off, room_always, campaign_always };
    for (const auto play : {Play::both_auto, Play::timeout, Play::defender_auto_then_call_off, Play::room_always, Play::campaign_always}) {
        std::array<std::string, 2> hashes;
        for (auto& hash : hashes) {
            auto setup = land_prompt_setup(true, true);
            setup.networked_transport = true; setup.auto_resolve_always = play == Play::room_always;
            auto game = take(Game::create(setup));
            check(game.configure_multiplayer_votes(30));
            unsigned resolved{}; land_prompt_layer(game, resolved, play == Play::campaign_always);
            const auto fleets = copied(game.galaxy().snapshot()->fleets());
            const auto record = land_conflict(game, setup);
            // The admission's own answer is "wait" for a room (it does not read the room's rule) and "Always" for a campaign.
            check(game.queue_conflict(record, land_arbitration(play != Play::campaign_always)));
            if (play == Play::room_always || play == Play::campaign_always) {
                for (unsigned i = 0; i < 4; ++i) {
                    const auto view = game.pending_conflict_view(gc::SeatId{1});
                    expect(!view || (view->arbitration.route == campaign::ConflictRoute::instant_auto && !view->land.active),
                        "Always is never turned back into a vote");
                    take(game.step(executor));
                }
                expect(resolved == 1 && !game.pending_conflict(), "Always, of the room or of the campaign, resolves a land battle at once");
                hash = game.state_sha256(); continue;
            }
            expect(wait_for_land_prompt(game, 1), "two human sides vote on a land conflict");
            const auto invader = game.pending_conflict_view(gc::SeatId{1}), defender = game.pending_conflict_view(gc::SeatId{2});
            expect(invader && defender && invader->arbitration.route == campaign::ConflictRoute::vote && invader->alert && defender->alert
                    && !invader->alert->begin_admitted && invader->alert->resolve_admitted && defender->alert->resolve_admitted
                    && invader->land == campaign::PendingLandChoices{true, true, true}
                    && defender->land == campaign::PendingLandChoices{true, true, false},
                "each side sees its own choices, whatever the room says about Retreat, and no Begin");
            if (play == Play::timeout) {
                for (unsigned i = 0; i < 20; ++i) take(game.step(executor));
                expect(resolved == 0 && game.pending_conflict(), "the vote waits for its time limit");
                for (unsigned i = 0; i < 20; ++i) take(game.step(executor));
            } else {
                check(game.submit({{game.completed_tick(), {2}, 1}, gc::BattleChoice{record.id, false}}));
                for (unsigned i = 0; i < 3; ++i) take(game.step(executor));
                expect(resolved == 0 && game.pending_conflict(), "one vote waits for the other side");
                if (play == Play::both_auto) check(game.submit({{game.completed_tick(), {1}, 1}, gc::BattleChoice{record.id, false}}));
                else check(game.submit({{game.completed_tick(), {1}, 1}, gc::PendingBattleRetreat{record.id}}));
                for (unsigned i = 0; i < 3; ++i) take(game.step(executor));
            }
            const bool called_off = play == Play::defender_auto_then_call_off;
            expect(!game.pending_conflict() && !game.battle() && resolved == (called_off ? 0U : 1U),
                "missing votes and two Auto-Resolves resolve; only the invader's own choice calls the attack off");
            if (called_off) expect(copied(game.galaxy().snapshot()->fleets()) == fleets, "the called off attack leaves every fleet as it was");
            hash = game.state_sha256();
        }
        expect(hashes[0] == hashes[1], "both peers reach the same state");
    }
}
// A seat that leaves while the prompt waits: nobody waits for it any more, and leaving never calls the attack off.
void land_prompt_seat_leaves() {
    const sim::InlineExecutor executor;
    enum class Leaves { invader, defender, both };
    for (const auto leaves : {Leaves::invader, Leaves::defender, Leaves::both}) {
        auto setup = land_prompt_setup(true, true);
        setup.networked_transport = true;
        setup.seat_control.emplace();
        setup.seat_control->teams.push_back({1, {1}, false});
        setup.seat_control->teams.push_back({2, {2}, false});
        for (std::uint32_t player = 1; player <= 2; ++player)
            setup.seat_control->controllers.push_back({player, gc::FactionControl::human, gc::FactionControl::ai, {}, {}});
        setup.seat_control->controllers.push_back({3, gc::FactionControl::ai, gc::FactionControl::ai, {}, {}});
        auto game = take(Game::create(setup));
        check(game.configure_multiplayer_votes(30));
        unsigned resolved{}; land_prompt_layer(game, resolved);
        const auto record = land_conflict(game, setup);
        check(game.queue_conflict(record, land_arbitration()));
        expect(wait_for_land_prompt(game, 1), "both human sides are asked");
        if (leaves != Leaves::defender) check(game.submit({{game.completed_tick(), {1}, 1}, gc::SeatLeave{}}));
        if (leaves != Leaves::invader) check(game.submit({{game.completed_tick(), {2}, 1}, gc::SeatLeave{}}));
        for (unsigned i = 0; i < 3; ++i) take(game.step(executor));
        if (leaves == Leaves::both) {
            expect(!game.pending_conflict() && resolved == 1, "with no human side left the battle resolves instead of waiting for nobody");
            continue;
        }
        const bool attacker_stays = leaves == Leaves::defender;
        const std::uint32_t stays = attacker_stays ? 1 : 2;
        const auto view = game.pending_conflict_view(gc::SeatId{stays});
        expect(view && view->choice_ready && resolved == 0 && view->required == std::vector<gc::PlayerId>{stays}
                && view->land == campaign::PendingLandChoices{true, true, attacker_stays},
            "the prompt stays open for the side that is still there, with its own choices");
        check(game.submit({{game.completed_tick(), {stays}, 1}, gc::BattleChoice{record.id, false}}));
        for (unsigned i = 0; i < 3; ++i) take(game.step(executor));
        expect(!game.pending_conflict() && resolved == 1, "its Auto-Resolve alone resolves the battle");
    }
}
}
int case_galactic_conflict_dispatch_tests() {
    try { layer_hooks(); land_fallback(); auto_resolve_registry_reset(); land_admission_refusal(); land_recording(); land_vote_route(); vote_tag_defaults(); coop_vote_route(); uninvolved_human_never_blocks_vote(); uninvolved_human_never_blocks_vote(true); third_human_sees_passive_alert_and_cannot_vote(); third_human_sees_passive_alert_and_cannot_vote(true); entry_failure_falls_back(); entry_failure_checkpoint(false); entry_failure_checkpoint(true); automatic_persistence(); child_persistence();
        land_prompt_choices(); land_prompt_exceptions(); land_prompt_checkpoint_and_replay(); land_prompt_votes(); land_prompt_seat_leaves(); }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    return galactic_test::failures ? 1 : 0;
}
