// #271 squadron sensors and #274 retail fog cells (docs/behaviour/space-visibility.md V-03,
// V-11 to V-17). The fixtures stage the FoC debug-build recordings RO-1 (S-91: an X-Wing
// squadron, enemies 300/700/900 away, a member teleported 1500 units, the leader killed, then
// all but one member) and RO-3 (S-93: a Tartan cruiser at a cell centre, targets at
// 1100/1200/1300/1204/1273) and check the recorded outcomes.

#include "../support/check.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/tactical/fog_cells.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "eawr/sim/world.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace tactical = eawr::sim::tactical;
namespace math = eawr::sim::math;
using math::Fixed;

eawr::testing::Checker local_checker;
int& failures = local_checker.failures;

void expect(const bool condition, const std::string_view message) {
    if (!condition) local_checker.check(condition, message, std::cerr, "FAIL: ");
}

constexpr std::int64_t one = std::int64_t{1} << 24;
constexpr tactical::PlayerId rebel = 11;  // service phase 11: see the linger case
constexpr tactical::PlayerId empire = 12;
constexpr tactical::TypeId container_type = 10; // `Team`, REVEAL 800
constexpr tactical::TypeId craft_type = 20;     // X-Wing: no REVEAL, so no profile
constexpr tactical::TypeId enemy_type = 30;     // staged enemies with no sensor of their own
constexpr tactical::TypeId tartan_type = 40;    // REVEAL 1200
constexpr tactical::TypeId corvette_type = 50;  // REVEAL 1000 (the last of 1200, 1000)

[[nodiscard]] Fixed units(const std::int64_t value) { return Fixed::from_raw(value * one); }
[[nodiscard]] math::Vec3 at(const std::int64_t x, const std::int64_t y) { return {units(x), units(y), Fixed{}}; }

[[nodiscard]] std::vector<tactical::SensorProfile> sensors() {
    return {{container_type, units(800)}, {tartan_type, units(1200)}, {corvette_type, units(1000)}};
}

// The craft have a hull so scripted damage (HD-30) can kill them.
[[nodiscard]] tactical::DurabilityTable durability() {
    tactical::DurabilityTable table;
    table.rules = {Fixed::from_raw(one / 5), Fixed::from_raw(one * 2 / 5), Fixed::from_raw(one / 3)};
    table.profiles.push_back(tactical::DurabilityProfile{craft_type, units(90), units(4), false, {}});
    return table;
}

// The RO-1 staging on Coruscant's grid: 130 x 130 cells of 100 from (-6500, 6500).
[[nodiscard]] tactical::FogRules coruscant() {
    tactical::FogRules rules;
    rules.map_left = units(-6500);
    rules.map_top = units(6500);
    rules.cell_size = units(100);
    rules.cells_wide = 130;
    rules.cells_tall = 130;
    rules.ramp_down_step = tactical::fog_ramp_down_step(units(6)).value();
    return rules;
}

[[nodiscard]] tactical::UnitState unit(const eawr::sim::EntityId id, const tactical::TypeId type,
    const tactical::PlayerId owner, const math::Vec3& position) {
    return tactical::UnitState{id, type, owner, position, math::identity_quat(), {}};
}

// IDs of the S-91 staging.
constexpr eawr::sim::EntityId squadron = 1;  // the team container
constexpr eawr::sim::EntityId leader = 2;    // member 1
constexpr eawr::sim::EntityId teleported = 6; // member 5
constexpr eawr::sim::EntityId e300 = 7;
constexpr eawr::sim::EntityId e700 = 8;
constexpr eawr::sim::EntityId e900 = 9;
constexpr eawr::sim::EntityId eaway = 10;
constexpr eawr::sim::EntityId efar = 11;  // 600 from the teleported fighter only
constexpr eawr::sim::EntityId lone = 12;  // a fighter without a squadron
constexpr eawr::sim::EntityId enear = 13; // 100 from the lone fighter

[[nodiscard]] tactical::TacticalSetup s91() {
    tactical::TacticalSetup setup;
    setup.seed = 12345;
    setup.players = {{rebel, 0, 1, tactical::player_flag_commandable}, {empire, 1, 2, tactical::player_flag_commandable}};
    // The squadron spawned at (2500, -2500) with its members at their recorded offsets; the
    // fifth member already sits where RO-1 teleported it.
    setup.units = {
        unit(squadron, container_type, rebel, at(2500, -2500)),
        unit(leader, craft_type, rebel, at(2513, -2493)),
        unit(3, craft_type, rebel, at(2512, -2421)),
        unit(4, craft_type, rebel, at(2446, -2465)),
        unit(5, craft_type, rebel, at(2485, -2559)),
        unit(teleported, craft_type, rebel, at(1000, -2500)),
        unit(e300, enemy_type, empire, at(2800, -2500)),
        unit(e700, enemy_type, empire, at(2500, -1800)),
        unit(e900, enemy_type, empire, at(2500, -3400)),
        unit(eaway, enemy_type, empire, at(1300, -2500)),
        unit(efar, enemy_type, empire, at(400, -2500)),
        unit(lone, craft_type, rebel, at(-4000, 4000)),
        unit(enear, enemy_type, empire, at(-3900, 4000)),
    };
    setup.squadrons = {{squadron, {leader, 3, 4, 5, teleported}}};
    return setup;
}

[[nodiscard]] tactical::PlayerCommand kill(const std::uint64_t tick, const std::uint64_t sequence,
    std::vector<eawr::sim::EntityId> targets) {
    return tactical::PlayerCommand{{tick, rebel, sequence}, std::move(targets), tactical::DamagePayload{units(1000)}};
}

[[nodiscard]] bool rebel_sees(const tactical::TacticalSnapshot& snapshot, const eawr::sim::EntityId id) {
    const auto seen = snapshot.visible_entities(rebel);
    return std::binary_search(seen.begin(), seen.end(), id);
}

[[nodiscard]] const tactical::TacticalInstance* instance(const tactical::TacticalSnapshot& snapshot,
    const eawr::sim::EntityId id) {
    for (const auto& entry : snapshot.instances()) {
        if (entry.entity_id == id) return &entry;
    }
    return nullptr;
}

[[nodiscard]] math::Vec3 position(const tactical::TacticalSnapshot& snapshot, const eawr::sim::EntityId id) {
    const auto* found = instance(snapshot, id);
    if (found == nullptr) return {};
    return {found->fixed_transform.rows[0][3], found->fixed_transform.rows[1][3], found->fixed_transform.rows[2][3]};
}

// The S-91 session: the teleport is staged, the leader dies at tick 2, members 2 to 4 at
// tick 3 (retail kills them together at t240) and the last one at tick 300.
[[nodiscard]] tactical::TacticalSession s91_session(const std::optional<tactical::FogRules>& fog) {
    auto session = tactical::TacticalSession::create(s91(), sensors(), durability(), {}, fog).value();
    for (auto&& command : {kill(2, 1, {leader}), kill(3, 2, {3, 4, 5}), kill(300, 3, {teleported})}) {
        expect(static_cast<bool>(session.submit(command)), "S-91 commands submit");
    }
    return session;
}

struct Trace {
    std::vector<std::string> rows; // tick, state hash, snapshot digest
    std::vector<std::shared_ptr<const tactical::TacticalSnapshot>> snapshots;
};

[[nodiscard]] Trace run(tactical::TacticalSession session, const std::uint64_t ticks, const std::size_t workers,
    const bool scramble) {
    if (scramble) session.scramble_storage_for_testing();
    const eawr::platform::ThreadWorkerAdapter executor(workers);
    Trace trace;
    trace.rows.push_back("0," + session.state_sha256() + "," + session.snapshot()->sha256());
    trace.snapshots.push_back(session.snapshot());
    for (std::uint64_t tick = 0; tick < ticks; ++tick) {
        auto stepped = session.step(executor);
        if (!stepped) {
            expect(false, "step failed: " + stepped.error().message);
            break;
        }
        trace.rows.push_back(std::to_string(stepped.value().completed_tick) + "," + stepped.value().state_sha256 + ","
            + stepped.value().snapshot->sha256());
        trace.snapshots.push_back(stepped.value().snapshot);
    }
    return trace;
}

void test_validation() {
    auto setup = s91();
    expect(static_cast<bool>(tactical::validate_setup(setup)), "the S-91 setup is valid");
    auto missing = setup;
    missing.squadrons[0].container = 99;
    expect(!tactical::validate_setup(missing), "a container must be a setup unit");
    auto foreign = setup;
    foreign.squadrons[0].members.push_back(e300);
    expect(!tactical::validate_setup(foreign), "craft must share the container's owner");
    auto unordered = setup;
    std::swap(unordered.squadrons[0].members[0], unordered.squadrons[0].members[1]);
    expect(!tactical::validate_setup(unordered), "craft IDs must strictly increase");
    auto twice = setup;
    twice.squadrons.push_back({lone, {leader}});
    expect(!tactical::validate_setup(twice), "no craft belongs to two squadrons");
    auto self = setup;
    self.squadrons[0].members.insert(self.squadrons[0].members.begin(), squadron);
    expect(!tactical::validate_setup(self), "a container is not its own craft");
    auto empty = setup;
    empty.squadrons[0].members.clear();
    expect(!tactical::validate_setup(empty), "a squadron lists at least one craft");

    expect(tactical::fog_ramp_down_step(units(6)).value() == 21, "SpaceFOWRegrowTime 6 s ramps 21 per service");
    expect(tactical::fog_ramp_down_step(units(3)).value() == 42, "3 s ramps 42");
    expect(!tactical::fog_ramp_down_step(Fixed{}), "a regrow time must be positive");
    expect(static_cast<bool>(tactical::validate_fog_rules(coruscant())), "the Coruscant grid is valid");
    auto rules = coruscant();
    rules.cell_size = Fixed{};
    expect(!tactical::validate_fog_rules(rules), "a cell must be positive");
    rules = coruscant();
    rules.cells_wide = 0;
    expect(!tactical::validate_fog_rules(rules), "a grid needs cells");
    rules = coruscant();
    rules.ramp_down_step = 0;
    expect(!tactical::validate_fog_rules(rules), "a zero step never regrows");
    rules = coruscant();
    rules.map_left = Fixed::from_raw(std::numeric_limits<std::int64_t>::max() - 10);
    expect(!tactical::validate_fog_rules(rules), "the grid must fit in Q24");
    expect(!tactical::TacticalSession::create(setup, sensors(), durability(), {}, rules), "a session rejects bad fog rules");
}

