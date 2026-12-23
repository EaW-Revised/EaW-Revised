// MV-51 (docs/behaviour/space-movement.md): every space move destination is held to the map's move
// bounds in x and y and to -5000..5000 in z; positions are not. A session without bounds clamps nothing.

#include "formation_support.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/tactical/session.hpp"

#include <cstdlib>
#include <optional>
#include <string>
#include <vector>

namespace formation_test_support {

namespace {

const tactical::MapBox bounded{Fixed{}, Fixed{}, tactical::MoveBounds{units(-1000), units(-1000), units(1000), units(1000)}};

struct BoundsRun {
    std::vector<std::optional<tactical::MotionState>> motion;
    std::vector<tactical::UnitState> units;
};

// 1: a corvette moved past the east edge; 2 and 3: a group sent past the west edge; 4: a corvette sent
// by attack-move past the north edge; 5: a corvette that starts outside the box (x 2500), which 6 guards.
[[nodiscard]] std::optional<BoundsRun> bounds_run(const tactical::MapBox& box) {
    tactical::TacticalReplay replay;
    replay.setup = setup({
        {1, corvette_type, 1, at(0, 0, -20), yaw(0), {}},
        {2, corvette_type, 1, at(-200, 400, -20), yaw(0), {}},
        {3, frigate_type, 1, at(-200, 700, -90), yaw(0), {}},
        {4, corvette_type, 1, at(300, -600, -20), yaw(0), {}},
        {5, corvette_type, 1, at(2500, 0, -20), yaw(0), {}},
        {6, corvette_type, 1, at(600, -200, -20), yaw(0), {}},
    });
    replay.final_tick_count = 40;
    replay.commands = {
        {{5, 1, 0}, {1}, tactical::MovePayload{at(3000, 200, 0)}},
        {{5, 1, 1}, {2, 3}, tactical::MovePayload{at(-4000, 500, 0)}},
        {{5, 1, 2}, {4}, tactical::AttackMovePayload{at(100, 6000, 0), 0}},
        {{5, 1, 3}, {6}, tactical::GuardPayload{{}, 5}},
    };
    auto created = tactical::TacticalSession::from_replay(replay, {}, {}, foc_table(), std::nullopt, tactical::CombatTable{},
        tactical::VictoryRules{}, tactical::AbilityTable{}, tactical::EconomyRules{}, box);
    expect(static_cast<bool>(created), "MV-51: the bounds session replays");
    if (!created) return std::nullopt;
    auto session = std::move(created).value();
    const eawr::platform::ThreadWorkerAdapter executor(1);
    for (std::uint64_t tick = 0; tick < replay.final_tick_count; ++tick) {
        auto stepped = session.step(executor);
        if (!stepped) {
            expect(false, "MV-51: step failed: " + stepped.error().message);
            return std::nullopt;
        }
    }
    BoundsRun result;
    for (eawr::sim::EntityId id = 0; id <= 6; ++id) result.motion.push_back(session.motion_state(id));
    result.units = session.units();
    return result;
}

[[nodiscard]] bool inside(const Vec3& point) {
    return point.x >= units(-1000) && point.x <= units(1000) && point.y >= units(-1000) && point.y <= units(1000);
}

} // namespace

void test_move_bounds() {
    const auto clamped = tactical::clamp_move_destination(at(-7000, 300, 9000), bounded);
    expect(clamped == at(-1000, 300, 5000), "MV-51: x and y are held to the box, z to 5000");
    expect(tactical::clamp_move_destination(at(20, -3000, -6000), bounded) == at(20, -1000, -5000),
        "MV-51: the low edges and -5000");
    expect(tactical::clamp_move_destination(at(-7000, 300, 9000), tactical::MapBox{}) == at(-7000, 300, 9000),
        "MV-51: without bounds a destination is not changed");

    const auto run = bounds_run(bounded);
    if (!run) return;
    const auto& motion = run->motion;
    // The east and north edges are off the map (MV-52): the open position search moves a point clamped onto them to its
    // first ring, 50 toward the unit (AV-23).
    const auto near_edge = [](const Vec3& point, const Vec3& edge) {
        const auto off = [](const Fixed a, const Fixed b) { return std::abs(a.raw() - b.raw()) <= units(50).raw(); };
        return off(point.x, edge.x) && off(point.y, edge.y);
    };
    expect(motion[1] && motion[1]->target.x < units(1000) && near_edge(motion[1]->target, at(1000, 200, 0)),
        "MV-51, AV-23: a move past the east edge ends 50 inside it, by its clamped point");
    expect(motion[2] && motion[3] && inside(motion[2]->target) && inside(motion[3]->target),
        "MV-51: each group member's slot is held to the box");
    expect(motion[2] && motion[3]
            && (motion[2]->target.x == units(-1000) || motion[3]->target.x == units(-1000)),
        "MV-51: the group spreads around the clamped point on the west edge");
    expect(motion[4] && motion[4]->target.y < units(1000) && near_edge(motion[4]->target, at(100, 1000, 0)),
        "MV-51, AV-23: an attack-move of a point is clamped like a move");
    expect(motion[6] && inside(motion[6]->target), "MV-51: an order aimed at a unit outside the box stops at the edge");
    const auto* outside = unit_of(run->units, 5);
    expect(outside != nullptr && outside->position.x == units(2500), "MV-51: a position outside the box is not moved");

    const auto open = bounds_run(tactical::MapBox{});
    if (!open) return;
    expect(open->motion[1] && open->motion[1]->target.x == units(3000), "MV-51: without bounds the move keeps its point");
    expect(open->motion[4] && open->motion[4]->target.y == units(6000), "MV-51: without bounds the attack-move keeps its point");
    expect(open->motion[6] && !inside(open->motion[6]->target),
        "MV-51: without bounds the guard approaches the unit outside the box");
}

} // namespace formation_test_support
