#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>
#include "../support/result.hpp"
#include "production_private.hpp"
#include "galactic_support.hpp"
#include "eawr/core/gc_profile.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/galactic/production.hpp"
#include "eawr/sim/galactic/replay.hpp"
#include "eawr/sim/galactic/observer.hpp"
#include "eawr/sim/galactic/fleet_intelligence.hpp"
#include "../../src/sim/galactic/checkpoint_fields_internal.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <iostream>
#include <limits>
#include <span>
#include <tuple>
#include <stdexcept>
#include <utility>

namespace galactic_production_test {
using namespace galactic_test;
namespace {
using eawr::testing::result_code_colon::take;
class ProductionCopyProbe final : public eawr::sim::PartitionExecutor {
public:
    explicit ProductionCopyProbe(const eawr::sim::PartitionExecutor& inner, bool fail = false)
        : inner_(inner), fail_(fail) {}
    std::size_t worker_count() const noexcept override { return inner_.worker_count(); }
    eawr::core::Result<void> execute(std::size_t partitions,
        const std::function<void(std::size_t)>& work) const override { return inner_.execute(partitions, work); }
    eawr::core::Result<void> execute_phase(std::string_view phase, std::size_t partitions,
        const std::function<void(std::size_t)>& work) const override {
        if (phase == "galactic-production-snapshot") {
            copies.push_back(partitions);
            if (fail_) {
                work(partitions - 1); // Leave genuinely partial staging, including the final planet.
                eawr::core::Diagnostic error; error.message = "synthetic production copy failure";
                return eawr::core::Result<void>::failure(std::move(error));
            }
        }
        return inner_.execute_phase(phase, partitions, work);
    }
    mutable std::vector<std::size_t> copies;
private:
    const eawr::sim::PartitionExecutor& inner_;
    bool fail_;
};
} // namespace

Fixed f(std::int64_t value) { return take(Fixed::from_integer(value)); }

galactic::GalacticSetup setup() {
    galactic::SyntheticGalaxyOptions options; options.players = 1; options.planets = 4;
    options.fleets_per_player = 1; options.members_per_fleet = 1; options.debug_commands = true;
    auto config = galactic::synthetic_galaxy(options);
    config.rules.maximum_fleet_movement_distance = f(10000); config.rules.fiscal_cycle_frames = 3;
    config.fleet_control = galactic::FleetControlSetup{{}, {{1000, false, true, false}}, {}};
    config.player_economy = galactic::PlayerEconomySetup{{{1, f(250), f(10000), 2, 5}}};
    config.fiscal = galactic::FiscalSetup{f(2500), {{1, true, f(1)}}, {}};
    config.production = galactic::ProductionSetup{5, {{1, true, false, true, f(50), f(0), {}, {}, {}, {}}}, {}};
    for (const auto& planet : config.planets) {
        config.fiscal->planets.push_back({planet.id, f(10)});
        galactic::PlanetProduction production;
        production.planet = planet.id; production.target_owner = 1; production.starbase_owner = 1;
        production.ground_occupier = 1; production.space_level = 1; production.maximum_space_level = 5;
        production.ground_slots = 3; production.space_slots = 3; production.maximum_ground_forces = 10;
        production.enabled = true; production.surface_accessible = true;
        galactic::ProductionOffer type; type.type = 1000; type.price = type.authored_price = f(100);
        type.seconds = take(Fixed::from_decimal("0.1")); type.tech = 2; type.population = f(1);
        type.affiliated = true; type.direct_build_allowed = true;
        production.offers.push_back(type);
        type.type = 1001; type.kind = galactic::ProductionKind::structure; type.population = f(0);
        production.offers.push_back(type);
        config.production->planets.push_back(production);
    }
    return config;
}

galactic::GameCommand buy(std::uint64_t tick, std::uint64_t sequence, galactic::PlanetId planet,
    galactic::TypeId type, galactic::ProductionDomain domain) {
    return {{tick, {1}, sequence}, galactic::ProductionCommand{planet, type, galactic::ProductionAction::buy, domain, 0}};
}

galactic::GameCommand cancel(std::uint64_t tick, std::uint64_t sequence, std::uint32_t index,
    galactic::TypeId type, galactic::ProductionAction action) {
    return {{tick, {1}, sequence}, galactic::ProductionCommand{1, type, action, galactic::ProductionDomain::ground, index}};
}

void submit(galactic::GalacticSession& game, galactic::GameCommand command) {
    if (auto result = game.submit(command); !result) throw std::runtime_error(result.error().message);
}

void admission() {
    eawr::sim::InlineExecutor serial; auto config = setup();
    auto game = take(galactic::GalacticSession::create(config));
    submit(game, buy(0, 1)); submit(game, buy(0, 2, 2)); submit(game, buy(0, 3, 3));
    const auto tick = take(game.step(serial));
    expect(tick.work.production_producers == 2 && tick.work.production_entries == 2, "work is bounded by active queues, not all planets/offers");
    expect(game.snapshot()->player_economy()->players[0].credits == f(50), "two planets atomically share the account");
    expect(game.snapshot()->production()->planets[2].queues[0].empty(), "third buy cannot overspend");
    expect(tick.snapshot->events().back().reason == galactic::GalacticRejectReason::production_admission, "typed admission rejection");
    // LSA-04/06: signed integer limits below -1 remain valid at session creation.
    for (const auto limit : {-2LL, -2147483648LL}) {
        auto input = setup();
        auto& offer = input.production->planets[0].offers[1];
        offer.planet_limit = offer.current_limit = offer.lifetime_limit = limit;
        const auto created = galactic::GalacticSession::create(input);
        expect(static_cast<bool>(created), "signed negative limits survive production validation");
        if (created) {
            const auto& producer = input.production->planets[0];
            const auto admitted = galactic::production_admission({*input.production, producer,
                input.production->players[0], input.player_economy->players[0], input.fleets,
                input.planets[0].owner, nullptr, 10000, 1}, &offer, galactic::ProductionDomain::ground);
            expect(admitted == galactic::ProductionAdmission::allowed, "every negative signed limit disables its cap");
        }
    }
    {
        auto input = setup(); auto& offer = input.production->planets[0].offers[0];
        offer.kind = galactic::ProductionKind::technology; offer.target_tech = 4294967295LL;
        expect(static_cast<bool>(galactic::GalacticSession::create(input)), "LSA-08 uint32 technology target survives session creation");
        const auto& producer = input.production->planets[0];
        const auto admitted = galactic::production_admission({*input.production, producer,
            input.production->players[0], input.player_economy->players[0], input.fleets,
            input.planets[0].owner, nullptr, 10000, 1}, &offer, galactic::ProductionDomain::ground);
        expect(admitted == galactic::ProductionAdmission::tech, "wrapped technology target is unavailable above the account maximum");
    }
    const auto check = [&](auto mutate, galactic::ProductionAdmission why, galactic::TypeId type = 1000) {
        auto input = setup(); mutate(input); auto session = take(galactic::GalacticSession::create(input));
        const auto& producer = input.production->planets[0];
        const auto offer = std::find_if(producer.offers.begin(), producer.offers.end(),
            [type](const auto& row) { return row.type == type; });
        const auto query = galactic::production_admission({*input.production, producer,
            input.production->players[0], input.player_economy->players[0], input.fleets,
            input.planets[0].owner, nullptr, 10000, 1}, &*offer, galactic::ProductionDomain::ground);
        expect(query == why, "read-only admission agrees with enqueue rejection");
        submit(session, buy(0, 1, 1, type)); auto result = take(session.step(serial));
        expect(result.snapshot->production()->planets[0].queues[0].empty(), "failed admission leaves queue empty");
        expect(result.snapshot->player_economy()->players[0].credits == f(250), "failed admission leaves ledger unchanged");
        expect(result.snapshot->events().back().value == static_cast<std::uint64_t>(why), "correct admission detail");
    };
    check([](auto& s) { s.player_economy->players[0].current_tech = 1; }, galactic::ProductionAdmission::tech);
    check([](auto& s) { s.production->players[0].locked = {1000}; }, galactic::ProductionAdmission::locked);
    check([](auto& s) { s.production->players[0].population_used = f(60); }, galactic::ProductionAdmission::population);
    check([](auto& s) { s.production->planets[0].ground_slots = 0; }, galactic::ProductionAdmission::slots, 1001);
    check([](auto& s) { s.production->planets[0].offers[0].current_limit = 0; }, galactic::ProductionAdmission::current_limit);
    check([](auto& s) { s.production->planets[0].offers[0].lifetime_limit = 0; }, galactic::ProductionAdmission::lifetime_limit);
    check([](auto& s) { s.production->planets[0].offers[0].required_structures = {{1001}}; }, galactic::ProductionAdmission::prerequisites);
    // LSA-09: requirements are source integers, not a campaign-load level bound.
    for (const auto level : {0LL, 5LL, 6LL, 99LL, -1LL, -2147483648LL, 2147483647LL}) {
        for (const bool ground : {true, false}) {
            auto input = setup(); auto& planet = input.production->planets[0];
            planet.ground_level = planet.space_level = 2;
            auto& offer = planet.offers[0];
            offer.domain = ground ? galactic::ProductionDomain::ground : galactic::ProductionDomain::space;
            (ground ? offer.required_ground_level : offer.required_space_level) = level;
            galactic::GalacticReplay replay; replay.setup = input;
            expect(take(galactic::parse_replay(take(galactic::write_replay(replay)))) == replay,
                "signed and oversized requirements survive replay encoding");
            std::string baseline;
            for (const auto workers : eawr::platform::determinism_worker_counts()) {
                eawr::platform::ThreadWorkerAdapter pool(workers);
                auto session = take(galactic::GalacticSession::create(input));
                const auto saved = take(session.save_checkpoint_state());
                auto restored = take(galactic::GalacticSession::create(input));
                (void)take(restored.load_checkpoint_state(saved));
                expect(take(restored.save_checkpoint_state()) == saved, "requirement checkpoint is canonical");
                const auto order = buy(0, 1, 1, 1000, offer.domain);
                submit(session, order); submit(restored, order);
                const auto result = take(session.step(pool));
                expect(take(restored.step(pool)).state_hash.get() == result.state_hash.get(),
                    "requirement checkpoint continuation matches");
                if (baseline.empty()) baseline = result.state_hash.get();
                expect(result.state_hash.get() == baseline, "requirement admission agrees on 1/2/4/8 workers");
                const bool blocked = level != 0;
                const auto channel = ground ? 0U : 1U;
                expect(result.snapshot->production()->planets[0].queues[channel].empty() == blocked,
                    "unsigned requirement gates enqueue against the actual base");
                expect(result.snapshot->player_economy()->players[0].credits == f(blocked ? 250 : 150),
                    "unreachable requirement never debits credits");
                if (blocked) expect(result.snapshot->events().back().value
                    == static_cast<std::uint64_t>(galactic::ProductionAdmission::prerequisites),
                    "unreachable requirement reports prerequisites rather than aborting load");
            }
        }
    }
    for (const auto level : {-2147483649LL, 2147483648LL}) {
        for (const bool ground : {true, false}) {
            auto input = setup(); auto& offer = input.production->planets[0].offers[0];
            (ground ? offer.required_ground_level : offer.required_space_level) = level;
            expect(!galactic::GalacticSession::create(input), "requirements outside source int32 remain invalid");
        }
    }
    for (const bool ground : {true, false}) {
        for (const auto level : {1LL, 99LL, -1LL, -2147483648LL}) {
            std::string baseline;
            for (const auto workers : eawr::platform::determinism_worker_counts()) {
                eawr::platform::ThreadWorkerAdapter pool(workers);
                auto input = setup(); auto& planet = input.production->planets[0];
                planet.ground_level = planet.space_level = 2;
                auto& offer = planet.offers[0]; offer.seconds = f(100);
                offer.domain = ground ? galactic::ProductionDomain::ground : galactic::ProductionDomain::space;
                (ground ? offer.required_ground_level : offer.required_space_level) = 1;
                auto session = take(galactic::GalacticSession::create(input));
                submit(session, buy(0, 1, 1, 1000, offer.domain));
                (void)take(session.step(pool));
                auto original = session.snapshot()->production()->planets[0];
                const auto channel = ground ? 0U : 1U;
                expect(original.queues[channel].size() == 1, "service fixture starts with admitted work");
                auto changed = original;
                (ground ? changed.ground_level : changed.space_level) = 0;
                (ground ? changed.offers[0].required_ground_level : changed.offers[0].required_space_level) = level;
                // Restore a synthetic queued owner after losing its prerequisite.
                // Signed/unreachable requirements cannot normally enter via purchase.
                galactic::checkpoint_detail::Writer before, after;
                before(original); after(changed);
                auto saved = take(session.save_checkpoint_state());
                const auto at = std::search(saved.begin(), saved.end(), before.bytes.begin(), before.bytes.end());
                if (at == saved.end() || before.bytes.size() != after.bytes.size())
                    throw std::runtime_error("queued producer checkpoint fixture not found");
                std::copy(after.bytes.begin(), after.bytes.end(), at);
                // Offers are authored once at setup, so the restored owner is built from the saved offer content (a checkpoint
                // whose offers differ from its owner's setup is refused on load).
                auto restore_input = input;
                (ground ? restore_input.production->planets[0].offers[0].required_ground_level
                        : restore_input.production->planets[0].offers[0].required_space_level) = level;
                auto restored = take(galactic::GalacticSession::create(restore_input));
                (void)take(restored.load_checkpoint_state(saved));
                const auto balance = restored.snapshot()->player_economy()->players[0].credits;
                const auto result = take(restored.step(pool));
                expect(result.snapshot->production()->planets[0].queues[channel].empty(),
                    "queue service cancels work with an unreachable unsigned prerequisite");
                expect(result.snapshot->player_economy()->players[0].credits == balance,
                    "lost prerequisite neither bills nor directly refunds queued work");
                expect(std::ranges::any_of(result.snapshot->events(), [](const auto& event) {
                    return event.kind == galactic::GalacticEventKind::production_cancelled;
                }), "lost prerequisite emits queue cancellation");
                if (baseline.empty()) baseline = result.state_hash.get();
                expect(result.state_hash.get() == baseline, "prerequisite servicing agrees on 1/2/4/8 workers");
            }
        }
    }
    auto zero_pop = setup(); zero_pop.production->players[0].population_used = f(60);
    auto structures = take(galactic::GalacticSession::create(zero_pop)); submit(structures, buy(0, 1, 1, 1001));
    (void)take(structures.step(serial)); expect(structures.snapshot()->production()->planets[0].queues[0].size() == 1, "zero-pop structure over cap allowed");
}

void offer_projection() {
    auto config = setup();
    // Foreign observer facts still require a fully listed faction provider.
    config.players.push_back({2, 2, 0});
    config.player_economy->players.push_back({2, f(250), f(10000), 2, 5});
    config.fiscal->players.push_back({2, true, f(1)});
    config.production->players.push_back({2, false, true, false, f(50), f(0), {}, {}, {}, {}});
    galactic::ObserverSetup observer;
    observer.human_observers = {1}; observer.solo_reference_human = 1; observer.reveal_delay_seconds = f(1);
    observer.players = {{1, false, false, 0, 1, {}}, {2, true, false, 0, 1, {}}};
    observer.types = {{1000, false, false, false}};
    for (const auto& planet : config.planets) {
        galactic::ObserverPlanet facts;
        facts.planet = planet.id; facts.allegiance = facts.target_owner = 1;
        facts.current_owner = facts.current_controller = 1;
        observer.planets.push_back(facts);
        observer.records.push_back({1, planet.id, true, 0, 0, 0, {}});
    }
    // Nonlocal and undiscovered payloads are deliberately still populated.
    observer.planets[1].allegiance = observer.planets[1].current_controller = 2;
    observer.records[2].discovered = false;
    for (const auto& planet : config.planets)
        observer.records.push_back({2, planet.id, true, 0, 0, 0, {}});
    config.observer = observer;
    std::vector<galactic::ObservedProductionOffer> baseline;
    for (auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter pool(workers);
        auto game = take(galactic::GalacticSession::create(config));
        // #9774: every publication of this run compares the lazily evaluated rows with a recomputation from the live state
        // (a difference throws from the publication), on every worker count.
        game.set_hash_verification(true);
        const auto initial = game.snapshot();
        const auto offers = initial->production_offers();
        expect(offers.size() == 4, "only discovered local-controlled producer offers published");
        for (const auto& row : offers) {
            expect(row.player == 1 && (row.planet == 1 || row.planet == 4), "secret producers have no rows");
            expect(row.current && row.admission == galactic::ProductionAdmission::allowed && row.price == f(100), "query publishes command price and list membership");
            expect(!row.eventual.has_value(), "unsourced eventual semantics remain unknown");
            expect(row.base_price == f(100), "authored price published beside the command price (GHUD-S57)");
            expect(row.population_fits, "room for the population is published (GHUD-S57)");
        }
        submit(game, buy(0, 1)); const auto tick = take(game.step(pool));
        expect(tick.work.observer_projection_records == observer.records.size(),
            "production offer publication rebuilds the observer projection only once");
        const auto fresh = galactic::observed_planets(*tick.snapshot->observer(),
            tick.snapshot->fleets(), {}, tick.snapshot->movement());
        expect(std::ranges::equal(tick.snapshot->observations(), fresh),
            "production admission consumes the current observer projection");
        const auto after = game.snapshot()->production_offers();
        expect(after.front().already_in_production, "queued type presence published");
        expect(initial->production_offers().front().already_in_production == false, "older publication immutable");
        for (const galactic::PlanetId planet : {1U, 2U, 4U}) {
            // #9774: one producer's rows are the same rows the whole column holds for that planet, on any worker count.
            std::vector<galactic::ObservedProductionOffer> expected;
            for (const auto& row : after) if (row.planet == planet) expected.push_back(row);
            expect(std::ranges::equal(game.snapshot()->production_offers_for(planet).rows, expected),
                "a producer's lazily evaluated rows equal its slice of the full column");
        }
        if (baseline.empty()) baseline.assign(after.begin(), after.end());
        else expect(std::equal(after.begin(), after.end(), baseline.begin(), baseline.end()), "offer projection equal on 1/2/4/8 workers");
    }
    {
        // #10260: a paused galaxy publishes every tick. A publication that shows nothing new says so, for the session's own
        // snapshot and for the seat's view of it; a change under the pause (here a purchase) names itself once.
        eawr::platform::ThreadWorkerAdapter pool(1);
        auto game = take(galactic::GalacticSession::create(config));
        submit(game, {{0, {1}, 1}, galactic::PauseGalaxy{}});
        (void)take(game.step(pool));
        auto shown = game.snapshot();
        auto seen = game.view_snapshot({1});
        const auto idle = [&](const std::string& label) {
            for (int i = 0; i < 3; ++i) {
                (void)take(game.step(pool));
                const auto own = game.snapshot()->display_change_since(*shown);
                const auto view = game.view_snapshot({1})->display_change_since(*seen);
                expect(own.empty() && view.empty(), label + ": " + std::string(own) + " / " + std::string(view));
            }
        };
        idle("an idle paused galaxy shows nothing new");
        submit(game, buy(game.completed_tick(), 2, 1, 1000, galactic::ProductionDomain::ground));
        (void)take(game.step(pool));
        expect(!game.snapshot()->display_change_since(*shown).empty()
            && !game.view_snapshot({1})->display_change_since(*seen).empty(), "a purchase under the pause shows");
        shown = game.snapshot();
        seen = game.view_snapshot({1});
        idle("and nothing new follows it");
        submit(game, {{game.completed_tick(), {1}, 3}, galactic::ResumeGalaxy{}});
        (void)take(game.step(pool));
        expect(game.snapshot()->display_change_since(*shown) == "clock", "the resume shows");
    }
    {
        // #9774: a publication carries the inputs of the offer rows, not the rows. Nothing is evaluated until a reader asks;
        // one planet's rows cost one producer, and the cache answers the same question twice.
        auto lazy_game = take(galactic::GalacticSession::create(config));
        const auto lazy = lazy_game.snapshot();
        // Hash verification (EAWR_VERIFY_GALACTIC_HASH=1) assembles the whole column once per publication to compare it with a
        // live recomputation but caches no producer, so everything below is counted from the work at this point.
        const auto base = lazy->production_offer_work();
        expect(lazy->production_offer_count() == 4 && lazy->production_offer_work().producers_evaluated == base.producers_evaluated,
            "the row count costs no evaluation");
        const auto first = lazy->production_offers_for(1);
        expect(first.size() == 2 && lazy->production_offer_work().producers_evaluated == base.producers_evaluated + 1
            && lazy->production_offer_work().rows_evaluated == base.rows_evaluated + 2, "one planet's rows evaluate one producer");
        expect(lazy->production_offers_for(2).empty() && lazy->production_offers_for(99).empty(),
            "a planet that is not an admitted producer has no rows");
        const auto again = lazy->production_offers_for(1);
        expect(again.rows.data() == first.rows.data() && lazy->production_offer_work().producers_evaluated == base.producers_evaluated + 1
            && lazy->production_offer_work().producers_reused == base.producers_reused + 1, "a producer's rows are cached");
        std::vector<galactic::ObservedProductionOffer> joined;
        for (const galactic::PlanetId planet : {1U, 4U}) {
            const auto rows = lazy->production_offers_for(planet);
            joined.insert(joined.end(), rows.begin(), rows.end());
        }
        const auto column = lazy->production_offers();
        expect(std::ranges::equal(column, joined) && column.data() == lazy->production_offers().data(),
            "the explicit column is the producers' rows in producer order, assembled once");
        expect(lazy->production_offer_work().producers_evaluated == base.producers_evaluated + 2,
            "the column reuses the producers already cached");
    }
    {
        // A story lock must reach the menu even when the purchase query sees insufficient credits first.
        auto input = config;
        input.player_economy->players[0].credits = f(100);
        input.production->technology_types = {{1000, 2, false, false, {1}}, {1001, 2, false, false, {1}}};
        input.production->planets[0].offers[0].seconds = f(60);
        eawr::sim::InlineExecutor executor;
        auto game = take(galactic::GalacticSession::create(input));
        submit(game, buy(0, 1));
        (void)take(game.step(executor));
        (void)take(game.apply_production_lock({1, 0, 1000, false}));
        const auto rows = game.snapshot()->production_offers();
        const auto found = std::ranges::find_if(rows, [](const auto& row) { return row.planet == 1 && row.type == 1000; });
        expect(found != rows.end() && found->already_in_production && !found->current
            && found->admission == galactic::ProductionAdmission::credits
            && found->capability == galactic::ProductionAdmission::locked,
            "queued type exposes the story lock separately from the purchase credits denial");
    }
    {
        // WST-40 DISABLE_BUILDABLE: the type stays listed (greyed), a new order is refused, the queued entry runs on, and
        // enabling it again restores the order. The disabled list is in the state and in a re-encoded session's setup.
        auto input = config;
        input.production->planets[0].offers[0].seconds = f(60);
        eawr::sim::InlineExecutor executor;
        auto game = take(galactic::GalacticSession::create(input));
        submit(game, buy(0, 1));
        (void)take(game.step(executor));
        const auto plain = game.state_sha256();
        expect(take(game.set_production_disabled(1, 1000, true)) && !take(game.set_production_disabled(1, 1000, true)),
            "a type is disabled once");
        const auto rows = game.snapshot()->production_offers();
        const auto found = std::ranges::find_if(rows, [](const auto& row) { return row.planet == 1 && row.type == 1000; });
        expect(found != rows.end() && found->current && found->capability == galactic::ProductionAdmission::allowed
            && found->admission == galactic::ProductionAdmission::disabled, "a disabled type is listed and cannot be ordered");
        expect(game.state_sha256() != plain, "the disabled list joins the session digest");
        submit(game, buy(1, 2));
        const auto refused = take(game.step(executor));
        expect(refused.snapshot->events().back().value == static_cast<std::uint64_t>(galactic::ProductionAdmission::disabled),
            "a new order of a disabled type is rejected");
        expect(refused.snapshot->production()->planets[0].queues[0].size() == 1, "the queued entry stays");
        expect(take(game.set_production_disabled(1, 1000, false)), "enabling takes it off");
        submit(game, buy(2, 3));
        (void)take(game.step(executor));
        expect(game.snapshot()->production()->planets[0].queues[0].size() == 2, "the enabled type can be ordered again");
    }
    {
        auto multiplayer = config;
        multiplayer.seats.push_back({{2}, 2, galactic::SeatKind::human, 1, true, 2});
        multiplayer.observer->human_observers = {1, 2}; multiplayer.observer->solo_reference_human = 0;
        multiplayer.production->players[1].human = true;
        multiplayer.production->players[1].pay_as_you_go = false;
        multiplayer.production->players[1].uses_population_cap = true;
        multiplayer.observer->players[1].ai = false;
        multiplayer.planets[1].owner = 2;
        auto& foreign = multiplayer.production->planets[1];
        foreign.target_owner = foreign.starbase_owner = foreign.ground_occupier = 2;
        auto& facts = multiplayer.observer->planets[1];
        facts.allegiance = facts.target_owner = facts.current_owner = facts.current_controller = 2;
        auto game = take(galactic::GalacticSession::create(multiplayer));
        const auto canonical = game.snapshot()->sha256();
        const auto host = game.view_snapshot({1}); const auto guest = game.view_snapshot({2});
        expect(!host->production_offers().empty() && !guest->production_offers().empty(),
            "both human contexts receive their own production menus");
        for (const auto& row : host->production_offers()) expect(row.player == 1 && row.planet != 2,
            "host menu excludes the guest's secret producer");
        for (const auto& row : guest->production_offers()) expect(row.player == 2 && row.planet == 2,
            "guest menu contains only its admitted producer");
        expect(game.view_snapshot({1})->production_offers().data() == host->production_offers().data()
            && game.view_snapshot({2})->production_offers().data() == guest->production_offers().data()
            && game.snapshot()->sha256() == canonical,
            "alternating menu queries reuse player caches without changing canonical state");
    }
    {
        auto active = config;
        active.rules.fiscal_cycle_frames = 1000;
        active.planets[1].owner = 2;
        auto& foreign = active.production->planets[1];
        foreign.target_owner = foreign.starbase_owner = foreign.ground_occupier = 2;
        for (auto& planet : active.production->planets) {
            planet.offers.front().seconds = f(2);
            // Large immutable content makes the encoded-byte budget observable without timing.
            for (galactic::TypeId id = 2000; id < 2064; ++id) {
                auto type = planet.offers.back(); type.type = id;
                planet.offers.push_back(std::move(type));
            }
        }
        active.production->technology_types = {{1000, 2, false, false, {1, 2}}, {2064, 5, true, true, {2}}};
        active.production->fleet_blockers.emplace(); // Preserve present-empty separately from absence.
        active.production->planets.front().offers.back().required_structures = {{1000, 1001}, {1001}};
        active.production->planets.front().offers.back().required_orbiting_units = {1000};
        std::vector<std::string> hashes;
        for (auto workers : eawr::platform::determinism_worker_counts()) {
            eawr::platform::ThreadWorkerAdapter pool(workers);
            auto game = take(galactic::GalacticSession::create(active));
            game.set_hash_verification(true);
            game.set_native_production_handler([](const auto& notice) {
                return eawr::core::Result<galactic::GalacticSession::NativeProductionPayment>::success(
                    {true, notice.player, notice.amount});
            });
            const auto admitted = take(game.admit_native_production({2, 2, 1000, f(100)}, pool));
            expect(admitted.admission == galactic::ProductionAdmission::allowed, "foreign AI production starts");
            submit(game, buy(0, 1));
            auto previous = take(game.step(pool));
            const auto canonical_size = game.canonical_state_bytes().size();
            for (std::size_t tick = 0; tick < 6; ++tick) {
                ProductionCopyProbe copy_probe(pool);
                const auto result = take(game.step(copy_probe));
                expect(copy_probe.copies == std::vector<std::size_t>{eawr::sim::tick_partition_count},
                    "one dirty production publication stages exactly one fixed partition set");
                expect(result.snapshot->production()->technology_types == active.production->technology_types
                    && result.snapshot->production()->fleet_blockers.has_value()
                    && result.snapshot->production()->fleet_blockers->empty(),
                    "partitioned copy retains nested technology affiliations and present-empty blockers");
                expect(result.snapshot->production()->planets.front().offers
                    == previous.snapshot->production()->planets.front().offers,
                    "changed queue snapshots retain every nested immutable offer prerequisite");
                expect(result.work.production_entries == 2, "both local and AI queues make progress");
                expect(result.work.production_hash_bytes > 0 && result.work.production_hash_bytes < canonical_size / 4,
                    "dirty production hashes mutable state and fixed-size digests, excluding immutable offer bytes");
                expect(result.work.production_offer_rebuilds == 0,
                    "active countdowns and AI payments reuse local offer rows");
                expect(result.snapshot->production_offers().data() == previous.snapshot->production_offers().data(),
                    "active ticks retain the immutable offer publication");
                expect(result.snapshot->player_economy()->players[1].credits < previous.snapshot->player_economy()->players[1].credits,
                    "AI bills really change its account on each observed tick");
                expect(result.snapshot->production()->planets.front().queues[0].front().last_remaining
                    < previous.snapshot->production()->planets.front().queues[0].front().last_remaining,
                    "human countdown really changes despite reused offer rows");
                if (workers == 1) hashes.push_back(result.state_hash.get());
                else expect(result.state_hash.get() == hashes[tick], "active production hashes agree across worker counts");
                previous = result;
            }
            // A membership change still invalidates the rows immediately.
            submit(game, cancel(game.completed_tick(), 2, 0));
            const auto cancelled = take(game.step(pool));
            expect(cancelled.work.production_offer_rebuilds == 1
                && !cancelled.snapshot->production_offers().front().already_in_production,
                "cancellation invalidates membership and refund admission inputs");
        }
        auto changed = active;
        changed.production->planets.front().offers.back().authored_price = f(123);
        auto original = take(galactic::GalacticSession::create(active));
        auto different = take(galactic::GalacticSession::create(changed));
        expect(original.state_sha256() != different.state_sha256(), "immutable offer content remains part of state identity");
        eawr::sim::InlineExecutor serial;
        // Direct restore accepts fresh owners. Prime the target's immutable digest through the hash API first.
        expect(original.cached_state_hash().get() != different.cached_state_hash().get(),
            "fresh owners cache different immutable offer digests");
        (void)take(original.step(serial));
        const auto saved = take(original.save_checkpoint_state());
        // Offers are authored once at setup and never rewritten, so an owner built from other offer content refuses the
        // checkpoint instead of adopting its offers (#6601).
        const auto refused = different.load_checkpoint_state(saved);
        expect(!refused && refused.error().message.find("production offers differ from setup") != std::string::npos,
            "a checkpoint whose offer content differs from the owner's setup is refused");
        auto fresh = take(galactic::GalacticSession::create(active));
        // Prime the target's cached digest first: the load must replace it with the restored owner's state.
        const auto primed = fresh.cached_state_hash().get();
        const auto restored = fresh.load_checkpoint_state(saved);
        if (!restored) throw std::runtime_error(restored.error().message);
        expect(primed != original.state_sha256() && fresh.cached_state_hash().get() == original.state_sha256(),
            "in-place checkpoint load replaces the cached state digest with the restored owner's content");
    }
    {
        // WGUI-170: renamed/synthetic ground, space and station offers retain
        // their identity and price while fiscal income changes admission.
        auto poor = config;
        poor.player_economy->players[0].credits = f(50);
        poor.fleet_control->types.push_back({1002, false, true, false});
        for (auto& planet : poor.production->planets) {
            auto type = planet.offers.front();
            type.type = 1002; type.domain = galactic::ProductionDomain::space;
            planet.offers.push_back(type);
            type.type = 1003; type.kind = galactic::ProductionKind::starbase;
            type.population = {}; type.base_level = 2;
            planet.offers.push_back(type);
            type.type = 1004; type.kind = galactic::ProductionKind::structure;
            planet.offers.push_back(type);
        }
        std::vector<galactic::ObservedProductionOffer> reference;
        std::vector<std::string> hashes;
        for (auto workers : eawr::platform::determinism_worker_counts()) {
            eawr::platform::ThreadWorkerAdapter pool(workers);
            auto game = take(galactic::GalacticSession::create(poor));
            game.set_hash_verification(true); // #9774: the lazily evaluated rows equal a live recomputation at every credit change
            const auto initial = game.snapshot();
            expect(initial->production_offers().size() == 10, "both observed producers retain all five poor offers");
            for (const auto& row : initial->production_offers())
                expect(row.current && row.admission == galactic::ProductionAdmission::credits
                    && row.price == f(100), "poor offer stays listed, disabled, with its cost");
            submit(game, buy(0, 1));
            auto previous_credits = initial->player_economy()->players.front().credits;
            std::uint64_t rebuild_ticks{};
            for (std::uint64_t tick = 0; tick < 7; ++tick) {
                const auto result = take(game.step(pool));
                // The offer rows are rebuilt exactly when a state section they read changed: an idle tick reuses them.
                const auto credits = result.snapshot->player_economy()->players.front().credits;
                if (credits == previous_credits)
                    expect(result.work.production_offer_rebuilds == 0 || tick == 0, "unchanged inputs reuse the published offer rows");
                else expect(result.work.production_offer_rebuilds == 1, "a credit change rebuilds the offer rows once");
                rebuild_ticks += result.work.production_offer_rebuilds;
                previous_credits = credits;
                if (workers == 1) hashes.push_back(result.state_hash.get());
                else expect(result.state_hash.get() == hashes[static_cast<std::size_t>(tick)], "income and refusals equal on 1/2/4/8");
                const bool funded = result.snapshot->player_economy()->players.front().credits >= f(100);
                for (const auto& row : result.snapshot->production_offers())
                    expect(row.current && row.price == f(100)
                        && row.admission == (funded ? galactic::ProductionAdmission::allowed : galactic::ProductionAdmission::credits),
                        "credits arriving re-enable the same list entries at the fiscal boundary");
            }
            expect(rebuild_ticks < 7, "idle ticks of the poor scenario reuse the offer rows");
            expect(game.snapshot()->production()->planets.front().queues[0].empty(), "poor direct purchase neither queues nor debits");
            expect(game.snapshot()->player_economy()->players.front().credits == f(130), "only income changed the poor account");
            const auto rows = game.snapshot()->production_offers();
            if (reference.empty()) reference.assign(rows.begin(), rows.end());
            else expect(std::ranges::equal(rows, reference), "list facts equal on 1/2/4/8");
            expect(initial->production_offers().front().admission == galactic::ProductionAdmission::credits, "retained poor publication stays immutable");
        }
        const auto hidden = [&](auto mutate, galactic::TypeId type = 1000) {
            auto blocked = poor; mutate(blocked);
            auto game = take(galactic::GalacticSession::create(blocked));
            const auto rows = game.snapshot()->production_offers();
            const auto found = std::ranges::find_if(rows, [type](const auto& row) { return row.planet == 1 && row.type == type; });
            expect(found != rows.end(), "secondary blocker has an observed offer");
            if (found == rows.end()) return;
            const auto& row = *found;
            expect(row.admission == galactic::ProductionAdmission::credits && !row.current,
                "credits never conceal a secondary list blocker");
        };
        hidden([](auto& s) { s.player_economy->players[0].current_tech = 1; });
        hidden([](auto& s) { s.production->players[0].locked = {1000}; });
        hidden([](auto& s) { s.production->planets[0].offers[0].required_structures = {{1001}}; });
        hidden([](auto& s) { s.production->planets[0].offers[0].current_limit = 0; });
        hidden([](auto& s) { s.production->planets[0].offers[0].lifetime_limit = 0; });
        hidden([](auto& s) { s.production->planets[0].offers[0].kind = galactic::ProductionKind::structure;
            s.production->planets[0].ground_slots = 0; });
        hidden([](auto& s) { s.production->planets[0].offers[1].planet_limit = 0; }, 1001);
        hidden([](auto& s) { s.production->planets[0].offers[3].base_level = 3; }, 1003);
        hidden([](auto& s) { s.production->planets[0].maximum_space_level = 1; }, 1003);
        hidden([](auto& s) { s.production->planets[0].target_owner = 2; });
        hidden([](auto& s) { s.production->planets[0].starbase_owner = 2; }, 1002);
        hidden([](auto& s) { s.production->planets[0].offers[0].required_ground_level = 1; });
        hidden([](auto& s) { s.production->planets[0].offers[2].required_space_level = 2; }, 1002);
        auto bounded = config;
        bounded.fleets.front().id = std::numeric_limits<eawr::sim::EntityId>::max() - 3;
        auto bounded_game = take(galactic::GalacticSession::create(bounded));
        expect(bounded_game.snapshot()->production_offers().size() == 4, "ID-bound scenario retains observed choices");
        for (const auto& row : bounded_game.snapshot()->production_offers())
            expect(row.current && row.admission == galactic::ProductionAdmission::resource_limit,
                "project ID bound disables a capable listed offer");
        auto full = config;
        full.production->maximum_human_queue = 1;
        full.player_economy->players[0].credits = f(150);
        auto game = take(galactic::GalacticSession::create(full));
        eawr::sim::InlineExecutor serial;
        submit(game, buy(0, 1, 1, 1001)); (void)take(game.step(serial));
        expect(game.snapshot()->production_offers().front().current, "full queue plus low funds keeps otherwise capable type listed");
        auto station_slot = poor;
        station_slot.player_economy->players[0].credits = f(150);
        auto other_station = station_slot.production->planets[0].offers[3];
        other_station.type = 1005;
        station_slot.production->planets[0].offers.push_back(other_station);
        auto stations = take(galactic::GalacticSession::create(station_slot));
        submit(stations, buy(0, 1, 1, 1003, galactic::ProductionDomain::space));
        (void)take(stations.step(serial));
        const auto station_rows = stations.snapshot()->production_offers();
        const auto other = std::ranges::find_if(station_rows, [](const auto& row) { return row.type == 1005; });
        expect(other != station_rows.end() && !other->current && !other->already_in_production
            && other->admission == galactic::ProductionAdmission::credits,
            "an occupied starbase queue slot hides the other station type despite low funds");
    }
    {
        // GHUD-S57: admission reports credits before population; the population fit is published on its own.
        auto poor = config;
        poor.player_economy->players[0].credits = f(50);
        const auto rows = [](const galactic::GalacticSetup& built) {
            auto game = take(galactic::GalacticSession::create(built));
            const auto snapshot = game.snapshot(); const auto view = snapshot->production_offers();
            return std::vector<galactic::ObservedProductionOffer>(view.begin(), view.end());
        };
        auto offers = rows(poor);
        expect(offers.size() == 4 && std::ranges::all_of(offers, [](const auto& row) {
            return row.current && row.admission == galactic::ProductionAdmission::credits && row.population_fits; }),
            "credits short, population room: the credits reason and a population fit");
        poor.production->players[0].population_used = f(50); // at the cap: type 1000 needs 1, type 1001 needs none
        offers = rows(poor);
        expect(offers.size() == 4 && std::ranges::all_of(offers, [](const auto& row) {
            return row.current && row.admission == galactic::ProductionAdmission::credits && row.population_fits == (row.type == 1001); }),
            "credits and population short: admission still says credits, the population fit says no");
        // A mod's non-1.0 uncorrupted factor is already inside the offer price; the base stays the authored cost.
        auto raised = config;
        for (auto& planet : raised.production->planets) planet.offers[0].price = f(120);
        offers = rows(raised);
        expect(std::ranges::any_of(offers, [](const auto& row) { return row.type == 1000; })
            && std::ranges::all_of(offers, [](const auto& row) {
                return row.type != 1000 || (row.price == f(120) && row.base_price == f(100)); }),
            "scaled price published against the unscaled authored cost");
    }
    config.observer.reset();
    expect(take(galactic::GalacticSession::create(config)).snapshot()->production_offers().empty(), "missing observer never invents offer knowledge");

    galactic::IncomeSetup income;
    galactic::EconomicType source; source.type = 900;
    source.reductions = {{1000, 1, take(Fixed::from_decimal("0.5")), true, false}};
    income.types = {source}; income.sources = {{1, 900, 1, 1, true, true}};
    for (const auto& planet : config.planets) income.planets.push_back({planet.id, false, false, false});
    income.offers = {{1, 1000, f(101), f(10)}};
    const auto adjusted = take(galactic::prepared_production_offer(config.production->planets[0].offers[0],
        &income, config.planets, 1, 1));
    expect(adjusted.price == f(51) && adjusted.seconds == f(10), "income query rounds once after location reduction");
    expect(!galactic::prepared_production_offer(config.production->planets[0].offers[1], &income,
        config.planets, 1, 1), "missing income basis cannot publish guessed price");
}

// WGEP-40/WGEP-66, GQP-11: a completed orbit unit is its own fleet at slot 0 and
// is not merged into the planet's existing slot-0 fleet. The observer projection
// must still show it: one slot card whose count covers both fleets.
void orbit_completion_shares_slot_card() {
    auto config = setup();
    config.production->planets[0].offers[0].domain = galactic::ProductionDomain::space;
    galactic::ObserverSetup observer;
    observer.human_observers = {1}; observer.solo_reference_human = 1; observer.reveal_delay_seconds = f(1);
    observer.players = {{1, false, false, 0, 1, {}}};
    observer.types = {{1000, false, false, false}};
    for (const auto& planet : config.planets) {
        galactic::ObserverPlanet facts;
        facts.planet = planet.id; facts.allegiance = facts.target_owner = 1;
        facts.current_owner = facts.current_controller = 1;
        observer.planets.push_back(facts);
        observer.records.push_back({1, planet.id, true, 0, 0, 0, {}});
    }
    config.observer = observer;
    const std::vector<galactic::FleetDisplayType> traits{{1000, false, false, false, false, {}, 0}};
    const std::vector<galactic::FleetDisplayVisibility> sight{{1, true}};
    std::optional<galactic::FleetIntelligence> baseline;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter pool(workers);
        auto game = take(galactic::GalacticSession::create(config));
        const auto before = galactic::observed_fleets(*game.snapshot(), 1, traits, 8, sight);
        expect(before.cards.size() == 1 && before.cards[0].count == 1 && before.cards[0].orbit_slot == 0,
            "starting fleet publishes a slot-0 card");
        submit(game, buy(0, 1, 1, 1000, galactic::ProductionDomain::space));
        for (int i = 0; i < 4; ++i) (void)take(game.step(pool));
        const auto fleets = game.snapshot()->fleets();
        expect(fleets.size() == 2 && fleets[0].orbit == 1 && fleets[1].orbit == 1
            && fleets[0].orbit_slot == 0 && fleets[1].orbit_slot == 0 && fleets[0].members.size() == 1
            && fleets[1].members.size() == 1, "completed unit is a new slot-0 fleet beside the existing one");
        const auto after = galactic::observed_fleets(*game.snapshot(), 1, traits, 8, sight);
        expect(after.cards.size() == 1 && after.cards[0].fleet == fleets[0].id && after.cards[0].count == 2
            && after.cards[0].groups.size() == 1 && after.cards[0].groups[0].count == 2,
            "purchased ship is counted on the slot-0 card instead of hidden");
        if (!baseline) baseline = after;
        else expect(*baseline == after, "slot card equal on 1/2/4/8 workers");
    }
}