// Replay v3 carries the squadron table; a replay without squadrons stays v2 byte for byte.
void test_replay() {
    auto session = s91_session(std::nullopt);
    const eawr::platform::ThreadWorkerAdapter executor(1);
    for (int tick = 0; tick < 5; ++tick) static_cast<void>(session.step(executor));
    const auto replay = session.record();
    const auto bytes = tactical::write_replay(replay);
    expect(bytes && tactical::peek_replay_format_version(bytes.value()) == tactical::replay_format_version_squadrons,
           "a replay with squadrons is written as v3");
    if (!bytes) return;
    const auto parsed = tactical::parse_replay(bytes.value());
    expect(parsed && parsed.value() == replay, "v3 round-trips the squadron table");
    auto plain = replay;
    plain.setup.squadrons.clear();
    const auto plain_bytes = tactical::write_replay(plain).value();
    expect(tactical::peek_replay_format_version(plain_bytes) == tactical::replay_format_version,
           "a replay without squadrons stays v2");
    auto relabelled = plain_bytes;
    relabelled[8] = static_cast<std::uint8_t>(tactical::replay_format_version_squadrons);
    expect(!tactical::parse_replay(relabelled), "v3 without squadrons is rejected: one encoding per replay");
    auto truncated = bytes.value();
    truncated.resize(truncated.size() - 1);
    expect(!tactical::parse_replay(truncated), "a truncated v3 replay is rejected");
}

// RO-1 under the exact rules v1 test (V-05 to V-07).
void test_squadron_exact() {
    const auto trace = run(s91_session(std::nullopt), 301, 1, false);
    if (trace.snapshots.size() != 302) return;
    const auto& zero = *trace.snapshots[0];
    expect(rebel_sees(zero, e300) && rebel_sees(zero, e700) && !rebel_sees(zero, e900) && !rebel_sees(zero, eaway),
           "RO-1 tick 0: the squadron sees the enemies at 300 and 700, not 900 (range 800)");
    expect(!rebel_sees(zero, enear), "RO-1: a fighter without a squadron reveals nothing");
    expect(zero.instances()[0].reveal_range == units(800) && !zero.instances()[1].reveal_range,
           "the container carries the sensor; the craft carry none");

    // After the first step the container sits at the bounding-box centre of its craft.
    const auto& first = *trace.snapshots[1];
    expect(position(first, squadron) == math::Vec3{Fixed::from_raw(1756 * one + one / 2), units(-2490), Fixed{}},
           "V-03: the container moves to the per-axis midpoint of its craft (1756.5, -2490)");
    expect(rebel_sees(first, eaway) && !rebel_sees(first, e300),
           "the single 800 circle moved to the midpoint: eaway seen, e300 now 1044 away");
    expect(!rebel_sees(first, efar), "no circle around the teleported fighter itself");

    // Leader death (tick 2): the container keeps its sensor at the survivors' centre.
    const auto& leaderless = *trace.snapshots[3];
    expect(instance(leaderless, leader) == nullptr && instance(leaderless, squadron) != nullptr
               && position(leaderless, squadron) == at(1756, -2490) && rebel_sees(leaderless, eaway),
           "V-03: the leader's death leaves the container and its reveal in place");

    // One member left (tick 3): the container moves onto it.
    const auto& last = *trace.snapshots[4];
    expect(position(last, squadron) == at(1000, -2500) && rebel_sees(last, eaway) && rebel_sees(last, efar),
           "V-03: with one member left the container sits on it");

    // The last member dies (tick 300): the container leaves with it.
    const auto& gone = *trace.snapshots[301];
    expect(instance(gone, teleported) == nullptr && instance(gone, squadron) == nullptr && !rebel_sees(gone, eaway),
           "the container leaves the session with its last craft");
}

// RO-1 and the linger under the retail fog cells (V-11 to V-17).
void test_squadron_cells() {
    const auto trace = run(s91_session(coruscant()), 400, 1, false);
    if (trace.snapshots.size() != 401) return;
    const auto& zero = *trace.snapshots[0];
    expect(rebel_sees(zero, e300) && rebel_sees(zero, e700) && !rebel_sees(zero, e900) && !rebel_sees(zero, eaway),
           "RO-1 cells, tick 0: 300 and 700 seen, 900 fogged (8-cell circle)");
    expect(!rebel_sees(zero, enear), "RO-1 cells: a lone fighter reveals nothing");
    // Tick 1: the container marks its circle at its new cell; eaway is inside it. e300's cell
    // is released and lingers while it regrows.
    expect(rebel_sees(*trace.snapshots[1], eaway) && rebel_sees(*trace.snapshots[1], e300),
           "tick 1: eaway revealed, e300 lingering");
    // V-15: Rebel's grid is serviced on ticks 11, 27, ...; the released cell reaches zero at
    // the 13th service, tick 203, so e300 is seen through completed tick 203 and fogged from
    // 204: 203 ticks after the release, as in S-91 (released t61, fogged t264).
    expect(rebel_sees(*trace.snapshots[203], e300) && !rebel_sees(*trace.snapshots[204], e300),
           "V-15: e300 fogs exactly 203 ticks after its cell was released");
    expect(rebel_sees(*trace.snapshots[203], e700) && !rebel_sees(*trace.snapshots[204], e700),
           "e700's released cell regrows on the same service");
    expect(!rebel_sees(*trace.snapshots[1], efar) && !rebel_sees(*trace.snapshots[3], efar),
           "no cells around the teleported fighter while the container sits at the midpoint");
    // The leader's death moves the centre by half a unit: no re-mark (V-12), reveal kept.
    expect(position(*trace.snapshots[3], squadron) == at(1756, -2490) && rebel_sees(*trace.snapshots[3], eaway),
           "leader death: the container and its cells stay");
    // One member left: the container moves 756 units and re-marks around it.
    expect(rebel_sees(*trace.snapshots[4], efar), "the container re-marks on the last member");
}

// RO-3 (S-93): a Tartan cruiser (1200, radius 12) held at the centre of cell (35, 40).
void test_cell_circle() {
    tactical::TacticalSetup setup;
    setup.players = {{rebel, 0, 1, tactical::player_flag_commandable}, {empire, 1, 2, tactical::player_flag_commandable}};
    const std::int64_t x = -6500 + 35 * 100 + 50;
    const std::int64_t y = 6500 - 40 * 100 - 50;
    setup.units = {
        unit(1, tartan_type, empire, at(x, y)),
        unit(2, enemy_type, rebel, at(x + 1100, y)),     // one cell inside, east
        unit(3, enemy_type, rebel, at(x, y + 1200)),     // the edge cell, north
        unit(4, enemy_type, rebel, at(x - 1300, y)),     // one cell outside, west
        unit(5, enemy_type, rebel, at(x + 900, y - 800)), // 9 east, 8 south: 1204
        unit(6, enemy_type, rebel, at(x - 900, y + 900)), // 9 west, 9 north: 1273
        unit(7, corvette_type, rebel, at(x + 3500, y - 1000)),
    };
    const auto cells = tactical::TacticalSession::create(setup, sensors(), {}, {}, coruscant()).value();
    const auto exact = tactical::TacticalSession::create(setup, sensors()).value();
    const auto sees = [](const tactical::TacticalSession& session, const eawr::sim::EntityId id) {
        const auto seen = session.snapshot()->visible_entities(empire);
        return std::binary_search(seen.begin(), seen.end(), id);
    };
    expect(sees(cells, 2) && sees(cells, 3) && !sees(cells, 4), "RO-3: 1100 seen, 1200 edge seen, 1300 fogged");
    expect(sees(cells, 5) && !sees(cells, 6), "RO-3: the circle reaches 1204 on the diagonal, not 1273");
    expect(sees(exact, 2) && sees(exact, 3) && !sees(exact, 4) && !sees(exact, 5) && !sees(exact, 6),
           "rules v1: the exact 1200 disc misses the 1204 target");
    const auto* grid = cells.fog_cells();
    expect(grid != nullptr, "a bound session exposes its fog cells");
    if (grid == nullptr) return;
    const auto count = [&](const std::size_t player) {
        const auto values = grid->values(player);
        return std::count_if(values.begin(), values.end(), [](const std::uint8_t value) { return value != 0U; });
    };
    expect(count(1) == 489, "RO-3: the Tartan's radius-12 circle is 489 cells, as recorded");
    expect(count(0) == 349, "RO-3: the corvette's radius-10 circle (range 1000, the last authored) is 349 cells");
}

// V-14: Kuat's story grid (M12), 160 x 160 cells of 100 from (-8000, 8000).
[[nodiscard]] tactical::FogRules kuat() {
    tactical::FogRules rules;
    rules.map_left = units(-8000);
    rules.map_top = units(8000);
    rules.cell_size = units(100);
    rules.cells_wide = 160;
    rules.cells_tall = 160;
    rules.ramp_down_step = tactical::fog_ramp_down_step(units(6)).value();
    return rules;
}

[[nodiscard]] math::Vec3 kuat_cell(const std::int64_t row, const std::int64_t column) {
    return at(-8000 + column * 100 + 50, 8000 - row * 100 - 50);
}

