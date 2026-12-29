#include "galactic_support.hpp"
#include "production_private.hpp"
#include "../support/result.hpp"
#include "../../src/campaign/production_filter.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/galactic/offer_pool.hpp"
#include "eawr/sim/galactic/production.hpp"
#include "eawr/sim/galactic/replay.hpp"
#include "eawr/sim/galactic/structure_requirement.hpp"

#include <array>
#include <exception>
#include <iostream>
#include <stdexcept>

namespace {
namespace gc = eawr::sim::galactic;
using namespace galactic_production_test;
using galactic_test::expect;
using eawr::testing::result_code_colon::take;
using Domain = gc::ProductionDomain;

void marker_contract() {
    eawr::units::GalacticType type;
    type.object_class = "DummyStructure";
    type.behavior = {"DUMMY_ORBITAL_STRUCTURE"};
    type.build_cost_credits = type.build_time_seconds = f(0);
    eawr::data::Definition base, variant;
    auto& tags = base.root.children;
    tags.resize(2);
    tags[0].name = "Is_Dummy"; tags[0].raw_text = "yes";
    tags[1].name = "Build_Max_Instances_Per_Planet"; tags[1].raw_text = "0";
    const std::array<const eawr::data::Definition*, 2> layers{&variant, &base};
    const auto marker = [&] { return eawr::campaign::production_filter_marker(type, layers); };
    expect(marker(), "inherited invisible non-buildable marker");
    tags[0].raw_text = "no"; expect(!marker(), "ordinary structures remain real prerequisites");
    tags[0].raw_text = "yes"; tags[1].raw_text = "1"; expect(!marker(), "positive limit");
    tags[1].raw_text = "0"; type.build_cost_credits = f(20); expect(!marker(), "paid structure");
    type.build_cost_credits = f(0);
    variant.root.children.emplace_back().name = "Text_ID";
    variant.root.children.back().raw_text = "visible";
    expect(!marker(), "named scripted conditions are not filters");
    gc::ProductionOffer building;
    building.required_structures = {{3, 5}};
    eawr::campaign::classify_production_filters(building, {3, 5});
    expect(!gc::StructureRequirement::read(building.required_structures.front()).menu_filter, "ground groups stay live");
    for (auto ids : std::vector<std::vector<gc::TypeId>>{{3}, {3, 3}, {3, 4}, {4, 5}, {3, 5, 6}}) {
        const auto original = ids;
        gc::StructureRequirement::classify(ids, [](auto id) { return id != 4; });
        expect(ids == original, "only two distinct invisible alternatives qualify");
    }
}

gc::GalacticSetup filtered() {
    auto config = census_setup();
    config.rules.fiscal_cycle_frames = 300;
    auto& planet = config.production->planets.front();
    planet.space_slots = 5;
    auto& ground = planet.offers[1];
    ground.seconds = f(1);
    ground.required_structures = {{1004}};
    auto orbital = ground;
    orbital.type = 1002;
    orbital.domain = Domain::space;
    orbital.required_structures.push_back({1005, 1003});
    eawr::campaign::classify_production_filters(orbital, {1003, 1005});
    planet.offers.push_back(orbital);
    for (gc::TypeId id = 1002; id <= 1005; ++id) config.census->types.push_back({id, f(0), 0});
    for (gc::TypeId id : {1003U, 1004U}) {
        planet.objects.push_back({id + 9000, id, 1, {}, Domain::space, gc::ProductionKind::structure});
        config.census->objects.push_back({id + 9000, id, 1, 1, 1, false, false, id});
    }
    return config;
}

void remove_actor(gc::GalacticSession& game, eawr::sim::EntityId id) {
    if (auto removed = game.despawn_script_object(id); !removed) throw std::runtime_error(removed.error().message);
}

// GPF-01: reproduce the selection script's effect, without a viewer or a game installation.
std::string run(const eawr::sim::PartitionExecutor& executor, bool move_filter) {
    auto game = take(gc::GalacticSession::create(filtered()));
    submit(game, buy(0, 1, 1, 1001));
    submit(game, buy(0, 2, 1, 1002, Domain::space));
    std::array<eawr::sim::EntityId, 2> ids{};
    for (unsigned tick = 0; tick <= 30; ++tick) {
        if (tick == 10 && move_filter) remove_actor(game, 10003);
        if (tick == 11 && move_filter) submit(game, buy(11, 3, 1, 1002, Domain::space));
        const auto step = take(game.step(executor));
        const auto& view = *step.snapshot;
        const auto& queues = view.production()->planets.front().queues;
        expect(view.player_economy()->players.front().credits == f(1800), "two charges, no refund or extra debit");
        if (tick == 11 && move_filter)
            expect(std::any_of(view.events().begin(), view.events().end(), [](const auto& event) {
                return event.kind == gc::GalacticEventKind::command_rejected
                    && event.value == static_cast<std::uint64_t>(gc::ProductionAdmission::prerequisites);
            }), "a missing filter still blocks new orders");
        for (std::size_t lane = 0; lane < 2; ++lane) {
            const auto& queue = queues[lane];
            if (tick == 0) ids[lane] = queue.at(0).build_id;
            if (tick < 30) {
                expect(queue.size() == 1 && queue.front().build_id == ids[lane] && queue.front().start_frame == 0
                    && queue.front().last_remaining == take(Fixed::from_ratio(30 - tick, 30)), "same paid order and timer");
            } else {
                expect(queue.empty() && std::any_of(view.events().begin(), view.events().end(), [&](const auto& event) {
                    return event.kind == gc::GalacticEventKind::production_completed && event.sequence == ids[lane];
                }), "original order finishes at the control tick");
            }
        }
    }
    return game.state_sha256();
}

void manual_cancel_and_pause() {
    eawr::sim::InlineExecutor executor;
    auto game = take(gc::GalacticSession::create(filtered()));
    submit(game, buy(0, 1, 1, 1002, Domain::space));
    submit(game, buy(0, 2, 1, 1002, Domain::space));
    const auto bought = take(game.step(executor));
    const auto& entries = bought.snapshot->production()->planets.front().queues[1];
    remove_actor(game, 10003);
    submit(game, {{1, {1}, 3}, gc::PauseGalaxy{}});
    (void)take(game.step(executor));
    const auto paused = take(game.step(executor));
    expect(paused.snapshot->clock().galactic_frame == bought.snapshot->clock().galactic_frame
        && paused.snapshot->production()->planets.front().queues[1] == entries, "pause retains both timers and IDs");
    submit(game, {{3, {1}, 4}, gc::ResumeGalaxy{}});
    (void)take(game.step(executor));
    const auto cancel_front = [&](std::uint64_t tick, eawr::sim::EntityId id) {
        submit(game, {{tick, {1}, tick + 1}, gc::ProductionCommand{1, 1002, gc::ProductionAction::cancel_index, Domain::space, 0, id}});
        return take(game.step(executor)).snapshot;
    };
    const auto stale = cancel_front(4, entries.at(1).build_id);
    expect(stale->production()->planets.front().queues[1].size() == 2
        && stale->player_economy()->players.front().credits == f(1800), "wrong build ID cannot cancel or refund");
    const auto cancelled = cancel_front(5, entries.at(0).build_id);
    const auto& next = cancelled->production()->planets.front().queues[1];
    expect(next.size() == 1 && next.front().build_id == entries.at(1).build_id
        && cancelled->player_economy()->players.front().credits == f(1900), "explicit cancel refunds once and advances the queue");
}

void guard_contracts() {
    eawr::sim::InlineExecutor executor;
    auto input = filtered();
    auto invalid = input;
    invalid.production->planets.front().offers.back().required_structures = {{0, 0, 1003}};
    expect(!gc::validate_production(invalid), "zero cannot become a structure identity");
    invalid.production->planets.front().offers.back().required_structures = {{0, 1003, 1003}};
    expect(!gc::validate_production(invalid), "a repeated identity is not an alternative");
    gc::GalacticReplay recording{input, 1, {}};
    gc::OfferPool pool;
    const auto bytes = take(gc::write_replay(recording, &pool));
    const auto restored = gc::OfferPool::decode(pool.encode());
    expect(restored && take(gc::parse_replay(bytes, {}, &*restored)) == recording, "pooled offers retain filter classification");
    expect(take(gc::parse_replay(take(gc::write_replay(recording)))) == recording, "inline replay retains filters");
    auto legacy = input;
    legacy.production->planets.front().offers.back().required_structures = {{1004}, {1005, 1003}};
    auto previous = take(gc::GalacticSession::create(legacy));
    submit(previous, buy(0, 1, 1, 1002, Domain::space));
    (void)take(previous.step(executor));
    remove_actor(previous, 10003);
    expect(take(previous.step(executor)).snapshot->production()->planets.front().queues[1].empty(),
        "an unmarked OR pair still requires a surviving facility");

    auto game = take(gc::GalacticSession::create(input));
    submit(game, buy(0, 1, 1, 1002, Domain::space));
    (void)take(game.step(executor));
    remove_actor(game, 10004);
    const auto loss = take(game.step(executor));
    expect(loss.snapshot->production()->planets.front().queues[1].empty()
        && loss.snapshot->player_economy()->players.front().credits == f(1900)
        && std::any_of(loss.snapshot->events().begin(), loss.snapshot->events().end(), [](const auto& event) {
            return event.kind == gc::GalacticEventKind::production_cancelled;
        }), "a separate required facility still cancels without a refund");
    input.production->players.front().human = false;
    input.production->players.front().pay_as_you_go = true;
    input.seats.front().kind = gc::SeatKind::ai;
    input.seats.front().human_side_id = 0;
    auto ai = take(gc::GalacticSession::create(input));
    ai.set_native_production_handler([](const auto& notice) {
        return eawr::core::Result<gc::GalacticSession::NativeProductionPayment>::success({true, notice.player, {}});
    });
    expect(take(ai.admit_native_production({1, 1, 1002, f(100)}, executor)).build != 0, "native order admitted");
    remove_actor(ai, 10003);
    expect(take(ai.step(executor)).snapshot->production()->planets.front().queues[1].empty(), "AI rechecks both groups");
}
} // namespace

int case_galactic_production_filter_tests() {
    try {
        marker_contract();
        guard_contracts();
        manual_cancel_and_pause();
        eawr::sim::InlineExecutor serial;
        (void)run(serial, false);
        const auto reference = run(serial, true);
        for (const auto count : {1U, 2U, 4U, 8U}) {
            eawr::platform::ThreadWorkerAdapter executor(count);
            expect(run(executor, true) == reference, "worker count cannot change production");
        }
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    return galactic_test::failures == 0 ? 0 : 1;
}