void technology_price_production() {
    auto config = setup();
    galactic::EconomyCorruptionState corruption;
    galactic::CorruptionEconomyPlayer player; player.player = 1; player.faction = 1; player.playable = true;
    player.price = {f(1), take(Fixed::from_decimal("0.9"))};
    player.time = {f(1), take(Fixed::from_decimal("0.95"))};
    player.technology_price_modifiers = {{900, take(Fixed::from_decimal("-0.5")), 2}};
    player.tech_purchase_multiplier = take(Fixed::from_decimal("0.5"));
    corruption.players = {player};
    for (const auto& planet : config.planets) corruption.planets.push_back({planet.id, {}, false, false, galactic::corruption_fixture::one, {}, {}, {}});
    auto research = config.production->planets[0].offers[0];
    research.price = f(101); research.seconds = f(10);
    research.kind = galactic::ProductionKind::technology; research.target_tech = 3; research.population = {};
    galactic::IncomeSetup basis; basis.offers = {{1, research.type, f(101), f(10)}};
    const auto prepare = [&](galactic::ProductionOffer original, const galactic::IncomeSetup* income) {
        return take(galactic::prepared_production_offer(original, income, config.planets, 1, 1, &corruption));
    };
    expect(prepare(research, &basis).price == f(51) && prepare(research, &basis).seconds == f(10),
        "research-only price factor precedes rounding and leaves duration intact");
    auto ordinary = research; ordinary.kind = galactic::ProductionKind::unit; ordinary.target_tech = 0;
    expect(prepare(ordinary, &basis).price == f(101), "ordinary production ignores technology-price factor");
    corruption.planets[0].corruption = galactic::corruption_fixture::Type::racketeering;
    // The authored decimal factor is represented in Q24 before multiplication;
    // duration retains that exact result instead of rounding back to decimal.
    const auto reduced_seconds = Fixed::from_raw(10 * player.time[1].raw());
    expect(prepare(research, &basis).price == f(45) && prepare(research, nullptr).price == f(45)
        && prepare(research, &basis).seconds == reduced_seconds,
        "corruption and technology factors combine before a single rounding step");
    corruption.players[0].tech_purchase_multiplier = take(Fixed::from_decimal("0.0001"));
    expect(prepare(research, &basis).price == f(1), "sourced fallback keeps production positive subcredit minimum");
    corruption = {}; corruption.players = {player};
    for (const auto& planet : config.planets) corruption.planets.push_back({planet.id, {}, false, false, galactic::corruption_fixture::one, {}, {}, {}});
    config.economy_corruption = corruption;
    for (auto& planet : config.production->planets) {
        auto& offer = planet.offers[0]; offer = research; offer.price = f(100); offer.seconds = f(100);
    }
    eawr::sim::InlineExecutor executor;
    auto game = take(galactic::GalacticSession::create(config));
    submit(game, buy(0, 1)); (void)take(game.step(executor));
    expect(game.snapshot()->production()->planets[0].queues[0].front().price == f(50)
        && game.snapshot()->player_economy()->players[0].credits == f(200), "research purchase records the shared factor once");
    (void)take(game.step(executor));
    expect(game.economy_corruption()->players[0].tech_purchase_multiplier == f(1)
        && game.snapshot()->production()->planets[0].queues[0].front().price == f(50), "expiry leaves stored queue price intact");
    submit(game, cancel(2, 2, 0)); (void)take(game.step(executor));
    expect(game.snapshot()->player_economy()->players[0].credits == f(250), "cancel refunds stored discounted price after expiry");
}