// V-13 (#830): a revealer's range counts as at least 10 units, so on a grid of 2-unit cells a
// range of 0 or 3 marks the same circle as 10 (5 cells) and 12 marks a wider one (6 cells).
void test_minimum_range() {
    const std::vector<tactical::Player> players{{rebel, 0, 1, tactical::player_flag_commandable},
        {empire, 1, 2, tactical::player_flag_commandable}};
    auto rules = kuat();
    rules.map_left = units(-100);
    rules.map_top = units(100);
    rules.cell_size = units(2);
    rules.cells_wide = rules.cells_tall = 100;
    for (const auto workers : std::vector<std::size_t>{1, 2, 4, 8}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto mark = [&](const std::int64_t range) {
            tactical::FogCells cells(rules, players);
            expect(cells.advance(0, false, std::vector<tactical::FogRevealer>{{1, empire, at(1, 1), units(range)}}, executor)
                       .has_value(), "V-13: the circle marks");
            return cells;
        };
        const auto ten = mark(10);
        expect(ten.revealed(1, at(11, 1)) && !ten.revealed(1, at(13, 1)), "V-13: 10 units reach 5 cells of 2 units");
        const auto wider = mark(12);
        expect(wider.revealed(1, at(13, 1)) && !wider.revealed(1, at(15, 1)), "V-13: 12 units reach 6 cells");
        for (const std::int64_t shorter : {0, 3, 9}) {
            const auto cells = mark(shorter);
            expect(std::ranges::equal(cells.values(1), ten.values(1)), "V-13: a shorter range marks the 10 unit circle");
        }
    }
}

// V-14: a circle over the top edge is drawn shifted down by its overhang; the bottom and the
// sides clip without a shift. Expected cells follow the debug build's row fill.
void test_top_edge_shift() {
    const std::vector<tactical::Player> players{{rebel, 0, 1, tactical::player_flag_commandable},
        {empire, 1, 2, tactical::player_flag_commandable}};
    const auto mark = [&](const std::vector<tactical::FogRevealer>& revealers, const std::size_t workers) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        tactical::FogCells cells(kuat(), players);
        expect(cells.advance(0, false, revealers, executor).has_value(), "V-14: the circles mark");
        return cells;
    };
    const auto count = [](const tactical::FogCells& cells) {
        const auto values = cells.values(1);
        return std::count_if(values.begin(), values.end(), [](const std::uint8_t value) { return value != 0U; });
    };
    const auto one = [&](const std::int64_t row, const std::int64_t column, const std::int64_t range,
                         const std::size_t workers) {
        return mark({{1, empire, kuat_cell(row, column), units(range)}}, workers);
    };
    std::vector<std::uint8_t> reference;
    for (const auto workers : std::vector<std::size_t>{1, 2, 4, 8}) {
        const auto o0 = one(12, 80, 1200, workers);
        expect(count(o0) == 489 && o0.revealed(1, kuat_cell(0, 80)) && !o0.revealed(1, kuat_cell(25, 80)),
            "V-14: a circle whose top row is the grid's first row is whole and unshifted");
        const auto o1 = one(11, 80, 1200, workers);
        expect(count(o1) == 482 && o1.revealed(1, kuat_cell(0, 77)) && o1.revealed(1, kuat_cell(0, 83))
                && !o1.revealed(1, kuat_cell(0, 76)) && !o1.revealed(1, kuat_cell(0, 84))
                && o1.revealed(1, kuat_cell(23, 80)) && !o1.revealed(1, kuat_cell(24, 80)),
            "V-14: one row over the top: row 0 takes the circle's top row and one bottom row is dropped");
        const auto o12 = one(0, 80, 1200, workers);
        expect(count(o12) == 257 && !o12.revealed(1, kuat_cell(0, 92)) && o12.revealed(1, kuat_cell(12, 92))
                && !o12.revealed(1, kuat_cell(13, 80)),
            "V-14: twelve rows over the top: the circle's widest row lands on row 12, its lower half is dropped");
        const auto bottom = one(155, 80, 1200, workers);
        const auto left = one(80, 0, 1200, workers);
        const auto right = one(80, 159, 1200, workers);
        const auto corner = one(159, 159, 1200, workers);
        expect(count(bottom) == 355 && bottom.revealed(1, kuat_cell(159, 91)) && !bottom.revealed(1, kuat_cell(159, 92))
                && bottom.revealed(1, kuat_cell(143, 80)),
            "V-14: the bottom edge clips without a shift");
        expect(count(left) == 257 && count(right) == 257 && left.revealed(1, kuat_cell(80, 12))
                && right.revealed(1, kuat_cell(80, 147)) && count(corner) == 135,
            "V-14: the sides clip without a shift");
        // The Eclipse at the start of M12: range 15000, 15 rows below the top edge.
        const auto eclipse = mark({{1, empire, at(-5281, 6464), units(15000)}}, workers);
        expect(count(eclipse) == 22552, "V-14: the Eclipse's shifted circle reveals 22552 of the 25600 cells");
        expect(eclipse.revealed(1, at(6365, -7078)) && eclipse.revealed(1, at(7117, -6126)),
            "V-14: the shifted circle reaches the Crusaders 17,861 and 17,670 away");
        expect(!eclipse.revealed(1, kuat_cell(0, 100)) && !eclipse.revealed(1, kuat_cell(0, 40))
                && eclipse.revealed(1, kuat_cell(0, 39)),
            "V-14: the grid's top row takes the circle's narrow top row");
        expect(!eclipse.revealed(0, at(6365, -7078)), "V-14: the shift reveals for the owner's team only");
        const auto huge = mark({{1, empire, at(-5281, 6464), units(5000000)}}, workers);
        const auto at_cap = mark({{1, empire, at(-5281, 6464), units((160 * 160 + 160) * 100)}}, workers);
        expect(count(huge) == 25600 && count(at_cap) == 25600, "V-14: a circle at or past the radius cap covers the grid");
        std::vector<std::uint8_t> joined;
        for (const auto* cells : {&o0, &o1, &o12, &bottom, &left, &right, &corner, &eclipse}) {
            const auto values = cells->values(1);
            joined.insert(joined.end(), values.begin(), values.end());
        }
        if (reference.empty()) reference = joined;
        expect(joined == reference, "V-14: the shifted circles agree across worker counts");
    }
}

// The session stages each tick's grids in the ones the tick before replaced: assigning grids over older ones gives the same
// grids as a new copy, shares every row with them and leaves earlier copies alone, over any history of circles, whole-map and
// script reveals, teams and grid sizes.
void test_grids_assigned_over_older_ones() {
    const std::vector<tactical::Player> players{{rebel, 0, 1, tactical::player_flag_commandable},
        {empire, 1, 2, tactical::player_flag_commandable}};
    const auto state = [](const tactical::FogCells& cells) {
        std::vector<std::uint8_t> bytes;
        cells.append_state(bytes);
        return bytes;
    };
    for (const auto workers : std::vector<std::size_t>{1, 4}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::mt19937 random(static_cast<std::mt19937::result_type>(20 + workers));
        const auto pick = [&](const std::uint32_t count) { return static_cast<std::int64_t>(random() % count); };
        tactical::FogCells copied(kuat(), players);
        auto current = copied;
        auto spare = tactical::FogCells(coruscant(), players); // another grid size to start from
        bool equal = true;
        bool shared = true;
        bool kept = true;
        std::vector<tactical::FogRevealer> revealers;
        for (std::uint64_t tick = 0; tick < 240; ++tick) {
            for (auto& revealer : revealers) {
                if (pick(3) == 0) revealer.position = kuat_cell(pick(160), pick(160));
            }
            if (revealers.size() < 12 && pick(4) == 0) {
                revealers.push_back({tick + 1, pick(2) == 0 ? rebel : empire, kuat_cell(pick(160), pick(160)), units(500 + pick(2500))});
            } else if (!revealers.empty() && pick(12) == 0) {
                revealers.erase(revealers.begin() + pick(static_cast<std::uint32_t>(revealers.size())));
            }
            const auto old = tick % 40 == 0 ? std::optional(current) : std::nullopt;
            const auto old_state = old ? state(*old) : std::vector<std::uint8_t>{};
            spare = current; // what the session does
            for (const auto player : {std::size_t{0}, std::size_t{1}}) shared = shared && spare.value_rows(player) == current.value_rows(player);
            auto next = copied; // a new copy, as before
            tactical::FogRevealChange change{pick(2) == 0 ? rebel : empire, pick(2) == 0};
            if (pick(2) == 0) {
                change = {change.player, false, 1U + static_cast<std::uint64_t>(pick(3)), true};
                equal = equal && spare.apply_reveal(change, executor).has_value() == next.apply_reveal(change, executor).has_value();
                change.undo = false;
                const auto centre = kuat_cell(pick(160), pick(160));
                change.x = centre.x;
                change.y = centre.y;
                change.inner = units(400 + pick(900));
                change.outer = units(200 + pick(900));
            }
            if (pick(5) == 0)
                equal = equal && spare.apply_reveal(change, executor).has_value() == next.apply_reveal(change, executor).has_value();
            const std::vector<tactical::FogFlash> flashes{{empire, kuat_cell(pick(160), pick(160)), units(300)}};
            equal = equal && spare.advance(tick, true, revealers, executor, flashes).has_value()
                && next.advance(tick, true, revealers, executor, flashes).has_value();
            std::swap(current, spare);
            copied = std::move(next);
            equal = equal && state(current) == state(copied)
                && current.local_reveal_count() == copied.local_reveal_count()
                && current.fully_revealed(rebel) == copied.fully_revealed(rebel)
                && std::ranges::equal(current.values(0), copied.values(0)) && std::ranges::equal(current.values(1), copied.values(1));
            kept = kept && (!old || state(*old) == old_state);
        }
        expect(equal, "fog grids staged in the ones before equal newly copied grids");
        expect(shared, "assigned fog grids share every row");
        expect(kept, "an earlier copy of the fog grids keeps its cells");
    }
}

