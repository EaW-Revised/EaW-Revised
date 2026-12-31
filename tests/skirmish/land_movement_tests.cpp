#include "eawr/sim/tactical/land_movement.hpp"
#include "eawr/sim/tactical/land_formation.hpp"
#include "eawr/sim/tactical/economy.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/math/trig.hpp"
#include "land_test_support.hpp"
#include "../support/reverse_partition_executor.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <limits>
#include <cstdlib>
#include <iostream>
#include <new>

static std::atomic<bool> measuring{};
static std::atomic<std::size_t> allocations{};
void* operator new(std::size_t size) {
    if (measuring.load(std::memory_order_relaxed)) allocations.fetch_add(1, std::memory_order_relaxed);
    if (auto* pointer = std::malloc(size ? size : 1)) return pointer;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size) { return ::operator new(size); }
// Keep the allocation guard's malloc/free pairing behind the matching delete operators.
#if defined(__GNUC__)
__attribute__((noinline))
#endif
void operator delete(void* pointer) noexcept { std::free(pointer); }
#if defined(__GNUC__)
__attribute__((noinline))
#endif
void operator delete[](void* pointer) noexcept { std::free(pointer); }
#if defined(__cpp_sized_deallocation)
void operator delete(void* pointer, std::size_t) noexcept { ::operator delete(pointer); }
void operator delete[](void* pointer, std::size_t) noexcept { ::operator delete[](pointer); }
#endif

namespace {
using namespace eawr;
using namespace sim::tactical;
using namespace land_test;
testing::Checker checks;
void expect(bool ok, const char* message) { checks.check(ok, message, std::cerr); }
const auto dt = Fixed::from_ratio(1, 30).value();

LandMovement movement(const Field& field, std::size_t squads = 1, std::size_t members = 3) {
    LandMovement::Checkpoint saved;
    for (std::size_t i = 0; i < squads; ++i) {
        LandMovingSquad s;
        s.object = static_cast<sim::EntityId>(10000 + i);
        s.position = centre(2, 3); s.maximum_speed = whole(20); s.rear_extent = whole(6);
        s.collision_class = units::LandCollisionGroup::infantry; // WLPA-82: the container's class makes it a body
        auto req = request(*field.terrain, 2, 3, 12, 3);
        LandPathArena arena;
        s.path = LandPathService::plan(field.occupancy, arena, req);
        s.next_node = 1; s.order = LandMoveOrder::following;
        saved.squads.push_back(s);
        for (std::size_t j = 0; j < members; ++j) {
            LandMovingMember m;
            // Reverse IDs versus storage ensures the service actually needs its ordered index.
            m.object = static_cast<sim::EntityId>(1 + i * members + members - 1 - j);
            m.squad = i; m.source.type = "synthetic-member"; m.source.kind = units::LandObjectKind::infantry;
            m.source.locomotor = "synthetic-locomotor"; m.source.movement_class = "walker";
            m.source.max_speed = whole(30);
            m.profile.maximum_speed = *m.source.max_speed;
            m.profile.acceleration = whole(45); m.profile.deceleration = whole(60);
            m.profile.turn_rate = whole(1);
            m.profile.collision_class = units::LandCollisionGroup::infantry; // WLPA-82: the class makes the pair soft
            m.mask = walker;
            m.slot = at(0, static_cast<std::int64_t>(j) * 2 - static_cast<std::int64_t>(members - 1));
            m.position = {s.position.x, Fixed::from_raw(s.position.y.raw() + m.slot.y.raw())};
            saved.members.push_back(m);
        }
    }
    return LandMovement::from_checkpoint(std::move(saved)).value();
}

Field obstacle() {
    return make_field({"...............", ".......#.......", ".......#.......", ".......#.......",
        ".......#.......", ".......#.......", "...............", "...............", "..............."});
}

// WLPA-99: a squad standing off the centre of its cell next to closed ground walks out along the path the planner built
// (the first segment used to cross the closed neighbour; the terrain row then ended the order a few units from the start).
void off_centre_start_walks() {
    sim::InlineExecutor serial;
    // 15 columns: the movement() fixture plans a route to column 12.
    auto field = make_field({"...............", "...............", "...############", "....##.........", "...............", "...............",
        "...............", "...............", "...............", "..............."});
    auto req = request(*field.terrain, 3, 3, 5, 8);
    req.start = {whole(67), whole(52)};
    LandPathArena arena;
    auto saved = movement(field, 1, 1).checkpoint();
    saved.squads[0].position = req.start;
    saved.squads[0].path = LandPathService::plan(field.occupancy, arena, req);
    saved.squads[0].next_node = 1;
    saved.squads[0].order = LandMoveOrder::following;
    expect(saved.squads[0].path.status == LandPathStatus::found, "off-centre start: the planner finds the route");
    saved.members[0].position = req.start;
    auto walking = LandMovement::from_checkpoint(saved).value();
    bool stepped = true;
    for (int tick = 0; tick < 150; ++tick) stepped &= static_cast<bool>(walking.step(field.occupancy, serial, dt));
    expect(stepped, "off-centre start: the steps succeed");
    expect(distance(req.start, walking.squads()[0].position) > whole(60), "off-centre start: the squad walks out of the stuck start");
}
void stationary_slot_recovery() {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = movement(field, 1, 9).checkpoint();
    auto& squad = saved.squads.front();
    squad.position = squad.path.nodes.back();
    squad.next_node = squad.path.nodes.size();
    squad.order = LandMoveOrder::reached;
    squad.has_mapped = true;
    for (auto& m : saved.members) {
        m.position = {squad.position.x, Fixed::from_raw(squad.position.y.raw() + m.slot.y.raw())};
    }
    // One member approaches its stationary slot across its heading at full speed.
    // With uninterrupted forward steps the target lies inside its turning circle.
    auto& member = saved.members[4];
    const auto target = member.position;
    member.position.x = Fixed::from_raw(target.x.raw() + whole(4).raw());
    member.facing = Fixed::from_ratio(1, 4).value();
    member.profile.turn_rate = Fixed::from_ratio(5, 4).value();
    member.speed = member.profile.maximum_speed;
    member.state = LandWalkState::moving;
    auto moving = LandMovement::from_checkpoint(saved).value();
    sim::InlineExecutor executor;
    for (int tick = 0; tick < 180; ++tick) {
        expect(static_cast<bool>(moving.step(field.occupancy, executor, dt)), "stationary slot recovery step");
        if (tick == 0) {
            const auto& turning = moving.members()[4];
            expect(turning.position == member.position && turning.speed == Fixed{} && turning.facing != member.facing,
                "the recovering soldier turns toward its own slot before walking");
        }
        if (tick >= 150) {
            for (std::size_t i = 0; i < saved.members.size(); ++i) {
                const auto& settled = moving.members()[i];
                const auto expected = i == 4 ? target : saved.members[i].position;
                expect(settled.position == expected && settled.speed == Fixed{} && settled.state == LandWalkState::stopped,
                    "all nine soldiers stay at rest in their own slots after recovery");
            }
        }
    }
}

// A standing soldier turns only when it is away from its place, and then towards that place. The heading of its squad is no
// reason to turn.
void standing_soldier_heading() {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = movement(field, 1, 9).checkpoint();
    auto& squad = saved.squads.front();
    squad.position = squad.path.nodes.back();
    squad.next_node = squad.path.nodes.size();
    squad.has_mapped = true;
    const auto eighth = Fixed::from_ratio(1, 8).value();
    for (auto& m : saved.members) {
        m.position = {squad.position.x, Fixed::from_raw(squad.position.y.raw() + m.slot.y.raw())};
        m.profile.turn_rate = Fixed::from_ratio(5, 4).value();
        m.speed = Fixed{};
        m.state = LandWalkState::stopped;
    }
    auto& turned = saved.members[2];
    turned.facing = eighth;
    auto& away = saved.members[4];
    const auto place = away.position;
    away.position.x = Fixed::from_raw(place.x.raw() + whole(4).raw());
    sim::InlineExecutor serial;
    for (const auto order : {LandMoveOrder::reached, LandMoveOrder::idle}) {
        saved.squads.front().order = order;
        const auto run = [&](const sim::PartitionExecutor& executor) {
            auto moving = LandMovement::from_checkpoint(saved).value();
            for (int tick = 0; tick < 90; ++tick)
                expect(static_cast<bool>(moving.step(field.occupancy, executor, dt)), "standing squad step");
            return moving.checkpoint();
        };
        const auto end = run(serial);
        expect(end.members[2].facing == eighth && end.members[2].position == turned.position,
            "a soldier in its place keeps its own heading beside a squad that faces elsewhere");
        expect(end.members[0].facing == saved.members[0].facing && end.squads.front().facing == saved.squads.front().facing,
            "nobody else turns either");
        // The place lies half a turn from the squad's heading.
        expect(std::llabs(end.members[4].facing.raw()) >= Fixed::scale / 2 - Fixed::scale / 36,
            "a soldier away from its place turns towards it and does not turn back on arrival");
        if (order == LandMoveOrder::reached) expect(end.members[4].position == place, "it walks back to its place");
        for (const unsigned workers : {1U, 2U, 4U, 8U}) {
            platform::ThreadWorkerAdapter threads(workers);
            expect(run(threads) == end, "standing soldiers turn the same at 1/2/4/8 workers");
        }
    }
}

void hover_hull_turn() {
    sim::InlineExecutor serial;
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = movement(field, 1, 1).checkpoint();
    auto& squad = saved.squads[0];
    auto& member = saved.members[0];
    const auto quarter = Fixed::from_ratio(1, 4).value();
    member.facing = squad.facing = quarter;
    squad.generic_team = true;
    squad.collision_class = units::LandCollisionGroup::none;
    auto control = LandMovement::from_checkpoint(saved).value();
    member.secondary_facing = quarter;
    member.profile.secondary_angle = quarter;
    member.profile.secondary_min = member.profile.secondary_max = Fixed::from_ratio(1, 2).value();
    member.profile.secondary_in_place = quarter;
    auto hover_tank = LandMovement::from_checkpoint(saved).value();
    expect(control.step(field.occupancy, serial, dt) && hover_tank.step(field.occupancy, serial, dt), "hover turn step");
    const auto& body = hover_tank.members()[0];
    expect(body.position == control.members()[0].position && body.facing == control.members()[0].facing
        && control.members()[0].hull_facing() == body.facing, "WLPA-102 preserves the primary path");
    expect(body.hull_facing() == sim::math::subtract(quarter, sim::math::multiply(dt, member.profile.secondary_max).value()).value(),
        "WLPA-102 moving hull consumes half the primary turn budget");
    auto restored = LandMovement::from_checkpoint(hover_tank.checkpoint()).value();
    expect(hover_tank.step(field.occupancy, serial, dt) && restored.step(field.occupancy, serial, dt)
        && hover_tank.checkpoint() == restored.checkpoint(), "WLPA-102 restore retains a partially turned hull");
    squad.generic_team = false;
    squad.collision_class = units::LandCollisionGroup::infantry;
    squad.turning = true;
    auto pivot = LandMovement::from_checkpoint(saved).value();
    expect(static_cast<bool>(pivot.step(field.occupancy, serial, dt)), "hover pivot step");
    expect(pivot.members()[0].position == member.position
        && pivot.members()[0].hull_facing() == sim::math::subtract(quarter, sim::math::multiply(dt, quarter).value()).value(),
        "WLPA-102 in-place turn uses its own coefficient at zero speed");
    squad.turning = false;
    member.facing = member.secondary_facing = squad.facing = squad.turn_start_heading = Fixed::from_ratio(-3, 8).value();
    auto reversal = LandMovement::from_checkpoint(saved).value();
    expect(static_cast<bool>(reversal.step(field.occupancy, serial, dt)), "hover reversal step");
    expect(reversal.members()[0].position == member.position
        && reversal.members()[0].hull_facing() == sim::math::add(member.facing, sim::math::multiply(dt, quarter).value()).value(),
        "WLPA-102 a cosine-limited reversal starts the hull turn before translation");

    // Redirect a moving tank. The container stops at the corner while its member still has braking speed.
    member.state = LandWalkState::moving;
    member.speed = squad.speed = whole(20);
    auto redirected = LandMovement::from_checkpoint(saved).value();
    expect(redirected.install_path(0, squad.path, saved.tick), "redirect a moving hover tank");
    expect(static_cast<bool>(redirected.step(field.occupancy, serial, dt)), "braking reversal step");
    const auto& braking = redirected.members()[0];
    expect(braking.position == member.position && braking.speed > Fixed{} && braking.speed < member.speed
        && braking.hull_facing() == reversal.members()[0].hull_facing(),
        "WLPA-102 a redirected hull starts turning on the first tick even with residual speed");

    squad.has_formation = false;
    member.position.x = sim::math::subtract(squad.position.x, whole(3)).value();
    auto trailing = LandMovement::from_checkpoint(saved).value();
    expect(trailing.install_path(0, squad.path, saved.tick) && trailing.step(field.occupancy, serial, dt),
        "redirect a vehicle trailing its path tracker");
    const auto& held = trailing.members()[0];
    expect(held.position == member.position && held.hull_facing() == braking.hull_facing(),
        "WLPA-102 a tracking offset cannot delay the first frame of a braking turn");

    squad.order = LandMoveOrder::idle;
    member.position = squad.position;
    member.state = LandWalkState::stopped;
    member.speed = squad.speed = Fixed{};
    member.profile.secondary_in_place = Fixed::from_ratio(3, 4).value();
    const auto half = Fixed::from_ratio(1, 2).value();
    squad.facing = member.facing = member.secondary_facing = Fixed::from_raw(-half.raw());
    member.profile.close_enough_angle = Fixed::from_ratio(1, 8).value();
    auto restricted = LandMovement::from_checkpoint(saved).value();
    expect(restricted.install_path(0, squad.path, saved.tick) && restricted.squads()[0].turning
        && restricted.members()[0].facing == member.facing, "WLPA-91 a restrictive start angle requires a pivot");
    expect(restricted.step(field.occupancy, serial, dt) && restricted.members()[0].position == member.position
        && restricted.members()[0].hull_facing() != member.secondary_facing,
        "WLPA-91 a restricted hover turns before it travels");

    member.profile.close_enough_angle = half;
    auto corner_saved = saved;
    auto& corner_profile = corner_saved.members[0].profile;
    corner_profile.turn_rate = Fixed::from_ratio(1, 32).value();
    corner_profile.min_speed_fraction_for_turn = whole(1);
    auto corner_path = squad.path;
    for (int repeat = 0; repeat < 2; ++repeat) {
        if (repeat) corner_path.nodes.insert(corner_path.nodes.begin() + 1, squad.position);
        auto corner = LandMovement::from_checkpoint(corner_saved).value();
        expect(corner.install_path(0, corner_path, saved.tick) && corner.squads()[0].turning,
            repeat ? "WLPA-91 a duplicate start cannot bypass the first real corner"
                   : "WLPA-91 a reversal below the minimum corner speed requires a pivot");
    }

    auto pivot_saved = saved;
    auto& pivot_profile = pivot_saved.members[0].profile;
    pivot_profile.secondary_min = pivot_profile.secondary_max = Fixed{};
    auto pivot_only = LandMovement::from_checkpoint(pivot_saved).value();
    expect(pivot_only.install_path(0, squad.path, saved.tick) && pivot_only.squads()[0].turning,
        "WLPA-102 a hull with no moving turn budget must pivot even on a permissive start");
    for (int tick = 0; tick < 32 && pivot_only.members()[0].position == member.position; ++tick) {
        const auto before = pivot_only.members()[0].hull_facing();
        expect(static_cast<bool>(pivot_only.step(field.occupancy, serial, dt)), "pivot-only turn step");
        const auto& current = pivot_only.members()[0];
        if (before != Fixed{}) {
            expect(current.position == member.position && std::abs(current.hull_facing().raw()) < std::abs(before.raw()),
                "WLPA-102 the pivot-only hull closes its yaw error at rest even after primary alignment");
        }
    }
    expect(pivot_only.members()[0].position.x > member.position.x && pivot_only.members()[0].hull_facing() == Fixed{},
        "WLPA-102 a pivot-only hull departs facing the new leg");

    // At 30 Hz either rate * dt or the subsequent coefficient product can round to zero.
    const auto tiny_pivot = [&](Fixed rate, Fixed coefficient, Fixed primary, Fixed hull) {
        pivot_profile.turn_rate = rate;
        pivot_profile.secondary_in_place = coefficient;
        pivot_saved.squads[0].facing = pivot_saved.members[0].facing = primary;
        pivot_saved.members[0].secondary_facing = hull;
        auto tiny = LandMovement::from_checkpoint(pivot_saved).value();
        expect(tiny.install_path(0, squad.path, saved.tick) && tiny.squads()[0].turning,
            "WLPA-102 a one-unit hull error still requires a pivot");
        expect(tiny.step(field.occupancy, serial, dt) && tiny.members()[0].position == member.position,
            "WLPA-102 a sub-unit pivot stays in place on its first step");
        expect(tiny.squads()[0].facing == Fixed{} && tiny.members()[0].facing == Fixed{},
            "WLPA-102 a positive primary pivot rate must advance even if rate times dt rounds to zero");
        expect(tiny.members()[0].hull_facing() == Fixed{},
            "WLPA-102 a positive hull pivot budget must advance even if either product rounds to zero");
        for (int tick = 0; tick < 3; ++tick)
            expect(static_cast<bool>(tiny.step(field.occupancy, serial, dt)), "finish sub-unit pivot");
        expect(tiny.members()[0].position.x > member.position.x, "WLPA-102 a sub-unit pivot cannot hold the vehicle forever");
    };
    const auto unit = Fixed::from_raw(1);
    tiny_pivot(whole(1), unit, Fixed{}, unit);
    tiny_pivot(unit, whole(1), Fixed{}, unit);
    tiny_pivot(unit, whole(1), Fixed::from_raw(-1), Fixed::from_raw(-1));

    auto ramp_saved = saved;
    ramp_saved.members[0].profile.secondary_min = Fixed{};
    auto ramp = LandMovement::from_checkpoint(ramp_saved).value();
    expect(ramp.install_path(0, squad.path, saved.tick) && ramp.step(field.occupancy, serial, dt),
        "accelerating hover departure");
    const auto first = half.raw() - std::abs(ramp.members()[0].hull_facing().raw());
    expect(ramp.step(field.occupancy, serial, dt)
        && first > 0 && half.raw() - std::abs(ramp.members()[0].hull_facing().raw()) > 2 * first,
        "WLPA-102 the moving turn budget grows as the hover accelerates");

    auto shallow_saved = saved;
    const auto shallow_angle = Fixed::from_ratio(1, 12).value();
    shallow_saved.squads[0].facing = shallow_saved.members[0].facing = shallow_saved.members[0].secondary_facing = shallow_angle;
    auto shallow = LandMovement::from_checkpoint(shallow_saved).value();
    expect(shallow.install_path(0, squad.path, saved.tick) && !shallow.squads()[0].turning
        && shallow.members()[0].facing == shallow_angle, "WLPA-91 a shallow departure keeps gradual primary steering");

    const auto step = sim::math::multiply(dt, member.profile.secondary_max).value();
    for (const int degrees : {90, -90, 179, -179, -180}) {
        const auto start = Fixed::from_ratio(degrees, 360).value();
        squad.facing = member.facing = member.secondary_facing = start;
        auto turn = LandMovement::from_checkpoint(saved).value();
        expect(turn.install_path(0, squad.path, saved.tick) && turn.members()[0].hull_facing() == start,
            "WLPA-102 installing a path preserves hull yaw");
        auto remaining = std::abs(start.raw());
        for (int tick = 0; tick < 32 && remaining > 0; ++tick) {
            expect(static_cast<bool>(turn.step(field.occupancy, serial, dt)), "hover arc step");
            const auto& current = turn.members()[0];
            remaining = std::max<std::int64_t>(0, remaining - step.raw());
            expect(current.position.x > member.position.x && current.position.y == member.position.y,
                "WLPA-102 a hover start travels on the new leg from the first tick");
            expect(std::abs(current.hull_facing().raw()) == remaining,
                "WLPA-102 the moving hull consumes one authored step through the full arc");
        }
        expect(remaining == 0, "hover arc reaches the requested bearing");
    }
}

void motion_inputs() {
    sim::InlineExecutor serial;
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = movement(field, 1, 1).checkpoint();
    saved.squads[0].generic_team = true;
    saved.squads[0].collision_class = units::LandCollisionGroup::none;
    saved.members[0].facing = Fixed::from_ratio(1, 4).value();
    auto moving = LandMovement::from_checkpoint(saved).value();
    expect(!moving.member_motion_inputs()[0].valid, "transient inputs are unavailable after restore");
    expect(static_cast<bool>(moving.step(field.occupancy, serial, dt)), "motion input step");
    const auto input = moving.member_motion_inputs()[0];
    expect(input.valid && input.turn_fraction_valid, "a generic-team member publishes both inputs");
    expect(input.heading_error == Fixed::from_ratio(-1, 4).value(), "heading error is the exact signed yaw to the target");
    expect(input.turn_fraction == whole(1), "a yaw beyond the budget consumes exactly the whole budget");
    for (std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto parallel_field = make_field(std::vector<std::string>(9, std::string(15, '.')));
        auto parallel = LandMovement::from_checkpoint(saved).value();
        platform::ThreadWorkerAdapter executor(workers);
        expect(static_cast<bool>(parallel.step(parallel_field.occupancy, executor, dt)), "parallel motion input step");
        expect(parallel.member_motion_inputs()[0] == input, "motion inputs match across worker counts");
    }
    const auto checkpoint = moving.checkpoint();
    auto restored = LandMovement::from_checkpoint(checkpoint).value();
    expect(!restored.member_motion_inputs()[0].valid && restored.checkpoint() == checkpoint,
        "restoring drops only transient presentation inputs");

    // LR13-09. With a saved stride the stop region depends on MOVE's
    // actual phase, including yaw spent while still accelerating.
    auto& foot = saved.members.front();
    foot.source.kind = units::LandObjectKind::vehicle;
    foot.source.locomotor = "WALK_LOCOMOTOR";
    foot.profile.walk_transition = foot.profile.start_clock = true;
    foot.state = LandWalkState::moving;
    foot.walker.frames = {30, 30, 0, 0, 0};
    foot.walker.steps = {whole(2), whole(1), {}, {}, {}};
    foot.walker.pivot_rate = whole(1);
    foot.walker.cursor = whole(29);
    for (const int sign : {-1, 1}) {
        foot.facing = Fixed::from_ratio(sign, 4).value();
        auto arc = LandMovement::from_checkpoint(saved).value();
        expect(static_cast<bool>(arc.step(field.occupancy, serial, dt)), "advance a stride on a tight turn");
        const auto& sample = arc.members().front();
        expect(sample.speed > Fixed{} && sample.speed < sample.profile.maximum_speed
            && arc.member_motion_inputs().front().turn_fraction == whole(1) && sample.walker.cursor == whole(1),
            "a full yaw step carries MOVE across the wrap even at low speed");
    }
}

// A formation member (stock vehicle) has a heading error but no turn fraction: the viewer keeps its estimate for it.
// A generic-team member held by the body-pair guard does not move, so it consumes no turn budget.
void motion_input_formation_and_revert() {
    sim::InlineExecutor serial;
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = movement(field, 1, 1).checkpoint();
    saved.members[0].facing = Fixed::from_ratio(1, 4).value();
    auto formation = LandMovement::from_checkpoint(saved).value();
    expect(static_cast<bool>(formation.step(field.occupancy, serial, dt)), "formation motion input step");
    const auto formation_input = formation.member_motion_inputs()[0];
    expect(formation_input.valid && !formation_input.turn_fraction_valid && formation_input.turn_fraction == Fixed{},
        "a formation member publishes the heading error but no turn fraction");

    const auto blocker_gap = [&](Fixed gap) {
        auto two = movement(field, 2, 1).checkpoint();
        const auto start = centre(3, 3);
        for (auto& squad : two.squads) {
            squad.generic_team = true;
            squad.collision_class = units::LandCollisionGroup::none;
        }
        auto& mover = two.squads[0]; auto& blocker = two.squads[1];
        mover.position = start; mover.order = LandMoveOrder::following; mover.next_node = 1;
        mover.path = plan(field, request(*field.terrain, 3, 3, 12, 3));
        blocker.position = {Fixed::from_raw(start.x.raw() + gap.raw()), start.y};
        blocker.order = LandMoveOrder::idle; blocker.next_node = blocker.path.nodes.size();
        auto& m = two.members[0]; auto& other = two.members[1];
        m.position = start; m.next_node = 1; m.facing = Fixed::from_ratio(1, 20).value(); m.speed = whole(30);
        m.profile.maximum_speed = whole(30); m.profile.acceleration = whole(45); m.profile.deceleration = whole(60);
        m.profile.turn_rate = whole(1); m.profile.radius = whole(3);
        m.profile.collision_class = units::LandCollisionGroup::vehicle;
        m.slot = {};
        other.position = blocker.position; other.facing = Fixed{}; other.speed = Fixed{}; other.slot = {};
        other.next_node = blocker.next_node; other.profile = m.profile;
        return LandMovement::from_checkpoint(two).value();
    };
    auto free_run = blocker_gap(whole(200));
    expect(static_cast<bool>(free_run.step(field.occupancy, serial, dt)), "unblocked generic step");
    expect(free_run.members()[0].speed > Fixed{} && free_run.member_motion_inputs()[0].turn_fraction == whole(1),
        "a moving generic member that turns at the limit publishes a full turn fraction");
    expect(free_run.remove_member(1) && free_run.members().size() == 1 && free_run.members()[0].object == 2
        && free_run.member_motion_inputs().size() == free_run.members().size(),
        "removing the first generic body leaves one motion input for the surviving member");
    auto held = blocker_gap(Fixed::from_ratio(602, 100).value());
    expect(static_cast<bool>(held.step(field.occupancy, serial, dt)), "blocked generic step");
    expect(held.members()[0].speed == Fixed{} && held.members()[0].state == LandWalkState::stopping,
        "the body-pair guard stops the member");
    const auto held_input = held.member_motion_inputs()[0];
    expect(held_input.turn_fraction_valid && held_input.turn_fraction == Fixed{},
        "a reverted member publishes a zero turn fraction that agrees with its zero speed");
}

void speed_rules() {
    expect(land_member_desired_speed(whole(10), whole(20), whole(1), false) == whole(10), "LR3-15 inclusive +1 deadband");
    expect(land_member_desired_speed(whole(10), whole(20), whole(-1), false) == whole(10), "LR3-15 inclusive -1 deadband");
    expect(land_member_desired_speed(whole(10), whole(20), whole(5), false) == whole(15), "lag blends toward member maximum");
    expect(land_member_desired_speed(whole(10), whole(20), whole(-5), false) == Fixed::from_ratio(15, 2).value(), "overshoot uses squared fraction");
    expect(land_member_desired_speed(whole(10), whole(20), whole(-10), false) == Fixed{}, "overshoot clamp reaches zero");
    expect(land_member_desired_speed(whole(10), whole(20), whole(100), true) == Fixed{}, "turn requests zero speed");
}

LandMovement::Checkpoint straggler_wait_guard(const sim::PartitionExecutor& executor, bool restore) {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto initial = movement(field, 1, 1).checkpoint();
    initial.squads[0].position = centre(5, 3);
    initial.squads[0].path = plan(field, request(*field.terrain, 5, 3, 12, 3));
    initial.members[0].position = centre(2, 3);
    initial.members[0].profile.maximum_speed = Fixed{};
    auto moving = LandMovement::from_checkpoint(initial).value();
    const auto end = initial.squads[0].path.nodes.back();
    int arrival = -1;
    for (int i = 0; i < 330; ++i) {
        expect(static_cast<bool>(moving.step(field.occupancy, executor, dt)), "straggler guard step");
        if (arrival < 0 && moving.squads()[0].position == end) arrival = i;
        if (i == 14 && restore) {
            const auto saved = moving.checkpoint();
            expect(saved.squads[0].straggler_wait_remaining < land_straggler_wait_visits,
                "straggler wait has retained qualified visits");
            expect(saved.members[0].straggler_best_lag > Fixed{}, "straggler best lag is retained");
            moving = LandMovement::from_checkpoint(saved).value();
        }
    }
    expect(moving.squads()[0].position == end, "stalled straggler releases leader through path end");
    // 30 waits, then 140 units at 20/s (210 ticks), then the end-point braking at 60/s^2 (about 5 more ticks): the walk is
    // not slowed by more than that.
    expect(arrival >= 0 && arrival <= 262, "the end-point slowdown adds only the braking tail to the released walk");
    return moving.checkpoint();
}

void straggler_near_hold_paths() {
    sim::InlineExecutor serial;
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    for (const bool corner : {false, true}) {
        auto state = movement(field, 1, 1).checkpoint();
        state.squads[0].position = centre(5, 3);
        const auto end = corner ? centre(10, 7) : centre(12, 3);
        state.squads[0].path = {LandPathStatus::found,
            corner ? std::vector<sim::math::Vec2>{centre(5, 3), centre(10, 3), end}
                   : std::vector<sim::math::Vec2>{centre(5, 3), end}, whole(200)};
        state.members[0].position = state.squads[0].position;
        state.members[0].profile.maximum_speed = Fixed{};
        auto moving = LandMovement::from_checkpoint(state).value();
        for (int i = 0; i < 500; ++i)
            expect(static_cast<bool>(moving.step(field.occupancy, serial, dt)), "near-hold straggler step");
        expect(moving.squads()[0].position == end, "near-hold straggler releases through path end, including a corner");
    }
}

void straggler_progress_guard() {
    sim::InlineExecutor serial;
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto state = movement(field, 1, 1).checkpoint();
    state.squads[0].position = centre(5, 3);
    state.squads[0].path = plan(field, request(*field.terrain, 5, 3, 12, 3));
    state.members[0].position = centre(2, 3);
    state.members[0].profile.maximum_speed = Fixed{};
    const auto start = state.squads[0].position;
    for (int i = 0; i < 45; ++i) {
        state.members[0].position.x = Fixed::from_raw(centre(2, 3).x.raw() + i * (Fixed::scale / 30));
        auto moving = LandMovement::from_checkpoint(state).value();
        expect(static_cast<bool>(moving.step(field.occupancy, serial, dt)), "catching straggler step");
        state = moving.checkpoint();
        expect(state.squads[0].position == start, "leader waits while straggler gains ground");
    }
    state.members[0].position = centre(2, 3);
    state.members[0].straggler_best_lag = Fixed::from_raw(-1);
    state.squads[0].straggler_wait_remaining = land_straggler_wait_visits;
    for (int i = 0; i < 40; ++i) {
        state.members[0].position.x = Fixed::from_raw(centre(2, 3).x.raw() + (i % 2) * (Fixed::scale / 30));
        auto moving = LandMovement::from_checkpoint(state).value();
        expect(static_cast<bool>(moving.step(field.occupancy, serial, dt)), "jittering straggler step");
        state = moving.checkpoint();
    }
    expect(state.squads[0].position != start && state.squads[0].straggler_wait_remaining == 0,
        "jitter without new progress releases the leader");
    auto spliced = LandMovement::from_checkpoint(state).value();
    const auto anchor = spliced.splice_anchor(0);
    expect(anchor.has_value(), "released moving squad has splice anchor");
    if (anchor) {
        LandPath splice{LandPathStatus::found, {*anchor, centre(12, 3)}, whole(100)};
        expect(spliced.splice_path(0, splice) == LandMovement::SpliceResult::installed, "new splice accepted after release");
        expect(spliced.squads()[0].straggler_wait_remaining == land_straggler_wait_visits
            && spliced.members()[0].straggler_best_lag == Fixed::from_raw(-1), "splice re-arms straggler guard");
    }
    auto reordered = LandMovement::from_checkpoint(state).value();
    LandPath path{LandPathStatus::found, {state.squads[0].position, centre(12, 3)}, whole(100)};
    expect(reordered.install_path(0, path, 0), "new order accepted after release");
    expect(reordered.squads()[0].straggler_wait_remaining == land_straggler_wait_visits
        && reordered.members()[0].straggler_best_lag == Fixed::from_raw(-1), "new order re-arms straggler guard");
}

void zero_heading_boundaries() {
    // Land paths are Vec2: a Z-only node is unrepresentable. Coincident planar nodes
    // are consumed before atan2 and must not change the path's eventual heading.
    std::optional<LandMovement::Checkpoint> coincident_reference, steering_reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        auto field = make_field(std::vector<std::string>(8, std::string(15, '.')));
        auto moving = movement(field, 1, 1);
        auto saved = moving.checkpoint();
        auto& squad = saved.squads.front();
        squad.path.nodes.insert(squad.path.nodes.begin() + 1, squad.position);
        moving = LandMovement::from_checkpoint(saved).value();
        expect(static_cast<bool>(moving.step(field.occupancy, executor, dt)), "FM-27: coincident land node does not abort");
        expect(moving.squads().front().next_node >= 2, "FM-27: coincident land node is consumed before heading calculation");
        expect(moving.squads().front().facing == Fixed{}, "FM-27: following positive-X land segment has zero heading");
        if (!coincident_reference) coincident_reference = moving.checkpoint();
        else expect(moving.checkpoint() == *coincident_reference, "FM-27: coincident land node agrees on 1/2/4/8 workers");

        // A legal wide map can quantize reciprocal distance to zero. The derived
        // normalized steering vector is then exactly (0,0), despite a nonzero target.
        const auto wide = whole(67108864);
        LandTerrainInput input;
        input.width = 3; input.height = 3; input.spacing = wide;
        input.heights.resize(9); input.surfaces.resize(9); input.passability.assign(9, clear);
        input.movement_masks = {{"walker", walker}};
        const auto terrain = std::make_shared<const LandTerrain>(LandTerrain::build(std::move(input)).value());
        auto grid = LandOccupancy::create(terrain, clear).value();
        const sim::math::Vec2 start{wide, wide}, target{whole(134217728), wide};
        const auto reciprocal = sim::math::divide(whole(1), wide);
        expect(reciprocal && reciprocal.value() == Fixed{}, "FM-27: wide-map steering reciprocal is exactly zero");
        LandMovement::Checkpoint state;
        LandMovingSquad team;
        team.object = 100; team.generic_team = true; team.position = start;
        team.order = LandMoveOrder::following; team.path.status = LandPathStatus::found;
        team.path.nodes = {start, target}; team.next_node = 1;
        state.squads.push_back(team);
        LandMovingMember member;
        member.object = 1; member.position = start; member.next_node = 1; member.mask = walker;
        member.facing = Fixed::from_ratio(1, 4).value();
        member.profile.maximum_speed = whole(1); member.profile.acceleration = whole(1);
        member.profile.deceleration = whole(1); member.profile.turn_rate = whole(1);
        state.members.push_back(member);
        auto zero_steering = LandMovement::from_checkpoint(state).value();
        expect(static_cast<bool>(zero_steering.step(grid, executor, whole(1))), "FM-27: zero land steering direction does not abort");
        expect(zero_steering.members().front().facing == Fixed{}, "FM-27: zero land steering direction selects exact zero heading");
        if (!steering_reference) steering_reference = zero_steering.checkpoint();
        else expect(zero_steering.checkpoint() == *steering_reference, "FM-27: zero land steering agrees on 1/2/4/8 workers");
    }
}