void cancel_identity() {
    auto old = cancel(0, 1, 1);
    const auto legacy = galactic::encode_payload(old.payload);
    expect(legacy.size() == 22, "old production cancel retains its exact encoding");
    const auto decoded = galactic::decode_payload(galactic::CommandLayer::galactic,
        galactic::galactic_opcodes::production, legacy);
    expect(decoded && *decoded == old.payload, "old cancel has no implicit identity guard");
    auto guarded = old;
    std::get<galactic::ProductionCommand>(guarded.payload).target_build_id = 1234;
    const auto bytes = galactic::encode_payload(guarded.payload);
    expect(bytes.size() == 31 && std::equal(legacy.begin(), legacy.end(), bytes.begin()), "versioned identity appends without changing base bytes");
    expect(galactic::decode_payload(galactic::CommandLayer::galactic,
        galactic::galactic_opcodes::production, bytes) == std::optional(guarded.payload), "guarded cancel payload round trip");
    const auto malformed = [&](std::vector<std::uint8_t> input) {
        expect(!galactic::decode_payload(galactic::CommandLayer::galactic,
            galactic::galactic_opcodes::production, input), "malformed cancel identity rejected");
    };
    auto input = bytes; input[22] = 2; malformed(input);
    input = bytes; std::fill(input.begin() + 23, input.end(), std::uint8_t{0}); malformed(input);
    input = bytes; input.pop_back(); malformed(input);
    input = bytes; input.push_back(0); malformed(input);
    input = bytes; input[16] = 0; malformed(input);

    std::string expected_hash;
    for (auto workers : eawr::platform::determinism_worker_counts()) {
    eawr::platform::ThreadWorkerAdapter serial(workers);
    auto config = setup();
    config.player_economy->players[0].credits = f(400);
    auto game = take(galactic::GalacticSession::create(config));
    submit(game, buy(0, 1)); submit(game, buy(0, 2)); (void)take(game.step(serial));
    const auto target = game.snapshot()->production()->planets[0].queues[0][1].build_id;
    for (int i = 0; i < 3; ++i) (void)take(game.step(serial));
    expect(game.snapshot()->production()->planets[0].queues[0].front().build_id == target, "completed head shifts the displayed target");
    submit(game, buy(4, 3));
    auto stale = cancel(4, 4, 1);
    std::get<galactic::ProductionCommand>(stale.payload).target_build_id = target;
    submit(game, stale); (void)take(game.step(serial));
    const auto& queue = game.snapshot()->production()->planets[0].queues[0];
    expect(queue.size() == 2 && queue[1].build_id != target, "stale same-type indexed cancel cannot remove the replacement");
    expect(game.snapshot()->events().back().value == static_cast<std::uint64_t>(galactic::ProductionAdmission::stale_entry), "stale identity has typed rejection detail");
    submit(game, cancel(5, 5, 1)); (void)take(game.step(serial));
    expect(game.snapshot()->production()->planets[0].queues[0].size() == 1, "unguarded old cancel preserves its indexed behavior");
    auto correct = cancel(6, 6, 0);
    std::get<galactic::ProductionCommand>(correct.payload).target_build_id = target;
    submit(game, correct); (void)take(game.step(serial));
    expect(game.snapshot()->production()->planets[0].queues[0].empty(), "matching guarded cancel removes its actual target");
    const auto hash = game.snapshot()->sha256();
    if (expected_hash.empty()) expected_hash = hash;
    else expect(hash == expected_hash, "guarded and legacy cancel sequence equal on 1/2/4/8 workers");
    }

}