// V-14: the Eclipse's shifted reveal survives a checkpoint.
void test_top_edge_checkpoint() {
    constexpr tactical::TypeId eclipse_type = 60;
    tactical::TacticalSetup setup;
    setup.players = {{rebel, 0, 1, tactical::player_flag_commandable}, {empire, 1, 2, tactical::player_flag_commandable}};
    setup.units = {
        unit(1, eclipse_type, empire, at(-5281, 6464)),
        unit(2, enemy_type, rebel, at(6365, -7078)),
        unit(3, enemy_type, rebel, at(7117, -6126)),
        unit(4, enemy_type, rebel, kuat_cell(0, 100)),
    };
    auto profiles = sensors();
    profiles.push_back({eclipse_type, units(15000)});
    const auto create = [&] {
        return std::move(tactical::TacticalSession::create(setup, profiles, durability(), {}, kuat())).value();
    };
    const auto sees = [](const tactical::TacticalSession& session, const eawr::sim::EntityId id) {
        const auto seen = session.snapshot()->visible_entities(empire);
        return std::binary_search(seen.begin(), seen.end(), id);
    };
    auto session = create();
    expect(sees(session, 2) && sees(session, 3) && !sees(session, 4),
        "V-14: the Empire sees the Crusaders' cells, not the top row beside the Eclipse");
    const eawr::platform::ThreadWorkerAdapter executor(2);
    for (int tick = 0; tick < 3; ++tick) expect(session.step(executor).has_value(), "V-14: the session steps");
    const auto saved = session.save_checkpoint_state();
    auto restored = create();
    expect(saved && restored.load_checkpoint_state(saved.value()) && restored.state_sha256() == session.state_sha256(),
        "V-14: a checkpoint of the shifted reveal loads to the same world");
    for (int tick = 0; tick < 3; ++tick) {
        expect(session.step(executor).has_value() && restored.step(executor).has_value(), "V-14: both sessions step");
    }
    expect(restored.state_sha256() == session.state_sha256() && sees(restored, 2) && sees(restored, 3) && !sees(restored, 4),
        "V-14: the loaded session keeps the shifted reveal");
}

// V-12: a revealer re-marks only after moving at least one cell width.
void test_quantisation() {
    const auto staged = [](const std::int64_t first, const std::int64_t centre) {
        tactical::TacticalSetup setup;
        setup.players = {{rebel, 0, 1, tactical::player_flag_commandable}, {empire, 1, 2, tactical::player_flag_commandable}};
        setup.units = {unit(1, container_type, rebel, at(centre, 0)), unit(2, craft_type, rebel, at(first, 0)),
            unit(3, craft_type, rebel, at(170, 0)), unit(4, enemy_type, empire, at(850, 0))};
        setup.squadrons = {{1, {2, 3}}};
        auto session = tactical::TacticalSession::create(setup, sensors(), durability(), {}, coruscant()).value();
        static_cast<void>(session.submit(kill(0, 1, {3})));
        return run(std::move(session), 400, 1, false);
    };
    // 80 -> -10: 90 units, the circle stays on column 65 and keeps holding column 73.
    const auto held = staged(-10, 80);
    expect(held.snapshots.size() == 401 && rebel_sees(*held.snapshots[400], 4),
           "V-12: a 90-unit move does not re-mark; the enemy stays revealed");
    // 70 -> -30: exactly one cell width re-marks on column 64; column 73 is released.
    const auto moved = staged(-30, 70);
    expect(moved.snapshots.size() == 401 && rebel_sees(*moved.snapshots[203], 4) && !rebel_sees(*moved.snapshots[204], 4),
           "V-12: a 100-unit move re-marks; the released cell regrows as V-15 says");
}

// Records every phase and runs it inline (the phase map in docs/simulation.md).
class PhaseRecorder final : public eawr::sim::PartitionExecutor {
public:
    [[nodiscard]] std::size_t worker_count() const noexcept override { return 4; }
    [[nodiscard]] eawr::core::Result<void> execute(
        const std::size_t count, const std::function<void(std::size_t)>& partition) const override {
        calls.emplace_back(std::string{}, count);
        return inline_executor.execute(count, partition);
    }
    [[nodiscard]] eawr::core::Result<void> execute_phase(const std::string_view phase, const std::size_t count,
        const std::function<void(std::size_t)>& partition) const override {
        calls.emplace_back(std::string(phase), count);
        return inline_executor.execute(count, partition);
    }
    mutable std::vector<std::pair<std::string, std::size_t>> calls;

private:
    eawr::sim::InlineExecutor inline_executor;
};

// The squadron and fog phases run partitioned, named, in order, before the visibility phase.
void test_phase_map() {
    auto session = s91_session(coruscant());
    const PhaseRecorder recorder;
    const std::vector<std::string> expected{"gather", "movement", "hull-service", "combat-input-refresh",
        "targeting", "unit-systems", "squadrons", "fog-reveal", "fog-cells", "visibility"};
    for (int tick = 0; tick < 5; ++tick) {
        recorder.calls.clear();
        expect(static_cast<bool>(session.step(recorder)), "phase map step");
        std::vector<std::string> names;
        for (const auto& [name, partitions] : recorder.calls) {
            const auto expected_partitions = name == "gather" ? 1U : eawr::sim::tick_partition_count;
            expect(partitions == expected_partitions, "phase " + name + " uses its deterministic partition count");
            names.push_back(name);
        }
        // The tick runs more named phases than these ten (projectiles, orders, object turns ...); these ten must
        // keep running in this order, partitioned, and the visibility phase must come after the fog phases.
        auto at = names.begin();
        bool in_order = true;
        for (const auto& wanted : expected) {
            at = std::find(at, names.end(), wanted);
            if (at == names.end()) { in_order = false; break; }
            ++at;
        }
        std::string actual;
        for (const auto& name : names) actual += (actual.empty() ? "" : ", ") + name;
        expect(in_order, "tick " + std::to_string(tick) + ": gather, movement, hull-service, combat-input-refresh, targeting, "
            "unit-systems, squadrons, fog-reveal, fog-cells, visibility run in this order; the tick ran: " + actual);
    }
}

// #495 V-19: a flash sets its cell in the target owner's grid alone, unheld, clamped into the
// grid, and the cell regrows like a released one (V-15: fogged at the 13th service).
void test_flash() {
    const std::vector<tactical::Player> players{
        {rebel, 0, 1, tactical::player_flag_commandable}, {empire, 1, 2, tactical::player_flag_commandable}};
    tactical::FogCells cells(coruscant(), players);
    const eawr::sim::InlineExecutor executor;
    const std::vector<tactical::FogFlash> flashes{{empire, at(0, 0)}, {empire, at(99999, 0)}};
    expect(static_cast<bool>(cells.advance(0, true, {}, executor, flashes)), "a flash applies");
    expect(cells.revealed(1, at(0, 0)) && !cells.revealed(0, at(0, 0)), "V-19: only the target owner's grid");
    expect(!cells.revealed(1, at(100, 0)), "V-19: only the shooter's own cell");
    expect(cells.revealed(1, at(6450, 0)), "V-19: a position outside the grid reveals the clamped edge cell");
    std::uint64_t fogged_at = 0;
    for (std::uint64_t tick = 1; tick < 400 && fogged_at == 0; ++tick) {
        expect(static_cast<bool>(cells.advance(tick, true, {}, executor)), "a service applies");
        if (!cells.revealed(1, at(0, 0))) fogged_at = tick;
    }
    // Empire (ID 12) is serviced on ticks 12, 28, ...: 238 at tick 12, fogged at its 13th service.
    expect(fogged_at == 12 + 12 * 16, "V-19: the flashed cell regrows over 13 services (tick 204)");
}

// V-20: while a player's whole map is revealed nothing is fogged for it, outside the grid included; the other players'
// grids are unchanged.
void test_reveal_all_outside() {
    const std::vector<tactical::Player> players{
        {rebel, 0, 1, tactical::player_flag_commandable}, {empire, 1, 2, tactical::player_flag_commandable}};
    tactical::FogCells cells(coruscant(), players);
    const eawr::sim::InlineExecutor executor;
    expect(!cells.revealed(1, at(99999, 0)) && !cells.fully_revealed(empire), "V-20: outside the grid is fogged before the reveal");
    expect(static_cast<bool>(cells.reveal_all(empire, executor)), "V-20: the reveal applies");
    expect(cells.fully_revealed(empire) && cells.revealed(1, at(99999, 0)) && cells.revealed(1, at(0, 0)),
        "V-20: a whole-map reveal fogs nothing for its player, outside the grid included");
    expect(!cells.revealed(0, at(99999, 0)) && !cells.revealed(0, at(0, 0)), "V-20: the other player's grid is unchanged");
    expect(static_cast<bool>(cells.restore_fog(empire, executor)), "V-20: the restore applies");
    expect(!cells.fully_revealed(empire) && !cells.revealed(1, at(99999, 0)), "V-20: the restore fogs outside the grid again");
}

// Worker counts, storage order and replay round trips reproduce every hash and digest.
// Grid-copy budget: snapshots and unchanged ticks share rows, while a one-cell flash
// copies one value row, independently of the number or ordering of workers.
void test_row_copy_budget() {
    auto rules = coruscant();
    rules.cells_wide = 512;
    rules.cells_tall = 512;
    const std::vector<tactical::Player> players{{rebel, 0, 1, tactical::player_flag_commandable},
        {empire, 1, 2, tactical::player_flag_commandable}};
    for (const auto workers : std::vector<std::size_t>{1, 2, 4, 8,
             eawr::platform::ThreadWorkerAdapter::hardware_worker_count()}) {
        tactical::FogCells cells(rules, players);
        const auto initial = cells.value_rows(0);
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        expect(static_cast<bool>(cells.advance(11, true, {}, executor)), "empty grid service succeeds");
        expect(cells.copied_grid_bytes() == 0 && cells.value_rows(0) == initial,
            "servicing empty grids copies no cell bytes");
        auto staged = cells;
        expect(staged.value_rows(0) == initial, "staging a grid copies no cell bytes");
        const std::vector<tactical::FogFlash> flashes{{rebel, at(0, 0)}};
        expect(static_cast<bool>(staged.advance(0, false, {}, executor, flashes)), "one-cell flash succeeds");
        expect(staged.copied_grid_bytes() == rules.cells_wide, "one flash copies exactly one value row, no holds");
        const auto flashed = staged.value_rows(0);
        std::size_t changed_rows = 0;
        for (std::size_t row = 0; row < initial.size(); ++row) changed_rows += initial[row] != flashed[row] ? 1U : 0U;
        expect(changed_rows == 1 && cells.value_rows(0) == initial && !cells.revealed(0, at(0, 0)),
            "only the flashed row changes, leaving the committed grid intact");
        expect(staged.value_rows(1) == cells.value_rows(1), "the other player's grid shares every row");
        expect(static_cast<bool>(staged.advance(1, false, {}, executor)), "unchanged tick succeeds");
        expect(staged.copied_grid_bytes() == 0 && staged.value_rows(0) == flashed,
            "retained snapshots and unchanged ticks copy no cell bytes");
        expect(static_cast<bool>(staged.advance(11, true, {}, executor)), "flash regrows on the player's service");
        expect(staged.copied_grid_bytes() == rules.cells_wide, "regrowth copies only the nonzero row");
        expect((*flashed[65])[65] == 255 && (*staged.value_rows(0)[65])[65] == 238,
            "regrowth leaves the earlier published row immutable");
    }
}

