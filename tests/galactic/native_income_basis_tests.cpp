#include "native_income_projection.hpp"
#include "eawr/sim/world.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <map>
#include <string>
#include <vector>

// PF #8542: the shadow view's incremental income projection equals the full projection byte for byte. A random but
// deterministic walk edits fleets, detached units, landed forces, production objects and actors (identities collide across
// sections on purpose, and planet-sourced and disabled declared sources are in the schema), reports the edited keys the way a
// view does, and after every round compares the incremental basis with the whole-state projection and with the legacy
// project_native_income + bonus + contribution path: sections, resolved sources and per-planet totals.
namespace gc = eawr::sim::galactic;
namespace sd = eawr::sim::galactic::session_detail;
using eawr::sim::math::Fixed;

namespace {
int failures = 0;
void check(bool ok, const std::string& what) {
    if (!ok) { std::cerr << "FAILED: " << what << '\n'; ++failures; }
}
Fixed f(std::int64_t n) { return Fixed::from_integer(n).value(); }
Fixed d(const char* n) { return Fixed::from_decimal(n).value(); }
struct Random {
    std::uint64_t state{0x9E3779B97F4A7C15ULL};
    std::uint32_t next(std::uint32_t bound) {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<std::uint32_t>((state >> 33) % bound);
    }
};
constexpr std::uint32_t planet_count = 10, id_pool = 40;

struct World {
    gc::IncomeSetup schema;
    gc::FiscalSetup fiscal;
    std::vector<gc::Planet> planets;
    std::vector<Fixed> base_credits;
    sd::NativeIncomeEdges edges;
    gc::IncomeState income;
    std::map<std::uint64_t, gc::Fleet> fleets;
    std::map<std::uint64_t, gc::DetachedUnit> detached;
    std::map<std::uint64_t, gc::CensusObject> actors;
    gc::PoliticalControlSetup control;
    gc::ProductionSetup production;
    // Views over the maps, rebuilt before each projection.
    std::vector<gc::Fleet> fleet_rows;
    std::vector<gc::DetachedUnit> detached_rows;
    std::vector<gc::CensusObject> actor_rows;
    void flatten() {
        fleet_rows.clear(); detached_rows.clear(); actor_rows.clear();
        for (const auto& [id, row] : fleets) { (void)id; fleet_rows.push_back(row); }
        for (const auto& [id, row] : detached) { (void)id; detached_rows.push_back(row); }
        for (const auto& [id, row] : actors) { (void)id; actor_rows.push_back(row); }
    }
    sd::NativeIncomeProjectionState state() const {
        return {&schema, &fiscal, base_credits, &edges, planets, fleet_rows, detached_rows, &control, &production, actor_rows, nullptr, &income};
    }
};

World make_world() {
    World world;
    gc::EconomicType a; a.type = 1; a.mining = gc::PlanetIncomeAbility{f(2), {}, d("1.5")};
    gc::EconomicType b; b.type = 2; b.mining = gc::PlanetIncomeAbility{{}, f(3), d("2")};
    gc::EconomicType c; c.type = 3; c.reductions = {{2000, 1, d("0.2"), false, true}};
    gc::EconomicType e; e.type = 4; e.mining = gc::PlanetIncomeAbility{d("0.25"), f(1), d("1")};
    world.schema.types = {a, b, c, e};
    for (std::uint32_t id = 1; id <= planet_count; ++id) {
        world.schema.planets.push_back({id, id % 3 == 0, false, false});
        world.planets.push_back({id, {}, id % 3});
        world.fiscal.planets.push_back({id, f(10 + id)});
        world.base_credits.push_back(f(10 + id));
        gc::ControlPlanet surface; surface.planet = id; world.control.planets.push_back(surface);
        gc::PlanetProduction row; row.planet = id; world.production.planets.push_back(row);
    }
    world.schema.sources = {{9000, 1, 3, 0, true, true}, {7, 2, 1, 1, false, false}, {9001, 4, 6, 0, true, true}};
    world.edges.assign(planet_count, {});
    world.income.gambling = {{3, 2, 100, f(2), false, 0}, {12, 5, 100, f(1), false, 0}, {9000, 3, 100, f(4), false, 0}};
    return world;
}
gc::Fleet random_fleet(Random& random, std::uint64_t id) {
    gc::Fleet fleet; fleet.id = id; fleet.owner = random.next(3); fleet.orbit = 1 + random.next(planet_count);
    if (random.next(4) == 0) fleet.motion.transit.emplace();
    for (auto n = random.next(4); n > 0; --n) fleet.members.push_back({1 + random.next(id_pool), 1 + random.next(6), false});
    return fleet;
}
gc::CensusObject random_actor(Random& random, std::uint64_t id) {
    gc::CensusObject actor; actor.id = id; actor.current_type = 1 + random.next(6); actor.owner = random.next(3);
    actor.original_type = 1 + actor.current_type % 6; // WGEP-175: never the type that earns
    actor.planet = random.next(planet_count + 1); actor.dead = random.next(8) == 0; actor.delete_pending = random.next(8) == 0;
    return actor;
}
void touch(std::vector<std::uint64_t>& keys, std::uint64_t key) { keys.push_back(key); }
void normalize(std::vector<std::uint64_t>& keys) {
    std::sort(keys.begin(), keys.end()); keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
}
bool sections_equal(const gc::IncomeProjectionBasis& a, const gc::IncomeProjectionBasis& b) {
    return *a.fleets == *b.fleets && *a.detached == *b.detached && *a.landed == *b.landed && *a.production == *b.production && *a.actors == *b.actors;
}
} // namespace