LandMovement::Checkpoint follow(const sim::PartitionExecutor& executor, bool restore) {
    auto field = obstacle();
    auto moving = movement(field);
    expect(walkable(field, moving.squads()[0].path, walker), "L4 provides an admitted detour");
    expect(moving.squads()[0].path.nodes.size() > 2, "obstacle requires a squad path detour");
    for (int tick = 0; tick < 1600; ++tick) {
        expect(static_cast<bool>(moving.step(field.occupancy, executor, dt)), "movement step succeeds");
        {
            // WLPA-36/69: only the container tests its centre point; a soldier has no terrain test and may clip a corner.
            const auto x = land_cell_of(moving.squads()[0].position.x, whole(20), field.columns);
            const auto y = land_cell_of(moving.squads()[0].position.y, whole(20), field.rows);
            expect(x && y && field.occupancy.admits(*x, *y, walker), "the container never commits inside the obstacle");
        }
        if (restore && (tick == 0 || tick == 19 || tick == 290 || tick == 650 || tick == 1250)) {
            const auto saved = moving.checkpoint();
            auto resumed = LandMovement::from_checkpoint(saved);
            expect(resumed && resumed->checkpoint() == saved, "every authoritative field round trips at arbitrary ticks");
            moving = std::move(*resumed);
        }
    }
    expect(moving.squads()[0].position == centre(12, 3), "squad center arrives around the wall");
    expect(moving.squads()[0].order == LandMoveOrder::reached, "arrival requires settled members, not just a completed path");
    for (const auto& m : moving.members()) {
        expect(m.speed == Fixed{} && m.state == LandWalkState::stopped, "members settle and stop");
        expect(distance(m.position, moving.squads()[0].position) <= whole(3), "members retain their formation slots");
        expect(m.source.locomotor == "synthetic-locomotor", "L2 per-member locomotor identity survives following");
    }
    return moving.checkpoint();
}

// LR13-17: the synthetic non-walker keeps its externally gated start behaviour.
// Nothing published a start gate in a live session, so a stock walker waited in `starting` for ever; the adapter now reads
// the clip and the movement keeps the clip clock itself. The result is the tick of the first displacement (0: none).
struct StartClipRun { int first_move{0}; int started_at{0}; bool arrived{}; LandMovement::Checkpoint end; };
StartClipRun start_clip_run(const sim::PartitionExecutor& executor, bool restore, bool clock, std::uint32_t ticks) {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto moving = movement(field, 1, 1);
    auto saved = moving.checkpoint();
    auto& profile = saved.members[0].profile;
    profile.walk_transition = true; profile.start_clock = clock;
    profile.start_clip_ticks = ticks;
    moving = LandMovement::from_checkpoint(saved).value();
    const auto origin = moving.squads()[0].position;
    StartClipRun run;
    for (int tick = 1; tick <= 400; ++tick) {
        expect(static_cast<bool>(moving.step(field.occupancy, executor, dt)), "start clip step");
        if (run.first_move == 0 && moving.squads()[0].position != origin) run.first_move = tick;
        if (run.started_at == 0 && moving.members()[0].state != LandWalkState::stopped && moving.members()[0].state != LandWalkState::starting)
            run.started_at = tick;
        if (restore && tick % 11 == 0) {
            const auto before = moving.checkpoint();
            auto resumed = LandMovement::from_checkpoint(before);
            expect(resumed && resumed->checkpoint() == before, "the start clip clock round trips");
            if (resumed) moving = std::move(*resumed);
        }
    }
    run.arrived = moving.squads()[0].order == LandMoveOrder::reached;
    run.end = moving.checkpoint();
    return run;
}