class FailAfterPhase final : public eawr::sim::PartitionExecutor {
public:
    explicit FailAfterPhase(const std::string_view phase) : phase_(phase) {}
    [[nodiscard]] std::size_t worker_count() const noexcept override { return 1; }
    [[nodiscard]] eawr::core::Result<void> execute(const std::size_t count,
        const std::function<void(std::size_t)>& partition) const override {
        return inline_.execute(count, partition);
    }
    [[nodiscard]] eawr::core::Result<void> execute_phase(const std::string_view phase, const std::size_t count,
        const std::function<void(std::size_t)>& partition) const override {
        auto result = inline_.execute(count, partition);
        if (!result || phase != phase_) return result;
        eawr::core::Diagnostic error;
        error.code = std::string(tactical::diagnostic_codes::worker_failure);
        error.message = "injected failure after fog staging";
        return eawr::core::Result<void>::failure(std::move(error));
    }
private:
    std::string_view phase_;
    eawr::sim::InlineExecutor inline_;
};

void test_staged_fog_failure() {
    const eawr::sim::InlineExecutor executor;
    for (const auto phase : {"fog-cells", "visibility"}) {
        auto session = s91_session(coruscant());
        auto reference = s91_session(coruscant());
        bool injected = false;
        for (int tick = 0; tick < 400; ++tick) {
            const auto expected = reference.step(executor);
            expect(static_cast<bool>(expected), "reference tick succeeds");
            if (reference.fog_cells()->copied_grid_bytes() == 0) {
                expect(static_cast<bool>(session.step(executor)), "pre-failure tick succeeds");
                continue;
            }
            // Locate an actual grid edit, including the squadron's deferred release.
            const auto completed = session.completed_tick();
            const auto hash = session.state_sha256();
            const auto snapshot = session.snapshot();
            const auto rows = session.fog_cells()->value_rows(0);
            expect(!session.step(FailAfterPhase(phase)), "late phase failure is propagated");
            expect(session.completed_tick() == completed && session.state_sha256() == hash && session.snapshot() == snapshot
                && session.fog_cells()->value_rows(0) == rows, "a failed tick commits no fog rows, anchors or snapshot");
            const auto retried = session.step(executor);
            expect(retried && expected && retried.value().state_sha256 == expected.value().state_sha256,
                "retry commits exactly the reference's edited fog state");
            for (int later = 0; later < 250; ++later) {
                const auto actual = session.step(executor);
                const auto next = reference.step(executor);
                expect(actual && next && actual.value().state_sha256 == next.value().state_sha256,
                    "retry preserves later fog hold counts, regrowth, visibility and hashes");
            }
            injected = true;
            break;
        }
        expect(injected, "failure injection exercised a tick that stages changed rows");
    }
}

void test_determinism() {
    for (const auto& fog : {std::optional<tactical::FogRules>{}, std::optional(coruscant())}) {
        const auto label = std::string(fog ? "cells" : "exact");
        const auto reference = run(s91_session(fog), 310, 1, false);
        for (const auto workers : eawr::platform::determinism_worker_counts()) {
            for (const bool scramble : {false, true}) {
                const auto other = run(s91_session(fog), 310, workers, scramble);
                expect(other.rows == reference.rows, label + ": " + std::to_string(workers) + " workers"
                    + (scramble ? ", scrambled" : "") + " reproduce every hash and digest");
            }
        }
        auto session = s91_session(fog);
        const eawr::platform::ThreadWorkerAdapter executor(1);
        for (int tick = 0; tick < 310; ++tick) static_cast<void>(session.step(executor));
        const auto parsed = tactical::parse_replay(tactical::write_replay(session.record()).value());
        expect(parsed.has_value(), label + ": the recording parses");
        if (!parsed) continue;
        auto replayed = tactical::TacticalSession::from_replay(parsed.value(), sensors(), durability(), {}, fog).value();
        const auto again = run(std::move(replayed), 310, 2, false);
        expect(again.rows == reference.rows, label + ": the written replay reproduces the session");
    }
    // Squadrons and fog cells are state; a session without either hashes as before.
    const auto plain = tactical::TacticalSession::create(s91(), sensors(), durability()).value();
    auto bare = s91();
    bare.squadrons.clear();
    const auto without = tactical::TacticalSession::create(bare, sensors(), durability()).value();
    expect(plain.state_sha256() != without.state_sha256(), "squadron membership is hashed");
    const auto fogged = tactical::TacticalSession::create(s91(), sensors(), durability(), {}, coruscant()).value();
    expect(fogged.state_sha256() != plain.state_sha256(), "fog cells are hashed when bound");
}

} // namespace

void test_reveal_owner_transfer() {
    const std::vector<tactical::Player> players{{rebel, 0, 1, tactical::player_flag_commandable},
        {empire, 1, 2, tactical::player_flag_commandable}, {13, 1, 2, tactical::player_flag_commandable}};
    auto rules = coruscant();
    rules.dense_circles = {{at(0, 0), units(1000)}};
    std::vector<std::uint8_t> reference;
    for (const auto workers : std::vector<std::size_t>{1, 2, 4, 8}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        tactical::FogCells cells(rules, players);
        std::vector<tactical::FogRevealer> revealers{{1, rebel, at(0, 0), units(275)},
            {2, rebel, at(100, 0), units(275)}};
        expect(cells.advance(0, false, revealers, executor).has_value(), "V-23: old owner marks overlapping sources");
        const auto retained = cells.value_rows(1);
        revealers[0].owner = empire;
        expect(cells.advance(1, false, revealers, executor).has_value(), "V-23: stationary source changes owner");
        expect(cells.revealed(1, at(0, 0)) && cells.revealed(2, at(0, 0)),
            "V-23: new owner and ally receive the dense circle immediately");
        expect((*retained[65])[65] == 0, "V-23: transfer preserves previously retained fog rows");
        for (std::uint64_t tick = 2; tick <= 240; ++tick)
            expect(cells.advance(tick, true, revealers, executor).has_value(), "V-23: transfer linger service succeeds");
        expect(!cells.revealed(0, at(-100, 0)) && cells.revealed(0, at(100, 0)),
            "V-23: old team's released-only cells expire while overlapping holds remain");
        // Transfer while moving exercises old-circle release with different coverage.
        revealers[0].owner = rebel;
        revealers[0].position = at(500, 0);
        expect(cells.advance(241, false, revealers, executor).has_value(), "V-23: moving source transfers back");
        expect(cells.revealed(0, at(500, 0)), "V-23: return transfer marks the current position");
        for (std::uint64_t tick = 242; tick <= 480; ++tick)
            expect(cells.advance(tick, true, revealers, executor).has_value(), "V-23: return transfer releases old holds");
        expect(!cells.revealed(1, at(0, 0)) && !cells.revealed(2, at(0, 0)),
            "V-23: former new-team holds expire without leaks or underflow");
        std::vector<std::uint8_t> bytes;
        cells.append_state(bytes);
        if (reference.empty()) reference = bytes;
        else expect(bytes == reference, "V-23: transfer state equals across 1/2/4/8 workers");
    }
}

// V-04, TL-24: a circle reveals for every player on its owner's team as the teams stand now. When a player's team changes
// (a story battle's Make_Ally or Make_Enemy), every circle leaves the grids of its owner's former allies and is marked for
// its current ones; the former allies' cells then fade as released cells do.
void test_team_change_regroups_circles() {
    const std::vector<tactical::Player> start{{rebel, 0, 1, tactical::player_flag_commandable},
        {empire, 1, 2, tactical::player_flag_commandable}, {13, 2, 2, 0}};
    auto allied = start;
    allied[2].team_id = 0; // player 13 joins the rebels
    std::vector<std::uint8_t> reference;
    for (const auto workers : std::vector<std::size_t>{1, 2, 4, 8}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        tactical::FogCells cells(coruscant(), start);
        const std::vector<tactical::FogRevealer> revealers{{1, rebel, at(0, 0), units(800)}, {2, 13, at(3000, 0), units(800)}};
        expect(cells.advance(0, false, revealers, executor, {}, {}, start).has_value(), "V-04: the circles mark");
        expect(cells.revealed(0, at(0, 0)) && !cells.revealed(2, at(0, 0)) && !cells.revealed(0, at(3000, 0)),
            "V-04: before the change each side holds only its own team's circles");
        expect(cells.advance(1, false, revealers, executor, {}, {}, allied).has_value(), "V-04: the team change marks");
        expect(cells.revealed(2, at(0, 0)) && cells.revealed(0, at(3000, 0)) && !cells.revealed(1, at(0, 0)),
            "V-04: after Make_Ally each side's circles reveal for the other at once, and for no one else");
        for (std::uint64_t tick = 2; tick <= 240; ++tick)
            expect(cells.advance(tick, true, revealers, executor, {}, {}, allied).has_value(), "V-04: the alliance holds");
        expect(cells.revealed(2, at(0, 0)) && cells.revealed(0, at(3000, 0)), "V-04: an allied circle stays held");
        for (std::uint64_t tick = 241; tick <= 480; ++tick)
            expect(cells.advance(tick, true, revealers, executor, {}, {}, start).has_value(), "V-04: the team change back services");
        expect(!cells.revealed(2, at(0, 0)) && !cells.revealed(0, at(3000, 0)) && cells.revealed(0, at(0, 0))
                && cells.revealed(2, at(3000, 0)),
            "V-04: after Make_Enemy the former ally's cells fade and each side keeps its own");
        std::vector<std::uint8_t> bytes;
        cells.append_state(bytes);
        if (reference.empty()) reference = bytes;
        else expect(bytes == reference, "V-04: the regrouped state equals across 1/2/4/8 workers");
    }
}