void timing_and_cancel() {
    eawr::sim::InlineExecutor serial; auto game = take(galactic::GalacticSession::create(setup()));
    submit(game, buy(0, 1)); submit(game, buy(0, 2)); (void)take(game.step(serial));
    const auto build = game.snapshot()->production()->planets[0].queues[0][1].build_id;
    submit(game, cancel(1, 3, 0, 1001)); (void)take(game.step(serial));
    expect(game.snapshot()->production()->planets[0].queues[0].size() == 2, "wrong indexed type does not mutate");
    submit(game, cancel(2, 4, 0)); (void)take(game.step(serial));
    expect(game.snapshot()->player_economy()->players[0].credits == f(150), "front cancel refunds stored prepaid price");
    expect(game.snapshot()->production()->planets[0].queues[0].front().build_id == build, "successor retains build identity");
    for (int i = 0; i < 3; ++i) (void)take(game.step(serial));
    expect(game.snapshot()->production()->planets[0].objects.size() == 1, "promoted front receives its full duration");
    expect(game.snapshot()->production()->planets[0].objects[0].paid_cost == f(100), "surface result records paid cost");
}

void inactive_work_budget() {
    eawr::sim::InlineExecutor serial; auto game = take(galactic::GalacticSession::create(setup()));
    (void)take(game.step(serial));
    const auto previous = game.snapshot();
    ProductionCopyProbe probe(serial);
    const auto idle = take(game.step(probe));
    expect(probe.copies.empty() && &*idle.snapshot->production() == &*previous->production(),
        "idle production publishes the same immutable storage without copying rows");
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter pool(workers);
        ProductionCopyProbe failing(pool, true);
        auto expected = take(galactic::GalacticSession::create(setup()));
        auto fallback = take(galactic::GalacticSession::create(setup()));
        submit(expected, buy(0, 1)); submit(fallback, buy(0, 1));
        for (unsigned tick = 0; tick < 3; ++tick) {
            const auto ordinary = take(expected.step(pool));
            const auto recovered = take(fallback.step(failing));
            expect(ordinary.snapshot->production() == recovered.snapshot->production()
                && ordinary.state_hash.get() == recovered.state_hash.get(),
                "partial failed staging falls back to the complete serial production copy on 1/2/4/8");
        }
        expect(!failing.copies.empty(), "failure coverage reaches a dirty snapshot copy");
    }
    expect(idle.work.production_producers == 0 && idle.work.production_entries == 0, "idle queues run no production phase");
    expect(idle.work.sections_reused >= 8, "idle production reuses its state digest");
}