void start_clip_clock() {
    sim::InlineExecutor serial;
    const auto ramp = [](const sim::PartitionExecutor& executor, bool resume, bool generic) {
        auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
        auto saved = movement(field, 1, 1).checkpoint();
        auto& squad = saved.squads.front();
        squad.has_formation = false;
        squad.generic_team = generic;
        if (generic) squad.collision_class = units::LandCollisionGroup::none;
        auto& starter = saved.members.front();
        starter.source.locomotor = "WALK_LOCOMOTOR";
        starter.profile.walk_transition = starter.profile.start_clock = true;
        starter.profile.start_clip_ticks = 9;
        auto moving = LandMovement::from_checkpoint(saved).value();
        for (int tick = 1; tick <= 10; ++tick) {
            const auto prior = moving.members().front();
            expect(static_cast<bool>(moving.step(field.occupancy, executor, dt)), "walker ramp step");
            const auto& member = moving.members().front();
            expect(member.speed > prior.speed && member.position != prior.position,
                "the walker moves and accelerates before its start clip ends");
            expect(member.state == (tick <= 9 ? LandWalkState::starting : LandWalkState::moving),
                "only the clip change waits for the start clock");
            if (!generic) expect(moving.squads().front().speed == member.speed,
                "a single walker's container accelerates with the member");
            if (resume && tick == 4) moving = LandMovement::from_checkpoint(moving.checkpoint()).value();
        }
        return moving.checkpoint();
    };
    {
        auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
        auto saved = movement(field, 1, 1).checkpoint();
        auto& squad = saved.squads.front();
        auto& body = saved.members.front();
        squad.has_formation = false;
        squad.speed = body.speed = whole(3);
        body.source.locomotor = "WALK_LOCOMOTOR";
        body.state = LandWalkState::moving;
        body.profile.walk_transition = body.profile.start_clock = true;
        body.profile.close_enough_angle = Fixed::from_ratio(1, 4).value();
        body.walker.frames = {30, 30, 0, 0, 0};
        body.walker.steps = {whole(1), whole(1), {}, {}, {}};
        body.walker.pivot_rate = whole(1);
        auto moving = LandMovement::from_checkpoint(saved).value();
        const auto goal = centre(10, 6);
        expect(moving.install_path(0, {LandPathStatus::found, {body.position, goal}, distance(body.position, goal)}, 0)
            && moving.step(field.occupancy, serial, dt), "walker accepts a redirect at low speed");
        const auto& first = moving.members().front();
        expect(first.position != body.position && first.facing == dt,
            "a steady MOVE retains the full yaw budget at partial speed");
        auto clocked = saved;
        auto& vehicle = clocked.members.front();
        vehicle.source.kind = units::LandObjectKind::vehicle;
        vehicle.profile.start_clip_ticks = 12;
        vehicle.walker.pivot_ticks = {3, 16, 0, 0, 3, 3, 16, 0, 0, 3};
        for (const int sign : {-1, 1}) {
            auto state = clocked;
            auto& leader = state.squads.front();
            auto& walker = state.members.front();
            leader.speed = walker.speed = {};
            walker.state = LandWalkState::stopped;
            const auto leg = centre(6, 3 + sign * 2);
            leader.path = {LandPathStatus::found, {walker.position, leg, centre(10, 3 + sign * 3)}, whole(200)};
            auto departure = LandMovement::from_checkpoint(state).value();
            expect(static_cast<bool>(departure.step(field.occupancy, serial, dt)), "routed walker departure");
            const auto& step = departure.members().front();
            expect(step.state == LandWalkState::starting && step.transition_frame == whole(1)
                && step.speed > Fixed{} && step.position.x > walker.position.x
                && step.facing.raw() * sign > 0 && step.facing.raw() * sign < dt.raw(),
                "the first turning step advances the opening clip, body and speed-scaled yaw together");
        }
        {
            auto state = clocked;
            auto& leader = state.squads.front();
            auto& walker = state.members.front();
            leader.position = walker.position = at(128, 60);
            leader.speed = walker.speed = {};
            walker.state = LandWalkState::stopped;
            walker.profile.radius = whole(2);
            walker.profile.close_enough_angle = Fixed::from_ratio(1, 2).value();
            leader.path = {LandPathStatus::found, {leader.position, at(64, 60), at(64, 120)}, whole(124)};
            // The pad is beside the return leg and clear of the outward step.
            const LandPadBody pads[] = {{9000, at(96, 65), {}, whole(1), whole(1)}};
            auto reverse_start = LandMovement::from_checkpoint(state, pads).value();
            expect(static_cast<bool>(reverse_start.step(field.occupancy, serial, dt)), "routed reversal beside a pad");
            const auto& step = reverse_start.members().front();
            const auto hull = sim::math::sin_cos_turn(step.facing);
            const auto dx = step.position.x.raw() - walker.position.x.raw();
            const auto dy = step.position.y.raw() - walker.position.y.raw();
            expect(step.state == LandWalkState::starting && step.speed > Fixed{}
                && dx * hull.cosine.raw() + dy * hull.sine.raw() > 0
                && step.position == reverse_start.squads().front().position && reverse_start.squads().front().next_node == 1,
                "an admitted reversal travels along the hull without spending the step backward on the route");
        }
        for (const bool routed_leg : {false, true}) {
            for (const int frame : {11, 12}) {
                auto state = clocked;
                auto& leader = state.squads.front();
                auto& walker = state.members.front();
                leader.speed = walker.speed = whole(18);
                walker.state = LandWalkState::starting;
                walker.transition_frame = whole(frame);
                leader.path = {LandPathStatus::found, {walker.position, centre(6, 5)}, whole(90)};
                if (routed_leg) leader.path.nodes.push_back(centre(10, 6));
                auto handoff = LandMovement::from_checkpoint(state).value();
                expect(static_cast<bool>(handoff.step(field.occupancy, serial, dt)), "turn through the start gate");
                const auto& step = handoff.members().front();
                const auto fraction = sim::math::divide(step.speed, walker.speed_limit()).value();
                expect(step.speed > walker.speed && step.speed < walker.speed_limit(), "handoff below top speed");
                if (frame == 11) {
                    expect(step.state == LandWalkState::starting && step.transition_frame == whole(12)
                        && step.facing == sim::math::multiply(dt, fraction).value(), "last start step scales yaw by speed");
                } else {
                    expect(step.state == LandWalkState::moving && step.transition_frame == Fixed{} && step.facing == dt
                        && handoff.member_motion_inputs().front().turn_fraction == whole(1) && step.walker.move_step == whole(1),
                        "first MOVE step consumes the full turn and playback budget");
                }
            }
        }
        for (const bool resume : {false, true}) {
            auto state = clocked;
            auto& stride = state.members.front().walker;
            stride.steps[0] = whole(2);
            stride.cursor = whole(29);
            auto arc = LandMovement::from_checkpoint(state).value();
            expect(arc.install_path(0, {LandPathStatus::found, {body.position, goal}, distance(body.position, goal)}, 0)
                && arc.step(field.occupancy, serial, dt), "turn across the stop region at low speed");
            const auto& sample = arc.members().front();
            expect(sample.walker.cursor == whole(1) && sample.walker.move_step == whole(2)
                && sample.speed < whole(5) && sample.facing == dt, "yaw carries the foot past frame zero");
            if (resume) arc = LandMovement::from_checkpoint(arc.checkpoint()).value();
            const auto start = arc.squads().front().position;
            const sim::math::Vec2 west{whole(10), start.y};
            expect(arc.drop_order(0) && arc.install_path(0, {LandPathStatus::found, {start, west}, distance(start, west)}, 0)
                && arc.step(field.occupancy, serial, dt), "reverse immediately after the wrap");
            const auto& braking = arc.members().front();
            expect(braking.state == LandWalkState::stopping && braking.walker.variant == 1
                && braking.walker.cursor == whole(2) && braking.speed < braking.stop_velocity,
                "the crossed footfall admits braking and carries its offset through restore");
        }
        for (const bool within : {false, true}) {
            auto state = clocked;
            auto& stride = state.members.front().walker;
            stride.move_step = Fixed::from_ratio(1, 10).value();
            stride.cursor = Fixed::from_raw(stride.move_step.raw() + (within ? 0 : 1));
            auto slow = LandMovement::from_checkpoint(state).value();
            const auto west = at(10, 60);
            expect(slow.install_path(0, {LandPathStatus::found, {body.position, west}, distance(body.position, west)}, 0)
                && slow.step(field.occupancy, serial, dt), "reverse at the edge of a slow stride's stop window");
            expect((slow.members().front().walker.variant == 1) == within,
                "the active rate admits its exact boundary and excludes the next frame fraction");
        }
        auto corner = body.position;
        corner.y = Fixed::from_raw(corner.y.raw() + Fixed::scale / 2);
        squad.speed = body.speed = whole(12);
        auto routed = LandMovement::from_checkpoint(saved).value();
        expect(routed.install_path(0, {LandPathStatus::found, {body.position, corner, goal}, whole(200)}, 0),
            "a close waypoint lies inside the turning circle");
        for (int tick = 0; tick < 60 && routed.squads().front().next_node == 1; ++tick)
            expect(static_cast<bool>(routed.step(field.occupancy, serial, dt)), "turn along a constrained route");
        expect(routed.squads().front().next_node > 1, "a walker cannot orbit an intermediate node");
        // A straight path stays fixed as the walker swings away from it. Its
        // correction depends on cross-track error, independent of leg length.
        LandFormationSettings lane{};
        lane.speed_authored = true;
        lane.minimum_side_error = Fixed::from_ratio(1, 10).value();
        lane.maximum_side_error = whole(30);
        const auto recover = [&](int end) {
            auto state = saved;
            auto& leader = state.squads.front();
            const auto start = leader.position;
            leader.order = LandMoveOrder::following;
            leader.path = {LandPathStatus::found, {start, centre(end, 3)}, whole((end - 2) * 20)};
            leader.next_node = 1;
            leader.position.y = state.members.front().position.y = Fixed::from_raw(start.y.raw() - Fixed::scale);
            auto walk = LandMovement::from_checkpoint(std::move(state)).value();
            expect(static_cast<bool>(walk.step(field.occupancy, serial, dt, false, {}, {}, {}, nullptr, {}, {}, {}, &lane)),
                "steady walking turn accepts authored side limits");
            return walk.members().front().facing;
        };
        const auto near_yaw = recover(7);
        const auto far_yaw = recover(12);
        expect(near_yaw > Fixed::from_ratio(17, 3600).value() && near_yaw < Fixed::from_ratio(18, 3600).value()
            && std::abs(near_yaw.raw() - far_yaw.raw()) < Fixed::scale / 100000,
            "a walker corrects the same side error by 1.72 degrees on both legs");
        // A new walk almost directly behind a parked walker can land on
        // either side of the half-turn wrap after rounding the approach.
        const auto reverse = [&](Fixed offset) {
            auto state = saved;
            auto& leader = state.squads.front();
            auto& foot = state.members.front();
            leader.speed = foot.speed = {};
            leader.position = foot.position = centre(10, 3);
            foot.state = LandWalkState::stopped;
            foot.profile.close_enough_angle = Fixed::from_ratio(1, 2).value();
            auto end = centre(2, 3);
            end.y = Fixed::from_raw(end.y.raw() + offset.raw());
            leader.path = {LandPathStatus::found, {leader.position, end}, distance(leader.position, end)};
            auto walk = LandMovement::from_checkpoint(std::move(state)).value();
            expect(static_cast<bool>(walk.step(field.occupancy, serial, dt, false, {}, {}, {}, nullptr, {}, {}, {}, &lane)),
                "start a reversal after a planted arrival");
            return walk.members().front().facing;
        };
        expect(reverse(Fixed::from_ratio(-1, 100).value()) > Fixed{}
            && reverse(Fixed::from_ratio(1, 100).value()) > Fixed{},
            "near-opposite departures choose the left arc on both sides of the bearing wrap");
        expect(reverse(whole(-1)) < Fixed{} && reverse(whole(1)) > Fixed{},
            "a resolved offset behind the walker still chooses the shorter arc");

        // A new order inside braking distance still owes the old path a
        // footfall. A turn admitted while moving spends yaw during that stop.
        auto outgoing = saved;
        auto& old_leg = outgoing.squads.front();
        auto& stride = outgoing.members.front();
        old_leg.maximum_speed = stride.profile.maximum_speed = stride.speed;
        old_leg.path.nodes = {stride.position, at(41, 60)};
        old_leg.path.length = whole(1);
        stride.walker.pivot_ticks = {3, 16, 16, 16, 4, 3, 16, 16, 16, 4};
        stride.walker.frames = {30, 30, 30, 30, 0};
        stride.walker.steps = {whole(1), whole(1), whole(1), whole(1), {}};
        stride.walker.cursor = whole(18);
        // WLAB-35. The departure clip can already have speed and a
        // cursor, but only the running cycle owes a stop at a footfall.
        auto departing = outgoing;
        auto& starter = departing.members.front();
        starter.profile.start_clip_ticks = 25;
        starter.transition_frame = whole(18);
        starter.state = LandWalkState::starting;
        auto interrupted = LandMovement::from_checkpoint(departing).value();
        expect(interrupted.drop_order(0) && interrupted.turn_in_place(0, at(20, 60), whole(90)),
            "a point behind the starting scout requests a pivot");
        interrupted = LandMovement::from_checkpoint(interrupted.checkpoint()).value();
        for (int visit = 1; visit <= 3; ++visit) {
            expect(static_cast<bool>(interrupted.step(field.occupancy, serial, dt)), "advance interrupted departure");
            const auto& after = interrupted.members().front();
            expect(after.position == starter.position && after.speed == Fixed{} && !after.walker.variant
                && after.transition_frame == Fixed{} && interrupted.squads().front().speed == Fixed{},
                "the departure ends without braking on the spot");
        }
        expect(interrupted.members().front().walker.pivot.clip != 0, "the scout enters its ordinary planted turn");
        auto boundary = outgoing;
        boundary.members.front().walker.cursor = whole(20);
        auto admitted = LandMovement::from_checkpoint(std::move(boundary)).value();
        expect(admitted.drop_order(0) && admitted.turn_in_place(0, at(20, 60), whole(90)),
            "a point order is admitted on a footfall");
        expect(static_cast<bool>(admitted.step(field.occupancy, serial, dt)), "advance past the old footfall");
        expect(!admitted.members().front().walker.variant && admitted.members().front().speed < stride.speed
            && admitted.members().front().position.x > stride.position.x,
            "the admission step slows once without entering the stop clip from the old leg");
        // WLAB-35. The point replaces the path, including when it is
        // already ahead. The same stride crosses frame 20 in both cases.
        for (const auto& point : {at(20, 60), at(140, 60)}) {
            auto scout = LandMovement::from_checkpoint(outgoing).value();
            expect(scout.drop_order(0) && scout.turn_in_place(0, point, whole(90)),
                "a moving walker accepts the point without a new travel leg");
            Fixed retained;
            for (int visit = 1; visit <= 5; ++visit) {
                const auto prior_position = scout.members().front().position;
                const auto prior_speed = scout.members().front().speed;
                expect(static_cast<bool>(scout.step(field.occupancy, serial, dt)), "advance a point order");
                const auto& after = scout.members().front();
                expect(after.position.x > prior_position.x && after.position == scout.squads().front().position
                    && after.facing == stride.facing && !after.walker.pivot.clip, "the scout translates before pivoting");
                if (visit == 1) retained = after.speed;
                if (visit <= 3) expect(after.speed == retained && retained < stride.speed && !after.walker.variant,
                    "the stride retains the first reduced speed to the boundary");
                else expect(after.speed < prior_speed && after.walker.variant == 3 && after.stop_velocity == retained,
                    "the stop clip owns the retained speed and brakes from it");
                if (visit == 1 || visit == 4) scout = LandMovement::from_checkpoint(scout.checkpoint()).value();
            }
        }
        // #11841. At Y=60 the recorded position grid is 2^-18. During
        // straight braking the last two grid steps survive the speed cut.
        auto coast = outgoing;
        auto& lead = coast.squads.front();
        auto& coasting = coast.members.front();
        lead.path = {LandPathStatus::found, {lead.position, at(20, 60)}, whole(20)};
        lead.next_node = 1;
        lead.order = LandMoveOrder::following;
        lead.speed = coasting.speed = whole(12);
        coasting.profile.deceleration = whole(12);
        coasting.walker.variant = 1;
        coasting.walker.cursor = whole(2);
        coasting.walker.prior_step = {Fixed::from_ratio(2, 5).value(), Fixed::from_raw(-128)};
        auto braking = LandMovement::from_checkpoint(coast).value();
        for (int visit = 0; visit < 3; ++visit) {
            const auto prior = braking.members().front().position;
            expect(static_cast<bool>(braking.step(field.occupancy, serial, dt, false, {}, {}, {}, nullptr, {}, {}, {}, &lane)),
                "brake along the previous quantized step");
            const auto& after = braking.members().front();
            expect(after.position.x > prior.x && after.position.y.raw() == prior.y.raw() - 128
                && after.walker.prior_step.y.raw() == -128, "the shallow lateral movement survives braking and restore");
            braking = LandMovement::from_checkpoint(braking.checkpoint()).value();
        }
        auto late = LandMovement::from_checkpoint(outgoing).value();
        const auto turn_goal = centre(5, 6);
        expect(late.drop_order(0) && late.install_path(0,
            {LandPathStatus::found, {stride.position, turn_goal}, distance(stride.position, turn_goal)}, 0),
            "replace a direct leg within its braking distance");
        for (int tick = 1; tick <= 3; ++tick) {
            expect(static_cast<bool>(late.step(field.occupancy, serial, dt, false, {}, {}, {}, nullptr, {}, {}, {}, &lane)),
                "advance the outgoing foot across the redirect");
            const auto& foot = late.members().front();
            expect(foot.walker.variant == (tick == 3 ? 3 : 0), "the third stop waits for its stride boundary");
            if (tick == 1) expect(foot.facing == stride.facing && foot.position.x > stride.position.x,
                "the replacement sample travels along the old heading");
            if (tick == 1) expect(late.squads().front().path.nodes.front() == foot.position,
                "measure the replacement line after the outgoing travel sample");
            if (tick == 3) expect(foot.speed < stride.speed && foot.facing > Fixed{} && foot.walker.cursor == whole(1),
                "the third stop starts with yaw and translation");
            if (tick == 2) late = LandMovement::from_checkpoint(late.checkpoint()).value();
        }

        // #12441. A contact holds the container for one visit while the walker keeps its
        // speed in a stop clip. No order was replaced, so the walk resumes on the next visit.
        auto held = outgoing;
        held.squads.front().path = {LandPathStatus::found, {at(30, 60), centre(12, 3)}, whole(210)};
        held.squads.front().next_node = 1;
        held.squads.front().order = LandMoveOrder::following;
        held.squads.front().speed = {};
        held.members.front().state = LandWalkState::stopping;
        held.members.front().walker.variant = 1;
        held.members.front().walker.cursor = whole(2);
        auto released = LandMovement::from_checkpoint(held).value();
        expect(static_cast<bool>(released.step(field.occupancy, serial, dt, false, {}, {}, {}, nullptr, {}, {}, {}, &lane)),
            "release a walker from a contact hold");
        expect(released.members().front().state == LandWalkState::moving && !released.members().front().walker.variant
            && released.members().front().speed >= stride.speed, "a contact hold does not run out a redirect stop");

        // #12441. At a corner the container follows the path at once. The walker's
        // step stays on its hull until the hull has turned to the new segment.
        auto cornering = outgoing;
        auto& tracker = cornering.squads.front();
        auto& hull = cornering.members.front();
        // This leg's first container step rounds longer than the walker's own, so the walker cannot simply arrive on it.
        const auto diagonal = at(100, 120);
        tracker.path = {LandPathStatus::found, {hull.position, diagonal, centre(12, 6)}, whole(300)};
        tracker.next_node = 1;
        tracker.order = LandMoveOrder::following;
        tracker.maximum_speed = hull.profile.maximum_speed = whole(12);
        tracker.speed = hull.speed = whole(1);
        auto bend = LandMovement::from_checkpoint(cornering).value();
        expect(static_cast<bool>(bend.step(field.occupancy, serial, dt)), "walk into a bend");
        const auto& body_at = bend.members().front();
        const sim::math::Vec2 stepped{Fixed::from_raw(body_at.position.x.raw() - hull.position.x.raw()),
            Fixed::from_raw(body_at.position.y.raw() - hull.position.y.raw())};
        const auto travel_heading = sim::math::atan2_turn(stepped.y, stepped.x);
        const auto path_heading = sim::math::atan2_turn(whole(60), whole(60));
        expect(travel_heading && path_heading && stepped != sim::math::Vec2{}
            && body_at.facing < Fixed::from_raw(path_heading.value().raw() / 2)
            && std::abs(travel_heading.value().raw() - body_at.facing.raw()) < Fixed::scale / 360,
            "a walker in a bend steps along its hull, not sideways along the path");

        // A stop already inside the side tolerance must not twist towards
        // the nearby point or snap sideways while passing it.
        squad.speed = squad.maximum_speed = body.speed = whole(30);
        squad.path = {LandPathStatus::found, {centre(2, 3), centre(10, 3)}, whole(160)};
        body.position = squad.position = at(194, 60);
        body.position.y = squad.position.y = Fixed::from_raw(60 * Fixed::scale - Fixed::scale / 2);
        body.walker.frames = {30, 30, 30, 30, 0};
        body.walker.steps = {whole(1), whole(1), whole(1), whole(1), {}};
        body.walker.cursor = whole(20);
        auto stop = LandMovement::from_checkpoint(saved).value();
        for (int tick = 0; tick < 32; ++tick) {
            expect(static_cast<bool>(stop.step(field.occupancy, serial, dt)), "brake beside the order point");
            const auto& foot = stop.members().front();
            if (!tick) expect(foot.walker.variant == 3, "the third region owns the first braking step");
            expect(foot.facing == body.facing && foot.position.y == body.position.y,
                "braking and passing the target keep the entry heading");
        }
        expect(stop.members().front().speed == Fixed{}, "the offset stop comes to rest");

        // A 42-frame departure at 2.704 frames per tick ends after 16
        // samples. The next cycle starts at frame 2, reaching region three
        // after 197 more samples (AT-AA at 275).
        body.position = squad.position = centre(2, 3);
        body.walker.frames = {42, 42, 42, 42, 0};
        body.walker.steps.fill(Fixed::from_ratio(2704, 1000).value());
        body.walker.steps.back() = {};
        body.walker.pivot_ticks = {3, 16, 16, 16, 4, 3, 16, 16, 16, 4};
        body.walker.cursor = Fixed::from_ratio(1264, 1000).value();
        body.state = LandWalkState::starting;
        body.profile.start_clip_ticks = 16;
        body.transition_frame = whole(16);
        auto cycle = LandMovement::from_checkpoint(saved).value();
        expect(cycle.step(field.occupancy, serial, dt) && cycle.members().front().walker.cursor == whole(2),
            "a fractional departure hands the correct whole frame to MOVE");
    }
    const auto pivot = [](const sim::PartitionExecutor& executor, bool resume, bool left) {
        auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
        auto saved = movement(field, 1, 1).checkpoint();
        auto& squad = saved.squads.front();
        squad.has_formation = false;
        squad.order = LandMoveOrder::idle;
        auto& body = saved.members.front();
        body.source.locomotor = "WALK_LOCOMOTOR";
        body.profile.walk_transition = body.profile.start_clock = true;
        body.profile.start_clip_ticks = 9;
        body.profile.close_enough_angle = {};
        body.walker.frames = {30, 30, 0, 0, 0};
        body.walker.steps = {whole(1), whole(1), {}, {}, {}};
        body.walker.pivot_rate = Fixed::from_ratio(1, 2).value();
        body.walker.pivot_ticks = {3, 16, 16, 16, 4, 3, 16, 16, 16, 4};
        auto moving = LandMovement::from_checkpoint(saved).value();
        const LandPath path{LandPathStatus::found, {centre(2, 3), centre(2, left ? 7 : 1)}, whole(80)};
        auto aim = LandMovement::from_checkpoint(saved).value();
        expect(aim.turn_towards(0, path.nodes.back(), 0), "turn to an ordered target without a travel leg");
        for (int tick = 0; tick < 100 && aim.squads().front().turning; ++tick) {
            expect(static_cast<bool>(aim.step(field.occupancy, executor, dt)), "turn the planted body");
            expect(aim.squads().front().position == squad.position && aim.members().front().position == body.position,
                "a chase heading marker never becomes a travel sample");
            if (resume && tick == 6) aim = LandMovement::from_checkpoint(aim.checkpoint()).value();
        }
        expect(!aim.squads().front().turning && aim.members().front().state == LandWalkState::stopped
            && aim.members().front().speed == Fixed{} && !aim.members().front().walker.pivot.clip,
            "the last turn pose leaves a stopped walker for the next chase decision");
        expect(moving.install_path(0, path, 0), "turn clock path accepted");
        expect(moving.step(field.occupancy, executor, dt) && !moving.members().front().walker.pivot.clip
            && moving.members().front().position == body.position, "standing order precedes the first opening sample");
        for (int tick = 1; tick <= 25; ++tick) {
            const auto prior = moving.members().front().facing;
            expect(static_cast<bool>(moving.step(field.occupancy, executor, dt)), "timed pivot step");
            const auto& member = moving.members().front();
            const auto& step = member.walker.pivot;
            if (tick <= 23) {
                const auto clip = (left ? 0 : 5) + (tick <= 3 ? 1 : tick <= 19 ? 2 : 5);
                expect(step.clip == clip && member.position == body.position && member.transition_frame == Fixed{},
                    "opening, full turn and exit own the stationary interval");
                if (tick <= 3 || tick > 19) expect(member.facing == prior, "opening and exit hold body facing");
                if (tick > 3 && tick < 18) expect(left ? member.facing > prior : member.facing < prior,
                    "the full step consumes its signed stopped turn budget");
            } else expect(!step.clip && member.state == LandWalkState::starting, "turn exit hands off to the start clock");
            if (tick == 24) expect(member.position != body.position && member.transition_frame == whole(1),
                "the exit hands off directly to the first translating sample");
            if (resume && step.clip && step.clip <= body.walker.pivot_ticks.size() && (tick == 2 || tick == 9 || tick == 21)) {
                auto invalid = moving.checkpoint();
                invalid.members.front().walker.pivot.elapsed = body.walker.pivot_ticks[step.clip - 1U];
                expect(!LandMovement::from_checkpoint(invalid), "out-of-range turn progress rejected");
                moving = LandMovement::from_checkpoint(moving.checkpoint()).value();
            }
        }
        auto redirected = LandMovement::from_checkpoint(saved).value();
        expect(redirected.install_path(0, path, 0), "turn before replacing the order");
        expect(static_cast<bool>(redirected.step(field.occupancy, executor, dt)), "admit the initial turn");
        for (int tick = 1; tick <= 27; ++tick) {
            if (tick == 3) {
                const LandPath reverse{LandPathStatus::found, {centre(2, 3), centre(2, left ? 1 : 7)}, whole(80)};
                expect(redirected.install_path(0, reverse, 0), "redirect in the opening");
            }
            expect(static_cast<bool>(redirected.step(field.occupancy, executor, dt)), "redirected pivot step");
            const auto& member = redirected.members().front();
            if (tick <= 11) {
                const auto clip = tick <= 4 ? (left ? 1 : 6) : tick <= 8 ? (left ? 5 : 10) : (left ? 6 : 1);
                expect(member.walker.pivot.clip == clip && member.facing == body.facing && member.position == body.position,
                    "an interrupted opening exits on the planted side before the opposite opening");
            }
            if (tick == 12) expect(left ? member.facing < body.facing : member.facing > body.facing,
                "only the newly planted step turns toward the replacement");
        }
        auto committed = LandMovement::from_checkpoint(saved).value();
        expect(committed.install_path(0, path, 0), "turn before a same-side redirect");
        expect(static_cast<bool>(committed.step(field.occupancy, executor, dt)), "admit the same-side turn");
        for (int tick = 1; tick <= 24; ++tick) {
            if (tick == 6) {
                const LandPath behind{LandPathStatus::found, {centre(2, 3), centre(1, left ? 4 : 2)}, whole(40)};
                expect(committed.drop_order(0) && committed.install_path(0, behind, 0), "replace during full step");
                if (resume) committed = LandMovement::from_checkpoint(committed.checkpoint()).value();
            }
            const auto prior = committed.members().front().facing;
            expect(static_cast<bool>(committed.step(field.occupancy, executor, dt)), "finish the committed step");
            if (tick >= 20) expect(committed.members().front().facing == prior, "interrupted exit holds the last step pose");
            if (tick == 24 && resume) committed = LandMovement::from_checkpoint(committed.checkpoint()).value();
            if (tick >= 6) expect(committed.members().front().walker.pivot.clip ==
                (tick < 20 ? (left ? 2 : 7) : (left ? 5 : 10)), "exit the old step before reopening on the same side");
        }
        // The session drops the old order before installing a lone walker's replacement.
        squad.speed = body.speed = whole(12);
        body.state = LandWalkState::moving;
        auto rolling = LandMovement::from_checkpoint(saved).value();
        expect(rolling.drop_order(0) && rolling.install_path(0, path, 0), "replace a moving order");
        bool planted = false;
        for (int tick = 1; tick <= 40; ++tick) {
            expect(static_cast<bool>(rolling.step(field.occupancy, executor, dt)), "braking before pivot");
            const auto& member = rolling.members().front();
            expect(!rolling.squads().front().turning || member.walker.pivot.clip,
                "the first stationary tick already owns a signed opening");
            if (tick == 1) expect(member.position.x > body.position.x && member.walker.variant,
                "braking step travels on the outgoing heading");
            expect(member.facing == body.facing, "no pivot yaw during the braking step or opening");
            if (member.walker.pivot.clip) {
                expect(!member.walker.variant && member.speed == Fixed{}, "pivot begins after planting");
                planted = true;
                break;
            }
            if (resume && tick == 4) rolling = LandMovement::from_checkpoint(rolling.checkpoint()).value();
        }
        expect(planted, "a braking stride cannot consume the replacement destination");
        // A redirect late in the last region must finish MOVE, then enter
        // the first end clip with the new stride's phase, not the old offset.
        squad.maximum_speed = body.profile.maximum_speed = body.speed;
        body.walker.frames = {32, 32, 32, 32, 32};
        body.walker.steps.fill(whole(1));
        body.walker.cursor = whole(30);
        auto late = LandMovement::from_checkpoint(saved).value();
        expect(late.drop_order(0) && late.install_path(0, path, 0), "replace late in the fourth region");
        for (int tick = 1; tick <= 4; ++tick) {
            const auto prior = late.members().front().position;
            expect(static_cast<bool>(late.step(field.occupancy, executor, dt)), "sample the stride boundary");
            const auto& member = late.members().front();
            expect(member.position.x > prior.x && member.facing == body.facing, "travel through braking without yaw");
            expect(member.walker.variant == (tick < 3 ? 0 : 1) && member.walker.cursor == whole((30 + tick) % 32),
                "wrap the stride before selecting the stop and advance its first frame");
            if (resume && tick == 2) late = LandMovement::from_checkpoint(late.checkpoint()).value();
        }
        return moving.checkpoint();
    };
    const auto left_pivot = pivot(serial, false, true), right_pivot = pivot(serial, false, false);
    const auto stride = [](const sim::PartitionExecutor& executor, bool resume) {
        auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
        auto saved = movement(field, 1, 1).checkpoint();
        auto& squad = saved.squads.front();
        squad.has_formation = false;
        squad.order = LandMoveOrder::idle;
        auto& body = saved.members.front();
        body.source.locomotor = "WALK_LOCOMOTOR";
        body.profile.walk_transition = body.profile.start_clock = true;
        body.profile.start_clip_ticks = 9;
        body.profile.close_enough_angle = {};
        body.walker.frames = {30, 30, 30, 30, 0};
        body.walker.steps = {whole(1), whole(1), whole(1), whole(1), {}};
        body.walker.pivot_rate = Fixed::from_ratio(1, 2).value();
        auto moving = LandMovement::from_checkpoint(saved).value();
        const LandPath path{LandPathStatus::found, {centre(2, 3), centre(2, 7)}, whole(80)};
        expect(moving.install_path(0, path, 0), "pivot path installed");
        bool launched = false, braking = false, settled = false;
        std::uint8_t variant = 0;
        for (int tick = 1; tick <= 360; ++tick) {
            expect(static_cast<bool>(moving.step(field.occupancy, executor, dt)), "stride step");
            const auto& member = moving.members().front();
            if (tick <= 14) expect(member.position == body.position && member.transition_frame == Fixed{}
                && moving.squads().front().turning, "the stopped turn budget owns the pivot before start");
            if (!launched && member.position != body.position) {
                launched = true;
                expect(member.state == LandWalkState::starting, "pivot exits into an accelerating start");
            }
            if (member.walker.variant) {
                expect(member.state == LandWalkState::stopping && member.stop_velocity > Fixed{},
                    "braking retains its entry velocity");
                if (!braking) {
                    variant = member.walker.variant;
                    braking = true;
                    auto invalid = moving.checkpoint();
                    invalid.members.front().walker.variant = 5;
                    expect(!LandMovement::from_checkpoint(invalid), "invalid stride index rejected");
                    if (resume) moving = LandMovement::from_checkpoint(moving.checkpoint()).value();
                } else expect(variant == member.walker.variant, "stop clip stays on its admitted stride region");
            } else if (braking && member.state == LandWalkState::stopped) {
                settled = true;
                break;
            }
        }
        expect(launched && braking && settled, "pivot, launch, brake and plant both feet");
        return moving.checkpoint();
    };
    // A final path node can fall inside the last step. The walker carries its
    // motion across the node, then settles without walking back to the marker.
    const auto coast = [](const sim::PartitionExecutor& executor, bool resume) {
        auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
        auto saved = movement(field, 1, 1).checkpoint();
        auto& squad = saved.squads.front();
        auto& body = saved.members.front();
        squad.has_formation = false;
        squad.speed = body.speed = whole(12);
        body.source.locomotor = "WALK_LOCOMOTOR";
        body.state = LandWalkState::moving;
        body.profile.walk_transition = body.profile.start_clock = true;
        body.walker.frames = {30, 30, 30, 30, 0};
        body.walker.steps = {whole(1), whole(1), whole(1), whole(1), {}};
        auto goal = body.position;
        goal.x = Fixed::from_raw(goal.x.raw() + Fixed::scale / 8);
        squad.path = {LandPathStatus::found, {body.position, goal}, whole(1)};
        auto moving = LandMovement::from_checkpoint(saved).value();
        for (int tick = 0; tick < 50; ++tick) {
            const auto prior = moving.members().front().position;
            expect(static_cast<bool>(moving.step(field.occupancy, executor, dt)), "braking across a final node");
            const auto& member = moving.members().front();
            expect(member.position.x >= prior.x && member.position.x > goal.x, "no snap to the goal during braking");
            if (tick == 1) expect(member.walker.cursor == whole(1), "a slow approach keeps the authored stop rate");
            if (tick == 0) {
                expect(member.walker.variant == 1 && member.speed < body.speed && member.speed > Fixed{},
                    "the last step starts at the admitted region and retains forward speed");
                if (resume) moving = LandMovement::from_checkpoint(moving.checkpoint()).value();
            }
        }
        expect(moving.members().front().state == LandWalkState::stopped
            && moving.squads().front().order == LandMoveOrder::reached, "a completed braking step releases the order");
        return moving.checkpoint();
    };
    // At twelve units/s, braking at sixty loses two units/s per tick.
    // The continuous horizon is 1.2 units but the discrete coast covers just 1.0.
    {
        auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
        auto saved = movement(field, 1, 1).checkpoint();
        auto& squad = saved.squads.front();
        auto& body = saved.members.front();
        squad.has_formation = false;
        squad.speed = body.speed = whole(12);
        body.source.locomotor = "WALK_LOCOMOTOR";
        body.state = LandWalkState::moving;
        body.profile.walk_transition = body.profile.start_clock = true;
        body.walker.frames = {30, 30, 30, 30, 0};
        body.walker.steps = {whole(1), whole(1), whole(1), whole(1), {}};
        auto goal = body.position;
        goal.x = Fixed::from_raw(goal.x.raw() + Fixed::scale * 9 / 8);
        squad.path = {LandPathStatus::found, {body.position, goal}, whole(2)};
        auto moving = LandMovement::from_checkpoint(saved).value();
        for (int tick = 0; tick < 40; ++tick)
            expect(static_cast<bool>(moving.step(field.occupancy, serial, dt)), "near-horizon brake");
        const auto& settled = moving.members().front();
        expect(settled.position.x >= goal.x && settled.position.y == goal.y && distance(settled.position, goal) < whole(1)
            && settled.state == LandWalkState::stopped, "a discrete brake reaches the order before releasing the stride");
    }
    const auto redirect = [](const sim::PartitionExecutor& executor, bool resume) {
        auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
        auto saved = movement(field, 1, 1).checkpoint();
        auto& squad = saved.squads.front();
        auto& body = saved.members.front();
        squad.has_formation = false;
        squad.speed = body.speed = body.profile.maximum_speed = whole(20);
        body.source.locomotor = "WALK_LOCOMOTOR";
        body.state = LandWalkState::moving;
        body.profile.walk_transition = body.profile.start_clock = true;
        body.profile.close_enough_angle = Fixed::from_ratio(1, 4).value();
        body.walker.frames = {12, 12, 12, 12, 0};
        body.walker.steps = {whole(1), whole(1), whole(1), whole(1), {}};
        auto moving = LandMovement::from_checkpoint(saved).value();
        auto sharp = LandMovement::from_checkpoint(saved).value();
        const auto behind = centre(1, 5);
        expect(sharp.install_path(0, {LandPathStatus::found, {body.position, behind}, distance(body.position, behind)}, 0)
            && sharp.step(field.occupancy, executor, dt), "moving turn back accepted");
        const auto& first = sharp.members().front();
        expect(first.hull_facing() != body.hull_facing() && first.position.x > body.position.x
            && first.speed < body.speed && sharp.squads().front().next_node == 1,
            "a sharp redirect yaws and brakes on the first step without consuming its destination");
        const auto travel_angle = sim::math::atan2_turn(Fixed::from_raw(first.position.y.raw() - body.position.y.raw()),
            Fixed::from_raw(first.position.x.raw() - body.position.x.raw()));
        expect(travel_angle && travel_angle.value() > body.facing && travel_angle.value() < first.facing,
            "the braking step travels between the incoming and outgoing bearings");
        const auto goal = centre(4, 5);
        expect(moving.drop_order(0) && moving.install_path(0,
            {LandPathStatus::found, {body.position, goal}, distance(body.position, goal)}, 0),
            "a lone walker redirects from its current position");
        bool braked = false;
        for (int tick = 1; tick <= 135; ++tick) {
            expect(static_cast<bool>(moving.step(field.occupancy, executor, dt)), "redirect through braking");
            const auto& member = moving.members().front();
            if (tick == 1) expect(member.hull_facing() != body.hull_facing(),
                "a moving walker begins turning on the replacement tick");
            if (!braked && member.walker.variant && distance(member.position, goal) < whole(5)) {
                braked = true;
                expect(member.stop_velocity > member.speed && member.speed > Fixed{}, "redirect brakes while translating");
                if (resume) moving = LandMovement::from_checkpoint(moving.checkpoint()).value();
            }
        }
        const auto& settled = moving.members().front();
        expect(braked && settled.state == LandWalkState::stopped && distance(settled.position, goal) < whole(4)
            && moving.squads().front().order == LandMoveOrder::reached, "redirect settles near the new goal on time");
        return moving.checkpoint();
    };
    {
        auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
        auto saved = movement(field, 1, 1).checkpoint();
        auto& squad = saved.squads.front();
        auto& body = saved.members.front();
        squad.has_formation = false;
        squad.next_node = squad.path.nodes.size();
        body.state = LandWalkState::stopping;
        body.profile.walk_transition = true;
        body.walker.frames = {12, 12, 0, 0, 0};
        body.walker.steps = {whole(1), whole(1), {}, {}, {}};
        body.walker.variant = 1;
        body.position.y = Fixed::from_raw(body.position.y.raw() + Fixed::scale / 1024);
        auto moving = LandMovement::from_checkpoint(saved).value();
        expect(static_cast<bool>(moving.step(field.occupancy, serial, dt)) && moving.members().front().facing == body.facing,
            "a sub-progress correction at the last node cannot jerk the planted walker sideways");
        squad.order = LandMoveOrder::reached;
        body.state = LandWalkState::stopped;
        body.walker.variant = 0;
        body.walker.pivot_rate = whole(1);
        body.profile.start_clock = true;
        body.profile.start_clip_ticks = 9;
        auto settled = LandMovement::from_checkpoint(saved).value();
        for (int tick = 0; tick < 60; ++tick) {
            expect(static_cast<bool>(settled.step(field.occupancy, serial, dt)), "step after a planted arrival");
            const auto& walker = settled.members().front();
            expect(walker.state == LandWalkState::stopped && walker.position == body.position
                && walker.facing == body.facing && walker.transition_frame == Fixed{},
                "a rounding-sized slot error after arrival must not restart the walker");
        }
    }
    {
        auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
        auto saved = movement(field, 1, 1).checkpoint();
        auto& squad = saved.squads.front();
        auto& body = saved.members.front();
        squad.has_formation = false;
        squad.speed = body.speed = body.profile.maximum_speed = whole(20);
        body.source.locomotor = "WALK_LOCOMOTOR";
        body.state = LandWalkState::moving;
        body.profile.walk_transition = body.profile.start_clock = true;
        body.profile.start_clip_ticks = 12;
        body.profile.close_enough_angle = Fixed::from_ratio(1, 2).value();
        body.walker.frames = {12, 12, 12, 12, 0};
        body.walker.steps = {whole(1), whole(1), whole(1), whole(1), {}};
        auto old_goal = body.position;
        old_goal.x = Fixed::from_raw(old_goal.x.raw() + whole(10).raw());
        squad.path = {LandPathStatus::found, {body.position, old_goal}, whole(10)};
        squad.speed = body.speed = {};
        body.state = LandWalkState::stopped;
        squad.order = LandMoveOrder::idle;
        auto start = LandMovement::from_checkpoint(saved).value();
        const auto behind = centre(1, 3);
        expect(start.install_path(0, {LandPathStatus::found, {body.position, behind}, whole(20)}, 0),
            "rearward start accepted");
        expect(static_cast<bool>(start.step(field.occupancy, serial, dt)) && start.members().front().position.x > body.position.x
            && start.squads().front().next_node == 1, "first reverse step follows the body without consuming the goal");
    }
    const auto redirected = redirect(serial, false);
    const auto stopped = coast(serial, false);
    const auto planted = stride(serial, false);
    const auto single = ramp(serial, false, false);
    const auto team = ramp(serial, false, true);
    // A wait of 29 logical frames (a one second clip, one frame short): the first displacement is on the 30th step.
    const auto clip = start_clip_run(serial, false, true, 29);
    expect(clip.first_move >= 29 && clip.first_move <= 31,
        "a Walk_Transition member holds the walk while its start clip plays, then walks (first displacement near tick 30)");
    expect(clip.started_at >= 29 && clip.started_at <= 31 && clip.arrived, "the member leaves starting when the clip is almost finished and the walk completes");
    const auto fast = start_clip_run(serial, false, true, 9);
    expect(fast.first_move >= 9 && fast.first_move <= 11, "a shorter wait (a faster playback) starts earlier");
    const auto none = start_clip_run(serial, false, true, 0);
    expect(none.first_move >= 1 && none.first_move <= 2, "a model without a MOVESTART clip has nothing to wait for");
    const auto held = start_clip_run(serial, false, false, 29);
    expect(held.first_move == 0 && !held.arrived, "without the adapter's clock only a published gate opens the start (hand-built profile)");
    expect(start_clip_run(serial, true, true, 29).end == clip.end, "save/restore through the start clip continues identically");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        expect(redirect(threads, true) == redirected, "redirect through braking survives restore on every worker count");
        expect(pivot(threads, true, true) == left_pivot && pivot(threads, true, false) == right_pivot,
            "both pivot directions resume through all phases on every worker count");
        expect(coast(threads, true) == stopped, "post-node braking resumes identically on every worker count");
        expect(stride(threads, true) == planted, "a mid-stop restore keeps the same halt on every worker count");
        expect(ramp(threads, true, false) == single && ramp(threads, true, true) == team,
            "walker acceleration survives restore and agrees across worker counts");
        expect(start_clip_run(threads, true, true, 29).end == clip.end, "the start clip walk equals on 1/2/4/8 workers");
    }
    test_support::ReverseOrderExecutor reverse(8);
    expect(start_clip_run(reverse, true, true, 29).end == clip.end, "the start clip walk equals with reverse partitions");
}