// V-04 in a story battle: Make_Ally shares the grid with the new ally from the next frame, Make_Enemy takes it back, and a
// checkpoint taken while allied resumes to the same world.
void test_story_ally_shares_fog() {
    tactical::TacticalSetup setup;
    setup.seed = 404;
    setup.players = {{1, 0, 1, tactical::player_flag_commandable}, {2, 1, 2, tactical::player_flag_commandable}, {3, 2, 3, 0}};
    setup.units = {unit(1, tartan_type, 1, at(0, 0)), unit(2, tartan_type, 2, at(-4000, 4000)), unit(3, tartan_type, 3, at(4000, -4000))};
    setup.story = tactical::StoryBattleSetup{};
    const eawr::sim::InlineExecutor executor;
    const auto stance = [](tactical::PlayerId player, tactical::PlayerId other, bool ally, std::uint64_t tick, std::uint64_t sequence) {
        return tactical::PlayerCommand{{tick, 1, sequence}, {}, tactical::ScriptStancePayload{player, other, ally}};
    };
    auto created = tactical::TacticalSession::create(setup, sensors(), durability(), {}, coruscant());
    expect(static_cast<bool>(created), "V-04: the story battle creates");
    if (!created) return;
    auto& session = created.value();
    const auto step_to = [&](tactical::TacticalSession& battle, std::uint64_t tick) {
        while (battle.completed_tick() < tick) if (!battle.step(executor)) { expect(false, "V-04: the battle steps"); return; }
    };
    step_to(session, 10);
    const auto sees = [](const tactical::TacticalSession& battle, std::size_t player, std::int64_t x, std::int64_t y) {
        return battle.fog_cells() != nullptr && battle.fog_cells()->revealed(player, at(x, y));
    };
    expect(!sees(session, 2, 0, 0) && !sees(session, 0, 4000, -4000), "V-04: before Make_Ally player 3 and player 1 share nothing");
    expect(session.submit(stance(1, 3, true, 10, 0)) && session.submit(stance(3, 1, true, 10, 1)), "V-04: Make_Ally submits");
    step_to(session, 12);
    expect(sees(session, 2, 0, 0) && sees(session, 0, 4000, -4000) && !sees(session, 1, 0, 0),
        "V-04: after Make_Ally the new allies see each other's coverage, the third side does not");
    const auto saved = session.save_checkpoint_state();
    auto restored = std::move(tactical::TacticalSession::create(setup, sensors(), durability(), {}, coruscant())).value();
    expect(saved && restored.load_checkpoint_state(saved.value()) && restored.state_sha256() == session.state_sha256(),
        "V-04: a checkpoint taken while allied loads to the same world");
    for (auto* battle : {&session, &restored}) {
        expect(battle->submit(stance(1, 3, false, 12, 2)) && battle->submit(stance(3, 1, false, 12, 3)), "V-04: Make_Enemy submits");
        step_to(*battle, 260);
    }
    expect(!sees(session, 2, 0, 0) && !sees(session, 0, 4000, -4000) && sees(session, 0, 0, 0) && sees(session, 2, 4000, -4000),
        "V-04: after Make_Enemy the former allies' shared cells fade and each keeps its own");
    expect(restored.state_sha256() == session.state_sha256(), "V-04: the restored battle reaches the same world");
}

// WST-42 ENABLE_FOW in a story battle: off, nothing is fogged for any player; the switch is saved with the battle; on again,
// the grids are as the revealers marked them.
void test_story_fog_switch() {
    tactical::TacticalSetup setup;
    setup.seed = 405;
    setup.players = {{1, 0, 1, tactical::player_flag_commandable}, {2, 1, 2, tactical::player_flag_commandable}};
    setup.units = {unit(1, tartan_type, 1, at(0, 0)), unit(2, tartan_type, 2, at(-4000, 4000))};
    setup.story = tactical::StoryBattleSetup{};
    const eawr::sim::InlineExecutor executor;
    const auto fog = [](bool off, std::uint64_t tick, std::uint64_t sequence) {
        return tactical::PlayerCommand{{tick, 1, sequence}, {}, tactical::ScriptStoryPayload{tactical::StoryCommand::fog, 0, off}};
    };
    auto created = tactical::TacticalSession::create(setup, sensors(), durability(), {}, coruscant());
    expect(static_cast<bool>(created), "WST-42: the story battle creates");
    if (!created) return;
    auto& session = created.value();
    const auto step_to = [&](tactical::TacticalSession& battle, std::uint64_t tick) {
        while (battle.completed_tick() < tick) if (!battle.step(executor)) { expect(false, "WST-42: the battle steps"); return; }
    };
    const auto sees_enemy = [](const tactical::TacticalSession& battle) {
        for (const auto& instance : battle.snapshot()->instances())
            if (instance.entity_id == 2) return (instance.visible_to & 1U) != 0;
        return false;
    };
    step_to(session, 10);
    expect(!sees_enemy(session) && !session.fog_cells()->revealed(0, at(-4000, 4000)), "WST-42: the enemy starts fogged");
    expect(static_cast<bool>(session.submit(fog(true, 10, 0))), "WST-42: ENABLE_FOW 0 submits");
    step_to(session, 12);
    expect(sees_enemy(session) && session.fog_cells()->revealed(0, at(4000, -4000)) && session.fog_cells()->fully_revealed(1)
            && session.fog_cells()->fully_revealed(2),
        "WST-42: with the fog off nothing is fogged for any player");
    const auto saved = session.save_checkpoint_state();
    auto restored = std::move(tactical::TacticalSession::create(setup, sensors(), durability(), {}, coruscant())).value();
    expect(saved && restored.load_checkpoint_state(saved.value()) && restored.state_sha256() == session.state_sha256()
            && restored.fog_cells()->fully_revealed(1),
        "WST-42: the switch is saved and restored with the battle");
    for (auto* battle : {&session, &restored}) {
        expect(static_cast<bool>(battle->submit(fog(false, 12, 1))), "WST-42: ENABLE_FOW 1 submits");
        step_to(*battle, 14);
    }
    expect(!sees_enemy(session) && !session.fog_cells()->revealed(0, at(-4000, 4000)) && !session.fog_cells()->fully_revealed(1),
        "WST-42: on again, the grids are as the revealers marked them");
    expect(restored.state_sha256() == session.state_sha256(), "WST-42: the restored battle reaches the same world");
}

// WST-42: a campaign battle that starts with the fog its campaign's story left off shows everything from its first frame.
void test_campaign_starts_without_fog() {
    tactical::TacticalSetup setup;
    setup.seed = 405;
    setup.players = {{1, 0, 1, tactical::player_flag_commandable}, {2, 1, 2, tactical::player_flag_commandable}};
    setup.units = {unit(1, tartan_type, 1, at(0, 0)), unit(2, tartan_type, 2, at(-4000, 4000))};
    setup.first_free_entity_id = 10; // a campaign battle shares the galaxy's identities
    setup.campaign.emplace();
    for (const tactical::PlayerId player : {1U, 2U}) {
        tactical::EconomyPlayer account; account.player = player; account.population_cap = 10;
        account.credit_cap = math::Fixed::from_integer(1000).value(); account.ai = player == 2;
        setup.campaign->players.push_back(account);
    }
    tactical::EconomyRules economy; economy.campaign = true; economy.players = setup.campaign->players;
    const eawr::sim::InlineExecutor executor;
    for (const bool off : {false, true}) {
        setup.campaign->fog_off = off;
        auto created = tactical::TacticalSession::create(setup, sensors(), durability(), {}, coruscant(), {}, {}, {}, economy);
        expect(static_cast<bool>(created), "WST-42: the campaign battle creates");
        if (!created) return;
        auto& session = created.value();
        for (int tick = 0; tick < 3; ++tick) {
            expect(session.fog_cells()->fully_revealed(1) == off && session.fog_cells()->revealed(0, at(-4000, 4000)) == off,
                "WST-42: the battle starts with the fog as the campaign's story left it");
            if (!session.step(executor)) { expect(false, "WST-42: the campaign battle steps"); return; }
        }
    }
}

void test_dense_and_multisample() {
    const std::vector<tactical::Player> players{{rebel, 0, 1, tactical::player_flag_commandable},
        {empire, 1, 2, tactical::player_flag_commandable}};
    auto rules = coruscant();
    rules.dense_circles = {{at(400, 0), units(200)}, {at(400, 0), units(200)}};
    std::vector<std::uint8_t> reference;
    for (const auto workers : std::vector<std::size_t>{1, 2, 4, 8}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        tactical::FogCells cells(rules, players);
        const std::vector<tactical::FogRevealer> revealers{{1, rebel, at(0, 0), units(1200), Fixed::from_raw(one / 5)}};
        expect(static_cast<bool>(cells.advance(0, false, revealers, executor)), "V-22: dense reveal succeeds");
        expect(cells.revealed(0, at(200, 0)) && !cells.revealed(0, at(300, 0)),
            "V-22: dense destination cells use the rounded reduced radius");
        expect(cells.revealed(0, at(800, 0)) && !cells.revealed(1, at(800, 0)),
            "V-22: normal cells retain full range, enemy grids remain separate");
        const std::vector<tactical::FogFlash> flashes{{empire, at(400, 0), units(200)}};
        expect(static_cast<bool>(cells.advance(1, false, revealers, executor, flashes)), "V-19: box flash succeeds");
        expect(cells.revealed(1, at(200, 0)) && cells.revealed(1, at(600, 0)) && !cells.revealed(1, at(700, 0)),
            "V-19: flash covers its circle including dense cells and no extra cells");
        const auto saved = cells.value_rows(0);
        expect(static_cast<bool>(cells.advance(2, false, {}, executor)), "V-22: destroyed revealer releases both ranges");
        for (std::uint64_t tick = 3; tick <= 230; ++tick)
            expect(static_cast<bool>(cells.advance(tick, true, {}, executor)), "V-22: released coverage regrows");
        expect(!cells.revealed(0, at(200, 0)) && !cells.revealed(0, at(800, 0)) && !cells.revealed(1, at(400, 0)),
            "V-22/V-19: dense, normal and flashed cells all expire without leaked holds");
        expect((*saved[65])[67] == 255, "V-22: retained rows remain immutable");
        std::vector<std::uint8_t> state;
        cells.append_state(state);
        if (reference.empty()) reference = state;
        else expect(state == reference, "V-22: 1/2/4/8 workers produce identical canonical fog");
        tactical::FogCells defaults(rules, players);
        const std::vector<tactical::FogRevealer> default_revealers{{1, rebel, at(0, 0), units(1200)}};
        expect(static_cast<bool>(defaults.advance(0, false, default_revealers, executor))
            && defaults.revealed(0, at(500, 0)), "V-22: missing multiplier defaults to one half");
    }

    tactical::TacticalSetup setup;
    setup.players = players;
    setup.units = {unit(1, tartan_type, rebel, at(0, 0)), unit(2, enemy_type, empire, at(1400, 0))};
    tactical::SensorProfile station{enemy_type, Fixed{}};
    station.reveals = false;
    station.multisample = true;
    station.half_extents = {units(250), units(50)};
    const std::vector<tactical::SensorProfile> table{station, {tartan_type, units(1200)}};
    for (const auto workers : std::vector<std::size_t>{1, 2, 4, 8}) {
        auto session = tactical::TacticalSession::create(setup, table, {}, {}, coruscant()).value();
        expect(session.snapshot()->visible_entities(rebel).size() == 2,
            "V-21: station centre outside reveal circle is visible through a box sample");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        expect(static_cast<bool>(session.step(executor)) && session.snapshot()->visible_entities(rebel).size() == 2,
            "V-21: partitioned visibility uses the box samples after tick zero");
    }
    auto centre_only = table;
    centre_only[0].multisample = false;
    auto hidden = tactical::TacticalSession::create(setup, centre_only, {}, {}, coruscant()).value();
    expect(hidden.snapshot()->visible_entities(rebel).size() == 1, "V-16: unflagged type still samples only its position");
    setup.units[1].rotation = tactical::yaw_rotation(units(90)).value();
    auto turned = tactical::TacticalSession::create(setup, table, {}, {}, coruscant()).value();
    expect(turned.snapshot()->visible_entities(rebel).size() == 1, "V-21: rectangular sample box follows yaw");
}