// #5982: a Remake-sized galaxy. The chain's effective XML has about 1150 priced objects (stock about 215) and every priced
// object is an offer on every planet; its largest campaign has 145 planets. One human front is the only producer.
galactic::GalacticSetup scale_setup(const std::uint32_t planets, const std::uint32_t offers, const bool pay_as_you_go) {
    galactic::SyntheticGalaxyOptions options; options.players = 1; options.planets = planets;
    options.fleets_per_player = 1; options.members_per_fleet = 1; options.debug_commands = true;
    auto config = galactic::synthetic_galaxy(options);
    config.rules.maximum_fleet_movement_distance = f(10000); config.rules.fiscal_cycle_frames = 100000;
    config.fleet_control = galactic::FleetControlSetup{{}, {{1000, false, true, false}}, {}};
    config.player_economy = galactic::PlayerEconomySetup{{{1, f(1000000), f(10000000), 2, 5}}};
    config.fiscal = galactic::FiscalSetup{f(2500), {{1, true, f(1)}}, {}};
    config.production = galactic::ProductionSetup{5, {{1, true, pay_as_you_go, true, f(1000000), f(0), {}, {}, {}, {}}}, {}};
    galactic::ObserverSetup observer;
    observer.human_observers = {1}; observer.solo_reference_human = 1; observer.reveal_delay_seconds = f(1);
    observer.players = {{1, false, false, 0, 1, {}}};
    observer.types = {{1000, false, false, false}};
    for (const auto& planet : config.planets) {
        config.fiscal->planets.push_back({planet.id, f(10)});
        galactic::PlanetProduction production;
        production.planet = planet.id; production.target_owner = 1; production.starbase_owner = 1;
        production.ground_occupier = 1; production.space_level = 1; production.maximum_space_level = 5;
        production.ground_slots = 3; production.space_slots = 3; production.maximum_ground_forces = 10;
        production.enabled = true; production.surface_accessible = true;
        for (std::uint32_t index = 0; index < offers; ++index) {
            galactic::ProductionOffer offer; offer.type = 1000 + index; offer.price = offer.authored_price = f(100);
            offer.seconds = f(index == 0 ? 60 : 10); offer.tech = 2; offer.population = f(1);
            offer.affiliated = true; offer.direct_build_allowed = true;
            if (index % 3 == 1) { offer.kind = galactic::ProductionKind::structure; offer.population = f(0); }
            if (index % 3 == 2) offer.domain = galactic::ProductionDomain::space;
            if (index % 4 == 3) offer.required_structures = {{1001, 1004}, {1007}};
            if (index % 5 == 4) offer.required_orbiting_units = {1000, 1002};
            production.offers.push_back(std::move(offer));
        }
        config.production->planets.push_back(std::move(production));
        galactic::ObserverPlanet facts;
        facts.planet = planet.id; facts.allegiance = facts.target_owner = 1;
        facts.current_owner = facts.current_controller = 1;
        observer.planets.push_back(facts);
        observer.records.push_back({1, planet.id, true, 0, 0, 0, {}});
    }
    config.fleet_control->types.clear();
    for (std::uint32_t index = 0; index < offers; ++index)
        if (index % 3 != 1) config.fleet_control->types.push_back({1000 + index, false, true, false});
    config.observer = observer;
    return config;
}

// #8524: the conflict-tail publication of a step reads only the sim-facing sections; the presented projections (income
// forecast, offer rows) come from the publication at the end of the step, which equals what a step without a tail shows.
void tail_publication_is_lean() {
    eawr::sim::InlineExecutor serial;
    auto plain = take(galactic::GalacticSession::create(scale_setup(6, 5, false)));
    auto tailed = take(galactic::GalacticSession::create(scale_setup(6, 5, false)));
    plain.set_hash_verification(true); tailed.set_hash_verification(true);
    bool tail_ran{}, tail_forecast{true};
    std::span<const galactic::ObservedProductionOffer> tail_offers;
    tailed.set_conflict_tail_handler([&](galactic::GalacticSession& session) {
        tail_ran = true;
        tail_forecast = session.snapshot()->economy_forecast() != nullptr;
        tail_offers = session.snapshot()->production_offers();
        return eawr::core::Result<void>::success();
    }, false);
    // Tick 0 executes a purchase: its credit change is an offer input, so the end publication has to rebuild the rows.
    submit(plain, buy(0, 1)); submit(tailed, buy(0, 1));
    for (unsigned tick = 0; tick < 3; ++tick) {
        tail_ran = false;
        const auto before = tailed.snapshot()->production_offers();
        const auto expected = take(plain.step(serial));
        const auto actual = take(tailed.step(serial));
        expect(tail_ran, "the conflict tail runs in every step");
        expect(expected.snapshot->economy_forecast() != nullptr, "the fixture presents an income forecast");
        expect(!tail_forecast, "the tail publication builds no income forecast");
        expect(tail_offers.data() == before.data(), "the tail publication keeps the previous offer rows");
        if (tick == 0)
            expect(actual.snapshot->production_offers().data() != before.data(),
                "the purchase changes an offer input, so the end publication rebuilt the rows the tail kept");
        expect(actual.snapshot->economy_forecast() != nullptr
            && *actual.snapshot->economy_forecast() == *expected.snapshot->economy_forecast(),
            "the end publication presents the same forecast as a step without a tail");
        expect(std::equal(actual.snapshot->production_offers().begin(), actual.snapshot->production_offers().end(),
            expected.snapshot->production_offers().begin(), expected.snapshot->production_offers().end()),
            "the end publication presents the same offer rows as a step without a tail");
    }
}