// LC-31: an ability can hold a walker that is at rest while its stop clip still runs. The hold stands only around the
// movement step, so an order given before it is accepted. The turn has to wait for the end of the clip: a state with
// both clips is refused, by a restore and by the next death of any unit.
struct HeldTurn {
    LandMovement::Checkpoint end;
    int accepted{-1}, opened{-1}; // the tick of the order, and of the first turn pose
};
LandMovement::Checkpoint walker_and_bystander(const Field& field) {
    auto saved = movement(field, 2, 1).checkpoint();
    for (std::size_t i = 0; i < 2; ++i) {
        auto& squad = saved.squads[i];
        auto& body = saved.members[i];
        squad.has_formation = false; squad.path = {}; squad.next_node = 0; squad.order = LandMoveOrder::idle;
        squad.collision_class = body.profile.collision_class = units::LandCollisionGroup::none;
        if (i) squad.position = centre(12, 7);
        body.slot = {}; body.position = squad.position;
    }
    auto& body = saved.members.front();
    body.source.locomotor = "WALK_LOCOMOTOR";
    body.profile.walk_transition = body.profile.start_clock = true;
    body.profile.start_clip_ticks = 9;
    body.profile.close_enough_angle = {};
    body.walker.frames = {30, 30, 30, 30, 0};
    body.walker.steps = {whole(1), whole(1), whole(1), whole(1), {}};
    body.walker.pivot_rate = Fixed::from_ratio(1, 2).value();
    body.walker.pivot_ticks = {3, 16, 16, 16, 4, 3, 16, 16, 16, 4};
    return saved;
}
bool held_step(LandMovement& moving, Field& field, const sim::PartitionExecutor& executor, bool held) {
    const auto object = moving.members().front().object;
    auto gates = moving.members().front().gates;
    gates.animation_prevents_movement = held;
    bool done = moving.set_gates(object, gates);
    done = moving.step(field.occupancy, executor, dt) && done;
    gates.animation_prevents_movement = false;
    return moving.set_gates(object, gates) && done;
}
// `release`: held steps after the order. Zero is a free walker.
HeldTurn held_walker_turn(const sim::PartitionExecutor& executor, int release) {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = walker_and_bystander(field);
    auto& squad = saved.squads.front();
    auto& body = saved.members.front();
    squad.speed = body.speed = whole(10);
    body.state = LandWalkState::moving;
    squad.path = {LandPathStatus::found, {centre(2, 3), centre(12, 3)}, whole(200)};
    squad.next_node = 1; squad.order = LandMoveOrder::following;
    const auto bystander = saved.members.back().object;
    auto moving = LandMovement::from_checkpoint(saved).value();
    HeldTurn result;
    for (int tick = 0; tick < 120; ++tick) {
        if (tick == 2) expect(moving.drop_order(0), "stop the walker");
        if (tick > 2 && result.accepted < 0 && moving.squads().front().speed == Fixed{}
            && moving.members().front().speed == Fixed{}) {
            expect(moving.members().front().walker.variant != 0, "the walker is at rest before its stop clip ends");
            expect(moving.turn_towards(0, at(40, 110), moving.state().tick), "the turn on the spot is accepted");
            result.accepted = tick;
        }
        const bool held = result.accepted >= 0 && tick < result.accepted + release;
        const auto prior = moving.squads().front().facing;
        expect(held_step(moving, field, executor, held), "step the stop and the turn");
        const auto& walker = moving.members().front().walker;
        expect(!walker.pivot.clip || !walker.variant, "a turn clip never runs together with a stop clip");
        if (walker.variant) expect(moving.squads().front().facing == prior, "no turn during the stop clip");
        if (result.opened < 0 && walker.pivot.clip) result.opened = tick;
        if (result.accepted >= 0) {
            if (tick == result.accepted) expect(moving.remove_member(bystander), "another unit can die in the window");
            auto restored = LandMovement::from_checkpoint(moving.checkpoint());
            expect(static_cast<bool>(restored), "the state can be restored in the window");
            if (!restored) break;
            moving = std::move(*restored);
            // The session drops the order here, before the first step towards the heading marker.
            if (result.opened >= 0 && !moving.squads().front().turning) break;
        }
    }
    expect(result.accepted >= 0 && result.opened >= 0 && !moving.squads().front().turning
        && !moving.members().front().walker.pivot.clip && moving.squads().front().facing > Fixed{},
        "the walker completes the turn");
    result.end = moving.checkpoint();
    return result;
}
// The same window with a new route: the last whole stop sample is already planted, but a fraction of the clip is left.
void held_walker_route() {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    sim::InlineExecutor serial;
    for (const bool held : {false, true}) {
        auto saved = walker_and_bystander(field);
        auto& body = saved.members.front();
        body.state = LandWalkState::stopping;
        body.stop_velocity = whole(10);
        body.walker.variant = 1;
        body.walker.cursor = Fixed::from_ratio(57, 2).value();
        const auto bystander = saved.members.back().object;
        auto moving = LandMovement::from_checkpoint(saved).value();
        expect(moving.install_path(0, {LandPathStatus::found, {centre(2, 3), centre(2, 7)}, whole(80)}, 0),
            "a route behind the shoulder is accepted at rest");
        expect(held_step(moving, field, serial, held), "step the end of the stop clip");
        const auto& walker = moving.members().front().walker;
        expect(!walker.variant && (walker.pivot.clip != 0) == !held, "only a free walker opens the turn at the last stop sample");
        expect(moving.remove_member(bystander) && LandMovement::from_checkpoint(moving.checkpoint()),
            "a death and a restore are accepted beside the new route");
        expect(held_step(moving, field, serial, held) && moving.members().front().walker.pivot.clip,
            "the turn is open one step later");
    }
}
void held_walker_turns() {
    sim::InlineExecutor serial;
    const auto free = held_walker_turn(serial, 0), brief = held_walker_turn(serial, 3), whole_clip = held_walker_turn(serial, 60);
    expect(free.opened == free.accepted, "a free walker opens its turn on the tick of the order");
    expect(brief.opened == brief.accepted + 3, "a hold that ends inside the stop clip opens the turn on the next step");
    expect(whole_clip.opened > whole_clip.accepted + 3 && whole_clip.opened < whole_clip.accepted + 60,
        "under a longer hold the turn opens when the stop clip is over");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        expect(held_walker_turn(threads, 0).end == free.end && held_walker_turn(threads, 60).end == whole_clip.end,
            "the held turn is the same on every worker count");
    }
    held_walker_route();
}