// V-05/10/13/16/22: the observer's range detects every foreign target. A pad's
// own reveal range and capture radius do not shorten the observing ship's sight.
void test_neutral_pad_detection() {
    constexpr tactical::PlayerId neutral = 13;
    const std::vector<tactical::Player> players{{rebel, 0, 1, tactical::player_flag_commandable},
        {empire, 1, 2, tactical::player_flag_commandable}, {neutral, 2, 3, 0}};
    tactical::SensorProfile pad{enemy_type, units(275)};
    tactical::SensorProfile observer{corvette_type, units(1000)};
    observer.dense_multiplier = Fixed::from_raw(one / 5);
    const std::vector<tactical::SensorProfile> table{pad, observer};
    for (const auto distance : {50, 100, 200, 400, 800, 1000, 1100}) {
        for (const auto owner : {rebel, empire, neutral}) {
            for (const bool dense : {false, true}) {
                std::string reference;
                for (const auto workers : {1U, 2U, 4U, 8U}) {
                    tactical::TacticalSetup setup;
                    setup.players = players;
                    setup.units = {unit(1, corvette_type, rebel, at(-distance, 0)),
                        unit(2, enemy_type, owner, at(0, 0))};
                    auto fog = coruscant();
                    if (dense) fog.dense_circles.push_back({at(0, 0), units(2000)});
                    auto created = tactical::TacticalSession::create(setup, table, {}, {}, fog);
                    expect(static_cast<bool>(created), "V-10: no-slot neutral pad detection fixture creates");
                    if (!created) continue;
                    auto& session = created.value();
                    const bool expected = owner == rebel || distance <= (dense ? 200 : 1000);
                    const auto check = [&] {
                        const auto seen = session.snapshot()->visible_entities(rebel);
                        return std::find(seen.begin(), seen.end(), 2) != seen.end();
                    };
                    expect(check() == expected, "V-10/16/22: target ownership and destination fog obey observer range");
                    const eawr::platform::ThreadWorkerAdapter executor(workers);
                    expect(static_cast<bool>(session.step(executor)) && check() == expected,
                        "V-10/16/22: partitioned tick preserves neutral pad detection range");
                    if (reference.empty()) reference = session.state_sha256();
                    else expect(reference == session.state_sha256(), "V-10: pad detection matches on 1/2/4/8 workers");
                    if (workers == 1) std::cout << "pad detection probe: distance=" << distance << " owner=" << owner
                        << " dense=" << dense << " seen=" << check() << '\n';
                }
            }
        }
    }
}