int main() {
    const eawr::sim::InlineExecutor executor;
    auto world = make_world();
    Random random;
    // Start from a populated galaxy.
    for (std::uint64_t id = 1; id <= 8; ++id) world.fleets[id] = random_fleet(random, id);
    for (std::uint64_t id = 1; id <= id_pool; id += 3) world.actors[id] = random_actor(random, id);
    world.flatten();
    auto previous = sd::project_native_income_basis(world.state(), nullptr, nullptr, executor);
    std::size_t income_moves = 0, source_moves = 0, shared_rounds = 0, settled_rounds = 0, order_moves = 0;
    // The modifier order a chain of views carries: each view starts from the order its predecessor published.
    std::vector<gc::IncomeModifierIdentity> chain_order;
    std::shared_ptr<const gc::IncomeOrderMemo> memo;
    constexpr int rounds = 600;
    for (int round = 0; round < rounds; ++round) {
        std::vector<std::uint64_t> fleet_keys, detached_keys, actor_keys, landed_keys, production_keys;
        // Some rounds edit nothing at all: the previous basis is returned as is.
        const auto edits = round % 7 == 3 ? 0U : 1 + random.next(5);
        for (std::uint32_t n = 0; n < edits; ++n) switch (random.next(5)) {
        case 0: {
            const auto id = 1 + random.next(10); touch(fleet_keys, id);
            if (random.next(3) == 0) world.fleets.erase(id); else world.fleets[id] = random_fleet(random, id);
            break; }
        case 1: {
            const auto id = 1 + random.next(id_pool); touch(detached_keys, id);
            if (random.next(3) == 0) world.detached.erase(id);
            else world.detached[id] = {{id, 1 + random.next(6), false}, random.next(3), 1 + random.next(planet_count)};
            break; }
        case 2: {
            const auto id = 1 + random.next(id_pool); touch(actor_keys, id);
            if (random.next(3) == 0) world.actors.erase(id); else world.actors[id] = random_actor(random, id);
            break; }
        case 3: {
            const auto planet = 1 + random.next(planet_count); touch(landed_keys, planet);
            auto& landed = world.control.planets[planet - 1].landed; landed.clear();
            for (auto m = random.next(4); m > 0; --m) landed.push_back({1 + random.next(id_pool), 1 + random.next(6), random.next(3)});
            break; }
        default: {
            const auto planet = 1 + random.next(planet_count); touch(production_keys, planet);
            auto& objects = world.production.planets[planet - 1].objects; objects.clear();
            for (auto m = random.next(4); m > 0; --m) objects.push_back({1 + random.next(id_pool), 1 + random.next(6), random.next(3), {}, {}, {}});
            break; }
        }
        // A view may name more keys than it changed; sometimes add a key that did not change.
        if (round % 5 == 1) touch(fleet_keys, 1 + random.next(10));
        if (round % 9 == 4) touch(landed_keys, 1 + random.next(planet_count));
        normalize(fleet_keys); normalize(detached_keys); normalize(actor_keys); normalize(landed_keys); normalize(production_keys);
        world.flatten();
        sd::NativeIncomeDelta delta;
        if (!fleet_keys.empty()) delta.fleets = &fleet_keys;
        if (!detached_keys.empty()) delta.detached = &detached_keys;
        if (!actor_keys.empty()) delta.actors = &actor_keys;
        if (!landed_keys.empty()) delta.landed = &landed_keys;
        if (!production_keys.empty()) delta.production = &production_keys;
        const auto incremental = sd::project_native_income_basis(world.state(), previous, &delta, executor);
        const auto whole = sd::project_native_income_basis(world.state(), nullptr, nullptr, executor);
        std::vector<gc::EconomicSource> legacy_sources;
        const auto legacy = sd::project_native_income_full(world.state(), executor, &legacy_sources);
        const std::string at = " (round " + std::to_string(round) + ")";
        check(sections_equal(*incremental, *whole), "gathered sections equal the whole gather" + at);
        check(*incremental->sources == *whole->sources, "resolved sources equal the whole projection" + at);
        check(*incremental->sources == legacy_sources, "resolved sources equal the legacy projection" + at);
        check(incremental->income.has_value() && incremental->income == whole->income, "per-planet totals equal the whole projection" + at);
        check(incremental->income == legacy, "per-planet totals equal the legacy projection" + at);
        if (!edits) { check(incremental == previous, "an unedited view keeps the previous basis" + at); ++shared_rounds; }
        { // the remembered order equals a fresh reconcile of the same start, and a settled order reconciles to itself
            const sd::IncomeSourceTables tables{world.schema.types, world.schema.planets, *incremental->sources, world.income.withdrawn};
            auto fresh = chain_order;
            const bool changed = sd::reconcile_income_order(fresh, world.income.gambling, tables, world.planets);
            auto again = fresh;
            check(!sd::reconcile_income_order(again, world.income.gambling, tables, world.planets) && again == fresh, "a reconciled order is a fixed point" + at);
            if (memo && memo->sources == incremental->sources && memo->to == chain_order) {
                check(!changed && fresh == memo->to, "a settled order needs no reconcile" + at);
                ++settled_rounds;
            } else {
                memo = std::make_shared<const gc::IncomeOrderMemo>(gc::IncomeOrderMemo{incremental->sources, fresh});
            }
            if (fresh != chain_order) ++order_moves;
            chain_order = fresh;
        }
        if (incremental->income != previous->income) ++income_moves;
        if (*incremental->sources != *previous->sources) ++source_moves;
        previous = incremental;
    }
    check(source_moves > 40 && income_moves > 20, "the walk moves the resolved sources and the totals (" + std::to_string(source_moves) + ", " + std::to_string(income_moves) + ")");
    check(shared_rounds > 40, "unedited rounds ran");
    check(settled_rounds > 100 && order_moves > 10, "the order walk settles and moves (" + std::to_string(settled_rounds) + ", " + std::to_string(order_moves) + ")");

    // WGEP-170: a planet ability change invalidates the resolved source even if its landed roster is unchanged.
    {
        auto sample = make_world(); sample.flatten();
        const auto before = sd::project_native_income_basis(sample.state(), nullptr, nullptr, executor);
        sample.control.planets[2].income_ability_terminated = true;
        const std::vector<std::uint64_t> planet{3};
        sd::NativeIncomeDelta delta; delta.landed = &planet;
        const auto retired = sd::project_native_income_basis(sample.state(), before, &delta, executor);
        const auto whole = sd::project_native_income_basis(sample.state(), nullptr, nullptr, executor);
        check(*retired->sources == *whole->sources && retired->income == whole->income && retired != before,
            "termination updates the incremental planet source");
        sample.control.planets[2].income_ability_terminated = false;
        const auto restored = sd::project_native_income_basis(sample.state(), retired, &delta, executor);
        check(*restored->sources == *before->sources && restored->income == before->income,
            "reactivation restores the incremental planet source");
        check(sd::project_native_income_basis(sample.state(), restored, &delta, executor) == restored,
            "an unchanged control row retains the income basis");
    }

    // An AI view copies the income state to publish a reordered modifier list, many times a second: the copy shares the type
    // and offer tables (copying them was most of a busy galaxy's view cost), and writing one copy leaves the other alone.
    {
        gc::IncomeState state;
        state.inputs.types = make_world().schema.types;
        state.inputs.offers = {{1, 2, f(3), f(4)}};
        auto copy = state;
        check(copy.inputs.types.shares_storage_with(state.inputs.types) && copy.inputs.offers.shares_storage_with(state.inputs.offers),
            "a copied income state shares the setup tables");
        copy.inputs.offers.front().price = f(5);
        check(!copy.inputs.offers.shares_storage_with(state.inputs.offers) && state.inputs.offers.rows().front().price == f(3),
            "writing a copy leaves the original");
    }

    // Negative control: an edit the view forgets to report leaves the incremental basis behind the whole projection.
    {
        world.actors.clear(); world.fleets.clear(); world.detached.clear();
        for (auto& planet : world.control.planets) planet.landed.clear();
        for (auto& planet : world.production.planets) planet.objects.clear();
        world.flatten();
        const auto before = sd::project_native_income_basis(world.state(), nullptr, nullptr, executor);
        gc::CensusObject miner; miner.id = 30; miner.original_type = 3; miner.current_type = 1; miner.owner = world.planets[0].owner; miner.planet = 1;
        world.actors[30] = miner; world.flatten();
        const sd::NativeIncomeDelta missed; // names nothing
        const auto stale = sd::project_native_income_basis(world.state(), before, &missed, executor);
        const auto whole = sd::project_native_income_basis(world.state(), nullptr, nullptr, executor);
        check(whole->income != before->income, "negative control: the forgotten edit changes the whole projection");
        check(stale->income != whole->income, "negative control: an unreported edit leaves the incremental totals behind");
        const std::vector<std::uint64_t> reported{30};
        sd::NativeIncomeDelta named; named.actors = &reported;
        check(sd::project_native_income_basis(world.state(), before, &named, executor)->income == whole->income, "reporting the edit restores equality");
    }
    if (failures) { std::cerr << failures << " failure(s)\n"; return 1; }
    std::cout << "native income basis: " << rounds << " rounds equal\n";
    return 0;
}
