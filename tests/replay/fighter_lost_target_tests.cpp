#include "fighter_support.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// OR-08, FO-03 (WMV-13): a squadron's attack order while its owner does not see the target. The squadron flies to the
// last seen place, stands on an idle cell's point at the end of each flight and gives the order up only when that
// point is within 40 units of the place.
namespace fighter_test_support {

namespace {

constexpr eawr::sim::EntityId team = 10;
constexpr eawr::sim::EntityId leader_craft = 11;
constexpr eawr::sim::EntityId target = 20;
constexpr eawr::sim::EntityId spotter = 30;

enum class Order { attack, none };

struct Lost {
    math::Vec3 place{};               // where the target is while the spotter sees it
    std::uint64_t leaves{};           // the tick the target is moved out of sight; 0 = out of sight from the start
    std::optional<std::uint64_t> returns{}; // the tick it is back at its place
    std::int64_t ticks{};
    std::optional<std::uint64_t> saved{};   // a checkpoint is taken here and the rest is run from both
    Order order{Order::attack};
    math::Vec3 away{at(9000, 0)};
};

struct Trace {
    std::vector<std::string> hashes;
    std::vector<tactical::SquadronState> states;
    std::vector<tactical::UnitState> container;
    std::vector<math::Vec3> leader;
    std::vector<eawr::sim::EntityId> held; // the leader's own target
};

[[nodiscard]] math::Vec3 cell_point(const std::int64_t x, const std::int64_t y) {
    const tactical::MapBox box{};
    return tactical::idle_cell_point(tactical::idle_cell_of(at(x, y), box), Fixed{}, box);
}

[[nodiscard]] double apart(const math::Vec3& a, const math::Vec3& b) {
    const double x = static_cast<double>(a.x.raw() - b.x.raw()) / static_cast<double>(one);
    const double y = static_cast<double>(a.y.raw() - b.y.raw()) / static_cast<double>(one);
    return std::sqrt(x * x + y * y);
}

[[nodiscard]] Trace run(const Lost& lost, const std::size_t workers) {
    Trace trace;
    tactical::TacticalSetup setup;
    setup.seed = seed;
    setup.players = players();
    const bool seen_first = lost.leaves != 0;
    setup.units = {unit(team, squadron_a, empire, at(0, 0)), unit(leader_craft, craft_type, empire, at(0, 0)),
        unit(12, craft_type, empire, at(-10, 10)), unit(target, frigate_type, rebel, lost.place),
        unit(spotter, carrier_type, empire, {lost.place.x, math::Fixed::from_raw(lost.place.y.raw() + 600 * one), {}})};
    setup.squadrons = {{team, {leader_craft, 12}}};
    auto table = motion();
    table.squadrons.spawners.clear();
    // Only the spotter sees, and only the target's first place; without it the target is never seen.
    const std::vector<tactical::SensorProfile> eyes{{carrier_type, units(seen_first ? 650 : 1)}};
    auto made = tactical::TacticalSession::create(setup, eyes, durability(), table, std::nullopt, combat());
    expect(static_cast<bool>(made), "OR-08: the lost-target fixture creates");
    if (!made) return trace;
    auto session = std::move(made).value();
    const eawr::platform::ThreadWorkerAdapter executor(workers);
    std::uint32_t sequence = 1;
    const auto submit = [&](const std::uint64_t tick, const tactical::PlayerId player, const eawr::sim::EntityId id,
                            const tactical::CommandPayload& payload) {
        const auto done = session.submit({{tick, player, sequence++}, {id}, payload});
        expect(static_cast<bool>(done), "OR-08: a fixture command submits" + (done ? std::string{} : ": " + done.error().message));
    };
    if (lost.order == Order::attack) submit(2, empire, team, tactical::AttackPayload{target});
    if (seen_first) submit(lost.leaves, rebel, target, tactical::ScriptTeleportPositionPayload{lost.away});
    if (lost.returns) submit(*lost.returns, rebel, target, tactical::ScriptTeleportPositionPayload{lost.place});
    std::optional<tactical::TacticalSession> restored;
    for (std::int64_t tick = 0; tick < lost.ticks; ++tick) {
        if (lost.saved && static_cast<std::uint64_t>(tick) == *lost.saved) {
            const auto saved = session.save_checkpoint_state();
            auto fresh = tactical::TacticalSession::from_replay(session.record(), eyes, durability(), table, std::nullopt, combat());
            expect(saved && fresh, "OR-08: a checkpoint saves while the target is out of sight");
            if (saved && fresh) {
                restored = std::move(fresh).value();
                expect(static_cast<bool>(restored->load_checkpoint_state(saved.value()))
                        && restored->canonical_state_bytes() == session.canonical_state_bytes(),
                    "OR-08: the checkpoint restores the squadron and the last seen place");
            }
        }
        const auto stepped = session.step(executor);
        expect(static_cast<bool>(stepped), "OR-08: the lost-target fixture steps");
        if (!stepped) return trace;
        trace.hashes.push_back(stepped.value().state_sha256);
        if (restored) {
            const auto other = restored->step(executor);
            expect(other && other.value().state_sha256 == trace.hashes.back(), "OR-08: the restored run follows the live one");
        }
        trace.states.push_back(session.squadron_state(team).value_or(tactical::SquadronState{}));
        const auto craft = session.combat_state(leader_craft);
        trace.held.push_back(craft ? craft->attack_target : eawr::sim::invalid_entity_id);
        for (const auto& state : session.units()) {
            if (state.entity_id == team) trace.container.push_back(state);
            if (state.entity_id == leader_craft) trace.leader.push_back(state.position);
        }
    }
    return trace;
}

[[nodiscard]] Trace checked(const Lost& lost, const std::string& label) {
    auto trace = run(lost, 1);
    expect(trace.hashes.size() == static_cast<std::size_t>(lost.ticks) && trace.container.size() == trace.hashes.size()
            && trace.leader.size() == trace.hashes.size(), label + ": the run is complete");
    for (const std::size_t workers : {2U, 4U, 8U})
        expect(run(lost, workers).hashes == trace.hashes, label + ": " + std::to_string(workers) + " workers hash like one");
    return trace;
}

// The ticks on which the squadron starts a flight to the place.
[[nodiscard]] std::vector<std::size_t> flights(const Trace& trace) {
    std::vector<std::size_t> starts;
    for (std::size_t tick = 1; tick < trace.states.size(); ++tick)
        if (trace.states[tick].mode == tactical::SquadronMode::move && trace.states[tick - 1].mode != tactical::SquadronMode::move)
            starts.push_back(tick);
    return starts;
}

[[nodiscard]] std::optional<std::size_t> order_end(const Trace& trace) {
    for (std::size_t tick = 5; tick < trace.container.size(); ++tick)
        if (trace.container[tick].order.kind != tactical::OrderKind::attack) return tick;
    return std::nullopt;
}

} // namespace

void test_lost_target_order_ends() {
    const auto place = cell_point(2000, 0);
    for (const std::uint64_t leaves : {std::uint64_t{40}, std::uint64_t{0}}) {
        const std::string label = leaves != 0 ? "OR-08, sight lost on the approach" : "OR-08, never seen";
        const auto trace = checked({place, leaves, {}, 1500, 60, Order::attack, at(9000, 0)}, label);
        if (trace.container.size() != 1500) return;
        const auto end = order_end(trace);
        expect(end.has_value(), label + ": the order ends on a cell point within 40 units of the place");
        if (!end) return;
        const auto& order = trace.container[*end].order;
        expect(order.kind == tactical::OrderKind::move && order.target == eawr::sim::invalid_entity_id
                && apart(order.destination, place) < 40.0, label + ": it becomes a move to where the squadron stands");
        double nearest = 1e9;
        for (std::size_t tick = 0; tick <= *end; ++tick) nearest = std::min(nearest, apart(trace.leader[tick], place));
        expect(nearest < 60.0, label + ": the squadron has flown to the last seen place, not after the target");
        for (std::size_t tick = *end; tick < trace.states.size(); ++tick) {
            const auto& state = trace.states[tick];
            expect(state.mode == tactical::SquadronMode::idle && state.target == eawr::sim::invalid_entity_id
                    && state.formation && state.formation->base_target == eawr::sim::invalid_entity_id
                    && state.formation->complete && trace.held[tick] == eawr::sim::invalid_entity_id,
                label + ": the squadron idles without a target or an order on one");
            if (failures != 0) return;
        }
    }
}

void test_lost_target_flights_repeat() {
    // Between two cell points of a row and 45 units beside it: no cell point lies within 40 units.
    const auto cell = cell_point(2000, 0);
    const math::Vec3 place{Fixed::from_raw(cell.x.raw() + 60 * one), Fixed::from_raw(cell.y.raw() + 45 * one), {}};
    const auto trace = checked({place, 40, {}, 2400, 900, Order::attack, at(9000, 0)}, "OR-08, no cell point near");
    if (trace.container.size() != 2400) return;
    expect(!order_end(trace), "OR-08: the order stands while every cell point is 40 units or more from the place");
    const auto starts = flights(trace);
    expect(starts.size() >= 8, "FO-03: the squadron flies to the place again and again, " + std::to_string(starts.size()) + " flights");
    for (std::size_t flight = 1; flight < starts.size(); ++flight) {
        const auto& before = trace.states[starts[flight] - 1];
        expect(before.idle_cell && apart(trace.container[starts[flight] - 1].position, before.anchor) == 0.0,
            "FM-26: each new flight starts after the squadron stood on its idle cell's point");
        expect(apart(trace.states[starts[flight]].anchor, place) == 0.0, "OR-08: each flight goes to the last seen place");
        // The first flight comes from far off; the others start on a cell point beside the place.
        if (flight > 1) expect(starts[flight] - starts[flight - 1] < 60, "FO-03: no long stand between two flights");
        std::size_t arrived = starts[flight - 1];
        while (trace.states[arrived].mode == tactical::SquadronMode::move) ++arrived;
        expect(trace.states[arrived].idle_cell == tactical::idle_cell_of(trace.leader[arrived], tactical::MapBox{}),
            "FD-09: each flight ends in the cell under the leader, not in the place's own");
    }
}

void test_lost_target_exactly_40() {
    // FO-03: the order ends only strictly under 40 units from the place; a cell point exactly 40 away keeps it.
    const auto cell = cell_point(2000, 0);
    for (const std::int64_t beside : {std::int64_t{40}, std::int64_t{39}}) {
        const math::Vec3 place{cell.x, Fixed::from_raw(cell.y.raw() + beside * one), {}};
        const std::string label = "OR-08, the cell point " + std::to_string(beside) + " units from the place";
        const auto trace = checked({place, 40, {}, 1500, {}, Order::attack, at(9000, 0)}, label);
        if (trace.container.size() != 1500) return;
        expect(order_end(trace).has_value() == (beside < 40), label + (beside < 40 ? ": the order ends" : ": the order holds"));
    }
}

void test_lost_target_seen_again() {
    const auto cell = cell_point(2000, 0);
    const math::Vec3 place{Fixed::from_raw(cell.x.raw() + 60 * one), Fixed::from_raw(cell.y.raw() + 45 * one), {}};
    const auto trace = checked({place, 40, 900, 1300, {}, Order::attack, at(9000, 0)}, "OR-08, seen again");
    if (trace.container.size() != 1300) return;
    expect(trace.states[895].target == eawr::sim::invalid_entity_id && trace.held[895] == eawr::sim::invalid_entity_id,
        "FT-01: the squadron holds no target while it can't be seen");
    expect(trace.states[903].target == target && trace.states[903].formation
            && trace.states[903].formation->attack_target == target, "FO-03: the squadron attacks at once when the target is seen again");
    bool fought = false;
    for (std::size_t tick = 903; tick < trace.held.size(); ++tick) fought = fought || trace.held[tick] == target;
    expect(fought && trace.container.back().order.kind == tactical::OrderKind::attack, "FT-05: its craft take the target back under the same order");
}

void test_lost_target_in_combat() {
    const auto place = cell_point(2000, 0);
    const auto trace = checked({place, 420, {}, 1600, {}, Order::attack, at(9000, 0)}, "OR-08, sight lost in combat");
    if (trace.container.size() != 1600) return;
    expect(trace.held[415] == target && !trace.states[415].approach, "OR-08: the fixture's squadron fights when the target goes");
    expect(trace.held[425] == eawr::sim::invalid_entity_id, "FT-01: the craft let go of it");
    expect(order_end(trace).has_value(), "OR-08: the order ends at the last seen place after a fight as well");
}

void test_own_target_lost_from_sight() {
    // FD-09: a target the squadron took itself is no order; the last seen place means nothing to it.
    const auto trace = checked({at(400, 0), 200, {}, 900, {}, Order::none, at(9000, 0)}, "FD-09, own target");
    if (trace.container.size() != 900) return;
    bool took = false;
    for (std::size_t tick = 0; tick < 200; ++tick) took = took || trace.states[tick].target == target;
    expect(took, "FD-09: the fixture's squadron takes the target itself");
    const auto starts = flights(trace);
    expect(std::none_of(starts.begin(), starts.end(), [&](const std::size_t tick) { return apart(trace.states[tick].anchor, at(400, 0)) < 40.0; })
            && trace.container.back().order.kind == tactical::OrderKind::none,
        "FD-09: without an attack order there is no flight to the last seen place");
}

} // namespace fighter_test_support