void lifecycle_and_gates() {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto moving = movement(field, 1, 1);
    sim::InlineExecutor executor;
    auto saved = moving.checkpoint();
    saved.squads[0].following_start = 3;
    saved.members[0].profile.walk_transition = true;
    saved.members[0].profile.turn_rate = Fixed::from_ratio(1, 4).value();
    moving = LandMovement::from_checkpoint(saved).value();
    for (int i = 0; i < 3; ++i) expect(static_cast<bool>(moving.step(field.occupancy, executor, dt)), "future start step");
    expect(moving.members()[0].position == saved.members[0].position, "LR1-18 future following-start prevents movement");
    expect(static_cast<bool>(moving.step(field.occupancy, executor, dt)), "start equality");
    expect(moving.members()[0].state == LandWalkState::starting && moving.members()[0].speed == Fixed{}, "walk start retained without a fabricated duration");
    LandMotionGates gates;
    gates.start_almost_finished = true;
    expect(moving.set_gates(1, gates), "publish start-clip admission");
    expect(moving.set_animation_progress(1, whole(7), whole(9)), "retain animation phase inputs");
    expect(static_cast<bool>(moving.step(field.occupancy, executor, dt)), "start admitted");
    expect(moving.members()[0].speed > Fixed{} && moving.members()[0].speed < whole(20), "LR3-14 acceleration does not copy parent speed");
    expect(moving.yield(0, 99, 20), "explicit yield admission");
    for (int i = 0; i < 50; ++i) expect(static_cast<bool>(moving.step(field.occupancy, executor, dt)), "yielded visits");
    expect(moving.squads()[0].order == LandMoveOrder::yielded, "no fixed-tick stall timeout");
    expect(!moving.observe_progress(0, 98, 21) && !moving.observe_progress(0, 99, 20), "wrong blocker or no progress cannot recover");
    expect(moving.observe_progress(0, 99, 21), "observed blocker progress admits recovery");
    const auto recovered = moving.checkpoint();
    moving = LandMovement::from_checkpoint(recovered).value();
    expect(moving.checkpoint() == recovered && moving.squads()[0].order == LandMoveOrder::recovering, "yield identities/recovery round trip");
    expect(moving.drop_order(0), "explicit contact order-drop seam");
    for (int i = 0; i < 50; ++i) expect(static_cast<bool>(moving.step(field.occupancy, executor, dt)), "dropped visits");
    expect(moving.squads()[0].order == LandMoveOrder::dropped, "dropped order never auto-reissues");
    auto replacement = request(*field.terrain, 2, 3, 12, 3);
    replacement.start = moving.squads()[0].position;
    expect(moving.install_path(0, plan(field, replacement), 0), "replacement path explicitly restores following");
    expect(moving.set_walk_state(1, LandWalkState::deploying), "deploy state seam");
    const auto position = moving.members()[0].position;
    expect(static_cast<bool>(moving.step(field.occupancy, executor, dt)), "deploy gate");
    expect(moving.members()[0].position == position && moving.members()[0].state == LandWalkState::deploying, "deployment waits for authoritative animation completion");
    gates.deployment_almost_finished = true; gates.turret_aligned = false;
    expect(moving.set_gates(1, gates), "turret gate input");
    expect(static_cast<bool>(moving.step(field.occupancy, executor, dt)), "turret blocked");
    expect(moving.members()[0].state == LandWalkState::deploying, "unaligned turret keeps deployment blocked");
    gates.turret_aligned = true;
    expect(moving.set_gates(1, gates), "turret aligned");
    expect(static_cast<bool>(moving.step(field.occupancy, executor, dt)), "deployment completion");
    expect(moving.members()[0].state == LandWalkState::deployed, "deployment completion is explicit");
    saved = moving.checkpoint(); saved.members[0].object = saved.squads[0].object;
    expect(!LandMovement::from_checkpoint(saved), "duplicate object IDs refused");
    saved = moving.checkpoint(); saved.squads[0].next_node = saved.squads[0].path.nodes.size() + 1;
    expect(!LandMovement::from_checkpoint(saved), "out-of-range restored tracker refused");
}