// WGT-30, SND-65 (legacy #11880): in a campaign's network battle the invader or the defender with overwhelming odds sees the
// whole map, once each.
void test_overwhelming_odds() {
    // The comparison: strictly more and exact.
    expect(!tactical::overwhelms(units(300), units(100), units(3)), "WGT-30: exactly the multiple is not enough");
    expect(tactical::overwhelms(Fixed::from_raw(units(300).raw() + 1), units(100), units(3)), "WGT-30: more than the multiple is");
    expect(!tactical::overwhelms(units(5), units(5), units(1)) && tactical::overwhelms(units(6), units(5), units(1)),
        "WGT-30: a multiple of one asks for more power only");
    expect(tactical::overwhelms(units(1), Fixed{}, units(999)) && !tactical::overwhelms(Fixed{}, Fixed{}, units(3)),
        "WGT-30: any power is more than none, no power is not");
    expect(!tactical::overwhelms(units(900000000), units(1000000), units(999)), "WGT-30: a multiple of 999 is compared as it is");
    expect(!tactical::overwhelms(units(std::int64_t{1} << 38), units(std::int64_t{1} << 37), units(std::int64_t{1} << 38)),
        "WGT-30: the product cannot overflow");
    expect(!tactical::overwhelms(units(9), units(1), Fixed{}) && !tactical::overwhelms(units(9), units(1), units(-1)),
        "WGT-30: a multiple that is not positive switches the rule off");
    expect(tactical::overrun_first_frame(units(30)) == 900 && tactical::overrun_first_frame(Fixed::from_raw(one / 2 + 1)) == 16
            && tactical::overrun_first_frame(units(-5)) == 0, "WGT-30: the time counts in frames, rounded up");

    constexpr tactical::PlayerId invader = 1, invader_ally = 2, defender = 3, defender_ally = 4;
    // `counts`: the ships of each of the four players, in ID order.
    const auto battle = [&](const std::array<int, 4>& counts) {
        tactical::TacticalSetup setup;
        setup.seed = 405;
        setup.players = {{invader, 0, 1, tactical::player_flag_commandable}, {invader_ally, 0, 1, tactical::player_flag_commandable},
            {defender, 1, 2, tactical::player_flag_commandable}, {defender_ally, 1, 2, tactical::player_flag_commandable}};
        eawr::sim::EntityId id = 1;
        for (std::size_t player = 0; player < counts.size(); ++player)
            for (int ship = 0; ship < counts[player]; ++ship)
                setup.units.push_back(unit(id++, tartan_type, setup.players[player].player_id,
                    at(player < 2 ? -4000 : 4000, -4000 + 2000 * static_cast<std::int64_t>(player) + 500 * ship)));
        setup.first_free_entity_id = 1000;
        setup.campaign.emplace();
        for (const auto& player : setup.players) {
            tactical::EconomyPlayer account;
            account.player = player.player_id;
            account.population_cap = 10;
            account.credit_cap = units(1000);
            account.ai = player.player_id != invader; // a network battle against the computer, unless a case says otherwise
            setup.campaign->players.push_back(account);
        }
        setup.campaign->network_conflict = tactical::CampaignNetworkConflict{invader, defender, false};
        return setup;
    };
    tactical::AbilityTable ratings; // a squadron's container is rated with the sum of its three craft
    ratings.combat_ratings = {{container_type, units(300)}, {craft_type, units(100)}, {enemy_type, units(10000)}, {tartan_type, units(100)}};
    tactical::VictoryRules victory; // every type but `enemy_type` matters for victory
    victory.relevant_types = {container_type, craft_type, tartan_type};
    auto hulls = durability();
    hulls.profiles.push_back(tactical::DurabilityProfile{tartan_type, units(90), units(4), false, {}});
    std::sort(hulls.profiles.begin(), hulls.profiles.end(),
        [](const auto& left, const auto& right) { return left.type_id < right.type_id; });
    const auto rules = [](const Fixed multiple) {
        auto fog = coruscant();
        fog.overrun_multiple = multiple;
        fog.overrun_first_frame = 20;
        return fog;
    };
    const auto money = [](const tactical::TacticalSetup& setup) {
        tactical::EconomyRules economy;
        economy.campaign = true;
        economy.players = setup.campaign->players;
        return economy;
    };
    const auto create = [&](const tactical::TacticalSetup& setup, const Fixed multiple) {
        return tactical::TacticalSession::create(setup, sensors(), hulls, {}, rules(multiple), {}, victory, ratings, money(setup));
    };
    const auto play_back = [&](const tactical::TacticalReplay& record, const Fixed multiple) {
        return tactical::TacticalSession::from_replay(record, sensors(), hulls, {}, rules(multiple), {}, victory, ratings, money(record.setup));
    };
    // The players told of the odds, and on which frame.
    using Told = std::vector<std::pair<std::uint64_t, tactical::PlayerId>>;
    const auto advance = [](tactical::TacticalSession& session, const std::uint64_t until, const auto& executor, Told& told) {
        while (session.completed_tick() < until) {
            const auto stepped = session.step(executor);
            if (!stepped) { expect(false, "WGT-30: the battle steps"); return; }
            for (const auto& event : stepped.value().snapshot->events())
                if (event.kind == tactical::EventKind::overwhelming_odds) told.emplace_back(event.tick, event.player);
        }
    };
    const auto revealed = [](const tactical::TacticalSession& session) {
        std::vector<tactical::PlayerId> players;
        for (const auto player : {invader, invader_ally, defender, defender_ally})
            if (session.fog_cells()->fully_revealed(player)) players.push_back(player);
        return players;
    };
    using Players = std::vector<tactical::PlayerId>;
    const auto lose = [](const std::uint64_t tick, const std::uint64_t sequence, const eawr::sim::EntityId ship) {
        return tactical::PlayerCommand{{tick, invader, sequence}, {ship}, tactical::DamagePayload{units(1000000)}};
    };
    // The invader has 4 ships, the defender 1; their allies have 1 and 6. Then the invader loses all four.
    const auto start = battle({4, 1, 1, 6});
    std::string reference;
    for (const auto workers : std::vector<std::size_t>{1, 2, 4, 8}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto created = create(start, units(3));
        expect(static_cast<bool>(created), "WGT-30: the network battle creates");
        if (!created) return;
        auto& session = created.value();
        Told told;
        advance(session, 30, executor, told);
        expect(told.empty() && revealed(session).empty(), "WGT-30: nothing before the first sample after the minimum time");
        advance(session, 40, executor, told);
        expect(told == Told{{30, invader}} && revealed(session) == Players{invader},
            "WGT-30: the invader alone is told and sees the whole map, also against a computer player; the enemy's ally does not count");
        // A debug command takes the reveal back: the rule does not fire again for this player.
        expect(static_cast<bool>(session.submit({{session.completed_tick(), invader, 0}, {}, tactical::RevealAllPayload{invader, true}})),
            "WGT-30: the restore command submits");
        advance(session, 42, executor, told);
        expect(revealed(session).empty(), "WGT-30: the debug command takes the reveal back");
        const auto saved = session.save_checkpoint_state();
        auto fresh = create(start, units(3));
        const bool loaded = saved && fresh && fresh.value().load_checkpoint_state(saved.value());
        expect(loaded && fresh.value().state_sha256() == session.state_sha256(), "WGT-30: the battle saves and loads after the reveal");
        advance(session, 70, executor, told);
        expect(told == Told{{30, invader}} && revealed(session).empty(), "WGT-30: a side gets it once in a battle");
        for (std::uint64_t ship = 1; ship <= 4; ++ship)
            expect(static_cast<bool>(session.submit(lose(70, ship, ship))), "WGT-30: the invader's losses submit");
        advance(session, 120, executor, told);
        expect(told == Told{{30, invader}, {75, defender}} && revealed(session) == Players{defender},
            "WGT-30: then the defender gets it, its one ship against none; the invader's ally does not count");
        if (loaded) {
            Told later;
            advance(fresh.value(), 70, executor, later);
            for (std::uint64_t ship = 1; ship <= 4; ++ship)
                expect(static_cast<bool>(fresh.value().submit(lose(70, ship, ship))), "WGT-30: the losses submit after the load");
            advance(fresh.value(), 120, executor, later);
            expect(later == Told{{75, defender}} && fresh.value().state_sha256() == session.state_sha256(),
                "WGT-30: the loaded battle knows that the invader already had it");
        }
        if (reference.empty()) reference = session.state_sha256();
        expect(session.state_sha256() == reference, "WGT-30: hashes equal on 1/2/4/8 workers");
        const auto written = tactical::write_replay(session.record());
        const auto parsed = written ? tactical::parse_replay(written.value()) : tactical::parse_replay({});
        expect(parsed && parsed.value().setup.campaign
                && parsed.value().setup.campaign->network_conflict == start.campaign->network_conflict,
            "WGT-30: the recording keeps the network marks");
        if (!parsed) continue;
        auto replay = play_back(parsed.value(), units(3));
        expect(static_cast<bool>(replay), "WGT-30: the recording binds");
        if (replay) {
            Told replayed;
            advance(replay.value(), 120, executor, replayed);
            expect(replayed == told && replay.value().state_sha256() == reference, "WGT-30: the recording plays back exactly");
        }
    }
    const eawr::sim::InlineExecutor executor;
    // Who is told in the first 60 frames, when the listed objects are destroyed on `frame`.
    const auto outcome = [&](const tactical::TacticalSetup& setup, const Fixed multiple,
                             const std::vector<eawr::sim::EntityId>& lost = {}, const std::uint64_t frame = 5) {
        Told told;
        auto created = create(setup, multiple);
        expect(static_cast<bool>(created), "WGT-30: the case creates");
        if (!created) return told;
        std::uint64_t sequence = 1;
        for (const auto ship : lost)
            expect(static_cast<bool>(created.value().submit(lose(frame, sequence++, ship))), "WGT-30: the case's losses submit");
        advance(created.value(), 60, executor, told);
        expect(told.empty() == revealed(created.value()).empty(), "WGT-30: the reveal and the notice come together");
        return told;
    };
    const Told invader_told{{30, invader}};
    expect(outcome(start, units(4)).empty(), "WGT-30: four times the power is not more than a multiple of four");
    expect(outcome(start, units(999)).empty(), "WGT-30: a multiple of 999 switches the rule off in effect");
    expect(outcome(start, Fixed{}).empty(), "WGT-30: a table without the multiple has no such rule");
    expect(outcome(battle({3, 5, 1, 0}), units(3)).empty(), "WGT-30: an ally's ships that would tip the result do not count");
    // What counts.
    {
        auto extra = battle({3, 0, 1, 0});
        extra.units.push_back(unit(5, enemy_type, invader, at(-4000, 4000)));
        expect(outcome(extra, units(3)).empty(), "WGT-30: a rated object that does not matter for victory does not count");
        expect(outcome(start, units(3), {1, 2, 3}, 30).empty(),
            "WGT-30: an object destroyed on the sampled frame does not count, nor does what is left of it later");
        auto wing = battle({0, 0, 1, 0});
        wing.units.push_back(unit(2, container_type, invader, at(-4000, 0)));
        for (eawr::sim::EntityId id = 3; id <= 5; ++id)
            wing.units.push_back(unit(id, craft_type, invader, at(-4000, 40 * static_cast<std::int64_t>(id))));
        wing.squadrons = {{2, {3, 4, 5}}};
        expect(outcome(wing, units(3)).empty(), "WGT-30: a squadron of three counts three, not six: its craft are not added again");
        expect(outcome(wing, units(2)) == invader_told, "WGT-30: a squadron counts by its container");
        expect(outcome(wing, units(2), {3, 4}) == invader_told, "WGT-30: a squadron that lost craft still counts in full");
        expect(outcome(wing, units(2), {3, 4, 5}) == Told{{30, defender}}, "WGT-30: a destroyed squadron does not count");
    }
    // Which battles have the rule.
    {
        auto humans = start;
        for (auto& account : humans.campaign->players) account.ai = false;
        expect(outcome(humans, units(3)) == invader_told, "WGT-30: a network battle between two humans has the rule");
        auto off = humans;
        off.campaign->network_conflict->overrun_off = true;
        expect(outcome(off, units(3)).empty(), "WGT-30: a corruption mission or a tutorial battle between two humans does not");
        auto story = start;
        story.story = tactical::StoryBattleSetup{};
        expect(outcome(story, units(3)).empty(), "WGT-30: a story battle has the rule switched off");
        auto wrong = start;
        wrong.campaign->network_conflict->defender = 9;
        expect(!tactical::validate_setup(wrong), "WGT-30: marks that name nobody of the battle are refused");
        wrong.campaign->network_conflict->defender = invader;
        expect(!tactical::validate_setup(wrong), "WGT-30: marks that name one player twice are refused");
    }
    // A recording and a save from before the marks, like every battle on one machine: silent, and the same with and without the values.
    {
        auto older = start;
        older.campaign->network_conflict.reset();
        expect(outcome(older, units(3)).empty(), "WGT-30: a battle without the marks has no such rule");
        auto before = create(older, Fixed{}); // the build that knew no such rule
        expect(static_cast<bool>(before), "WGT-30: the older battle creates");
        if (!before) return;
        Told told;
        advance(before.value(), 25, executor, told);
        const auto saved = before.value().save_checkpoint_state();
        advance(before.value(), 60, executor, told);
        const auto bytes = tactical::write_replay(before.value().record());
        const auto parsed = bytes ? tactical::parse_replay(bytes.value()) : tactical::parse_replay({});
        expect(parsed && !parsed.value().setup.campaign->network_conflict, "WGT-30: an older recording reads without the marks");
        if (!parsed) return;
        const auto again = tactical::write_replay(parsed.value());
        expect(again && again.value() == bytes.value(), "WGT-30: a setup without the marks keeps its bytes");
        const auto marked = tactical::write_replay(tactical::TacticalReplay{start, 0, {}});
        const auto plain = tactical::write_replay(tactical::TacticalReplay{older, 0, {}});
        expect(marked && plain && marked.value().size() == plain.value().size() + 12, "WGT-30: the marks add three words, only when set");
        auto replay = play_back(parsed.value(), units(3));
        expect(static_cast<bool>(replay), "WGT-30: the older recording binds");
        if (replay) {
            advance(replay.value(), 60, executor, told);
            expect(told.empty() && replay.value().state_sha256() == before.value().state_sha256(), "WGT-30: an older recording matches");
        }
        auto resumed = create(older, units(3));
        expect(saved && resumed && resumed.value().load_checkpoint_state(saved.value()), "WGT-30: the older save loads");
        if (resumed) {
            advance(resumed.value(), 60, executor, told);
            expect(told.empty() && resumed.value().state_sha256() == before.value().state_sha256(), "WGT-30: an older save goes on the same");
        }
    }
}

int main() {
    test_neutral_pad_detection();
    test_reveal_owner_transfer();
    test_team_change_regroups_circles();
    test_story_ally_shares_fog();
    test_story_fog_switch();
    test_campaign_starts_without_fog();
    test_dense_and_multisample();
    test_validation();
    test_replay();
    test_squadron_exact();
    test_squadron_cells();
    test_cell_circle();
    test_minimum_range();
    test_top_edge_shift();
    test_grids_assigned_over_older_ones();
    test_top_edge_checkpoint();
    test_quantisation();
    test_phase_map();
    test_row_copy_budget();
    test_staged_fog_failure();
    test_flash();
    test_reveal_all_outside();
    test_overwhelming_odds();
    test_determinism();
    if (failures != 0) {
        std::cerr << failures << " squadron/fog check(s) failed\n";
        return 1;
    }
    std::cout << "squadron sensor and fog cell contracts passed\n";
    return 0;
}