// #8524: inside a tick scope every publication is lean; the scope's end publishes one full snapshot that equals the one an
// unscoped step publishes. The lean snapshot never reaches the state hash or the canonical bytes, and its economy input
// (the income rows the AI reads) is the full one's.
void tick_scope_publishes_one_full_snapshot() {
    namespace gp = eawr::gc_profile;
    eawr::sim::InlineExecutor serial;
    auto plain = take(galactic::GalacticSession::create(scale_setup(6, 5, false)));
    auto scoped = take(galactic::GalacticSession::create(scale_setup(6, 5, false)));
    plain.set_hash_verification(true); scoped.set_hash_verification(true);
    scoped.set_conflict_tail_handler([](galactic::GalacticSession&) { return eawr::core::Result<void>::success(); }, false);
    plain.set_conflict_tail_handler([](galactic::GalacticSession&) { return eawr::core::Result<void>::success(); }, false);
    submit(plain, buy(0, 1)); submit(scoped, buy(0, 1));
    for (unsigned tick = 0; tick < 3; ++tick) {
        const auto before = scoped.snapshot()->production_offers();
        const auto expected = take(plain.step(serial));
        scoped.begin_tick_scope();
        const auto actual = take(scoped.step(serial));
        expect(actual.snapshot->economy_forecast() == nullptr, "a snapshot published inside the scope presents no forecast");
        expect(actual.snapshot->production_offers().data() == before.data(), "and keeps the previous offer rows");
        expect(actual.snapshot->economy_input_generation()->income == expected.snapshot->economy_input_generation()->income,
            "its economy input carries the same income rows as the full one");
        expect(actual.state_sha256 == expected.state_sha256 && scoped.canonical_state_bytes() == plain.canonical_state_bytes(),
            "the state hash and the canonical bytes are the same inside the scope");
        const auto profiling = gp::enabled.exchange(true);
        const auto index = static_cast<std::size_t>(gp::Phase::make_snapshot);
        const auto calls_before = gp::snapshot()[index].calls;
        scoped.end_tick_scope(&serial);
        const auto calls = gp::snapshot()[index].calls - calls_before;
        gp::enabled.store(profiling);
        expect(calls == 1, "the scope's end builds exactly one snapshot");
        const auto full = scoped.snapshot();
        expect(full->economy_forecast() != nullptr && *full->economy_forecast() == *expected.snapshot->economy_forecast(),
            "the scope's end presents the forecast of an unscoped step");
        expect(std::equal(full->production_offers().begin(), full->production_offers().end(),
            expected.snapshot->production_offers().begin(), expected.snapshot->production_offers().end()),
            "and its offer rows");
        if (tick == 0) expect(full->production_offers().data() != before.data(), "the purchase's offer change was rebuilt at the end");
        scoped.end_tick_scope(&serial); // a second end with no open scope changes nothing
        expect(scoped.snapshot() == full, "an end without a scope publishes nothing");
    }
}

// #8524: the victory tail and the frame timer of one tick republish twice; inside one snapshot batch the pair costs one build.
void frame_finish_shares_one_build() {
    namespace gp = eawr::gc_profile;
    eawr::sim::InlineExecutor serial;
    const auto builds = [&](const bool batched) {
        auto game = take(galactic::GalacticSession::create(scale_setup(6, 5, false)));
        (void)take(game.step(serial));
        const auto profiling = gp::enabled.exchange(true);
        const auto index = static_cast<std::size_t>(gp::Phase::make_snapshot);
        const auto before = gp::snapshot()[index].calls;
        if (batched) game.begin_snapshot_batch();
        game.finish_victory_frame();
        game.finish_conflict_frame_timer();
        const auto settled = batched ? game.snapshot() : std::shared_ptr<const galactic::GalacticSnapshot>{};
        if (batched) game.end_snapshot_batch();
        const auto calls = gp::snapshot()[index].calls - before;
        gp::enabled.store(profiling);
        (void)settled;
        return std::pair{calls, game.state_sha256()};
    };
    const auto separate = builds(false), batched = builds(true);
    expect(separate.first == 2, "without a batch the victory tail and the frame timer each build a snapshot");
    expect(batched.first == 1, "inside a batch the pair builds one snapshot");
    expect(batched.second == separate.second, "the batched pair leaves the same state hash");
}

struct ScaleRun {
    std::uint64_t rebuilds{}, copies{}, hash_bytes{}, producers{}, credit_changes{}, offer_changes{}, unshared_offers{};
    std::vector<std::string> hashes;
    double wall_ms{}, compare_ms{};
    eawr::gc_profile::Snapshot phases{};
};

ScaleRun scale_run(const galactic::GalacticSetup& config, const bool order, const std::size_t workers, const unsigned ticks) {
    namespace gp = eawr::gc_profile;
    eawr::platform::ThreadWorkerAdapter pool(workers);
    ProductionCopyProbe probe(pool);
    auto game = take(galactic::GalacticSession::create(config));
    if (order) submit(game, buy(0, 1));
    (void)take(game.step(probe)); // the order executes; not measured
    probe.copies.clear();
    ScaleRun run;
    auto credits = game.snapshot()->player_economy()->players.front().credits;
    gp::enabled.store(true);
    const auto before = gp::snapshot();
    const auto begin = std::chrono::steady_clock::now();
    auto previous = game.snapshot();
    for (unsigned tick = 0; tick < ticks; ++tick) {
        const auto result = take(game.step(probe));
        {
            // What the async AI bind does per publication: compare each planet's rows with the previous publication's.
            const auto compare_begin = std::chrono::steady_clock::now();
            const auto& before_rows = previous->production()->planets;
            const auto& after_rows = result.snapshot->production()->planets;
            for (std::size_t index = 0; index < after_rows.size(); ++index)
                if (before_rows[index].offers != after_rows[index].offers) ++run.offer_changes;
                else if (!before_rows[index].offers.shares_storage_with(after_rows[index].offers)) ++run.unshared_offers;
            run.compare_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - compare_begin).count();
            previous = result.snapshot;
        }
        run.rebuilds += result.work.production_offer_rebuilds;
        run.hash_bytes += result.work.production_hash_bytes;
        run.hashes.push_back(result.state_hash.get());
        run.producers += result.work.production_producers;
        const auto now = result.snapshot->player_economy()->players.front().credits;
        if (now != credits) ++run.credit_changes;
        credits = now;
    }
    run.wall_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count() - run.compare_ms;
    gp::enabled.store(false);
    run.phases = gp::difference(before, gp::snapshot());
    run.copies = probe.copies.size();
    if (order) expect(!game.snapshot()->production()->planets.front().queues[0].empty(), "the human front is still building");
    return run;
}

void payg_scale() {
    namespace gp = eawr::gc_profile;
    constexpr std::uint32_t planets = 145, offers = 1150;
    constexpr unsigned ticks = 40;
    const std::array<gp::Phase, 12> shown{gp::Phase::tick_game_step, gp::Phase::tick_production, gp::Phase::tick_population,
        gp::Phase::tick_state_hash, gp::Phase::make_snapshot, gp::Phase::snap_menus, gp::Phase::snap_economy_input,
        gp::Phase::snap_forecast, gp::Phase::snap_offers, gp::Phase::snap_construct, gp::Phase::snap_observer, gp::Phase::snap_sorted};
    std::vector<std::string> reference;
    for (const std::size_t workers : {std::size_t{1}, std::size_t{8}}) {
        for (const auto& [label, payg, order] : {std::tuple{"idle (no order)", true, false},
                std::tuple{"order, pay at purchase", false, true}, std::tuple{"order, pay as you go", true, true}}) {
            const auto run = scale_run(scale_setup(planets, offers, payg), order, workers, ticks);
            std::cout << "payg_scale workers=" << workers << " [" << label << "] ticks=" << ticks
                << " wall_ms/tick=" << run.wall_ms / ticks << " offer_rebuilds=" << run.rebuilds
                << " production_copies=" << run.copies << " credit_changes=" << run.credit_changes
                << " active_producers/tick=" << run.producers / ticks << " hash_bytes/tick=" << run.hash_bytes / ticks
                << " ai_offer_compare_ms/tick=" << run.compare_ms / ticks << " offer_rows_changed=" << run.offer_changes;
            for (const auto phase : shown)
                std::cout << ' ' << gp::names[static_cast<std::size_t>(phase)] << "_ms/tick="
                    << static_cast<double>(run.phases[static_cast<std::size_t>(phase)].inclusive_ns) / 1e6 / ticks;
            std::cout << '\n';
            // A bill moves the balance every tick; neither the offer rows, nor the shared offer tables, nor the order of
            // events may depend on it (#5982).
            expect(run.rebuilds == 0, "an active front at any pay mode leaves the offer rows alone");
            expect(run.offer_changes == 0 && run.unshared_offers == 0, "consecutive publications share every offer table");
            expect(!order || run.credit_changes == (payg ? ticks : 0), "only a pay-as-you-go front bills each tick");
            if (order && payg) {
                if (reference.empty()) reference = run.hashes;
                else expect(run.hashes == reference, "state hashes equal on 1 and 8 workers");
            }
        }
    }
}

// #5982: the offer rows are keyed on the balance only where admission reads it (pay at purchase). A pay-as-you-go human
// is billed every tick, so its rows must survive that, and must still agree with a fresh evaluation at every balance
// (hash verification recomputes every reused row set and throws on a stale one).
void payg_offer_rows() {
    for (const bool payg : {true, false}) {
        for (const auto workers : eawr::platform::determinism_worker_counts()) {
            eawr::platform::ThreadWorkerAdapter pool(workers);
            auto config = scale_setup(4, 9, payg);
            // 10 s at 30 ticks/s; a pay-as-you-go account of 5 credits cannot pay for more than a few ticks.
            for (auto& planet : config.production->planets) planet.offers[0].seconds = f(10);
            config.player_economy->players[0].credits = payg ? f(5) : f(130);
            auto game = take(galactic::GalacticSession::create(config));
            game.set_hash_verification(true);
            submit(game, buy(0, 1));
            std::uint64_t rebuilds_after_order{}, credit_changes{};
            auto previous = game.snapshot()->player_economy()->players.front().credits;
            bool stalled{};
            for (unsigned tick = 0; tick < 60; ++tick) {
                const auto result = take(game.step(pool));
                const auto credits = result.snapshot->player_economy()->players.front().credits;
                if (tick > 0) {
                    rebuilds_after_order += result.work.production_offer_rebuilds;
                    if (credits != previous) ++credit_changes;
                }
                stalled = stalled || (payg && credits < f(1));
                previous = credits;
                const auto rows = result.snapshot->production_offers();
                expect(!rows.empty(), "the human keeps its offer rows");
                for (const auto& row : rows) {
                    if (row.planet != 1 || row.type != 1000) continue;
                    expect(row.already_in_production, "the queued type is flagged on every publication");
                    // Pay as you go admits at any balance; pay at purchase listed 100 against what is left.
                    const bool affordable = payg || credits >= f(100);
                    expect((row.admission == galactic::ProductionAdmission::allowed) == affordable
                        && row.price == f(100), "a row agrees with the balance at every tick");
                }
            }
            if (payg) {
                expect(credit_changes >= 3 && stalled, "the pay-as-you-go account was billed and ran dry mid-build");
                expect(rebuilds_after_order == 0, "a pay-as-you-go bill does not rebuild the offer rows");
            } else {
                expect(credit_changes == 0, "pay at purchase debits once");
                expect(rebuilds_after_order == 0, "queue progress alone does not rebuild the offer rows");
            }
            // Cancelling refunds the stored price: the balance moves and the rows follow it.
            submit(game, cancel(game.completed_tick(), 2, 0));
            const auto cancelled = take(game.step(pool));
            expect(cancelled.work.production_offer_rebuilds == 1 && !cancelled.snapshot->production_offers().front().already_in_production,
                "cancel rebuilds the rows once");
            if (!payg)
                for (const auto& row : cancelled.snapshot->production_offers())
                    if (row.type == 1000) expect(row.admission == galactic::ProductionAdmission::allowed,
                        "the refund re-enables the pay-at-purchase row");
        }
    }
}

void refund_recipient() {
#ifdef NDEBUG
    // WGEP-64 release semantics for the debug-invalid builder/recipient mismatch.
    // The debug ownership command reaches this case without mutating queue bytes.
    auto config = setup(); config.rules.fiscal_cycle_frames = 1000;
    config.players.push_back({2, 1, 0});
    config.seats.push_back({{2}, 2, galactic::SeatKind::human, 1, true, 2});
    config.player_economy->players.push_back({2, f(25), f(10000), 2, 5});
    config.fiscal->players.push_back({2, true, f(1)});
    config.production->players.push_back({2, true, false, true, f(50), f(0), {}, {}, {}, {}});
    eawr::sim::InlineExecutor serial; auto game = take(galactic::GalacticSession::create(config));
    submit(game, buy(0, 1)); (void)take(game.step(serial));
    submit(game, owner(1, {1}, 2, 1, 2));
    auto order = cancel(1, 1, 0); order.key.seat = {2}; submit(game, order);
    (void)take(game.step(serial));
    expect(game.snapshot()->production()->planets[0].queues[0].empty(), "builder mismatch does not reject release cancellation");
    expect(game.snapshot()->player_economy()->players[0].credits == f(150), "refund does not credit the recorded builder");
    expect(game.snapshot()->player_economy()->players[1].credits == f(125), "refund credits the supplied recipient");
#endif // The mismatched builder intentionally violates the WGEP-64 debug assertion.
}