void neighbour_contract() {
    LandNeighbours index;
    constexpr std::size_t count = 800;
    index.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        const auto x = static_cast<std::int64_t>(i % 40) * 16 - 320;
        const auto y = static_cast<std::int64_t>(i / 40) * 16 - 160;
        // Negative coordinates, cell-edge crossings, unequal radii and reversed sweeps.
        index.bodies[i] = {at(x, y), at(x + static_cast<std::int64_t>(i % 13) - 6,
            y + static_cast<std::int64_t>(i % 7) - 3), whole(static_cast<std::int64_t>(i % 4))};
    }
    index.build(whole(1));
    expect(index.safe(), "ordinary signed swept bounds use the neighbour index");
    std::vector<std::size_t> candidates;
    std::size_t work = 0;
    for (std::size_t i = 0; i < count; ++i) {
        index.query(i, candidates);
        work += candidates.size();
        expect(std::is_sorted(candidates.begin(), candidates.end())
            && std::adjacent_find(candidates.begin(), candidates.end()) == candidates.end(),
            "neighbour queries return unique ascending ranks");
        const auto& a = index.bodies[i];
        for (std::size_t j = 0; j < count; ++j) {
            if (i == j) continue;
            const auto& b = index.bodies[j];
            const auto overlap = [](Fixed a0, Fixed a1, Fixed ar, Fixed b0, Fixed b1, Fixed br) {
                return std::min(a0.raw(), a1.raw()) - ar.raw() <= std::max(b0.raw(), b1.raw()) + br.raw()
                    && std::min(b0.raw(), b1.raw()) - br.raw() <= std::max(a0.raw(), a1.raw()) + ar.raw();
            };
            if (overlap(a.from.x, a.to.x, a.radius, b.from.x, b.to.x, b.radius)
                && overlap(a.from.y, a.to.y, a.radius, b.from.y, b.to.y, b.radius))
                expect(std::binary_search(candidates.begin(), candidates.end(), j), "no intersecting swept boxes lost at bucket boundaries");
        }
    }
    expect(work < count * 8, "sparse 800-member fixture keeps candidate work linear within budget");
    // Tiny geometry must retain the full scan's rounded-to-zero squared distances.
    index.resize(2);
    index.bodies[0] = {at(0, 0), at(0, 0), Fixed::from_raw(1)};
    index.bodies[1] = {{Fixed::from_raw(1000), {}}, {Fixed::from_raw(1000), {}}, Fixed::from_raw(1)};
    index.build(whole(1)); index.query(0, candidates);
    expect(candidates == std::vector<std::size_t>{1}, "broad phase preserves sub-square-root-quantum contacts");
    index.bodies[1].present = false;
    index.build(whole(1)); index.query(0, candidates);
    expect(candidates.empty(), "discovery excludes members absent from committed occupancy");
    index.bodies[1].from.x = Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
    index.build(whole(1));
    expect(!index.safe(), "extreme arithmetic keeps the original full-scan diagnostic path");
}

// WLPA-88/89: a squad that is walking keeps walking through a re-order. The new path (searched from the node the squad
// finishes its segment at) is spliced in behind it; a first corner beyond the smooth-start gate is refused untouched.
LandMovement::Checkpoint reorder_splice(const sim::PartitionExecutor& executor, bool restore) {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto moving = movement(field, 1, 3);
    const auto reload = [&] { if (restore) moving = LandMovement::from_checkpoint(moving.checkpoint()).value(); };
    for (int i = 0; i < 10; ++i) {
        expect(static_cast<bool>(moving.step(field.occupancy, executor, dt)), "walk before the re-order");
        reload();
    }
    expect(moving.squads()[0].speed > Fixed{}, "the squad is translating before the re-order");
    const auto anchor = moving.bounded_splice_anchor(0);
    if (anchor) moving.cut_splice_anchor(0, *anchor);
    expect(anchor && *anchor == moving.squads()[0].path.nodes[moving.squads()[0].next_node],
        "WLPA-88 the anchor is the node that ends the current segment");
    if (!anchor) return moving.checkpoint();
    // The search runs from the anchor while the squad keeps walking; the anchor holds until it is reached.
    auto replacement = request(*field.terrain, 12, 3, 12, 7);
    replacement.start = *anchor;
    const auto path = plan(field, replacement);
    expect(path.status == LandPathStatus::found && path.nodes.front() == *anchor, "the replacement starts at the anchor");
    for (int i = 0; i < 5; ++i) {
        expect(static_cast<bool>(moving.step(field.occupancy, executor, dt)), "walk during the search");
        expect(moving.squads()[0].speed > Fixed{} && moving.splice_anchor(0) == anchor, "no stop while the re-order is searched");
        reload();
    }
    // A path that does not start at the anchor, or one for a squad with no anchor, is refused with no change.
    const auto before = moving.checkpoint();
    auto stale = path; stale.nodes.front() = at(1, 1);
    expect(moving.splice_path(0, stale) == LandMovement::SpliceResult::rejected && moving.checkpoint() == before,
        "a stale anchor is refused untouched");
    expect(moving.splice_path(0, path) == LandMovement::SpliceResult::installed, "WLPA-88 the search result splices in");
    const auto& squad = moving.squads()[0];
    expect(squad.order == LandMoveOrder::following && !squad.turning && squad.next_node == 1
        && squad.path.nodes.size() == path.nodes.size() + 1 && squad.path.nodes.front() == squad.position
        && squad.path.nodes[1] == *anchor, "the squad finishes the current segment, then follows the new path");
    int ticks = 0;
    while (moving.squads()[0].order == LandMoveOrder::following && ticks < 900) {
        expect(static_cast<bool>(moving.step(field.occupancy, executor, dt)), "walk the spliced path");
        if (moving.squads()[0].order == LandMoveOrder::following)
            expect(moving.squads()[0].speed > Fixed{} && !moving.squads()[0].turning, "never zero speed across the splice window");
        ++ticks;
        if (ticks % 7 == 0) reload();
    }
    expect(moving.squads()[0].order == LandMoveOrder::reached && moving.squads()[0].position == path.nodes.back(),
        "the spliced order completes at the new destination");
    return moving.checkpoint();
}

// WLPA-103 (legacy #11579): a planted single walker given the same Move again on every tick spends its standing admission
// sample once, plays its start clip once and walks off with the speed it built, as it does when ordered once.
void reorder_every_tick_walks() {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    sim::InlineExecutor executor;
    auto saved = movement(field, 1, 1).checkpoint();
    saved.squads.front().has_formation = false;
    saved.squads.front().order = LandMoveOrder::idle;
    auto& body = saved.members.front();
    body.source.locomotor = "WALK_LOCOMOTOR";
    body.profile.walk_transition = body.profile.start_clock = true;
    body.profile.start_clip_ticks = 9;
    body.profile.close_enough_angle = {};
    body.walker.frames = {30, 30, 0, 0, 0};
    body.walker.steps = {whole(1), whole(1), {}, {}, {}};
    body.walker.pivot_rate = Fixed::from_ratio(1, 2).value();
    body.walker.pivot_ticks = {3, 16, 16, 16, 4, 3, 16, 16, 16, 4};
    const auto goal = centre(12, 3);
    const auto walk = [&](bool every_tick) {
        auto moving = LandMovement::from_checkpoint(saved).value();
        Fixed clip{};
        bool walked = false;
        for (std::uint64_t tick = 0; tick < 30; ++tick) {
            const auto before = moving.members().front();
            if (tick == 0 || every_tick) {
                const auto from = moving.squads().front().position;
                expect(moving.drop_order(0)
                    && moving.install_path(0, {LandPathStatus::found, {from, goal}, distance(from, goal)}, tick),
                    "WLPA-103: the repeated Move installs its path");
                if (tick == 1) expect(moving.squads().front().following_start == 1,
                    "WLPA-103: a re-order before the admission sample keeps it");
                expect(moving.members().front().speed == before.speed, "WLPA-103: a re-order keeps the walker's speed");
            }
            expect(static_cast<bool>(moving.step(field.occupancy, executor, dt)), "WLPA-103: walker step");
            const auto& member = moving.members().front();
            if (tick == 0) expect(member.position == body.position, "WLPA-103: the standing order spends one sample at rest");
            if (member.state == LandWalkState::starting) {
                expect(member.transition_frame > clip, "WLPA-103: a re-order does not restart the start clip");
                clip = member.transition_frame;
            }
            walked = walked || member.state == LandWalkState::moving;
        }
        expect(walked, "WLPA-103: the start clip ends and the walker moves on");
        return distance(body.position, moving.members().front().position);
    };
    const auto once = walk(false);
    const auto repeated = walk(true);
    expect(once > whole(10), "WLPA-103: a walker ordered once walks off");
    expect(repeated > Fixed::from_raw(once.raw() / 2), "WLPA-103: a walker re-ordered on every tick walks off as well");
}

void reorder_gate() {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    sim::InlineExecutor executor;
    const auto slow = [&](Fixed rate, Fixed minimum = {}) {
        auto moving = movement(field, 1, 3);
        auto saved = moving.checkpoint();
        for (auto& member : saved.members) {
            member.profile.turn_rate = rate;
            member.profile.min_speed_fraction_for_turn = minimum;
        }
        moving = LandMovement::from_checkpoint(saved).value();
        for (int i = 0; i < 10; ++i) expect(static_cast<bool>(moving.step(field.occupancy, executor, dt)), "walk");
        return moving;
    };
    const auto from_anchor = [&](const LandMovement& moving, std::int64_t to_x, std::int64_t to_y) {
        auto req = request(*field.terrain, 12, 3, to_x, to_y);
        req.start = *moving.splice_anchor(0);
        return plan(field, req);
    };
    // WLPA-89/90: a corner keeps the walk while it has turn speed; only a corner whose turn speed falls below the authored
    // minimum fraction (here a fifth of the top speed; this quarter turn gets about an eighth) falls back to the stop.
    auto sharp = slow(Fixed::from_ratio(1, 100).value(), Fixed::from_ratio(1, 5).value());
    const auto before = sharp.checkpoint();
    expect(sharp.splice_path(0, from_anchor(sharp, 12, 7)) == LandMovement::SpliceResult::sharp && sharp.checkpoint() == before,
        "a corner below the minimum turn speed fraction falls back and changes nothing");
    expect(sharp.splice_path(0, from_anchor(sharp, 14, 3)) == LandMovement::SpliceResult::installed,
        "a collinear continuation is smooth at any turn rate");
    auto lenient = slow(Fixed::from_ratio(1, 100).value(), Fixed::from_ratio(1, 10).value());
    expect(lenient.splice_path(0, from_anchor(lenient, 12, 7)) == LandMovement::SpliceResult::installed,
        "the same slow corner is smooth when the minimum fraction is below its turn speed");
    auto slowest = slow(Fixed::from_ratio(1, 100).value());
    expect(slowest.splice_path(0, from_anchor(slowest, 12, 7)) == LandMovement::SpliceResult::installed,
        "no authored minimum: even a very slow turn rate keeps the squad walking (WLPA-89 retail rule)");
    auto smooth = slow(whole(1));
    expect(smooth.splice_path(0, from_anchor(smooth, 12, 7)) == LandMovement::SpliceResult::installed,
        "a quarter turn is smooth when the slowest member turns a full turn per second");
    auto fixed = slow(Fixed{});
    expect(fixed.splice_path(0, from_anchor(fixed, 12, 7)) == LandMovement::SpliceResult::installed,
        "a squad with a non-turning member never turns in place");
    // Only a squad translating on its own path has an anchor: a dropped, yielded or still-turning squad keeps the old drop.
    auto moving = slow(whole(1));
    expect(moving.yield(0, 99, 1) && !moving.splice_anchor(0), "a yielded squad has no anchor");
    expect(moving.drop_order(0) && !moving.splice_anchor(0), "a dropped squad has no anchor");
    // Standing start unchanged (WLPA-68): an accepted path from a non-moving squad turns in place first.
    auto replacement = request(*field.terrain, 12, 3, 12, 7);
    replacement.start = moving.squads()[0].position;
    expect(moving.install_path(0, plan(field, replacement), 0) && moving.squads()[0].turning,
        "a standing start still turns in place before walking");
    // WLPA-91: only a team container always turns in place first. A single object (a hero, a lone vehicle) walks off at
    // once when its heading error is within one frame's turn or within the move-start angle, and turns first beyond it.
    const auto standing_start = [&](bool formation, Fixed close_enough, std::int64_t to_x, std::int64_t to_y) {
        auto saved = movement(field, 1, 1).checkpoint();
        saved.squads[0].has_formation = formation; saved.squads[0].order = LandMoveOrder::idle; saved.squads[0].speed = Fixed{};
        saved.members[0].profile.close_enough_angle = close_enough;
        auto idle = LandMovement::from_checkpoint(std::move(saved)).value();
        const LandPath path{LandPathStatus::found, {centre(2, 3), centre(to_x, to_y)}, whole(80)};
        const bool accepted = idle.install_path(0, path, 0);
        return accepted && idle.squads()[0].turning;
    };
    const auto quarter = Fixed::from_ratio(9, 32).value(); // a little over a quarter turn
    const auto eighth = Fixed::from_ratio(1, 8).value();
    expect(standing_start(true, quarter, 2, 7), "a team container turns in place first whatever its move-start angle");
    expect(!standing_start(false, quarter, 2, 7), "a single object walks off a quarter turn from its heading when the move-start angle allows it");
    expect(standing_start(false, eighth, 2, 7), "a single object turns in place first when the heading error is beyond its move-start angle");
    expect(!standing_start(false, Fixed{}, 6, 3), "a single object already on its first heading never turns in place");
    expect(standing_start(false, Fixed{}, 2, 7), "no move-start angle: only a heading error within one frame's turn walks off");
    auto turning_saved = slow(whole(1)).checkpoint();
    turning_saved.squads[0].turning = true;
    expect(!LandMovement::from_checkpoint(turning_saved).value().splice_anchor(0), "a squad still turning has no anchor");
    auto stopped_saved = slow(whole(1)).checkpoint();
    stopped_saved.squads[0].speed = Fixed{};
    expect(!LandMovement::from_checkpoint(stopped_saved).value().splice_anchor(0), "a stopped squad has no anchor");
    auto short_leg = slow(whole(1));
    while (short_leg.squads()[0].order == LandMoveOrder::following
        && short_leg.bounded_splice_anchor(0) != short_leg.splice_anchor(0))
        expect(static_cast<bool>(short_leg.step(field.occupancy, executor, dt)), "approach the end of the short leg");
    const auto short_anchor = short_leg.bounded_splice_anchor(0);
    expect(short_anchor && short_anchor == short_leg.splice_anchor(0), "a short remaining leg keeps its endpoint");
    if (short_anchor) {
        const auto path = from_anchor(short_leg, 12, 7);
        expect(short_leg.splice_path(0, path) == LandMovement::SpliceResult::installed, "short leg replacement installs");
        for (int i = 0; i < 900 && short_leg.squads()[0].order == LandMoveOrder::following; ++i)
            expect(static_cast<bool>(short_leg.step(field.occupancy, executor, dt)), "finish short leg replacement");
        expect(short_leg.squads()[0].order == LandMoveOrder::reached && short_leg.squads()[0].position == path.nodes.back(),
            "short leg replacement reaches its destination");
    }
}

// WLPA-90/91: corner speed, start gate and approach slowdown. A squad of one soldier walks a two-leg path on open ground at
// 20 units/second with a deceleration of 60; its turn rate is a twentieth of a turn per second (18 degrees per second) so
// that the corner caps matter.
double real(Fixed value) { return static_cast<double>(value.raw()) / static_cast<double>(Fixed::scale); }
const auto slow_turn = Fixed::from_ratio(1, 20).value();

LandTurnLimits corner_limits(Fixed rate, Fixed minimum = {}) {
    LandTurnLimits limits;
    limits.maximum_speed = whole(20); limits.turn_rate = rate; limits.deceleration = whole(60);
    limits.minimum_fraction = minimum; limits.turns = true;
    return limits;
}

// LR13-24/25, WLPA-90. Reproduce the open-ground parts of the measured
// turns without requiring a map, mod, obstacle or second unit.
void walking_departures() {
    auto field = make_field(std::vector<std::string>(26, std::string(26, '.')));
    auto saved = movement(field, 1, 1).checkpoint();
    auto& squad = saved.squads.front();
    auto& body = saved.members.front();
    squad.has_formation = false;
    squad.position = body.position = at(240, 200);
    squad.maximum_speed = body.profile.maximum_speed = Fixed::from_ratio(1404, 100).value();
    body.source.locomotor = "WALK_LOCOMOTOR";
    body.source.kind = units::LandObjectKind::vehicle;
    body.profile.walk_transition = body.profile.start_clock = true;
    // 61 stored samples at 30 fps, playback 72/35. The opening takes
    // one initial step plus ceil((59 - 72/35) / (72/35)) elapsed ticks.
    body.profile.start_clip_ticks = 29;
    body.profile.acceleration = Fixed::from_ratio(142044, 10000).value();
    body.profile.deceleration = Fixed::from_ratio(144414, 10000).value();
    body.profile.turn_rate = Fixed::from_ratio(39, 1000).value();
    body.profile.close_enough_angle = Fixed::from_ratio(1, 2).value();
    body.profile.min_speed_fraction_for_turn = Fixed::from_ratio(1, 10).value();
    body.walker.frames = {80, 60, 0, 0, 0};
    body.walker.steps = {Fixed::from_ratio(72, 35).value(), Fixed::from_ratio(72, 35).value(), {}, {}, {}};
    body.walker.pivot_rate = Fixed::from_ratio(1, 40).value();
    body.walker.pivot_ticks = {3, 16, 0, 0, 3, 3, 16, 0, 0, 3};
    LandFormationSettings lane{};
    lane.speed_authored = true;
    lane.minimum_side_error = Fixed::from_ratio(1, 10).value();
    lane.maximum_side_error = whole(30);
    sim::InlineExecutor serial;
    const auto step = [&](LandMovement& walk, bool guided = true) {
        expect(static_cast<bool>(walk.step(field.occupancy, serial, dt, false, {}, {}, {}, nullptr, {}, {}, {}, guided ? &lane : nullptr)),
            "advance the walking turn");
    };
    squad.turn_start_heading = squad.facing = body.facing = Fixed::from_ratio(-150, 360).value();
    for (const bool routed : {false, true}) {
        const auto goal = at(450, 220);
        squad.path = {LandPathStatus::found, {body.position, goal}, distance(body.position, goal)};
        if (routed) {
            squad.path.nodes.push_back(at(450, 340));
            squad.path.length = Fixed::from_raw(squad.path.length.raw() + whole(120).raw());
        }
        auto idle = saved;
        idle.squads.front().order = LandMoveOrder::idle;
        idle.members.front().profile.min_speed_fraction_for_turn = Fixed::from_ratio(3, 10).value();
        auto pivot = LandMovement::from_checkpoint(idle).value();
        expect(pivot.install_path(0, squad.path, 0, &lane) && pivot.squads().front().turning,
            "a long bend fitted below the minimum requires a pivot even with a continuation");
        step(pivot);
        step(pivot);
        expect(pivot.members().front().walker.pivot.clip && pivot.members().front().position == body.position,
            "the pivot opens without a walking step");

        const LandPadBody pads[] = {{9000, at(340, 214), {}, whole(1), whole(1)}};
        auto start = saved;
        start.members.front().profile.radius = whole(2);
        auto walk = routed ? LandMovement::from_checkpoint(start, pads).value() : LandMovement::from_checkpoint(start).value();
        double handoff = 0;
        const auto yaw = sim::math::multiply(body.profile.turn_rate, dt).value();
        for (int tick = 1; tick <= 100; ++tick) {
            const auto prior = walk.members().front().position;
            const auto prior_facing = walk.members().front().facing;
            const auto prior_speed = walk.members().front().speed;
            step(walk);
            const auto& foot = walk.members().front();
            if (tick >= 29 && tick <= 31) {
                const auto hull = sim::math::sin_cos_turn(foot.facing);
                const auto dx = foot.position.x.raw() - prior.x.raw();
                const auto dy = foot.position.y.raw() - prior.y.raw();
                expect(dx * hull.cosine.raw() + dy * hull.sine.raw() > 0
                    && foot.position == walk.squads().front().position && foot.speed == walk.squads().front().speed
                    && walk.squads().front().next_node == 1, "the admitted step follows the hull across handoff beside a pad");
                const auto used = Fixed::from_raw(foot.facing.raw() - prior_facing.raw());
                if (tick == 29) {
                    const auto fraction = sim::math::divide(foot.speed, foot.speed_limit()).value();
                    expect(std::abs(real(foot.speed) / 30 - 0.4577) < 0.0002 && used == sim::math::multiply(yaw, fraction).value()
                        && foot.state == LandWalkState::starting && foot.transition_frame == whole(29) && foot.walker.move_step == Fixed{},
                        "the last opening sample still accelerates and scales yaw");
                } else {
                    expect(foot.speed < prior_speed && used == yaw && foot.state == LandWalkState::moving
                        && foot.transition_frame == Fixed{} && foot.walker.move_step == foot.walker.steps[0],
                        "the first capped step already spends full MOVE yaw and saves the playback rate");
                }
            }
            if (tick >= 30 && tick < 35) handoff += real(foot.speed) / 30;
            if (tick == 35) expect(std::abs(handoff / 5 - 0.4154) < 0.0002,
                "turn braking starts on the first MOVE sample");
            if (tick == 50) expect(std::abs(real(foot.speed) / 30 - 0.2408) < 0.0002,
                "deceleration scales down as the walker slows");
            if (tick == 29 || tick == 75) walk = routed ? LandMovement::from_checkpoint(walk.checkpoint(), pads).value()
                : LandMovement::from_checkpoint(walk.checkpoint()).value();
        }
        const auto& foot = walk.members().front();
        expect(foot.state == LandWalkState::moving && std::abs(real(foot.speed) / 30 - 0.1019) < 0.0002
            && walk.member_motion_inputs().front().turn_fraction == whole(1),
            "a long reverse departure keeps turning at full rate without restarting");

        auto longer = saved;
        auto& opening = longer.members.front();
        opening.profile.start_clip_ticks = 30;
        opening.transition_frame = whole(29);
        opening.state = LandWalkState::starting;
        opening.speed = longer.squads.front().speed = whole(8);
        longer.tick = 29;
        auto below_top = LandMovement::from_checkpoint(longer).value();
        step(below_top);
        const auto last_start = below_top.members().front();
        expect(last_start.state == LandWalkState::starting && last_start.speed > opening.speed
            && last_start.walker.move_step == Fixed{} && last_start.transition_frame == whole(30),
            "a 30-step clock still accelerates on step 30 at partial speed");
        step(below_top);
        const auto& first_move = below_top.members().front();
        expect(first_move.state == LandWalkState::moving && first_move.speed < last_start.speed
            && first_move.facing.raw() - last_start.facing.raw() == yaw.raw()
            && first_move.walker.move_step == opening.walker.steps[0],
            "step 31 switches cap, yaw and gait together at partial speed");

        auto forward = saved;
        auto& mover = forward.squads.front();
        auto& walker = forward.members.front();
        mover.facing = mover.turn_start_heading = walker.facing = Fixed::from_ratio(-75, 360).value();
        auto shallow = LandMovement::from_checkpoint(forward).value();
        for (int tick = 0; tick < 40; ++tick) step(shallow);
        expect(shallow.members().front().speed == mover.maximum_speed && shallow.members().front().facing < Fixed{},
            "a positive full-speed bend stays at cruise during the turn on either route");

        // The departure has aligned on an eastbound leg. Restore during
        // a later steering correction without installing another order.
        mover.path.nodes[1] = at(450, 200);
        forward.tick = 100;
        mover.path.length = whole(routed ? 350 : 210);
        mover.turn_start_heading = body.facing;
        mover.facing = walker.facing = {};
        mover.speed = walker.speed = mover.maximum_speed;
        walker.state = LandWalkState::moving;
        auto cruise = LandMovement::from_checkpoint(forward).value();
        step(cruise);
        auto corrected = cruise.checkpoint();
        corrected.squads.front().facing = corrected.members.front().facing = Fixed::from_raw(5 * yaw.raw());
        cruise = LandMovement::from_checkpoint(corrected).value();
        for (int tick = 0; tick < 3; ++tick) {
            step(cruise);
            expect(cruise.members().front().speed == mover.maximum_speed, "steering cannot reinstate a released departure cap");
            cruise = LandMovement::from_checkpoint(cruise.checkpoint()).value();
        }
    }

    {
        auto rolling = saved;
        auto& mover = rolling.squads.front();
        auto& foot = rolling.members.front();
        mover.facing = foot.facing = {};
        mover.speed = foot.speed = mover.maximum_speed;
        foot.state = LandWalkState::moving;
        foot.profile.min_speed_fraction_for_turn = Fixed::from_ratio(3, 10).value();
        const auto anchor = at(300, 200);
        mover.path = {LandPathStatus::found, {foot.position, anchor}, whole(60)};
        auto walk = LandMovement::from_checkpoint(rolling).value();
        const auto back = at(90, 300);
        expect(walk.splice_path(0, {LandPathStatus::found, {anchor, back}, distance(anchor, back)})
            == LandMovement::SpliceResult::sharp, "the same turn floor applies when joining a replacement");

        auto& contact = rolling.contacts.emplace_back();
        contact.first = contact.route_actor = mover.temporary_first = mover.object;
        contact.installed = contact.search_succeeded = true;
        contact.search = LandContactSearch::installed;
        mover.temporary_path = mover.path;
        mover.temporary_next = 1;
        auto held = LandMovement::from_checkpoint(rolling).value();
        expect(held.place_under_route(0, mover.path) && held.held_by_contact(0)
            && held.squads().front().turn_start_heading == mover.facing,
            "a new leg under a detour replaces the old departure reference");
    }

    // At a still sharper angle, the minimum deviation controls speed.
    // Issue the turn during MOVE so the opening ramp cannot mask a restart.
    for (const bool routed : {false, true}) {
        auto rolling = saved;
        auto& mover = rolling.squads.front();
        auto& foot = rolling.members.front();
        mover.facing = mover.turn_start_heading = foot.facing = {};
        mover.speed = foot.speed = mover.maximum_speed;
        foot.state = LandWalkState::moving;
        mover.path = {LandPathStatus::found, {foot.position, at(440, 200)}, whole(200)};
        auto walk = LandMovement::from_checkpoint(rolling).value();
        const auto back = at(100, 250);
        LandPath reverse{LandPathStatus::found, {foot.position, back}, distance(foot.position, back)};
        if (routed) {
            reverse.nodes.push_back(at(220, 250));
            reverse.length = Fixed::from_raw(reverse.length.raw() + whole(120).raw());
        }
        expect(walk.install_path(0, std::move(reverse), 0, &lane), "admit a near reversal at cruise speed");
        for (int tick = 0; tick < 370; ++tick) {
            step(walk);
            if (tick == 140) walk = LandMovement::from_checkpoint(walk.checkpoint()).value();
            if (tick >= 70) expect(std::abs(real(walk.members().front().speed) / 30 - 0.0841) < 0.0003,
                "hold the low turn speed throughout the reversal");
        }
        if (routed) {
            for (int tick = 0; tick < 600 && walk.squads().front().next_node == 1; ++tick) step(walk);
            expect(walk.squads().front().next_node > 1, "the completed reversal releases the next leg");
        }
    }

    // Crossing a nearby marker must not cut the stride short or let it
    // accelerate. Repeat with no side guidance and with an earlier leg.
    const auto check_crossing = [&](bool routed, bool guided, int percent, bool offset) {
        auto crossing = saved;
        auto& mover = crossing.squads.front();
        auto& foot = crossing.members.front();
        mover.facing = foot.facing = {};
        mover.turn_start_heading = offset ? Fixed::from_ratio(-150, 360).value() : Fixed{};
        const auto fraction = Fixed::from_ratio(percent, 100).value();
        mover.speed = foot.speed = sim::math::multiply(mover.maximum_speed, fraction).value();
        foot.state = LandWalkState::moving;
        foot.walker.cursor = whole(77);
        foot.walker.move_step = sim::math::multiply(foot.walker.steps[0], fraction).value();
        auto marker = foot.position;
        marker.x = Fixed::from_raw(marker.x.raw() + Fixed::scale / 8);
        const auto start = offset ? at(100, 210) : at(200, 200);
        marker.y = start.y;
        mover.path = {LandPathStatus::found, {start, marker}, distance(start, marker)};
        if (routed) {
            mover.path.nodes.insert(mover.path.nodes.begin(), at(160, 200));
            mover.path.length = distance(mover.path.nodes.front(), marker);
            mover.next_node = 2;
        }
        auto crossing_walk = LandMovement::from_checkpoint(crossing).value();
        const int wait = percent == 50 ? 3 : 2;
        for (int tick = 0; tick < wait; ++tick) {
            step(crossing_walk, guided);
            const auto& current = crossing_walk.members().front();
            const auto& leader = crossing_walk.squads().front();
            if (offset && tick == 0) expect(leader.facing > mover.facing, "the walker steers toward the offset leg");
            expect(current.position.x > marker.x && current.speed == foot.speed && leader.speed == foot.speed
                && !current.walker.variant && current.walker.move_step == foot.walker.move_step
                && leader.next_node == mover.next_node && leader.order == LandMoveOrder::following,
                "the walker passes the marker at stride speed");
            crossing_walk = LandMovement::from_checkpoint(crossing_walk.checkpoint()).value();
        }
        const auto rate = std::max(0.75, real(fraction));
        const auto loss = real(foot.profile.deceleration) * rate * rate / 30;
        for (int tick = 1; tick <= 3; ++tick) {
            step(crossing_walk, guided);
            const auto& current = crossing_walk.members().front();
            expect(current.walker.variant == 1 && current.stop_velocity == foot.speed
                && std::abs(real(current.speed) - (real(foot.speed) - tick * loss)) < 0.0001,
                "braking starts on the first footfall and keeps the entry rate beyond the marker");
            crossing_walk = LandMovement::from_checkpoint(crossing_walk.checkpoint()).value();
        }
    };
    for (const bool routed : {false, true}) for (const bool guided : {false, true}) for (const int percent : {50, 90, 100})
        check_crossing(routed, guided, percent, false);
    // The fitted departure still requests a slowdown as the offset leg ends.
    check_crossing(false, true, 100, true);

    // The full-speed arc misses the point by more than the stopping
    // distance. It still crosses the perpendicular through the goal.
    const auto goal = at(165, 290);
    squad.path = {LandPathStatus::found, {body.position, goal}, distance(body.position, goal)};
    auto walk = LandMovement::from_checkpoint(saved).value();
    for (int tick = 0; tick < 440; ++tick) step(walk);
    const auto& settled = walk.members().front();
    expect(walk.squads().front().order == LandMoveOrder::reached && settled.speed == Fixed{}
        && distance(settled.position, goal) > whole(7) && distance(settled.position, goal) < whole(20),
        "a walking turn stops beside its goal without snapping to it or continuing past it");
}

void corner_fractions() {
    const sim::math::Vec2 east{whole(1), Fixed{}};
    const auto limits = corner_limits(slow_turn);
    const auto straight = land_corner_fraction(east, at(100, 0), limits);
    const auto degrees45 = land_corner_fraction(east, at(71, 71), limits);
    const auto degrees90 = land_corner_fraction(east, at(0, 100), limits);
    const auto degrees180 = land_corner_fraction(east, at(-100, 0), limits);
    expect(straight == whole(1) && degrees45 == whole(1), "a straight continuation and a 45 degree corner keep full speed at this rate");
    expect(degrees90 > Fixed::from_ratio(78, 100).value() && degrees90 < Fixed::from_ratio(79, 100).value(),
        "a quarter turn at 18 degrees/second over 100 units keeps about 78.5 percent of the top speed (w d / 2)");
    expect(degrees180 > Fixed::from_ratio(39, 100).value() && degrees180 < Fixed::from_ratio(40, 100).value(),
        "a U-turn is limited by the deviation rule to about 39 percent");
    expect(degrees45 > degrees90 && degrees90 > degrees180, "a sharper corner never keeps more speed");
    expect(land_corner_fraction(east, at(-100, 0), corner_limits(slow_turn, Fixed::from_ratio(1, 2).value())) == Fixed{},
        "a corner below the minimum turn speed fraction stops to turn");
    expect(land_corner_fraction(east, at(0, 100), corner_limits(slow_turn, Fixed::from_ratio(1, 2).value())) == degrees90,
        "a corner above the minimum keeps its turn speed");
    auto fixed = limits; fixed.turns = false;
    expect(land_corner_fraction(east, at(-100, 0), fixed) == whole(1), "a body that does not turn is never limited");
    expect(land_corner_fraction(east, at(0, 0), limits) == whole(1), "a zero-length segment has no corner");
    expect(land_corner_fraction(east, at(0, 100), corner_limits(whole(1))) == whole(1), "a fast turn rate takes the corner at full speed");
}

LandMovement corner_squad(const Field& field, const std::vector<sim::math::Vec2>& nodes, Fixed rate, Fixed minimum = {}) {
    auto saved = movement(field, 1, 1).checkpoint();
    auto& squad = saved.squads[0];
    squad.position = nodes.front(); squad.facing = Fixed{}; squad.turn_start_heading = Fixed{};
    squad.maximum_speed = whole(20);
    squad.path = LandPath{LandPathStatus::found, nodes, whole(400)};
    squad.next_node = 1; squad.order = LandMoveOrder::following;
    saved.members[0].position = nodes.front();
    saved.members[0].profile.turn_rate = rate;
    saved.members[0].profile.min_speed_fraction_for_turn = minimum;
    return LandMovement::from_checkpoint(std::move(saved)).value();
}

void research_speed() {
    sim::InlineExecutor serial;
    auto field = make_field(std::vector<std::string>(20, std::string(30, '.')));
    const auto quarter = Fixed::from_ratio(1, 4).value();
    const auto half = Fixed::from_ratio(1, 2).value();
    auto initial = movement(field, 1, 1).checkpoint();
    auto& body = initial.members.front();
    initial.squads.front().has_formation = false;
    body.profile.maximum_speed = whole(20);
    body.profile.acceleration = whole(900);
    const auto step = [&](LandMovement& moving) {
        expect(static_cast<bool>(moving.step(field.occupancy, serial, dt)), "research walk step");
    };
    auto plain = LandMovement::from_checkpoint(initial).value();
    step(plain);
    auto moving = LandMovement::from_checkpoint(plain.checkpoint()).value();
    expect(moving.set_speed_bonus(0, {}, quarter) && moving.state() == plain.state(),
        "a direct object's wrapper cannot grant a second speed source");
    const auto anchor = moving.bounded_splice_anchor(0);
    expect(anchor.has_value(), "direct object is translating");
    if (!anchor) return;
    moving.cut_splice_anchor(0, *anchor);
    const auto before = moving.checkpoint();
    CombatBonuses combined{};
    combined[1] = combined[5] = quarter;
    expect(moving.set_speed_bonus(0, combined[5], combined[5]), "combined tier refreshes the direct object");
    const auto once = moving.checkpoint();
    expect(moving.set_speed_bonus(0, combined[5], combined[5]) && moving.state() == once
        && moving.members()[0].profile == body.profile && moving.squads()[0].maximum_speed == whole(20)
        && moving.members()[0].speed_limit() == whole(25) && moving.squads()[0].speed_limit() == whole(25),
        "same-type wrapper and member scale once from immutable bases without drift");
    expect(once.squads[0].path == before.squads[0].path && once.squads[0].next_node == before.squads[0].next_node
        && moving.splice_anchor(0) == anchor && once.members[0].state == before.members[0].state,
        "completion keeps the splice tracker and walking state");
    step(moving);
    step(plain);
    expect(plain.members()[0].speed == whole(20) && moving.members()[0].speed == whole(25)
        && moving.members()[0].position.x > plain.members()[0].position.x,
        "the member moves faster on the active order");
    auto saved = moving.checkpoint();
    saved.squads[0].research_maximum.reset();
    saved.members[0].research_maximum.reset();
    expect(!LandMovement::from_checkpoint(saved), "an unmodified roster refuses over-base saved speed");
    expect(saved.members[0].bind_speed_bonus(quarter, &saved.squads[0], quarter), "saved bonus binds on restore");
    const auto restored = LandMovement::from_checkpoint(saved);
    expect(restored && restored->state() == moving.state(), "live research restores the faster order");
    saved.members[0].speed = Fixed::from_raw(whole(25).raw() + 1);
    expect(!LandMovement::from_checkpoint(saved), "a single raw unit above the effective limit is refused");
    expect(moving.set_speed_bonus(0, {}, {}) && moving.members()[0].speed == whole(20)
        && moving.squads()[0].speed == whole(20) && moving.splice_anchor(0) == anchor
        && LandMovement::from_checkpoint(moving.checkpoint()).has_value(), "withdrawal clamps speed and retains the order");
    const auto floor = Fixed::from_ratio(-99, 100).value(); // WHE-55 after category reduction
    expect(moving.set_speed_bonus(0, floor, {}) && moving.members()[0].speed_limit() > Fixed{}
        && moving.members()[0].speed_limit() == Fixed::from_raw(20 * (Fixed::scale + floor.raw())),
        "WHE-55 signed floor remains a positive multiplier");
    const auto slow = moving.checkpoint();
    expect(!moving.set_speed_bonus(0, Fixed::from_raw(std::numeric_limits<std::int64_t>::max()), {})
        && moving.state() == slow, "overflow leaves the effective limits untouched");

    auto team = movement(field, 1, 2);
    expect(team.set_speed_bonus(0, half, {}) && team.members()[0].speed_limit() == whole(45)
        && team.members()[1].speed_limit() == whole(30) && team.squads()[0].speed_limit() == whole(20),
        "LC-82 a soldier's own modifier never lifts the team cap");
    expect(team.set_speed_bonus(0, half, quarter) && team.squads()[0].speed_limit() == whole(25),
        "a targeted team scales its own capped base");
    auto generic = movement(field, 1, 2).checkpoint();
    generic.squads[0].generic_team = true;
    generic.squads[0].collision_class = units::LandCollisionGroup::none;
    generic.squads[0].maximum_speed = {};
    for (auto& m : generic.members) { m.profile.acceleration = whole(1800); m.next_node = 1; }
    auto independent = LandMovement::from_checkpoint(generic).value();
    expect(independent.set_speed_bonus(0, half, quarter), "generic speed applied");
    step(independent);
    expect(independent.members()[0].speed == whole(45) && independent.members()[1].speed == whole(30),
        "LC-83 independent members use their own maxima despite a zero wrapper cap");
    body.profile.walk_transition = true;
    body.profile.start_clock = true;
    body.profile.start_clip_ticks = 10;
    auto starting = LandMovement::from_checkpoint(initial).value();
    step(starting);
    const auto elapsed = starting.members()[0].transition_frame;
    expect(elapsed > Fixed{} && starting.set_speed_bonus(0, quarter, {}), "speed arrives during the start clip");
    step(starting);
    expect(starting.members()[0].transition_frame > elapsed && starting.members()[0].position == body.position
        && starting.members()[0].state == LandWalkState::starting, "the running start clock is neither bypassed nor reset");

    // At 18 degrees/s the turn cap is about 15.7. Its fraction falls from 0.785 to 0.628 after the upgrade.
    auto corner = corner_squad(field, {at(60, 60), at(60, 160)}, slow_turn, Fixed::from_ratio(7, 10).value());
    auto boosted = LandMovement::from_checkpoint(corner.checkpoint()).value();
    expect(boosted.set_speed_bonus(0, quarter, quarter), "team corner speed applied");
    step(corner);
    step(boosted);
    expect(!corner.squads()[0].turning && boosted.squads()[0].turning,
        "WLPA-90 tests the unchanged minimum turn fraction against the effective maximum");
}