// WGA-159: a plan that ends while its admitted build still waits behind the front entry cancels it by identity.
void finish_task_behind_front() {
    eawr::sim::InlineExecutor serial; auto config = setup(); config.player_economy->players[0].credits = f(2000);
    config.production->players[0].pay_as_you_go = true;
    auto game = take(galactic::GalacticSession::create(config));
    submit(game, buy(0, 1)); submit(game, buy(0, 2)); submit(game, buy(0, 3)); (void)take(game.step(serial));
    const auto before = game.snapshot()->production()->planets[0].queues[0];
    expect(before.size() == 3, "three pay-as-you-go entries queue on the planet");
    const auto credits = game.snapshot()->player_economy()->players[0].credits;
    expect(static_cast<bool>(game.finish_native_production_task(before[1].build_id, false, f(1))),
        "finished task behind the front entry cancels instead of failing the session");
    const auto after = game.snapshot()->production()->planets[0].queues[0];
    expect(after.size() == 2 && after[0] == before[0] && after[1] == before[2],
        "only the finished entry leaves; the front keeps its countdown and the tail keeps its place");
    expect(game.snapshot()->player_economy()->players[0].credits == credits, "an unstarted entry has nothing paid to refund");
    expect(static_cast<bool>(game.finish_native_production_task(before[0].build_id, false, f(1))), "finished front entry still cancels");
    const auto last = game.snapshot()->production()->planets[0].queues[0];
    expect(last.size() == 1 && last[0].build_id == before[2].build_id && last[0].start_frame == game.snapshot()->clock().galactic_frame,
        "front cancellation starts its successor");
}

void queue_policies() {
    eawr::sim::InlineExecutor serial; auto config = setup(); config.player_economy->players[0].credits = f(2000);
    auto game = take(galactic::GalacticSession::create(config));
    for (std::uint64_t i = 1; i <= 6; ++i) submit(game, buy(0, i));
    const auto filled = take(game.step(serial));
    expect(game.snapshot()->production()->planets[0].queues[0].size() == 5, "human queue cap counts all entries");
    expect(filled.snapshot->events().back().value == static_cast<std::uint64_t>(galactic::ProductionAdmission::queue_full), "sixth buy reports queue full");
    // WGEP-174: a cap of 0 (a negative authored cap is stored as 0) refuses every human buy, credits untouched; 62 is the
    // largest accepted cap and 63 and above are refused at setup (the original's saves break at 63 entries).
    {
        auto zero = config; zero.production->maximum_human_queue = 0;
        auto zero_game = take(galactic::GalacticSession::create(zero));
        const auto credits = zero_game.snapshot()->player_economy()->players[0].credits;
        submit(zero_game, buy(0, 1)); submit(zero_game, buy(0, 2, 1, 1001));
        const auto refused = take(zero_game.step(serial));
        expect(zero_game.snapshot()->production()->planets[0].queues[0].empty() && zero_game.snapshot()->production()->planets[0].queues[1].empty(),
            "a cap of 0 leaves both human queues empty");
        expect(refused.snapshot->events().back().value == static_cast<std::uint64_t>(galactic::ProductionAdmission::queue_full),
            "a cap of 0 reports queue full on the human buy");
        expect(zero_game.snapshot()->player_economy()->players[0].credits == credits, "a refused buy at cap 0 takes no credits");
        auto top = config; top.production->maximum_human_queue = 62;
        expect(static_cast<bool>(galactic::GalacticSession::create(top)), "a cap of 62 is accepted");
        auto over = config; over.production->maximum_human_queue = 63;
        expect(!galactic::GalacticSession::create(over), "a cap of 63 is refused at setup");
    }
    submit(game, cancel(1, 7, 4)); (void)take(game.step(serial));
    expect(game.snapshot()->production()->planets[0].queues[0].front().start_frame == 0, "tail cancellation does not restart the front");
    const auto balance = game.snapshot()->player_economy()->players[0].credits;
    submit(game, cancel(2, 8, 0, 0, galactic::ProductionAction::stop)); (void)take(game.step(serial));
    expect(game.snapshot()->production()->planets[0].queues[0].empty() && game.snapshot()->player_economy()->players[0].credits == balance, "bulk stop clears without direct refund");
    auto typed = take(galactic::GalacticSession::create(config));
    submit(typed, buy(0, 1)); submit(typed, buy(0, 2, 1, 1001)); submit(typed, buy(0, 3)); (void)take(typed.step(serial));
    const auto first = typed.snapshot()->production()->planets[0].queues[0].front().build_id;
    submit(typed, cancel(1, 4, 0, 1000, galactic::ProductionAction::cancel_type)); (void)take(typed.step(serial));
    expect(typed.snapshot()->production()->planets[0].queues[0].size() == 2 && typed.snapshot()->production()->planets[0].queues[0].front().build_id == first, "type cancel removes last matching entry");
    config.production->planets[0].offers[1].required_orbiting_units = {1000};
    auto lost = take(galactic::GalacticSession::create(config)); submit(lost, buy(0, 1, 1, 1001)); submit(lost, buy(0, 2, 1, 1001));
    (void)take(lost.step(serial)); const auto old_balance = lost.snapshot()->player_economy()->players[0].credits;
    submit(lost, orbit(1, {1}, 3, config.fleets[0].id, 2)); const auto removed = take(lost.step(serial));
    expect(lost.snapshot()->production()->planets[0].queues[0].empty() && lost.snapshot()->player_economy()->players[0].credits == old_balance, "lost prerequisites cancel without direct refund");
    std::vector<std::uint64_t> cancelled;
    for (const auto& event : removed.snapshot->events()) if (event.kind == galactic::GalacticEventKind::production_cancelled) cancelled.push_back(event.sequence);
    expect(cancelled.size() == 2 && cancelled[0] > cancelled[1], "prerequisite sweep cancels backwards");
    config = setup(); config.production->players[0].pay_as_you_go = true; config.player_economy->players[0].credits = f(0);
    auto suspended = take(galactic::GalacticSession::create(config)); submit(suspended, buy(0, 1));
    for (int i = 0; i < 3; ++i) (void)take(suspended.step(serial));
    expect(suspended.snapshot()->production()->planets[0].queues[0].front().last_remaining == config.production->planets[0].offers[0].seconds, "shortage resets timer to last paid service frontier");
}

void base_and_tech_completion() {
    eawr::sim::InlineExecutor serial; auto config = setup();
    auto& planet = config.production->planets[0]; planet.space_level = 0;
    auto station = planet.offers[0]; station.domain = galactic::ProductionDomain::space;
    station.kind = galactic::ProductionKind::starbase; station.base_level = 1; station.population = f(0);
    planet.offers[0] = station; planet.offers[1].domain = galactic::ProductionDomain::space;
    planet.objects.push_back({10000, 1001, 1, f(100), galactic::ProductionDomain::space, galactic::ProductionKind::structure});
    config.production->players[0].counts = {{1001, 1, 1}};
    auto base = take(galactic::GalacticSession::create(config));
    submit(base, buy(0, 1, 1, 1000, galactic::ProductionDomain::space));
    for (int i = 0; i < 4; ++i) (void)take(base.step(serial));
    const auto& completed = base.snapshot()->production()->planets[0];
    expect(completed.space_level == 1 && completed.starbase_type == 1000 && completed.starbase_owner == 1, "station completion records authored level/type/owner");
    expect(completed.objects.empty(), "level-one station clears orbital facilities");
    const auto& counts = base.snapshot()->production()->players[0].counts;
    expect(counts[0].owned == 1 && counts[0].historical == 1 && counts[1].owned == 0 && counts[1].historical == 1, "station creation and facility removal update owned counts without deleting history");
    config = setup(); auto& tech = config.production->planets[0].offers[0];
    tech.kind = galactic::ProductionKind::technology; tech.target_tech = 4; tech.population = f(0);
    auto& unlocked = config.production->planets[0].offers[1]; unlocked.tech = 3;
    unlocked.initially_locked = true; unlocked.slicer_unlockable = true;
    config.production->technology_types = {{1001, 3, true, true, {1}}, {2000, 0, true, true, {1}}};
    auto research = take(galactic::GalacticSession::create(config)); submit(research, buy(0, 1));
    for (int i = 0; i < 4; ++i) (void)take(research.step(serial));
    expect(research.snapshot()->player_economy()->players[0].current_tech == 4, "technology sets authored target rather than adding one");
    expect(research.snapshot()->production()->players[0].unlocked == std::vector<galactic::TypeId>{1001, 2000}, "WGEP-147 completion includes registered types absent from all offers");
}

// WST-33: a starbase on one planet and a ground structure on another complete in the same tick; the story hears the build
// (and, for the station, its level) in (planet, build, kind) order, the same on every worker count.
void construct_story_notices() {
    using Notice = galactic::GalacticSession::ConstructStoryNotice;
    struct Row {
        std::uint64_t tick{};
        Notice::Kind kind{};
        galactic::PlanetId planet{};
        galactic::TypeId type{};
        galactic::PlayerId owner{};
        bool space{};
        std::int64_t level{};
        bool operator==(const Row&) const = default;
    };
    std::vector<Row> reference;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        eawr::platform::ThreadWorkerAdapter pool(workers);
        auto config = setup();
        auto& first = config.production->planets[0]; first.space_level = 0;
        auto station = first.offers[0]; station.domain = galactic::ProductionDomain::space;
        station.kind = galactic::ProductionKind::starbase; station.base_level = 1; station.population = f(0);
        first.offers[0] = station;
        auto game = take(galactic::GalacticSession::create(config));
        std::vector<Row> rows; std::uint64_t now{};
        game.set_construct_story_handler([&](const Notice& n) {
            rows.push_back({now, n.kind, n.planet, n.type, n.owner, n.space, n.level});
            return eawr::core::Result<void>::success();
        });
        submit(game, buy(0, 1, 1, 1000, galactic::ProductionDomain::space));
        submit(game, buy(0, 2, 2, 1001, galactic::ProductionDomain::ground));
        for (std::uint64_t i = 0; i < 8; ++i) { now = i; (void)take(game.step(pool)); }
        expect(rows.size() == 3 && rows[0].kind == Notice::Kind::built && rows[1].kind == Notice::Kind::base_level
            && rows[2].kind == Notice::Kind::built && rows[0].planet == 1 && rows[1].planet == 1 && rows[2].planet == 2
            && rows[0].type == 1000 && rows[0].space && rows[1].level == 1 && rows[2].type == 1001 && !rows[2].space
            && rows[0].owner == 1 && rows[0].tick == rows[2].tick,
            "two builds completing in one tick reach the story in planet order: the station, its level, then the structure");
        if (workers == 1) reference = rows; else expect(rows == reference, "the construct notices are equal on 1/2/4/8 workers");
    }
    // A technology completion is not a construction.
    auto config = setup(); auto& tech = config.production->planets[0].offers[0];
    tech.kind = galactic::ProductionKind::technology; tech.target_tech = 4; tech.population = f(0);
    config.production->technology_types = {{1001, 3, true, true, {1}}, {2000, 0, true, true, {1}}};
    auto research = take(galactic::GalacticSession::create(config));
    int heard = 0;
    research.set_construct_story_handler([&](const Notice&) { ++heard; return eawr::core::Result<void>::success(); });
    submit(research, buy(0, 1));
    eawr::sim::InlineExecutor serial;
    for (int i = 0; i < 6; ++i) (void)take(research.step(serial));
    expect(research.snapshot()->player_economy()->players[0].current_tech == 4 && heard == 0, "a technology completion sends no construct notice");
}