struct CornerRun {
    LandMovement::Checkpoint end;
    Fixed fastest_after{}, final_speed{};
    double corner_cap{0}; // the largest speed / cos(error) while the heading is unmet near the corner: the corner's turn speed
    bool turned{}, stopped_at_corner{}, arrived{}, speed_held{true}, cosine_held{true};
};

CornerRun corner_run(const sim::PartitionExecutor& executor, bool restore, const std::vector<sim::math::Vec2>& nodes, Fixed rate,
    Fixed minimum = {}) {
    auto field = make_field(std::vector<std::string>(20, std::string(30, '.')));
    auto moving = corner_squad(field, nodes, rate, minimum);
    CornerRun run;
    const auto corner = nodes[1];
    const auto last = nodes.back();
    int ticks = 0;
    while (moving.squads()[0].order == LandMoveOrder::following && ticks < 2500) {
        const auto position = moving.squads()[0].position;
        const auto left = real(distance(position, last));
        // The heading error of this tick against the segment the squad walks, before it steps.
        double error_turns = 0;
        {
            const auto& before = moving.squads()[0];
            auto ahead = before.next_node;
            while (ahead < nodes.size() && nodes[ahead] == before.position) ++ahead;
            if (ahead < nodes.size()) {
                const auto heading = sim::math::atan2_turn(Fixed::from_raw(nodes[ahead].y.raw() - before.position.y.raw()),
                    Fixed::from_raw(nodes[ahead].x.raw() - before.position.x.raw())).value();
                error_turns = std::fabs(real(sim::math::wrap_turn(Fixed::from_raw(heading.raw() - before.facing.raw()))));
            }
        }
        expect(static_cast<bool>(moving.step(field.occupancy, executor, dt)), "corner walk step");
        const auto& squad = moving.squads()[0];
        run.turned = run.turned || squad.turning;
        // Position stays on the path, so the body never runs along it against its facing: while the heading error is beyond
        // one frame's turn the speed is at most the top speed times the cosine of the error (zero at a quarter turn).
        if (error_turns > real(rate) / 30.0 + 1e-6 && !squad.turning)
            run.cosine_held = run.cosine_held
                && real(squad.speed) <= 20.0 * std::max(0.0, std::cos(6.283185307179586 * error_turns)) + 1e-3;
        {
            // The corner's turn speed is the cap before the cosine of the heading error scales it.
            const auto cosine = std::cos(6.283185307179586 * error_turns);
            if (error_turns > real(rate) / 30.0 + 1e-6 && cosine > 0.2 && squad.next_node >= 2 && !squad.turning
                && distance(squad.position, corner) < whole(60))
                run.corner_cap = std::max(run.corner_cap, real(squad.speed) / cosine);
        }
        if (squad.next_node >= 2 && distance(squad.position, corner) > whole(85)) run.fastest_after = std::max(run.fastest_after, squad.speed);
        run.stopped_at_corner = run.stopped_at_corner || (distance(squad.position, corner) < whole(1) && squad.speed == Fixed{});
        // WLPA-91: within the last stretch the speed never exceeds the speed that brakes to a stop at the path end.
        if (squad.next_node + 1 >= nodes.size() && left < 3.0)
            run.speed_held = run.speed_held && real(squad.speed) <= std::sqrt(2.0 * 60.0 * left) + 0.001;
        run.final_speed = squad.speed;
        ++ticks;
        if (restore && ticks % 11 == 0) moving = LandMovement::from_checkpoint(moving.checkpoint()).value();
    }
    run.arrived = moving.squads()[0].order == LandMoveOrder::reached && moving.squads()[0].position == last;
    run.end = moving.checkpoint();
    return run;
}

void corner_trajectories() {
    sim::InlineExecutor serial;
    const std::vector<sim::math::Vec2> d45{at(60, 100), at(260, 100), at(331, 171)};
    const std::vector<sim::math::Vec2> d90{at(60, 100), at(260, 100), at(260, 200)};
    const std::vector<sim::math::Vec2> d180{at(60, 100), at(260, 100), at(160, 100)};
    const auto run45 = corner_run(serial, false, d45, slow_turn);
    const auto run90 = corner_run(serial, false, d90, slow_turn);
    const auto run180 = corner_run(serial, false, d180, slow_turn);
    expect(run45.arrived && run90.arrived && run180.arrived, "the squad arrives at the end of a 45, 90 and 180 degree path");
    expect(!run45.turned && !run90.turned && !run180.turned, "a corner never stops the walk to turn in place without a minimum fraction");
    expect(run45.corner_cap > 19.9 && run45.corner_cap < 20.1, "a 45 degree corner keeps the top speed as its turn speed");
    expect(run90.corner_cap < 17.0 && run90.corner_cap > 14.0,
        "a 90 degree corner's turn speed is near 78.5 percent of the top speed");
    expect(run180.corner_cap < 9.0 && run180.corner_cap > 6.0, "a 180 degree corner's turn speed is near 39 percent");
    expect(run180.corner_cap < run90.corner_cap && run90.corner_cap < run45.corner_cap, "a sharper corner is taken slower");
    expect(run90.fastest_after == whole(20) && run180.fastest_after == whole(20),
        "once the heading is met the squad is back at the top speed");
    expect(run45.speed_held && run90.speed_held && run180.speed_held, "the approach never exceeds the braking speed to the end point");
    expect(run45.cosine_held && run90.cosine_held && run180.cosine_held,
        "while the heading is unmet the speed never exceeds the top speed times the cosine of the heading error");
    expect(run45.final_speed < whole(5) && run90.final_speed < whole(5) && run180.final_speed < whole(5),
        "the squad reaches the end point slowly, not at the top speed");
    for (const auto* run : {&run45, &run90, &run180}) {
        const auto& squad = run->end.squads[0];
        const auto& nodes = squad.path.nodes;
        const auto out = sim::math::Vec2{Fixed::from_raw(nodes.back().x.raw() - nodes[nodes.size() - 2].x.raw()),
            Fixed::from_raw(nodes.back().y.raw() - nodes[nodes.size() - 2].y.raw())};
        const auto heading = sim::math::atan2_turn(out.y, out.x).value();
        const auto error = sim::math::wrap_turn(Fixed::from_raw(squad.facing.raw() - heading.raw())).raw();
        expect(std::llabs(error) <= Fixed::scale / 500, "the facing swings to the heading of the last leg");
    }
    // A corner with no turn speed (minimum fraction above it) stops at the corner, turns in place, then walks on.
    const auto stopping = corner_run(serial, false, d90, slow_turn, Fixed::from_ratio(9, 10).value());
    expect(stopping.arrived && stopping.turned && stopping.stopped_at_corner,
        "a corner below the minimum turn speed fraction brakes to a stop, turns in place and arrives");
    // Save/restore in the middle of the turn and every worker count give the same end state.
    expect(corner_run(serial, true, d90, slow_turn).end == run90.end, "save/restore across the corner continues identically");
    expect(corner_run(serial, true, d180, slow_turn).end == run180.end, "save/restore across a U-turn continues identically");
    expect(corner_run(serial, true, d90, slow_turn, Fixed::from_ratio(9, 10).value()).end == stopping.end,
        "save/restore across a stop-and-turn corner continues identically");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        expect(corner_run(executor, true, d90, slow_turn).end == run90.end, "the corner walk equals on 1/2/4/8 workers");
        expect(corner_run(executor, false, d180, slow_turn).end == run180.end, "the U-turn walk equals on 1/2/4/8 workers");
    }
    test_support::ReverseOrderExecutor reverse(8);
    expect(corner_run(reverse, true, d90, slow_turn).end == run90.end, "the corner walk equals with reverse partitions");
}

// WLPA-91: a single object may walk off at once whatever its heading error, but it never runs against its facing: ordered
// straight behind itself it rotates at zero speed until its error is under a quarter turn, then walks and arrives.
void reverse_start(const sim::PartitionExecutor& executor) {
    auto field = make_field(std::vector<std::string>(20, std::string(30, '.')));
    const std::vector<sim::math::Vec2> nodes{at(260, 100), at(160, 100)};
    auto saved = corner_squad(field, nodes, slow_turn).checkpoint();
    saved.squads[0].has_formation = false;
    saved.squads[0].facing = Fixed{}; // east; the path leads west
    auto moving = LandMovement::from_checkpoint(std::move(saved)).value();
    const auto start = moving.squads()[0].position;
    bool held_while_behind = true, rotated = false;
    int ticks = 0;
    while (moving.squads()[0].order == LandMoveOrder::following && ticks < 2000) {
        const auto before = moving.squads()[0];
        expect(static_cast<bool>(moving.step(field.occupancy, executor, dt)), "reverse start step");
        const auto error = std::fabs(real(sim::math::wrap_turn(Fixed::from_raw(Fixed::scale / 2 - before.facing.raw()))));
        if (error > 0.25 + 1e-3) held_while_behind = held_while_behind && moving.squads()[0].position == start;
        rotated = rotated || moving.squads()[0].facing != before.facing;
        ++ticks;
    }
    expect(held_while_behind && rotated, "a unit ordered straight behind itself rotates at zero speed instead of walking backwards");
    expect(moving.squads()[0].order == LandMoveOrder::reached && moving.squads()[0].position == nodes.back(),
        "the unit that rotated first still arrives");
}

// A re-order while the squad is turning through a corner: the new path splices in behind the squad, which never stops.
LandMovement::Checkpoint cornering_reorder(const sim::PartitionExecutor& executor, bool restore) {
    auto field = make_field(std::vector<std::string>(20, std::string(30, '.')));
    auto moving = corner_squad(field, {at(60, 100), at(260, 100), at(260, 200)}, slow_turn);
    const auto reload = [&] { if (restore) moving = LandMovement::from_checkpoint(moving.checkpoint()).value(); };
    int ticks = 0;
    while (moving.squads()[0].next_node < 2 && ticks < 900) {
        expect(static_cast<bool>(moving.step(field.occupancy, executor, dt)), "walk to the corner");
        ++ticks;
    }
    for (int i = 0; i < 40; ++i) {
        expect(static_cast<bool>(moving.step(field.occupancy, executor, dt)), "turn through the corner");
        reload();
    }
    expect(moving.squads()[0].speed > Fixed{} && moving.squads()[0].speed < whole(20) && !moving.squads()[0].turning
        && moving.squads()[0].facing != Fixed{} && moving.squads()[0].facing < Fixed::from_ratio(1, 4).value(),
        "the squad is slowed and half way through its turn when it is re-ordered");
    const auto anchor = moving.bounded_splice_anchor(0);
    expect(anchor.has_value(), "a squad cornering has a splice anchor");
    if (!anchor) return moving.checkpoint();
    moving.cut_splice_anchor(0, *anchor);
    expect(moving.squads()[0].awaiting_splice, "the cut path ends at a splice anchor, not a destination");
    const LandPath replacement{LandPathStatus::found, {*anchor, {whole(460), anchor->y}}, whole(200)};
    const auto before_install = moving.squads()[0].facing;
    expect(moving.splice_path(0, replacement) == LandMovement::SpliceResult::installed,
        "a squad that is cornering splices the new path in without stopping");
    expect(!moving.squads()[0].awaiting_splice && moving.squads()[0].turn_start_heading == before_install,
        "the spliced path measures its first corner from the current facing");
    int walked = 0, zero_visits = 0;
    while (moving.squads()[0].order == LandMoveOrder::following && walked < 2500) {
        // The replacement turns a quarter turn at the anchor: the cosine cap holds the speed at zero for the visit that
        // starts with exactly that heading error, and for no other visit.
        double error_turns = 0;
        {
            const auto& before = moving.squads()[0];
            const auto target = before.path.nodes[std::min<std::size_t>(before.next_node, before.path.nodes.size() - 1)];
            const auto heading = sim::math::atan2_turn(Fixed::from_raw(target.y.raw() - before.position.y.raw()),
                Fixed::from_raw(target.x.raw() - before.position.x.raw())).value();
            error_turns = std::fabs(real(sim::math::wrap_turn(Fixed::from_raw(heading.raw() - before.facing.raw()))));
        }
        expect(static_cast<bool>(moving.step(field.occupancy, executor, dt)), "walk the re-ordered path");
        if (!(moving.squads()[0].speed > Fixed{})) ++zero_visits;
        expect(!moving.squads()[0].turning && (moving.squads()[0].speed > Fixed{} || error_turns > 0.249),
            "never zero speed through the re-order except at the cosine cap of a quarter turn");
        ++walked;
        if (walked % 7 == 0) reload();
    }
    expect(zero_visits <= 1, "the re-order stops for one visit at most, at the quarter turn of the anchor");
    expect(moving.squads()[0].order == LandMoveOrder::reached && moving.squads()[0].position == replacement.nodes.back(),
        "the re-ordered squad arrives at the new destination");
    return moving.checkpoint();
}

void cornering_reorder_contracts() {
    sim::InlineExecutor serial;
    const auto reference = cornering_reorder(serial, false);
    expect(cornering_reorder(serial, true) == reference, "save/restore through a corner re-order continues identically");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        expect(cornering_reorder(executor, true) == reference, "the corner re-order equals on 1/2/4/8 workers");
    }
    test_support::ReverseOrderExecutor reverse(8);
    expect(cornering_reorder(reverse, true) == reference, "the corner re-order equals with reverse partitions");
}

void allocation_and_stress() {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    sim::InlineExecutor executor;
    auto moving = movement(field, 1, 1);
    // Warm across several cell boundaries as well as the initial occupancy snapshot. L1's
    // old/new touched-cell union reaches its steady capacity only after a member changes cells.
    for (int i = 0; i < 120; ++i) expect(static_cast<bool>(moving.step(field.occupancy, executor, dt)), "warm movement scratch");
    allocations = 0; measuring = true;
    bool ok = true;
    for (int i = 0; i < 12; ++i) ok &= static_cast<bool>(moving.step(field.occupancy, executor, dt));
    measuring = false;
    expect(ok && allocations == 0, "warmed movement hot path allocates no heap storage");
    // Exercise the new retained stopped/stopped dispatcher while measuring the warmed late hot path.
    auto retained_field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto retained_seed = movement(retained_field, 2, 1).checkpoint();
    for (auto& s : retained_seed.squads) s.order = LandMoveOrder::idle;
    // Deployed soldiers cannot be sent away, so the overlapping idle containers keep one retained stopped/stopped row.
    for (auto& m : retained_seed.members) { m.profile.radius = whole(6); m.state = LandWalkState::deployed; }
    auto retained = LandMovement::from_checkpoint(std::move(retained_seed)).value();
    for (std::uint64_t frame = 0; frame < 8; ++frame) {
        expect(static_cast<bool>(retained.step(retained_field.occupancy, executor, dt)), "warm retained contact motion");
        expect(static_cast<bool>(retained.service_contacts(retained_field.occupancy, executor, frame)), "warm retained contact service");
    }
    expect(!retained.contacts().empty(), "allocation fixture actually has retained stopped/stopped contacts");
    allocations = 0; measuring = true; ok = true;
    for (std::uint64_t frame = 8; frame < 20; ++frame) {
        ok &= static_cast<bool>(retained.step(retained_field.occupancy, executor, dt));
        ok &= static_cast<bool>(retained.service_contacts(retained_field.occupancy, executor, frame));
    }
    measuring = false;
    expect(ok && allocations == 0, "warmed movement plus retained contact/discovery service allocates no heap storage");
    std::optional<LandMovement::Checkpoint> reference;
    for (std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        // Synthetic: 49 squads x 18 members = 882 members; no land session setup is wired yet.
        auto stress_field = make_field(std::vector<std::string>(9, std::string(15, '.')));
        auto stress = movement(stress_field, 49, 18);
        for (int i = 0; i < 10; ++i) expect(static_cast<bool>(stress.step(stress_field.occupancy, threads, dt)), "stress warmup");
        const auto begin = std::chrono::steady_clock::now();
        for (int i = 0; i < 150; ++i) expect(static_cast<bool>(stress.step(stress_field.occupancy, threads, dt)), "stress step");
        const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
        std::cout << "synthetic-land workers=" << workers << " squads=49 members=882 ticks=150 ms_per_tick=" << elapsed / 150 << '\n';
        const auto saved = stress.checkpoint();
        if (workers == 1U) std::cout << "land contacts bodies before=882 after=" << stress.body_count() << '\n';
        if (!reference) reference = saved;
        else expect(saved == *reference, "multi-squad 882-member final checkpoint equals across worker counts");
    }
    auto reverse_field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto reverse_stress = movement(reverse_field, 49, 18);
    test_support::ReverseOrderExecutor reverse(8);
    for (int i = 0; i < 160; ++i)
        expect(static_cast<bool>(reverse_stress.step(reverse_field.occupancy, reverse, dt)), "reverse multi-squad stress step");
    expect(reverse_stress.checkpoint() == *reference, "multi-squad 882-member checkpoint equals in reverse partition order");
}
}

int main() {
    hover_hull_turn(); stationary_slot_recovery(); standing_soldier_heading();
    motion_inputs(); off_centre_start_walks(); motion_input_formation_and_revert(); speed_rules(); straggler_progress_guard(); straggler_near_hold_paths(); zero_heading_boundaries(); lifecycle_and_gates(); start_clip_clock(); held_walker_turns(); neighbour_contract(); reorder_gate(); reorder_every_tick_walks();
    corner_fractions(); walking_departures(); research_speed(); corner_trajectories(); cornering_reorder_contracts();
    { sim::InlineExecutor reverse_serial; reverse_start(reverse_serial); }
    {
        sim::InlineExecutor spliced;
        const auto reference = reorder_splice(spliced, false);
        expect(reorder_splice(spliced, true) == reference, "WLPA-88 save/restore mid-splice continues identically");
        for (std::size_t workers : {1U, 2U, 4U, 8U}) {
            platform::ThreadWorkerAdapter executor(workers);
            expect(reorder_splice(executor, true) == reference, "WLPA-88 1/2/4/8 workers match across the splice");
        }
        test_support::ReverseOrderExecutor reverse(8);
        expect(reorder_splice(reverse, true) == reference, "WLPA-88 reverse partition order matches across the splice");
    }
    sim::InlineExecutor serial;
    const auto stalled = straggler_wait_guard(serial, false);
    expect(straggler_wait_guard(serial, true) == stalled, "straggler guard restores mid-count");
    const auto reference = follow(serial, false);
    expect(follow(serial, true) == reference, "save/restore continues identically");
    for (std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        expect(straggler_wait_guard(executor, true) == stalled, "straggler guard matches at 1/2/4/8 workers");
        expect(follow(executor, true) == reference, "1/2/4/8 workers and arbitrary checkpoint ticks match");
    }
    test_support::ReverseOrderExecutor reverse(8);
    expect(follow(reverse, true) == reference, "reverse partition traversal matches");
    allocation_and_stress();
    return checks.finish();
}