galactic::GalacticSetup blocker_setup() {
    auto config = setup(); config.rules.fiscal_cycle_frames = 1000;
    // Both players share a human side: WGEP-24 checks different ownership, not hostility.
    config.players.push_back({2, 1, 0});
    config.seats.push_back({{2}, 2, galactic::SeatKind::human, 1, true, 2});
    config.player_economy->players.push_back({2, f(250), f(10000), 2, 5});
    config.fiscal->players.push_back({2, true, f(1)});
    config.production->players.push_back({2, true, false, true, f(50), f(0), {}, {}, {}, {}});
    auto& station = config.production->planets[0].offers[0];
    station.domain = galactic::ProductionDomain::space;
    station.kind = galactic::ProductionKind::starbase; station.base_level = 2;
    station.population = f(0); station.seconds = take(Fixed::from_decimal("0.11"));
    config.fleets[0].owner = 2; config.fleets[0].orbit = 1;
    config.production->fleet_blockers = std::vector<galactic::FleetProductionBlocker>{{config.fleets[0].id, false, false, true}};
    return config;
}

void live_starbase_blockers() {
    eawr::sim::InlineExecutor serial;
    const auto check = [&](auto mutate, bool blocked) {
        auto config = blocker_setup(); mutate(config);
        auto game = take(galactic::GalacticSession::create(config));
        submit(game, buy(0, 1, 1, 1000, galactic::ProductionDomain::space));
        const auto result = take(game.step(serial));
        const auto& planet = game.snapshot()->production()->planets[0];
        expect(planet.queues[1].empty() == blocked, "WGEP-24 declaration and live owner/orbit admission");
        expect(game.snapshot()->player_economy()->players[0].credits == f(blocked ? 250 : 150), "blocked admission has no debit");
        if (blocked) expect(result.snapshot->events().back().value == static_cast<std::uint64_t>(galactic::ProductionAdmission::slots), "blocker uses existing slot rejection");
    };
    check([](auto&) {}, true);
    check([](auto& c) { c.fleets[0].owner = 1; }, false);
    check([](auto& c) { c.fleets[0].orbit = 2; }, false);
    check([](auto& c) { c.production->fleet_blockers->front().pending_deletion = true; }, false);
    check([](auto& c) { c.production->fleet_blockers->front().skips_space_combat = true; }, false);
    check([](auto& c) { c.production->fleet_blockers->front().cancels_starbase_production = false; }, false);
    check([](auto& c) { c.production->fleet_blockers->clear(); c.production->planets[0].starbase_blocked = true; }, false);
    check([](auto& c) { c.production->fleet_blockers.reset(); c.production->planets[0].starbase_blocked = true; }, true);
    // Admission observes departure immediately, rather than retaining a planet flag.
    auto departed = blocker_setup(); auto departure_game = take(galactic::GalacticSession::create(departed));
    submit(departure_game, orbit(0, {2}, 1, departed.fleets[0].id, 2));
    (void)take(departure_game.step(serial));
    submit(departure_game, buy(1, 1, 1, 1000, galactic::ProductionDomain::space));
    (void)take(departure_game.step(serial));
    expect(departure_game.snapshot()->production()->planets[0].queues[1].size() == 1, "departed fleet releases admission blocker");
    auto travelling = blocker_setup(); travelling.movement.emplace();
    auto& movement = *travelling.movement; movement.mode_modifier = f(1);
    movement.types = {{1000, f(1), f(100), 0, true, false, false, false}};
    movement.players = {{1, f(1), f(0), false}, {2, f(1), f(0), false}};
    for (const auto& planet : travelling.planets) movement.planets.push_back({planet.id, f(1), false});
    for (const auto& player : travelling.players) for (const auto& planet : travelling.planets)
        movement.access.push_back({player.player_id, planet.id, true, false});
    auto transit_game = take(galactic::GalacticSession::create(travelling));
    submit(transit_game, {{0, {2}, 1}, galactic::MoveFleet{travelling.fleets[0].id, {1, 2}, {}}});
    (void)take(transit_game.step(serial));
    expect(transit_game.snapshot()->fleets()[0].motion.transit.has_value(), "real departure retains an in-transit fleet");
    submit(transit_game, buy(1, 1, 1, 1000, galactic::ProductionDomain::space));
    (void)take(transit_game.step(serial));
    expect(transit_game.snapshot()->production()->planets[0].queues[1].size() == 1, "in-transit fleet does not block its retained source orbit");
    // #10297: the hostile fleet's ARRIVAL tick raises movement_conflict; the conflict tail queues the battle only after
    // production ran, so the queued starbase must already see that conflict (WGEP-38: pending conflict skips the check).
    {
        auto arriving = travelling; arriving.fleets[0].orbit = 2;
        arriving.production->planets[0].offers[0].seconds = f(100000);
        for (auto& row : arriving.movement->access) if (row.player == 2 && row.planet == 1) row.potential_conflict = true;
        auto game = take(galactic::GalacticSession::create(arriving));
        submit(game, buy(0, 1, 1, 1000, galactic::ProductionDomain::space));
        (void)take(game.step(serial));
        submit(game, {{1, {2}, 1}, galactic::MoveFleet{arriving.fleets[0].id, {2, 1}, {}}});
        bool arrived = false;
        std::string trail;
        for (int i = 0; i < 3000 && !arrived; ++i) {
            const auto result = take(game.step(serial));
            const auto& events = result.snapshot->events();
            for (const auto& e : events) if (e.kind == galactic::GalacticEventKind::command_rejected) trail += " rejected:" + std::to_string(static_cast<int>(e.reason));
            if (i % 500 == 0 || (!result.snapshot->fleets().empty() && !result.snapshot->fleets()[0].motion.transit && result.snapshot->fleets()[0].orbit == 1 && trail.find(" at1") == std::string::npos)) {
                const auto& fleet = result.snapshot->fleets()[0];
                trail += " i" + std::to_string(i) + (fleet.motion.transit ? "T" : "o") + std::to_string(fleet.orbit);
                if (!fleet.motion.transit && fleet.orbit == 1) trail += " at1";
            }
            arrived = std::any_of(events.begin(), events.end(), [](const auto& e) { return e.kind == galactic::GalacticEventKind::movement_conflict; });
            if (arrived) {
                expect(std::none_of(events.begin(), events.end(), [](const auto& e) { return e.kind == galactic::GalacticEventKind::production_cancelled; }),
                    "#10297 arrival tick with a conflict does not cancel the queued starbase");
                expect(result.snapshot->production()->planets[0].queues[1].size() == 1, "#10297 queued starbase survives the arrival tick");
            }
        }
        expect(arrived, "#10297 hostile fleet arrives with a conflict:" + trail);
    }
    auto successor = blocker_setup(); successor.fleets[0].orbit = 2;
    successor.production->planets[0].offers[1].domain = galactic::ProductionDomain::space;
    auto promoted = take(galactic::GalacticSession::create(successor));
    submit(promoted, buy(0, 1, 1, 1000, galactic::ProductionDomain::space));
    submit(promoted, buy(0, 2, 1, 1001, galactic::ProductionDomain::space));
    (void)take(promoted.step(serial));
    submit(promoted, orbit(1, {2}, 1, successor.fleets[0].id, 1));
    (void)take(promoted.step(serial));
    const auto& front = promoted.snapshot()->production()->planets[0].queues[1].front();
    expect(front.type == 1001 && front.start_frame == 1 && front.last_remaining == front.full_seconds, "cancellation starts successor at full duration and returns before billing");
    auto invalid = blocker_setup(); invalid.production->fleet_blockers->push_back(invalid.production->fleet_blockers->front());
    expect(!galactic::validate_setup(invalid), "duplicate blocker identity rejected");
    invalid = blocker_setup(); invalid.production->fleet_blockers->front().fleet = 999999;
    expect(!galactic::validate_setup(invalid), "unknown blocker identity rejected");
    for (bool pending : {false, true}) {
        auto config = blocker_setup(); config.fleets[0].orbit = 2;
        auto game = take(galactic::GalacticSession::create(config));
        submit(game, buy(0, 1, 1, 1000, galactic::ProductionDomain::space));
        submit(game, buy(0, 2, 1, 1001, galactic::ProductionDomain::ground));
        (void)take(game.step(serial));
        // Arrive on the expiry frame: cancellation must precede starbase completion.
        submit(game, orbit(3, {2}, 1, config.fleets[0].id, 1));
        (void)take(game.step(serial)); (void)take(game.step(serial));
        const auto result = take(game.step(serial, pending));
        const auto& planet = result.snapshot->production()->planets[0];
        expect(planet.space_level == (pending ? 2 : 1), "WGEP-38 skips orbit cancellation only with pending conflict");
        expect(planet.queues[1].empty(), "expired front completed or cancelled once");
        expect(result.snapshot->player_economy()->players[0].credits == f(50), "automatic cancellation has no direct refund");
        expect(std::count_if(result.snapshot->events().begin(), result.snapshot->events().end(), [](const auto& e) {
            return e.kind == galactic::GalacticEventKind::production_cancelled;
        }) == (pending ? 0 : 1), "automatic cancellation notification emitted exactly once");
    }
}
// #8490 / WGEP-24: a fleet formed after setup (here a split into a fresh fleet) blocks a station purchase
// once it holds the orbit, for the human purchase and the AI's eligibility query alike, and stops
// blocking when it leaves.
void split_fleet_starbase_blockers() {
    eawr::sim::InlineExecutor serial;
    auto config = blocker_setup(); config.fleets[0].orbit = 2;
    const auto source = config.fleets[0].id; const auto member = config.fleets[0].members.at(0).id;
    auto game = take(galactic::GalacticSession::create(config));
    submit(game, {{0, {2}, 1}, galactic::TransferFleetMembers{{{source, member}}, 0, 0}});
    (void)take(game.step(serial));
    galactic::FleetId split{};
    for (const auto& fleet : game.snapshot()->fleets()) if (fleet.owner == 2) split = fleet.id;
    expect(split != 0 && split != source, "the split formed a fresh fleet");
    const auto& rows = *game.snapshot()->production()->fleet_blockers;
    const auto row = std::find_if(rows.begin(), rows.end(), [&](const auto& r) { return r.fleet == split; });
    expect(row != rows.end() && row->cancels_starbase_production && !row->pending_deletion,
        "a fresh fleet declares that it cancels starbase production");
    expect(std::is_sorted(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.fleet < b.fleet; }),
        "blocker declarations stay ordered by fleet ID");
    const auto ai_query = [&](const galactic::GalacticSnapshot& snap) {
        const auto& production = *snap.production(); const auto& producer = production.planets[0];
        return galactic::production_admission({production, producer, production.players[0], snap.player_economy()->players[0],
            snap.fleets(), producer.target_owner, nullptr, 10000, 1}, &producer.offers[0], galactic::ProductionDomain::space, true);
    };
    submit(game, orbit(1, {2}, 1, split, 1));
    (void)take(game.step(serial));
    expect(ai_query(*game.snapshot()) == galactic::ProductionAdmission::slots, "AI eligibility refuses a station under the split fleet");
    submit(game, buy(2, 1, 1, 1000, galactic::ProductionDomain::space));
    auto result = take(game.step(serial));
    expect(result.snapshot->production()->planets[0].queues[1].empty(), "human station purchase refused under the split fleet");
    expect(result.snapshot->events().back().value == static_cast<std::uint64_t>(galactic::ProductionAdmission::slots), "split fleet uses the station slot rejection");
    submit(game, orbit(3, {2}, 2, split, 2));
    (void)take(game.step(serial));
    expect(ai_query(*game.snapshot()) == galactic::ProductionAdmission::allowed, "AI eligibility allows the station after the fleet leaves");
    submit(game, buy(4, 2, 1, 1000, galactic::ProductionDomain::space));
    (void)take(game.step(serial));
    expect(game.snapshot()->production()->planets[0].queues[1].size() == 1, "human station purchase allowed after the fleet leaves");
}
} // namespace galactic_production_test
