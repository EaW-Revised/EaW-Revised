#include "eawr/sim/tactical/land_movement.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/math/trig.hpp"
#include "land_test_support.hpp"
#include "../support/reverse_partition_executor.hpp"

#include <cstdio>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace eawr;
using namespace sim::tactical;
using namespace land_test;
testing::Checker checks;
void expect(bool ok, const char* message) { checks.check(ok, message, std::cerr); }
const auto dt = Fixed::from_ratio(1, 30).value();
// A member box of half extent 4.243 has a diagonal of 6.0: the squad body of one such soldier is the 6-unit disc the
// member-level fixtures used before the squad became the collision body (WLPA-95).
const auto box_half = Fixed::from_ratio(4243, 1000).value();
const auto no_gap = land_contact_no_gap;
double real(Fixed value) { return static_cast<double>(value.raw()) / static_cast<double>(Fixed::scale); }

LandMovement::Checkpoint seed(const Field& field, bool stopped = false, std::size_t count = 2) {
    LandMovement::Checkpoint saved;
    saved.contact_settings = {100000, 5, whole(2), whole(120)};
    for (std::size_t i = 0; i < count; ++i) {
        LandMovingSquad squad;
        squad.object = static_cast<sim::EntityId>(1000 + i);
        squad.collision_class = units::LandCollisionGroup::vehicle; // a hard body: the maneuver rules, not the soft repulsion
        const bool right = i % 2 == 0;
        const auto lane = static_cast<std::int64_t>(i / 2);
        squad.position = centre(right ? 2 : stopped ? 7 : 12, 3 + lane * 2);
        squad.facing = right ? Fixed{} : Fixed::from_ratio(1, 2).value();
        squad.maximum_speed = whole(20); squad.formation_length = whole(8);
        auto req = request(*field.terrain, right ? 2 : stopped ? 7 : 12, 3 + lane * 2,
            right ? 12 : 2, 3 + lane * 2);
        squad.path = plan(field, req); squad.next_node = 1;
        squad.order = stopped && !right ? LandMoveOrder::idle : LandMoveOrder::following;
        saved.squads.push_back(squad);
        LandMovingMember member;
        member.object = static_cast<sim::EntityId>(i + 1); member.squad = i;
        member.position = squad.position; member.facing = squad.facing;
        member.profile = {whole(20), whole(45), whole(60), whole(1), whole(6), false, eawr::units::LandCollisionGroup::none};
        member.mask = walker;
        member.hard_x = box_half; member.hard_y = box_half;
        saved.members.push_back(member);
    }
    return saved;
}
void publish(Field& field, LandMovement& movement) {
    std::vector<LandOccupation> occupations;
    for (const auto& m : movement.members()) {
        LandOccupation occupation; occupation.object = m.object;
        const auto x = land_cell_of(m.position.x, field.terrain->spacing(), field.columns).value();
        const auto y = land_cell_of(m.position.y, field.terrain->spacing(), field.rows).value();
        occupation.primary_cells.push_back(y * field.columns + x);
        occupations.push_back(occupation);
    }
    sim::InlineExecutor serial;
    expect(static_cast<bool>(field.occupancy.commit(occupations, serial)), "publish synthetic committed member occupancy");
}
LandContact retained(LandContactKind kind = LandContactKind::moving_moving) {
    LandContact c; c.first = 1000; c.second = 1001; c.kind = kind; c.score = whole(100);
    return c;
}

void quota_and_states() {
    sim::InlineExecutor serial;
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = seed(field, true);
    saved.contacts.push_back(retained(LandContactKind::moving_stopped));
    saved.contact_settings.complexity_quota = 0;
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 1)), "zero-quota service");
    expect(movement.contacts().size() == 1 && movement.contacts()[0].search == LandContactSearch::quota_denied,
        "LR3-01 quota denial is explicit and keeps the contact");
    expect(movement.checkpoint().contact_complexity == 0 && movement.contacts()[0].search_passes == 0,
        "denied requests do not search or charge");
    expect(!movement.contacts()[0].first_stopped && !movement.contacts()[0].second_stopped
        && !movement.contacts()[0].first_speed_limit && !movement.contacts()[0].second_speed_limit,
        "WLPA-92 quota denial does not impose speed roles");
    saved = movement.checkpoint(); saved.contact_settings.complexity_quota = 135;
    saved.contact_complexity = 135; // exact quota equality refuses
    movement = LandMovement::from_checkpoint(saved).value();
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 2)), "quota equality service");
    expect(movement.contacts()[0].search == LandContactSearch::quota_denied, "strict less-than admission at equality");
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 5)), "synchronization residue reset");
    expect(movement.contacts()[0].installed && movement.contacts()[0].search_succeeded,
        "reset residue admits and installs an L4 path around the stopped counterpart");
    expect(movement.checkpoint().contact_complexity == field.occupancy.cells().size(),
        "successful first pass charges the complete cell graph, not expansions");
    expect(!movement.contacts()[0].motion_observed && movement.squads()[0].position == saved.squads[0].position,
        "late installation has no second ordinary movement turn");
    const auto after = movement.checkpoint();
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 5)) && movement.checkpoint() == after,
        "duplicate late service neither resets quota nor repeats contact work");
    {
        // WLPA-96: an installed route whose container makes no progress counts down its retry visits.
        auto counting = LandMovement::from_checkpoint(after).value();
        expect(counting.contacts()[0].retry_remaining == land_contact_retry_visits, "an installed route starts with the full retry count");
        for (std::uint64_t tick = 6; tick <= 15; ++tick)
            expect(static_cast<bool>(counting.service_contacts(field.occupancy, serial, tick)), "installed route no-progress visit");
        expect(counting.contacts().size() == 1 && counting.contacts()[0].installed
            && counting.contacts()[0].retry_remaining == land_contact_retry_visits - 10,
            "WLPA-96 ten visits without progress leave 20 of 30 on an installed route");
    }
    auto replaced = LandMovement::from_checkpoint(after).value();
    LandPath replacement{LandPathStatus::found, {replaced.squads()[1].position, centre(12, 3)}, whole(100)};
    expect(replaced.install_path(1, replacement, 0) && replaced.squads()[0].temporary_first
        && replaced.members()[0].collision_lock && replaced.contacts()[0].restart_tick == 0,
        "WLPA-105 a new path for the stopped body of a moving/stopped row keeps the mover's route, its lock and its row");

    // A hard counterpart seals a one-cell corridor; both attempts fail and both charge.
    auto corridor = make_field({"###############", "###############", "###############", "...............",
        "###############", "###############", "###############", "###############", "###############"});
    saved = seed(corridor, true); saved.contacts.push_back(retained(LandContactKind::moving_stopped));
    saved.squads[1].maximum_speed = Fixed{}; // an immobile blocker cannot be pushed aside (WLPA-57): the search stays failed
    movement = LandMovement::from_checkpoint(saved).value(); publish(corridor, movement);
    expect(static_cast<bool>(movement.service_contacts(corridor.occupancy, serial, 1)), "two-pass failed path service");
    expect(movement.contacts()[0].search == LandContactSearch::no_route && movement.contacts()[0].search_passes == 2,
        "a completed no-route differs from a quota-denied request");
    expect(movement.checkpoint().contact_complexity == 2 * corridor.occupancy.cells().size(),
        "LR3-03 both failed search passes charge the whole graph");
    expect(movement.squads()[0].path == saved.squads[0].path && !movement.squads()[0].temporary_first,
        "failed search never installs a tracker or consumes the base order");


    saved = seed(field, true); saved.contacts.push_back(retained(LandContactKind::moving_stopped));
    saved.members[0].collision_lock = 99;
    // The idle blocker cannot be pushed (WLPA-57): a lock refusal now lets the push run (review #4840 F1), and this case is
    // about the refusal itself and the WLPA-92 retry that follows it.
    saved.squads[1].maximum_speed = Fixed{};
    movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 1)), "lock-rejected result service");
    // The push that runs after the refusal (it refuses the immovable blocker before any search) leaves its own no_route.
    expect(!movement.contacts()[0].search_succeeded && !movement.contacts()[0].installed
        && movement.contacts()[0].state == LandContactState::unresolvable
        && movement.contacts()[0].charged_nodes == 0 && movement.checkpoint().contact_complexity == 0,
        "a lock that refuses the install is known before the search: no search, no quota charge (#4840 B2)");
    expect(movement.squads()[0].path == saved.squads[0].path, "lock rejection preserves the ordinary path");
    saved = movement.checkpoint();
    saved.members[0].collision_lock = 0;
    movement = LandMovement::from_checkpoint(saved).value();
    for (std::uint64_t tick = 2; tick <= 16; ++tick)
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, tick)), "retry qualification");
    saved = movement.checkpoint();
    expect(saved.contacts[0].retry_remaining == 15, "unresolvable pair retains no-progress visits");
    movement = LandMovement::from_checkpoint(saved).value();
    for (std::uint64_t tick = 17; tick <= 31; ++tick)
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, tick)), "restored retry qualification");
    expect(movement.contacts()[0].installed, "unresolvable pair re-decides and installs after the bound");
    const auto retry_reference = movement.checkpoint();
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        auto parallel = LandMovement::from_checkpoint(saved).value();
        for (std::uint64_t tick = 17; tick <= 31; ++tick)
            expect(static_cast<bool>(parallel.service_contacts(field.occupancy, executor, tick)), "parallel retry qualification");
        expect(parallel.checkpoint() == retry_reference, "retry state agrees at 1/2/4/8 workers");
    }

    saved = seed(field, true); saved.contacts.push_back(retained(LandContactKind::moving_stopped));
    saved.members[1].profile.radius = whole(1000000000);
    saved.squads[1].maximum_speed = Fixed{};
    movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 1)), "oversized authored blocker footprint");
    expect(movement.contacts()[0].search == LandContactSearch::no_route,
        "oversized footprints rasterize only the actual grid and produce a completed route refusal");

    // Same-score contacts are admitted in canonical member-ID order.
    saved = seed(field, true, 4);
    saved.contacts = {retained(LandContactKind::moving_stopped), retained(LandContactKind::moving_stopped)};
    saved.contacts[1].first = 1002; saved.contacts[1].second = 1003;
    saved.contact_settings.complexity_quota = field.occupancy.cells().size();
    movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 1)), "equal-score service");
    expect(movement.contacts()[0].installed && movement.contacts()[1].search == LandContactSearch::quota_denied,
        "equal virtual scores use ascending object IDs and quota is tested per request");

    saved = seed(field); saved.contacts.push_back(retained());
    saved.members[0].profile.maximum_speed = Fixed{}; saved.squads[0].maximum_speed = Fixed{};
    saved.members[1].profile.maximum_speed = Fixed{}; saved.squads[1].maximum_speed = Fixed{};
    saved.contact_settings.minimum_prediction_distance = whole(200);
    movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 1)), "zero-speed search attempts");
    expect(movement.contacts()[0].charged_nodes == 4 * field.occupancy.cells().size(),
        "LR3-02 zero-speed attempts charge before speed admission, including role-swap alternatives");
}

void roles_and_prediction() {
    sim::InlineExecutor serial;
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = seed(field);
    saved.contact_settings.minimum_prediction_distance = whole(200);
    saved.contacts.push_back(retained());
    const auto primary = [&](LandMovement::Checkpoint input) {
        auto movement = LandMovement::from_checkpoint(std::move(input)).value(); publish(field, movement);
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 1)), "pair role service");
        return movement.checkpoint();
    };
    auto result = primary(saved);
    expect(result.contacts[0].primary == 1001 && result.contacts[0].route_actor == 1000,
        "equal formations choose higher first-member ID as primary and route the other actor");
    saved.squads[0].collision_class = units::LandCollisionGroup::large_vehicle;
    result = primary(saved);
    expect(result.contacts[0].primary == 1000 && result.contacts[0].route_actor == 1001,
        "higher container collision class precedes formation and speed choices");
    saved.squads[0].collision_class = units::LandCollisionGroup::vehicle; saved.squads[0].formation_length = whole(30);
    result = primary(saved);
    expect(result.contacts[0].primary == 1000, "longer formation precedes first-member ID");
    // Squad 1 becomes a single object (no formation): it is a body by its own member's class, equal in rank to squad 0.
    saved.squads[1].has_formation = false; saved.squads[0].maximum_speed = whole(10);
    saved.members[1].profile.collision_class = units::LandCollisionGroup::vehicle;
    saved.members[1].collision_class = static_cast<std::uint32_t>(units::LandCollisionGroup::vehicle);
    result = primary(saved);
    expect(result.contacts[0].primary == 1000, "without both formations lower maximum speed is primary");
    saved.members[0].pass_admitted = true; saved.members[1].pass_admitted = true;
    result = primary(saved);
    expect(result.contacts[0].route_actor == result.contacts[0].primary
        && result.contacts[0].route == LandContactRoute::pass, "pass setup routes the primary actor");

    saved = seed(field); saved.contacts.push_back(retained());
    saved.members[1].position.y = whole(150); saved.squads[1].position.y = whole(150);
    result = primary(saved);
    expect(result.contacts.empty() && result.contact_complexity == 0,
        "LR3-09 a stale prediction resolves without choosing or searching a maneuver");

    saved = seed(field, true); saved.squads[0].order = LandMoveOrder::idle;
    saved.members[1].position = at(44, 60); saved.squads[1].position = at(44, 60);
    auto c = retained(LandContactKind::stopped_stopped); saved.contacts.push_back(c);
    result = primary(saved);
    expect(result.contacts[0].kind == LandContactKind::stopped_stopped
        && result.contacts[0].state == LandContactState::infantry_push && result.contacts[0].installed
        && result.contact_complexity == field.occupancy.cells().size(),
        "WLPA-57 two idle overlapping containers: one is chosen and its whole container is sent to an open spot (one search)");
    saved.contact_settings.complexity_quota = 0;
    result = primary(saved);
    expect(result.contacts[0].state == LandContactState::initial && result.contact_complexity == 0
        && result.contacts[0].search == LandContactSearch::quota_denied,
        "stopped/stopped separation is queued pathfinding: a zero quota denies it");

    // Members of one generic team are bodies of their own (vehicle companies stay member-level, unchanged).
    saved = seed(field); saved.squads.pop_back(); saved.squads[0].generic_team = true;
    saved.squads[0].collision_class = units::LandCollisionGroup::none;
    saved.members[1].squad = 0; saved.members[1].position = at(50, 60);
    saved.contacts.push_back(retained());
    saved.contacts[0].first = 1; saved.contacts[0].second = 2;
    saved.members[0].slot = at(0, -2); saved.members[1].slot = at(0, 2);
    saved.contact_settings.complexity_quota = 0;
    result = primary(saved);
    expect(result.contacts[0].state == LandContactState::offset_exchange && result.contact_complexity == 0,
        "same-formation compatible offsets dispatch without queued pathfinding");
    saved.members[0].offset_compatible = false;
    result = primary(saved);
    expect(result.contacts[0].state == LandContactState::follower_speed
        && result.contacts[0].first_stopped && !result.contacts[0].second_stopped,
        "same-formation incompatible offsets use slot order and deterministic ID tie break");
}

void terrain_and_dynamic_inputs() {
    sim::InlineExecutor serial;
    auto field = make_field({"...............", "...............", "...............", ".......#.......",
        "...............", "...............", "...............", "...............", "..............."});
    auto saved = seed(field, false, 1);
    saved.squads[0].position = centre(6, 3); saved.members[0].position = centre(6, 3);
    saved.squads[0].path = {LandPathStatus::found, {centre(6, 3), centre(12, 3)}, whole(120)};
    saved.contact_settings.complexity_quota = 0;
    auto movement = LandMovement::from_checkpoint(saved).value();
    expect(static_cast<bool>(movement.step(field.occupancy, serial, whole(1))), "blocked ordinary terrain step");
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 0)), "late terrain discovery");
    expect(movement.contacts().size() == 1 && movement.contacts()[0].kind == LandContactKind::terrain
        && movement.contacts()[0].state == LandContactState::initial, "terrain discovers a distinct retained initial state");
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 1)), "terrain quota denial");
    expect(movement.contacts()[0].search == LandContactSearch::quota_denied, "terrain has explicit denied ordinary service");
    expect(!movement.contacts()[0].first_stopped, "denied terrain search does not stop the squad");
    auto away_state = movement.checkpoint();
    away_state.squads[0].path = {LandPathStatus::found, {away_state.squads[0].position, centre(2, 3)}, whole(80)};
    away_state.squads[0].next_node = 1;
    away_state.squads[0].facing = Fixed::from_ratio(1, 2).value(); // facing west, as the path leads: no turn to wait for
    away_state.members[0].facing = away_state.squads[0].facing;
    auto away = LandMovement::from_checkpoint(away_state).value();
    const auto before_away = away.squads()[0].position;
    expect(static_cast<bool>(away.step(field.occupancy, serial, dt)) && away.squads()[0].position != before_away,
        "a denied terrain contact leaves an otherwise clear squad moving");
    auto retry_state = movement.checkpoint();
    retry_state.contact_settings.complexity_quota = 100000;
    retry_state.members[0].collision_lock = 99;
    auto retry = LandMovement::from_checkpoint(retry_state).value();
    expect(static_cast<bool>(retry.service_contacts(field.occupancy, serial, 2)), "terrain rejected search");
    expect(retry.contacts()[0].state == LandContactState::unresolvable, "terrain rejection is retained for retry");
    retry_state = retry.checkpoint();
    auto denied_state = retry_state;
    denied_state.contact_settings.complexity_quota = 0;
    denied_state.contacts[0].retry_remaining = 1;
    denied_state.members[0].collision_lock = 0;
    auto denied_retry = LandMovement::from_checkpoint(denied_state).value();
    expect(static_cast<bool>(denied_retry.service_contacts(field.occupancy, serial, 3)), "terrain retry reaches zero while denied");
    expect(denied_retry.contacts()[0].retry_remaining == 0 && denied_retry.contacts()[0].search == LandContactSearch::quota_denied,
        "denied terrain retry remains ready at zero");
    denied_state = denied_retry.checkpoint();
    denied_state.contact_settings.complexity_quota = 100000;
    denied_retry = LandMovement::from_checkpoint(denied_state).value();
    expect(static_cast<bool>(denied_retry.service_contacts(field.occupancy, serial, 4)) && denied_retry.contacts()[0].installed,
        "denied terrain retry installs when quota becomes available");
    auto progressed_state = retry_state;
    progressed_state.contacts[0].retry_remaining = 1;
    ++progressed_state.members[0].progress;
    auto progressed_retry = LandMovement::from_checkpoint(progressed_state).value();
    expect(static_cast<bool>(progressed_retry.service_contacts(field.occupancy, serial, 3))
        && progressed_retry.contacts()[0].retry_remaining == land_contact_retry_visits,
        "terrain progress resets retry countdown");
    retry_state.members[0].collision_lock = 0;
    retry = LandMovement::from_checkpoint(retry_state).value();
    for (std::uint64_t tick = 3; tick <= 32; ++tick)
        expect(static_cast<bool>(retry.service_contacts(field.occupancy, serial, tick)), "terrain retry visit");
    expect(retry.contacts()[0].installed, "terrain retries and installs after backoff");
    auto settings = saved.contact_settings; settings.complexity_quota = 100000;
    expect(movement.configure_contacts(settings), "publish authored quota change");
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 5)), "terrain path admission");
    expect(movement.contacts()[0].kind == LandContactKind::terrain && movement.contacts()[0].installed,
        "terrain resolves through an accepted L4 temporary route");
    expect(movement.squads()[0].path == saved.squads[0].path, "terrain temporary path preserves the base order");
    LandPathRequest recovery;
    recovery.entity = saved.squads[0].object;
    recovery.start = movement.squads()[0].position;
    recovery.end = saved.squads[0].path.nodes.back();
    recovery.mask = saved.members[0].mask;
    recovery.radius = saved.members[0].profile.radius;
    const auto smoothed = plan(field, recovery);
    recovery.smooth = false;
    const auto cells = plan(field, recovery);
    expect(smoothed.status == LandPathStatus::found && smoothed.nodes.size() < cells.nodes.size(),
        "the ordinary route shortcuts cells around the obstacle");
    expect(movement.squads()[0].temporary_path.nodes == cells.nodes,
        "terrain recovery keeps every cell of the detour");
    saved = seed(field, false, 1);
    saved.squads[0].position.x = Fixed::from_raw(std::numeric_limits<std::int64_t>::min());
    LandContact bad_terrain; bad_terrain.first = 1000;
    bad_terrain.terrain_target.x = Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
    saved.contacts.push_back(bad_terrain);
    auto invalid_terrain = LandMovement::from_checkpoint(saved).value();
    expect(!invalid_terrain.service_contacts(field.occupancy, serial, 1),
        "terrain prediction arithmetic failure propagates a diagnostic instead of a route outcome");
    saved = seed(field, false, 1);
    LandContact outside; outside.first = 1000; outside.terrain_target = at(1000000000, 60);
    saved.contacts.push_back(outside); saved.squads[0].path.nodes.back() = outside.terrain_target;
    auto outside_terrain = LandMovement::from_checkpoint(saved).value();
    expect(static_cast<bool>(outside_terrain.service_contacts(field.occupancy, serial, 1))
        && outside_terrain.contacts()[0].search == LandContactSearch::no_route,
        "out-of-grid terrain endpoints fail before a world-distance-sized sampling loop");

    auto dynamic = make_field(std::vector<std::string>(5, std::string(7, '.')));
    auto req = request(*dynamic.terrain, 1, 2, 5, 2);
    const auto ordinary = plan(dynamic, req);
    auto empty_dynamic = req;
    empty_dynamic.blocked_cells.clear(); empty_dynamic.collision_cells.clear();
    expect(plan(dynamic, empty_dynamic) == ordinary,
        "L4 result remains identical with explicitly empty dynamic geometry");
    req.blocked_cells = {17};
    const auto route = plan(dynamic, req);
    expect(route.status == LandPathStatus::found && route.nodes.size() > 2,
        "copied hard dynamic cells participate in L4 smoothing and search");
    req.blocked_cells.clear();
    req.collision_cells = {31, 3, 10, 17, 24}; // deliberately unordered, a complete soft barrier
    expect(plan(dynamic, req).status == LandPathStatus::no_route, "first pass excludes collision-marked edges");
    req.allow_collision_edges = true;
    expect(plan(dynamic, req).status == LandPathStatus::found, "second pass admits collision-marked edges");
    req.allow_collision_edges = false; req.collision_cells.clear(); req.blocked_cells = {17};
    LandPathArena arena;
    auto search = LandPathService::begin(dynamic.occupancy, arena, req);
    static_cast<void>(LandPathService::step(search, 1));
    const auto checkpoint = search.checkpoint();
    auto resumed = LandPathService::restore(dynamic.occupancy, arena, checkpoint);
    expect(static_cast<bool>(resumed), "dynamic geometry is part of the L4 typed checkpoint");
    while (!search.ended()) static_cast<void>(search.run(1));
    if (resumed) {
        while (!resumed.value().ended()) static_cast<void>(resumed.value().run(1));
        expect(resumed.value().result() == search.result(), "restored dynamic search preserves exact hard-cell admission");
    }
}

void live_subtype_and_bounded_escape_retries() {
    sim::InlineExecutor serial;
    auto field = make_field(std::vector<std::string>(21, std::string(15, '.')));
    auto saved = seed(field, true);
    saved.squads[0].order = LandMoveOrder::idle;
    saved.members[1].position = at(44, 60); saved.squads[1].position = at(44, 60);
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 0)), "stopped pair discovery");
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 1)), "stopped pair retained service");
    expect(movement.contacts()[0].kind == LandContactKind::stopped_stopped
        && movement.contacts()[0].state == LandContactState::infantry_push && movement.contacts()[0].installed,
        "subtype regression begins stopped/stopped and sends one container to an open spot");
    saved = movement.checkpoint(); saved.squads[0].progress = 7; saved.squads[1].progress = 9;
    movement = LandMovement::from_checkpoint(saved).value();
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 2)), "stopped-pair progress baseline refresh");
    expect(movement.contacts()[0].first_progress == 7 && movement.contacts()[0].second_progress == 9,
        "early stopped/stopped return consumes current progress baselines");
    saved = movement.checkpoint(); saved.squads[0].order = LandMoveOrder::following;
    // The retained key survives a restored live behaviour transition; no replacement notification
    // recreates it, so frozen subtype dispatch cannot accidentally pass this regression.
    movement = LandMovement::from_checkpoint(saved).value();
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 3)), "live moving/stopped transition");
    expect(movement.contacts()[0].kind == LandContactKind::moving_stopped
        && movement.contacts()[0].installed, "live moving state replaces the stale stopped/stopped dispatcher; the installed route stays");

    saved = seed(field, false, 16); saved.contact_settings.complexity_quota = 0;
    saved.contact_settings.minimum_prediction_distance = whole(200);
    for (auto& m : saved.members) m.profile.maximum_speed = Fixed{};
    for (auto& s : saved.squads) s.maximum_speed = Fixed{};
    for (sim::EntityId first = 1; first < 16; first += 2) {
        auto c = retained(); c.first = 1000 + first - 1; c.second = c.first + 1; c.deadlock_remaining = 1;
        saved.contacts.push_back(c);
    }
    movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 1)), "eight initial failed escape attempts");
    const auto total_charges = [](const LandMovement& moving) {
        std::uint64_t total = 0;
        for (const auto& c : moving.contacts()) total += c.charged_nodes;
        return total;
    };
    const auto initial_charge = total_charges(movement);
    expect(initial_charge == 16 * field.occupancy.cells().size(), "each first qualified escape makes only its two attempted passes");
    for (std::uint64_t frame = 2; frame < 10; ++frame) {
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, frame)), "denied failed-escape retry visit");
        expect(total_charges(movement) == initial_charge,
            "N stuck pairs do not re-search every tick outside the quota after their first failed escape");
    }
    const auto checkpoint = movement.checkpoint();
    movement = LandMovement::from_checkpoint(checkpoint).value();
    expect(movement.checkpoint() == checkpoint, "failed-escape admission state and progress baselines survive restore");
    auto settings = checkpoint.contact_settings; settings.complexity_quota = field.occupancy.cells().size();
    expect(movement.configure_contacts(settings), "enable one graph's authored retry quota");
    // #4840 B3: a failed escape waits the WLPA-92 retry count of visits without pair progress before it searches again, also
    // while the quota would admit it (it used to search on every admitted tick). It failed at frame 1; frames 2-31 are the
    // 30 counted visits (ordinary service, not queued); frame 32 queues the retry.
    for (std::uint64_t frame = 10; frame < 32; ++frame) {
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, frame)), "failed escape backoff visit");
        expect(total_charges(movement) == initial_charge, "a failed escape does not search again before the retry count");
    }
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 32)), "quota-admitted failed escape retry");
    expect(total_charges(movement) == initial_charge + 2 * field.occupancy.cells().size(),
        "after the retry count one admitted two-pass retry may overshoot quota and denies the remaining stuck pairs");
    std::size_t terminal = 0, ready = 0;
    for (const auto& c : movement.contacts()) {
        terminal += c.state == LandContactState::no_action && !c.first_stopped && !c.second_stopped;
        ready += c.retry_failed && c.retry_remaining == 0 && c.search == LandContactSearch::quota_denied;
    }
    expect(terminal == 1 && ready == 7,
        "WLPA-97: the second failed escape takes the terminal no_action rung; the denied ones stay ready at zero");
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 33))
        && total_charges(movement) == initial_charge + 2 * field.occupancy.cells().size(),
        "no stuck pair searches again before the quota resets");
}

void deadlock() {
    LandContact c = retained();
    for (int i = 0; i < 100; ++i)
        expect(!land_deadlock_visit(c, whole(10), Fixed{}, Fixed{}, Fixed{}, whole(1), whole(1), true, false),
            "nonqualifying assigned speed does not become an elapsed-time deadlock");
    expect(c.deadlock_remaining == 30 && !c.recorded_member, "nonqualifying visits preserve counter and clear recorded member");
    expect(!land_deadlock_visit(c, Fixed{}, Fixed{}, Fixed{}, Fixed{}, whole(1), whole(1), true, true)
        && c.deadlock_remaining == 30, "observed progress does not count as a deadlock qualification");
    expect(!land_deadlock_visit(c, Fixed{}, Fixed{}, whole(1), Fixed{}, whole(1), whole(1), true, false)
        && c.deadlock_remaining == 30, "collision-modified threshold equality does not qualify");
    for (int i = 0; i < 29; ++i)
        expect(!land_deadlock_visit(c, Fixed{}, Fixed{}, Fixed{}, Fixed{}, Fixed{}, Fixed{}, true, false),
            "nonpositive acceleration uses LR3-11 fallback without premature recovery");
    expect(c.deadlock_remaining == 1 && land_deadlock_visit(c, Fixed{}, Fixed{}, Fixed{}, Fixed{},
        Fixed{}, Fixed{}, true, false), "the thirtieth qualified visit enters deadlock");

    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = seed(field); saved.contacts.push_back(retained());
    saved.contact_settings.minimum_prediction_distance = whole(200);
    saved.contact_settings.complexity_quota = 0;
    saved.contacts[0].deadlock_remaining = 1;
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    sim::InlineExecutor serial;
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 1)), "retained qualified pair escape");
    expect(movement.contacts()[0].state == LandContactState::recovery && movement.contacts()[0].installed,
        "LR3-07 active deadlock escapes through ordinary service even with zero queued quota");
    expect(movement.contacts()[0].route_actor == movement.contacts()[0].primary
        && movement.contacts()[0].first_stopped != movement.contacts()[0].second_stopped
        && movement.contacts()[0].route == LandContactRoute::escape_opposed,
        "LR3-12 recovery assigns escaping/stopped roles and opposed-direction option");
    const auto recovered = movement.checkpoint();
    expect(LandMovement::from_checkpoint(recovered)->checkpoint() == recovered,
        "deadlock count, roles, temporary tracker, locks and quota round trip");
    auto invalid = recovered; invalid.contacts[0].deadlock_remaining = 31;
    expect(!LandMovement::from_checkpoint(invalid), "invalid restored deadlock counter refused");
    invalid = recovered; invalid.contacts[0].route_actor = 0;
    expect(!LandMovement::from_checkpoint(invalid), "installed tracker without a route actor refused");
    const auto stopped = movement.members()[0].position;
    for (std::uint64_t frame = 2; frame < 20; ++frame) {
        expect(static_cast<bool>(movement.step(field.occupancy, serial, dt)), "escape physical turn");
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, frame)), "escape retained service");
    }
    expect(movement.members()[0].position == stopped && movement.members()[1].position != recovered.members[1].position,
        "two-member recovery physically advances escape actor while counterpart stays stopped");

    // Same live escape and same separation along the lane. The peer must
    // still yield on a crossing leg, but can move once the actor is clear.
    // It does so on a first attempt and after a failed one.
    for (const bool failed : {false, true}) for (const bool vehicle : {false, true}) for (const int lane : {3, 6}) {
        auto trial = recovered;
        trial.contacts[0].retry_failed = failed;
        trial.squads[0].path = plan(field, request(*field.terrain, 2, 3, 8, 3));
        if (vehicle) {
            trial.squads[0].maximum_speed = trial.members[0].profile.maximum_speed = whole(40);
            ++trial.squads[1].progress;
        } else trial.squads[0].collision_class = units::LandCollisionGroup::infantry;
        auto& escaping = trial.squads[1];
        escaping.position = trial.members[1].position = centre(7, lane);
        escaping.temporary_path = {LandPathStatus::found, {centre(12, lane), escaping.position, centre(2, lane)}, whole(200)};
        escaping.temporary_next = 2;
        if (vehicle) {
            escaping.temporary_path.nodes.erase(escaping.temporary_path.nodes.begin());
            escaping.temporary_next = 1;
        }
        auto pair = LandMovement::from_checkpoint(trial).value();
        publish(field, pair);
        expect(static_cast<bool>(pair.service_contacts(field.occupancy, serial, 2)), "recheck the live escape");
        expect(!pair.contacts().empty() && pair.contacts().front().installed
            && pair.contacts().front().first_stopped == (lane == 3) && pair.squads()[1].temporary_first != 0,
            "release only the clear peer while retaining the actor's recovery path");
        expect(static_cast<bool>(pair.step(field.occupancy, serial, dt)), "step the yielding pair");
        expect((pair.squads()[0].position == stopped) == (lane == 3),
            "the waiting squad moves only after the crossing is clear");
        if (vehicle && lane == 6) {
            // Put a third, idle vehicle in the released tank's lane. Step
            // without another service pass to exercise the sweep alone.
            auto blocked = pair.checkpoint();
            const auto extra = seed(field, false, 3);
            blocked.squads.push_back(extra.squads.back());
            blocked.members.push_back(extra.members.back());
            blocked.squads.back().order = LandMoveOrder::idle;
            blocked.squads.back().position = blocked.members.back().position = centre(4, 3);
            auto traffic = LandMovement::from_checkpoint(blocked).value();
            publish(field, traffic);
            auto closest = whole(1000);
            for (int tick = 0; tick < 60; ++tick) {
                expect(static_cast<bool>(traffic.step(field.occupancy, serial, dt)), "step toward live blocker");
                closest = std::min(closest, distance(traffic.squads()[0].position, traffic.squads()[2].position));
            }
            expect(closest >= whole(11) && closest < whole(20),
                "released tank approaches the live blocker without passing through it");
        }
    }

    // A first leg can run the whole way. An equally fast partner is released on it once the actor has walked away: not
    // while the pair is still near, and not at any distance when the actor has only just set out.
    for (const bool walked : {true, false}) for (const int lane : {5, 8}) {
        auto trial = recovered;
        trial.squads[0].path = plan(field, request(*field.terrain, 2, 3, 8, 3));
        auto& escaping = trial.squads[1];
        escaping.position = trial.members[1].position = centre(lane == 5 ? 4 : 12, lane);
        const auto set_out = walked ? centre(lane == 5 ? 7 : 9, lane) : escaping.position;
        escaping.temporary_path = {LandPathStatus::found, {set_out, centre(lane == 5 ? 2 : 14, lane)}, whole(100)};
        escaping.temporary_next = 1;
        auto pair = LandMovement::from_checkpoint(trial).value();
        publish(field, pair);
        expect(static_cast<bool>(pair.service_contacts(field.occupancy, serial, 2)), "recheck a long first leg");
        expect(!pair.contacts().empty() && pair.contacts().front().installed
            && pair.contacts().front().first_stopped == (lane == 5 || !walked),
            "a partner on a long first leg is released only when the actor has walked away");
    }

    saved = seed(field, false, 3); saved.contact_settings.minimum_prediction_distance = whole(250);
    saved.members[2].position = at(240, 65); saved.squads[2].position = at(240, 65);
    saved.squads[2].facing = Fixed::from_ratio(1, 2).value();
    saved.squads[2].path = {LandPathStatus::found, {at(240, 65), at(40, 65)}, whole(200)};
    saved.members[2].facing = saved.squads[2].facing;
    saved.squads[0].collision_class = units::LandCollisionGroup::giant_vehicle;
    saved.contacts = {retained(), retained()}; saved.contacts[1].second = 1002;
    for (auto& entry : saved.contacts) { entry.state = LandContactState::deadlocked; entry.deadlock_remaining = 0; }
    movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 1)), "multi-source deadlock service");
    expect(!movement.contacts()[0].installed && !movement.contacts()[1].installed,
        "LR3-12 multiple retained deadlock sources do not take the single-counterpart escape branch");
}

void head_on() {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = seed(field); saved.contact_settings.complexity_quota = 0;
    auto movement = LandMovement::from_checkpoint(saved).value();
    sim::InlineExecutor serial;
    bool yielded = false, escaped = false;
    std::string trace; // one line per 5 frames, printed only when the contract fails
    std::uint64_t too_close = 0, first_too_close = 0;
    const auto real = [](Fixed n) { return static_cast<double>(n.raw()) / Fixed::scale; };
    for (std::uint64_t frame = 0; frame < 900; ++frame) {
        expect(static_cast<bool>(movement.step(field.occupancy, serial, dt)), "head-on ordinary turn");
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, frame)), "head-on late turn");
        for (const auto& contact : movement.contacts()) {
            yielded |= contact.first_stopped || contact.second_stopped;
            escaped |= contact.state == LandContactState::recovery && contact.motion_observed;
        }
        if (frame % 5 == 0) {
            trace += "frame " + std::to_string(frame) + " gap " + std::to_string(real(distance(movement.members()[0].position,
                movement.members()[1].position)));
            for (const auto& s : movement.squads()) trace += " | squad " + std::to_string(s.object) + " at "
                + std::to_string(real(s.position.x)) + ',' + std::to_string(real(s.position.y)) + " speed " + std::to_string(real(s.speed))
                + " assigned " + std::to_string(real(s.assigned_speed)) + " order " + std::to_string(static_cast<int>(s.order))
                + " temp " + std::to_string(s.temporary_first) + '/' + std::to_string(s.temporary_next);
            for (const auto& c : movement.contacts()) trace += " | contact " + std::to_string(c.first) + '-' + std::to_string(c.second)
                + " kind " + std::to_string(static_cast<int>(c.kind)) + " state " + std::to_string(static_cast<int>(c.state))
                + " stop " + std::to_string(c.first_stopped) + std::to_string(c.second_stopped) + " dl " + std::to_string(c.deadlock_remaining)
                + " installed " + std::to_string(c.installed) + " search " + std::to_string(static_cast<int>(c.search))
                + " motion " + std::to_string(c.motion_observed) + " actor " + std::to_string(c.route_actor);
            trace += '\n';
        }
        // The bodies are the containers: they never come closer than the summed radii (12). The soldiers are not bodies and
        // lag or lead their container by a fraction of a unit while it starts and stops (job body-job6 measured 11.77 at the
        // first frames of the escape, with the containers 13.3 apart), so they only have to stay within one unit of that.
        if (!(distance(movement.squads()[0].position, movement.squads()[1].position) >= whole(12))
            || !(distance(movement.members()[0].position, movement.members()[1].position) >= whole(11))) {
            ++too_close;
            if (first_too_close == 0) first_too_close = frame + 1;
        }
    }
    // Both squads must get to their ends: a pair stuck on its escape route still shows one tick of motion on a recovery row,
    // so progress alone cannot tell a passed pair from a held one.
    const bool both_reached = movement.squads()[0].order == LandMoveOrder::reached && movement.squads()[1].order == LandMoveOrder::reached;
    expect(yielded && escaped && both_reached, "head-on pair yields deterministically, escapes, and both squads reach their ends");
    expect(too_close == 0, "head-on squads never pass through one another (containers 12 apart, soldiers within one unit of that)");
    if (!(yielded && escaped && both_reached) || too_close != 0) std::cerr << "head-on yielded=" << yielded << " escaped=" << escaped
        << " both_reached=" << both_reached << " frames_closer_than_12=" << too_close << " first=" << first_too_close << '\n' << trace;
}

// F2: a pushed idle squad walks a temporary route with no base path. When the body that pushed it dies, the route is cleared
// and the squad's move is complete: the state must stay valid (a refused removal would abort the match).
void pushed_squad_pusher_dies() {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = seed(field, true);
    auto& pushed = saved.squads[0];
    pushed.order = LandMoveOrder::recovering; pushed.path = {}; pushed.next_node = 0;
    pushed.temporary_path = LandPath{LandPathStatus::found, {pushed.position, centre(4, 3)}, whole(40)};
    pushed.temporary_next = 1; pushed.temporary_first = 1000; pushed.temporary_second = 1001;
    // The route is owned by an installed contact row (a state with a route and no row is refused).
    auto row = retained(LandContactKind::moving_stopped);
    row.installed = true; row.search_succeeded = true; row.search = LandContactSearch::installed;
    row.route_actor = 1000; row.state = LandContactState::infantry_push;
    saved.contacts.push_back(row);
    auto movement = LandMovement::from_checkpoint(saved);
    expect(movement.has_value(), "a pushed routeless squad is a valid state");
    if (!movement) return;
    const bool removed = movement->remove_member(2); // the last soldier of the pusher (squad 1)
    expect(removed, "the pusher's death is accepted while the pushed squad walks its route");
    if (!removed) return;
    expect(movement->squads().size() == 1 && movement->squads()[0].order == LandMoveOrder::reached
        && movement->squads()[0].temporary_first == 0, "the pushed squad's move is complete when its route is cleared");
    expect(LandMovement::from_checkpoint(movement->checkpoint()).has_value(), "the state after the death restores");
}

// How the body a detour goes round leaves the field: its last member dies, or its squad boards or jumps (one call for both).
enum class Leaves { by_death, by_detach };
bool take_away(LandMovement& movement, Leaves how, sim::EntityId squad, sim::EntityId member) {
    return how == Leaves::by_death ? movement.remove_member(member) : movement.detach_squad(squad).has_value();
}
LandMovingMember detour_member(sim::EntityId id, std::size_t squad, sim::math::Vec2 position, units::LandCollisionGroup group) {
    LandMovingMember member;
    member.object = id; member.squad = squad; member.position = position; member.mask = walker;
    member.profile = {whole(20), whole(45), whole(60), whole(1), whole(6), false, group};
    member.hard_x = member.hard_y = whole(4);
    return member;
}

// #12468: every member of a generic team tracks the team's detour itself. When the body it goes round leaves, the members'
// trackers and locks go with the route: a refused removal aborts the match.
void generic_detour_body_leaves(units::LandCollisionGroup group, Leaves how) {
    auto field = make_field(std::vector<std::string>(15, std::string(24, '.')));
    sim::InlineExecutor serial;
    LandMovement::Checkpoint saved;
    saved.contact_settings = {100000, 5, whole(2), whole(120)};
    LandMovingSquad team;
    team.object = 1000; team.has_formation = team.generic_team = true;
    team.position = centre(2, 7); team.maximum_speed = whole(20);
    LandMovingSquad vehicle;
    vehicle.object = 1001; vehicle.position = centre(8, 7); vehicle.collision_class = units::LandCollisionGroup::vehicle;
    saved.squads = {team, vehicle};
    for (int i = 0; i < 3; ++i) {
        saved.members.push_back(detour_member(static_cast<sim::EntityId>(1 + i), 0, at(40, 140 + 14 * i), group));
        saved.members.back().slot = at(0, 14 * i);
    }
    saved.members.push_back(detour_member(9, 1, vehicle.position, units::LandCollisionGroup::vehicle));
    auto movement = LandMovement::from_checkpoint(saved).value();
    expect(movement.install_path(0, plan(field, request(*field.terrain, 2, 7, 20, 7)), 0), "the generic team takes the move");
    bool detour = false;
    for (std::uint64_t tick = 1; tick < 600 && !detour; ++tick) {
        expect(static_cast<bool>(movement.step(field.occupancy, serial, dt))
            && static_cast<bool>(movement.service_contacts(field.occupancy, serial, tick)), "generic detour turn");
        detour = movement.squads()[0].temporary_first == 1001 || movement.squads()[0].temporary_second == 1001;
    }
    expect(detour && movement.members()[0].temporary_next == 1 && movement.members()[0].collision_lock == 1001,
        "the generic team starts a detour round the idle vehicle");
    if (!detour) return;
    const bool accepted = take_away(movement, how, 1001, 9);
    expect(accepted, how == Leaves::by_death ? "#12468 the death of the body a generic team goes round is accepted"
        : "#12468 boarding or jumping of the body a generic team goes round is accepted");
    if (!accepted) return;
    expect(movement.squads().size() == 1 && movement.squads()[0].temporary_first == 0 && movement.squads()[0].temporary_second == 0
        && movement.squads()[0].temporary_path.nodes.empty(), "the team's detour goes with the body");
    expect(movement.members().size() == 3 && std::all_of(movement.members().begin(), movement.members().end(),
        [](const auto& m) { return m.temporary_next == 0 && m.collision_lock == 0; }), "no team member keeps a detour tracker or a lock");
    expect(LandMovement::from_checkpoint(movement.checkpoint()).has_value(), "the state after the removal restores");
}

// #12470: a lock left on a body that is gone refused every later detour, so the vehicle gave up at the next obstacle.
void detour_body_leaves_and_mover_arrives(Leaves how) {
    auto field = make_field(std::vector<std::string>(15, std::string(24, '.')));
    sim::InlineExecutor serial;
    LandMovement::Checkpoint saved;
    saved.contact_settings = {100000, 5, whole(2), whole(120)};
    for (std::size_t i = 0; i < 3; ++i) { // the mover, and two vehicles that cannot move on its line
        LandMovingSquad squad;
        squad.object = static_cast<sim::EntityId>(1000 + i); squad.position = centre(i == 0 ? 2 : i == 1 ? 7 : 13, 7);
        squad.collision_class = units::LandCollisionGroup::vehicle; squad.maximum_speed = i == 0 ? whole(20) : Fixed{};
        saved.squads.push_back(squad);
        saved.members.push_back(detour_member(static_cast<sim::EntityId>(1 + i), i, squad.position, units::LandCollisionGroup::vehicle));
    }
    auto movement = LandMovement::from_checkpoint(saved).value();
    expect(movement.install_path(0, plan(field, request(*field.terrain, 2, 7, 20, 7)), 0), "the vehicle takes the move");
    bool gone = false;
    for (std::uint64_t tick = 1; tick < 1500 && movement.squads()[0].order != LandMoveOrder::reached; ++tick) {
        expect(static_cast<bool>(movement.step(field.occupancy, serial, dt))
            && static_cast<bool>(movement.service_contacts(field.occupancy, serial, tick)), "vehicle detour turn");
        if (gone || movement.squads()[0].temporary_first == 0) continue;
        gone = true;
        expect(movement.members()[0].collision_lock == 1001, "the first detour locks the vehicle to the first obstacle");
        expect(take_away(movement, how, 1001, 2), "the first obstacle leaves the field");
        expect(movement.members()[0].collision_lock == 0, "#12470 no member keeps a lock to a body that is gone");
    }
    expect(gone, "the vehicle starts a detour round the first obstacle");
    expect(movement.squads()[0].order == LandMoveOrder::reached && movement.squads()[0].position.x > whole(395),
        how == Leaves::by_death ? "#12470 the vehicle passes the next obstacle and arrives after the first one died"
            : "#12470 the vehicle passes the next obstacle and arrives after the first one boarded or jumped");
}

void detour_body_leaves() {
    for (const auto how : {Leaves::by_death, Leaves::by_detach}) {
        generic_detour_body_leaves(units::LandCollisionGroup::infantry, how);
        generic_detour_body_leaves(units::LandCollisionGroup::vehicle, how);
        detour_body_leaves_and_mover_arrives(how);
    }
}

// A stormtrooper squad has no detour in a one-cell passage. A failed
// path-around must not give the squad a move order for the idle walker.
void infantry_meets_idle_walker(units::LandCollisionGroup group, int degrees) {
    sim::InlineExecutor serial;
    auto corridor = make_field({"###############", "###############", "###############", "...............",
        "###############", "###############", "###############", "###############", "###############"});
    auto saved = seed(corridor, true);
    saved.squads[0].collision_class = units::LandCollisionGroup::infantry;
    saved.squads[0].speed = whole(20);
    auto& walker_squad = saved.squads[1];
    walker_squad.has_formation = false;
    walker_squad.path = {};
    walker_squad.next_node = 0;
    auto& walker_body = saved.members[1];
    walker_body.source.locomotor = "WALK_LOCOMOTOR";
    walker_body.profile.collision_class = group;
    const auto angle = Fixed::from_ratio(degrees, 360).value();
    walker_body.profile.close_enough_angle = angle;
    expect(!walker_body.walker_needs_start_turn(angle, dt), "the authored start angle is inclusive");
    expect(walker_body.walker_needs_start_turn(Fixed::from_raw(-angle.raw() - 1), dt),
        "one fixed-point step outside the angle needs a turn");
    expect(!walker_body.walker_needs_start_turn(Fixed::from_raw(angle.raw() + 1), Fixed::from_raw(angle.raw() + 1)), "one frame of yaw is admitted");
    const auto start = walker_body.position;
    // The seed uses +1/2 turn, which the first step normalizes to -1/2.
    const auto facing = sim::math::wrap_turn(walker_body.facing);
    auto movement = LandMovement::from_checkpoint(saved).value();
    publish(corridor, movement);
    expect(static_cast<bool>(movement.service_contacts(corridor.occupancy, serial, 0)), "discover infantry and walker");
    expect(movement.contacts().size() == 1, "the pass predicts a contact with the stationary walker");
    bool yielded = false, moved = false, turned = false;
    for (std::uint64_t tick = 1; tick <= 180; ++tick) {
        expect(static_cast<bool>(movement.service_contacts(corridor.occupancy, serial, tick)), "service infantry and walker");
        const auto& squad = movement.squads()[1];
        const auto& member = movement.members()[1];
        yielded |= squad.temporary_first != 0 || member.collision_lock != 0;
        expect(static_cast<bool>(movement.step(corridor.occupancy, serial, dt)), "step infantry and walker");
        moved |= squad.position != start || member.position != start || member.speed != Fixed{};
        turned |= sim::math::wrap_turn(member.facing) != facing;
    }
    expect(!yielded, "the passing team cannot install a route or lock on the walker");
    expect(!moved, "the idle walker stays in place in the corridor");
    expect(!turned, "the idle walker keeps its heading in the corridor");
    expect(movement.squads()[0].position.x < start.x, "blocked infantry do not walk through the walker");

    // On open ground the team can clear an initial overlap. Its start
    // cell and all eight neighbours lie inside the summed radii (46).
    auto open = make_field(std::vector<std::string>(9, std::string(15, '.')));
    saved.squads[0].position = saved.members[0].position = centre(6, 3);
    saved.squads[0].path = {LandPathStatus::found, {centre(6, 3), centre(12, 3)}, whole(120)};
    walker_body.profile.radius = whole(40);
    auto passing = LandMovement::from_checkpoint(saved).value();
    publish(open, passing);
    expect(static_cast<bool>(passing.service_contacts(open.occupancy, serial, 0)), "discover overlapping approach");
    expect(static_cast<bool>(passing.service_contacts(open.occupancy, serial, 1)), "route overlapping approach");
    const auto& detour = passing.squads()[0].temporary_path;
    expect(detour.nodes.size() > 2 && detour.nodes.front() == saved.squads[0].position
        && distance(detour.nodes[1], start) >= whole(46) && detour.nodes.back() == centre(12, 3),
        "the infantry step clear and keep their destination");
    expect(!passing.squads()[1].temporary_first && !passing.members()[1].collision_lock,
        "the stationary walker receives no route or lock");
}

// A lone heavy walker and a stormtrooper team. Exercise the temporary route a
// contact installs with no base move, and a normal move past the same team.
void walker_after_push() {
    sim::InlineExecutor serial;
    for (const bool pushed : {true, false}) {
        auto field = make_field(std::vector<std::string>(15, std::string(20, '.')));
        auto saved = seed(field, true);
        auto& squad = saved.squads[0];
        auto& body = saved.members[0];
        squad.has_formation = false;
        squad.maximum_speed = whole(15);
        squad.position = body.position = at(140, 120);
        body.source.locomotor = "WALK_LOCOMOTOR";
        body.profile = {whole(15), whole(30), whole(30), Fixed::from_ratio(1, 6).value(), whole(16), true,
            units::LandCollisionGroup::giant_vehicle};
        body.profile.close_enough_angle = Fixed::from_ratio(30, 360).value();
        body.profile.start_clock = true;
        body.profile.start_clip_ticks = 30;
        body.walker.pivot_rate = Fixed::from_ratio(1, 12).value();
        body.walker.frames = {30, 30, 30, 30, 0};
        body.walker.steps = {whole(1), whole(1), whole(1), whole(1), {}};
        body.hard_x = body.hard_y = whole(12);
        saved.squads[1].collision_class = units::LandCollisionGroup::infantry;
        saved.squads[1].position = saved.members[1].position = at(162, 120);
        if (pushed) {
            squad.order = LandMoveOrder::recovering;
            squad.path = {};
            squad.next_node = 0;
            squad.temporary_path = LandPath{LandPathStatus::found, {squad.position, at(134, 120)}, whole(6)};
            squad.temporary_next = 1;
            squad.temporary_first = 1000;
            squad.temporary_second = 1001;
            body.collision_lock = 1001;
            auto row = retained(LandContactKind::moving_stopped);
            row.installed = row.search_succeeded = true;
            row.search = LandContactSearch::installed;
            row.route_actor = 1000;
            row.state = LandContactState::infantry_push;
            saved.contacts.push_back(row);
        } else {
            squad.path = LandPath{LandPathStatus::found, {squad.position, at(240, 120)}, whole(100)};
        }
        auto movement = LandMovement::from_checkpoint(saved).value();
        publish(field, movement);
        for (std::uint64_t tick = 0; tick < 900; ++tick) {
            expect(static_cast<bool>(movement.step(field.occupancy, serial, dt)), "walker and troopers step");
            expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, tick)), "walker and troopers contacts");
        }
        const auto& member = movement.members()[0];
        const auto& parent = movement.squads()[0];
        expect(parent.order == LandMoveOrder::reached && !parent.temporary_first, "walker route is complete");
        expect(member.speed == Fixed{} && member.state == LandWalkState::stopped && distance(member.position, parent.position) < whole(1),
            pushed ? "walker settles after the short push" : "walker settles after walking past a trooper");
    }
}

void stopped_path_around() {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = seed(field, true);
    auto movement = LandMovement::from_checkpoint(saved).value();
    sim::InlineExecutor serial;
    bool searched = false, installed = false, moved = false;
    for (std::uint64_t tick = 0; tick < 1500; ++tick) {
        expect(static_cast<bool>(movement.step(field.occupancy, serial, dt)), "moving/stopped ordinary turn");
        const auto before = movement.members()[0].position;
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, tick)), "moving/stopped late turn");
        expect(movement.members()[0].position == before, "late contact service cannot displace members");
        for (const auto& c : movement.contacts()) {
            searched |= c.search_succeeded; installed |= c.installed; moved |= c.motion_observed;
        }
        expect(distance(movement.members()[0].position, movement.members()[1].position) >= whole(12),
            "moving/stopped detour never penetrates the stopped counterpart");
    }
    expect(searched && installed && moved, "search success, installation and later physical motion are all observed");
    expect(movement.squads()[0].order == LandMoveOrder::reached
        && movement.squads()[0].position == centre(12, 3), "moving squad passes the stopped member and completes its base order");
    expect(movement.squads()[1].position == saved.squads[1].position, "stopped counterpart stays stopped");
}

struct CrowdResult {
    LandMovement::Checkpoint state;
    std::uint64_t trace{};
};
CrowdResult crowd(const sim::PartitionExecutor& executor, bool restore, std::size_t workers, bool full_scan = false) {
    std::vector<std::string> picture(13, std::string(21, '.'));
    for (std::size_t y = 0; y < picture.size(); ++y) if (y < 5 || y > 7) picture[y][10] = '#';
    auto field = make_field(picture);
    LandMovement::Checkpoint saved;
    saved.contact_settings = {150, 5, whole(2), whole(80)};
    for (std::size_t i = 0; i < 8; ++i) {
        const bool east = i % 2 == 0;
        const auto lane = static_cast<std::int64_t>(i / 2);
        LandMovingSquad s;
        s.object = static_cast<sim::EntityId>(1000 + i);
        s.collision_class = units::LandCollisionGroup::vehicle;
        s.position = centre(east ? 2 + lane : 18 - lane, 4 + lane);
        s.facing = east ? Fixed{} : Fixed::from_ratio(1, 2).value();
        s.maximum_speed = whole(20); s.rear_extent = whole(8); s.formation_length = whole(12);
        auto req = request(*field.terrain, east ? 2 + lane : 18 - lane, 4 + lane, east ? 18 : 2, 4 + lane);
        s.path = plan(field, req); s.next_node = 1; s.order = LandMoveOrder::following;
        saved.squads.push_back(s);
        for (std::size_t j = 0; j < 2; ++j) {
            LandMovingMember m;
            m.object = static_cast<sim::EntityId>(2 * i + 2 - j); m.squad = i;
            m.slot = at(0, j ? 6 : -6); m.position = s.position;
            m.position.y = Fixed::from_raw(m.position.y.raw() + m.slot.y.raw() * (east ? 1 : -1));
            m.facing = s.facing; m.mask = walker;
            m.profile = {whole(30), whole(45), whole(60), whole(1), whole(4), false, eawr::units::LandCollisionGroup::none};
            saved.members.push_back(m);
        }
    }
    auto movement = LandMovement::from_checkpoint(saved).value();
    movement.set_reference_pair_scans(full_scan);
    std::uint64_t trace = 1469598103934665603ULL;
    const auto mix = [&](std::uint64_t value) { trace = (trace ^ value) * 1099511628211ULL; };
    bool saw_contact = false, saw_response = false;
    const auto start = std::chrono::steady_clock::now();
    for (std::uint64_t tick = 0; tick < 1200; ++tick) {
        expect(static_cast<bool>(movement.step(field.occupancy, executor, dt)), "crowd ordinary motion");
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, executor, tick)), "crowd late contact service");
        for (const auto& m : movement.members()) {
            mix(static_cast<std::uint64_t>(m.position.x.raw())); mix(static_cast<std::uint64_t>(m.position.y.raw()));
            mix(static_cast<std::uint64_t>(m.speed.raw()));
        }
        for (const auto& c : movement.contacts()) {
            saw_contact = true; saw_response |= c.search != LandContactSearch::none || c.first_stopped || c.second_stopped;
            mix(c.first); mix(c.second); mix(static_cast<std::uint64_t>(c.state)); mix(c.deadlock_remaining);
            mix(static_cast<std::uint64_t>(c.search)); mix(c.charged_nodes);
        }
        if (restore && (tick == 0 || tick == 1 || tick == 29 || tick == 30 || tick == 71 || tick == 301 || tick == 700)) {
            const auto checkpoint = movement.checkpoint();
            auto resumed = LandMovement::from_checkpoint(checkpoint);
            expect(resumed && resumed->checkpoint() == checkpoint, "crowd arbitrary-tick authoritative round trip");
            if (resumed) movement = std::move(*resumed);
            movement.set_reference_pair_scans(full_scan);
        }
    }
    const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    std::cout << "synthetic-land-contacts workers=" << workers << " squads=8 members=16 ticks=1200 ms_per_tick="
        << elapsed / 1200 << " trace=" << trace << '\n';
    expect(saw_contact && saw_response, "chokepoint crowd exercises retained contacts and actual response");
    return {movement.checkpoint(), trace};
}
}

namespace {
LandMovement::Checkpoint straggler_contact(const sim::PartitionExecutor& executor, bool restore, bool trace = false, bool wedge = false) {
    auto field = make_field(std::vector<std::string>(15, std::string(20, '.')));
    auto saved = seed(field, true);
    saved.squads[0].collision_class = saved.squads[1].collision_class = units::LandCollisionGroup::infantry;
    saved.members.clear();
    saved.squads[0].position = at(120, 100);
    saved.squads[0].path = {LandPathStatus::found, {at(120, 100), at(260, 100)}, whole(140)};
    saved.squads[0].next_node = 1;
    saved.squads[1].position = at(95, wedge ? 110 : 105);
    saved.squads[1].path = {};
    saved.squads[1].next_node = 0;
    for (std::size_t i = 0; i < (wedge ? 5U : 4U); ++i) {
        LandMovingMember m;
        m.object = static_cast<sim::EntityId>(i + 1); m.squad = i >= 3 ? 1 : 0;
        m.source.kind = units::LandObjectKind::infantry;
        m.position = i >= 3 ? at(95 + static_cast<std::int64_t>(i - 3) * 10, wedge ? 110 : 105)
            : at(80 + static_cast<std::int64_t>(i) * 10, 100);
        m.slot = at(0, static_cast<std::int64_t>(i) * 10);
        if (i >= 3) m.slot = {};
        m.profile = {whole(30), whole(90), whole(90), whole(2), wedge ? Fixed::from_ratio(9, 2).value() : whole(3), false, eawr::units::LandCollisionGroup::infantry};
        m.mask = walker;
        saved.members.push_back(m);
    }
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    bool saw_contact = false, caught_up_while_waiting = false;
    std::size_t blocked_member_steps{};
    // The denser two-peer fixture spends longer reforming than the one-peer case.
    const std::uint64_t ticks = wedge ? 180 : 150;
    for (std::uint64_t tick = 0; tick < ticks; ++tick) {
        expect(static_cast<bool>(movement.step(field.occupancy, executor, dt)), "straggler ordinary motion");
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, executor, tick)), "straggler late contacts");
        saw_contact |= !movement.contacts().empty();
        for (const auto& m : movement.members()) blocked_member_steps += m.assigned_speed > Fixed{}
            && m.speed == Fixed{} && m.state == LandWalkState::stopping && !m.terrain_blocked;
        for (std::size_t i = 0; i < 3; ++i) caught_up_while_waiting |= movement.squads()[0].speed == Fixed{}
            && movement.members()[i].position != saved.members[i].position;
        if (restore && tick == 49) {
            const auto checkpoint = movement.checkpoint();
            auto resumed = LandMovement::from_checkpoint(checkpoint);
            expect(resumed && resumed->checkpoint() == checkpoint, "straggler contact checkpoint round trip");
            if (resumed) movement = std::move(*resumed);
        }
        if (trace && (tick == 11 || tick == 49 || tick == 149 || tick + 1 == ticks)) {
            const auto real = [](Fixed n) { return static_cast<double>(n.raw()) / Fixed::scale; };
            std::cout << (wedge ? "straggler-wedge tick=" : "straggler tick=") << tick + 1 << " parent=" << real(movement.squads()[0].position.x)
                << ',' << real(movement.squads()[0].position.y) << " speed=" << real(movement.squads()[0].speed)
                << " temporary=" << movement.squads()[0].temporary_first << '\n';
            for (const auto& m : movement.members()) std::cout << " member=" << m.object
                << " position=" << real(m.position.x) << ',' << real(m.position.y) << " lock=" << m.collision_lock << '\n';
            for (const auto& c : movement.contacts()) std::cout << " contact=" << c.first << ',' << c.second
                << " kind=" << static_cast<unsigned>(c.kind) << " state=" << static_cast<unsigned>(c.state)
                << " actor=" << c.route_actor << " installed=" << c.installed << '\n';
        }
    }
    expect(distance(saved.squads[0].position, movement.squads()[0].position) > whole(10),
        wedge ? "two-peer infantry wedge reforms and moves more than ten units within 180 ticks"
            : "stragglers reform around idle company and parent moves more than ten units within 150 ticks");
    if (wedge) expect(movement.squads()[0].speed > Fixed{}, "two-peer infantry wedge parent keeps moving after recovery");
    // WLPA-82: the lagging soldiers are not bodies, so an idle company's soldier in their way holds nothing: no contact row
    // exists, the soldiers recover their slots while the parent waits, and the parent moves on by its own gate.
    expect(!saw_contact && caught_up_while_waiting, "one soldier's position cannot stop its squad: stragglers recover with no contact");
    if (trace) std::cout << "straggler blocked_member_steps=" << blocked_member_steps << '\n';
    for (std::size_t i = 3; i < saved.members.size(); ++i)
        expect(movement.members()[i].position == saved.members[i].position && movement.squads()[1].order == LandMoveOrder::idle,
            "idle neighbouring company keeps its position and order");
    return movement.checkpoint();
}

// #4825 / WLPA-36/69 (squad body): soldiers whose slots fall into a building's blocked belt walk straight through it, as retail
// does: a formation soldier has no terrain test, detour or lock of its own. Only the container's centre point is tested, so
// the squad passes the corner and never holds a contact row for it.
struct CornerOutcome {
    LandMovement::Checkpoint state;
    bool crossed{}, reached{}, clipped{}, route_untouched{true}, parent_unlocked{true}, contact_seen{};
    std::string trace; // one block per 30 ticks, printed only when the corner contract fails
};
// Cells are centred on multiples of the 20-unit pitch (round, not floor): the route sits at y=20 (row 1), members at
// y=60/100 (rows 3/5, inside the wall rows 3..7); a route at y=50 would be row 3 and block the parent itself.
CornerOutcome member_corner(const sim::PartitionExecutor& executor, bool restore, std::size_t count, bool reverse, bool with_wall,
    bool single = false) {
    std::vector<std::string> rows(12, std::string(30, '.'));
    if (with_wall) for (std::size_t y = 3; y <= 7; ++y) for (std::size_t x = 8; x <= 10; ++x) rows[y][x] = '#';
    auto field = make_field(rows);
    LandMovement::Checkpoint saved;
    saved.contact_settings = {100000, 5, whole(2), whole(120)};
    LandMovingSquad squad;
    squad.object = 1000; squad.maximum_speed = whole(30); squad.formation_length = whole(8);
    squad.collision_class = units::LandCollisionGroup::infantry;
    squad.has_formation = !single; // a lone hero, bike or vehicle: it keeps its own terrain test (WLPA-69)
    squad.position = reverse ? at(500, 20) : at(80, 20);
    squad.facing = reverse ? Fixed::from_ratio(1, 2).value() : Fixed{};
    const auto goal = reverse ? at(80, 20) : at(500, 20);
    squad.path = {LandPathStatus::found, {squad.position, goal}, whole(420)};
    squad.next_node = 1; squad.order = LandMoveOrder::following;
    saved.squads.push_back(squad);
    for (std::size_t i = 0; i < count; ++i) {
        LandMovingMember m;
        m.object = static_cast<sim::EntityId>(i + 1); m.squad = 0;
        m.source.kind = units::LandObjectKind::infantry;
        // A one-member squad's slot lies 80 units off the container, inside the wall rows while the container is abreast of the wall.
        const auto offset = count == 1 ? 80 : static_cast<std::int64_t>(i) * 40;
        m.slot = at(0, reverse ? -offset : offset);
        m.position = at(reverse ? 500 : 80, 20 + offset);
        m.facing = squad.facing;
        m.profile = {whole(30), whole(90), whole(90), whole(2), whole(3), false, eawr::units::LandCollisionGroup::infantry};
        m.mask = walker;
        saved.members.push_back(m);
    }
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    CornerOutcome out;
    bool restored = !restore;
    for (std::uint64_t tick = 0; tick < 1800; ++tick) {
        expect(static_cast<bool>(movement.step(field.occupancy, executor, dt)), "corner ordinary motion");
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, executor, tick)), "corner late contacts");
        const auto& parent = movement.squads()[0];
        out.crossed |= reverse ? parent.position.x < whole(260) : parent.position.x > whole(260);
        out.route_untouched &= parent.temporary_first == 0 && parent.path == saved.squads[0].path;
        out.contact_seen |= !movement.contacts().empty();
        for (const auto& m : movement.members()) {
            if (m.object == 1) out.parent_unlocked &= m.collision_lock == 0;
            const auto x = land_cell_of(m.position.x, whole(20), field.columns);
            const auto y = land_cell_of(m.position.y, whole(20), field.rows);
            out.clipped |= !x || !y || !field.occupancy.admits(*x, *y, m.mask);
        }
        if (tick % 30 == 0) {
            const auto real = [](Fixed n) { return static_cast<double>(n.raw()) / Fixed::scale; };
            out.trace += "tick " + std::to_string(tick) + " parent " + std::to_string(real(parent.position.x)) + ','
                + std::to_string(real(parent.position.y)) + " speed " + std::to_string(real(parent.speed))
                + " order " + std::to_string(static_cast<int>(parent.order)) + " next " + std::to_string(parent.next_node) + '\n';
            for (const auto& m : movement.members()) out.trace += "  member " + std::to_string(m.object) + " at "
                + std::to_string(real(m.position.x)) + ',' + std::to_string(real(m.position.y)) + " speed " + std::to_string(real(m.speed))
                + " state " + std::to_string(static_cast<int>(m.state)) + '\n';
        }
        if (!restored && tick == 300) {
            const auto checkpoint = movement.checkpoint();
            auto resumed = LandMovement::from_checkpoint(checkpoint);
            expect(resumed && resumed->checkpoint() == checkpoint, "mid-corner checkpoint round trip");
            if (resumed) movement = std::move(*resumed);
            restored = true;
        }
    }
    out.reached = movement.squads()[0].order == LandMoveOrder::reached;
    for (const auto& m : movement.members()) out.reached &= m.speed == Fixed{} && m.state == LandWalkState::stopped;
    out.state = movement.checkpoint();
    return out;
}

void member_terrain_detours() {
    const sim::InlineExecutor serial;
    {
        // F3: a single object (no formation) keeps its own terrain veto; only formation soldiers clip corners.
        const auto lone = member_corner(serial, false, 1, false, true, true);
        expect(!lone.clipped, "WLPA-69 a lone object never commits inside a blocked cell (it has its own terrain test)");
        const auto soldier = member_corner(serial, false, 1, false, true, false);
        expect(soldier.clipped, "WLPA-69 a formation soldier at the same place clips the blocked belt");
    }
    for (const bool reverse : {false, true}) {
        for (const std::size_t count : {2U, 3U}) {
            const auto outcome = member_corner(serial, false, count, reverse, true);
            expect(outcome.crossed && outcome.reached, "the squad passes the corner and its soldiers settle in their slots");
            if (!(outcome.crossed && outcome.reached))
                std::cerr << "corner reverse=" << reverse << " count=" << count << " crossed=" << outcome.crossed
                    << " reached=" << outcome.reached << '\n' << outcome.trace;
            expect(outcome.clipped, "WLPA-36/69 soldiers clip the blocked belt: a soldier has no terrain test, detour or lock");
            expect(outcome.route_untouched && outcome.parent_unlocked && !outcome.contact_seen,
                "a soldier in the blocked belt leaves the squad route, its lock and the container untouched and holds no contact");
            expect(member_corner(serial, true, count, reverse, true).state == outcome.state,
                "save/restore at the corner equals uninterrupted motion");
            for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
                platform::ThreadWorkerAdapter threads(workers);
                expect(member_corner(threads, false, count, reverse, true).state == outcome.state,
                    "corner crossing equals at 1/2/4/8 workers");
                test_support::ReverseOrderExecutor order(workers);
                expect(member_corner(order, false, count, reverse, true).state == outcome.state,
                    "corner crossing equals with reverse partitions");
            }
        }
    }
    const auto open = member_corner(serial, false, 3, false, false);
    expect(open.crossed && open.reached && !open.clipped && open.route_untouched && !open.contact_seen,
        "open ground has nothing to clip");
}
}

// LR3-11 with the corner cosine cap: two bodies that must turn through more than a quarter turn rotate at zero speed. That
// is progress, so the contact layer neither counts a deadlock nor sends one of them on a spurious escape.
void rotating_pair_is_not_deadlocked() {
    sim::InlineExecutor serial;
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = seed(field, false, 2);
    for (std::size_t i = 0; i < 2; ++i) {
        auto& s = saved.squads[i];
        s.position = centre(8 + static_cast<std::int64_t>(i), 3); s.facing = Fixed{}; // both face east; the path leads west
        s.path = LandPath{LandPathStatus::found, {s.position, centre(2, 3)}, whole(120)};
        s.next_node = 1; s.order = LandMoveOrder::following;
        saved.members[i].position = s.position; saved.members[i].facing = Fixed{};
        saved.members[i].profile.turn_rate = Fixed::from_ratio(1, 20).value(); // 90 degrees takes 5 s, well past 30 visits
    }
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    bool escaped = false, progressed_in_place = false;
    for (std::uint64_t tick = 0; tick < 200; ++tick) {
        expect(static_cast<bool>(movement.step(field.occupancy, serial, dt)), "rotating pair ordinary motion");
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, tick)), "rotating pair late contacts");
        for (const auto& c : movement.contacts())
            escaped = escaped || c.state == LandContactState::deadlocked || c.state == LandContactState::recovery || c.installed;
        if (tick == 20)
            progressed_in_place = movement.squads()[0].position == saved.squads[0].position
                && movement.squads()[1].position == saved.squads[1].position
                && movement.squads()[0].facing != Fixed{} && movement.squads()[0].progress > 0 && movement.squads()[1].progress > 0;
    }
    expect(progressed_in_place, "a body rotating at zero speed stays in place and counts as making progress");
    expect(!escaped, "two bodies rotating at zero speed are not deadlocked and take no escape route");
}

// WLPA-68/79: a started path turns the squad in place at the rate clamp before it translates.
void squad_turning_state() {
    sim::InlineExecutor serial;
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = seed(field, false, 1);
    saved.squads[0].order = LandMoveOrder::idle;
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    const auto start = movement.squads()[0].position;
    LandPath north{LandPathStatus::found, {start, centre(2, 7)}, whole(100)};
    expect(movement.install_path(0, north, 0) && movement.squads()[0].turning, "WLPA-68 install enters the squad turning state");
    auto previous = movement.squads()[0].facing;
    bool moved_while_turning = false, member_moved = false, saw_turning = false;
    for (int tick = 0; tick < 60; ++tick) {
        expect(static_cast<bool>(movement.step(field.occupancy, serial, dt)), "squad turning step");
        const auto& s = movement.squads()[0];
        if (s.turning) {
            saw_turning = true;
            if (s.position != start) moved_while_turning = true;
            if (movement.members()[0].position != saved.members[0].position) member_moved = true;
            expect(movement.members()[0].state == LandWalkState::turning || movement.members()[0].state == LandWalkState::stopped,
                "WLPA-79 members mirror the squad turning state");
            expect(s.facing != previous, "WLPA-68 parent facing advances while turning");
        }
        previous = s.facing;
    }
    expect(saw_turning && !moved_while_turning && !member_moved, "WLPA-68 no translation while the squad turns");
    expect(!movement.squads()[0].turning && movement.squads()[0].position != start, "WLPA-68 squad moves after the turn");
    const auto round_trip = LandMovement::from_checkpoint(movement.checkpoint());
    expect(round_trip && round_trip.value().checkpoint() == movement.checkpoint(), "WLPA-80 turning flag survives checkpoint restore");

    // Saving mid-turn and restoring continues tick for tick like the uninterrupted run.
    auto fresh = LandMovement::from_checkpoint(saved).value(); publish(field, fresh);
    expect(fresh.install_path(0, north, 0) && fresh.squads()[0].turning, "mid-turn setup enters turning");
    expect(static_cast<bool>(fresh.step(field.occupancy, serial, dt)) && fresh.squads()[0].turning, "mid-turn setup still turning");
    auto resumed = LandMovement::from_checkpoint(fresh.checkpoint()).value(); publish(field, resumed);
    for (int tick = 0; tick < 60; ++tick) {
        expect(static_cast<bool>(fresh.step(field.occupancy, serial, dt)) && static_cast<bool>(resumed.step(field.occupancy, serial, dt)),
            "mid-turn continuation step");
        expect(resumed.checkpoint() == fresh.checkpoint(), "WLPA-80 restore mid-turn continues identically tick for tick");
    }

    // A path accepted while the squad is already moving does not re-enter turning.
    auto reorder = LandMovement::from_checkpoint(saved).value(); publish(field, reorder);
    expect(reorder.install_path(0, north, 0), "re-order setup first path");
    for (int tick = 0; tick < 60 && reorder.squads()[0].turning; ++tick) expect(static_cast<bool>(reorder.step(field.occupancy, serial, dt)), "re-order setup turn");
    expect(!reorder.squads()[0].turning && reorder.squads()[0].order == LandMoveOrder::following, "re-order setup is moving");
    LandPath again{LandPathStatus::found, {reorder.squads()[0].position, centre(12, 7)}, whole(100)};
    expect(reorder.install_path(0, again, 0) && !reorder.squads()[0].turning, "WLPA-68 re-order of a moving squad does not re-enter turning");

    // A path accepted while the squad is still turning keeps it turning toward the new heading (the retail
    // turning service re-reads the desired facing from the current path; only the idle state enters turning).
    auto midturn = LandMovement::from_checkpoint(saved).value(); publish(field, midturn);
    expect(midturn.install_path(0, north, 0) && midturn.squads()[0].turning, "re-order mid-turn setup enters turning");
    expect(static_cast<bool>(midturn.step(field.occupancy, serial, dt)) && midturn.squads()[0].turning, "re-order mid-turn setup still turning");
    LandPath redirected{LandPathStatus::found, {midturn.squads()[0].position, centre(12, 7)}, whole(100)};
    expect(midturn.install_path(0, redirected, 0) && midturn.squads()[0].turning,
        "WLPA-68 re-order during turn-in-place keeps the squad turning");

    // A member with a zero turn rate never freezes the squad in turning.
    auto zero_rate = saved;
    zero_rate.members[0].profile.turn_rate = {};
    auto stuck = LandMovement::from_checkpoint(zero_rate).value(); publish(field, stuck);
    expect(stuck.install_path(0, north, 0) && !stuck.squads()[0].turning, "WLPA-68 zero turn rate member: squad never enters turning");
    for (int tick = 0; tick < 60; ++tick) expect(static_cast<bool>(stuck.step(field.occupancy, serial, dt)), "zero-rate squad step");
    expect(stuck.squads()[0].position != start, "zero turn rate squad still translates");
}

// WLPA-82 (#4841 PR B): the authored UnitCollisionClass (WLPA-73), never the object kind, decides which
// moving/stopped pairs repulse. Infantry and Bike are soft; every other class keeps the path-around.
LandContact moving_stopped_after_service(units::LandObjectKind kind, units::LandCollisionGroup mover,
    units::LandCollisionGroup idle) {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = seed(field, true);
    saved.squads[0].speed = whole(20); // a squad at speed zero predicts toward its slot instead of along its path
    saved.contacts.push_back(retained(LandContactKind::moving_stopped));
    saved.squads[0].collision_class = mover; saved.squads[1].collision_class = idle;
    saved.members[0].source.kind = kind; saved.members[1].source.kind = kind;
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    sim::InlineExecutor serial;
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 1)), "authored-class late service");
    expect(movement.contacts().size() == 1, "authored-class pair keeps its canonical contact");
    if (movement.contacts().empty()) return {};
    return movement.contacts()[0];
}

void authored_class_eligibility() {
    using units::LandCollisionGroup;
    using units::LandObjectKind;
    const auto soft = moving_stopped_after_service(LandObjectKind::vehicle, LandCollisionGroup::infantry, LandCollisionGroup::infantry);
    expect(soft.state == LandContactState::repulsion && !soft.installed,
        "WLPA-82 a vehicle-kind type authored Infantry repulses (the class decides)");
    const auto bike = moving_stopped_after_service(LandObjectKind::vehicle, LandCollisionGroup::bike, LandCollisionGroup::infantry);
    expect(bike.state == LandContactState::repulsion, "WLPA-82 a Bike mover repulses an Infantry peer");
    const auto bike_peer = moving_stopped_after_service(LandObjectKind::vehicle, LandCollisionGroup::infantry, LandCollisionGroup::bike);
    expect(bike_peer.state == LandContactState::repulsion, "WLPA-82 an Infantry mover repulses a Bike peer");
    const auto vehicle = moving_stopped_after_service(LandObjectKind::infantry, LandCollisionGroup::vehicle, LandCollisionGroup::vehicle);
    expect(vehicle.state != LandContactState::repulsion,
        "WLPA-82 an infantry-kind type authored Vehicle stays hard (path-around)");
    {
        // WLPA-82: a formation squad without a class has no body, whatever its soldiers author.
        auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
        auto saved = seed(field, true);
        saved.squads[0].collision_class = LandCollisionGroup::none; saved.squads[1].collision_class = LandCollisionGroup::none;
        saved.members[0].profile.collision_class = LandCollisionGroup::infantry; saved.members[1].profile.collision_class = LandCollisionGroup::infantry;
        auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
        sim::InlineExecutor serial;
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 1)), "classless squads late service");
        expect(movement.body_count() == 0 && movement.contacts().empty(),
            "WLPA-82 a squad without a container class has no body: soldiers that author Infantry change nothing");
    }
    const auto mixed = moving_stopped_after_service(LandObjectKind::infantry, LandCollisionGroup::infantry, LandCollisionGroup::vehicle);
    expect(mixed.state != LandContactState::repulsion, "WLPA-82 both members must be Infantry or Bike: a vehicle peer is hard");
    const auto giant = moving_stopped_after_service(LandObjectKind::infantry, LandCollisionGroup::giant_vehicle, LandCollisionGroup::infantry);
    expect(giant.state != LandContactState::repulsion, "WLPA-82 a giant mover is hard");
}

// WLPA-82 in step(): the pair-sweep exemption reads BOTH members' authored class. A mover that holds a retained
// repulsion row steps into an idle peer's hard disc only when the peer is Infantry or Bike as well.
Fixed guard_displacement(units::LandCollisionGroup mover, units::LandCollisionGroup idle, bool with_row,
    const sim::PartitionExecutor& executor, LandMoveOrder peer_order = LandMoveOrder::idle) {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = seed(field, true);
    saved.squads[0].position = at(100, 60);
    saved.squads[0].path = {LandPathStatus::found, {at(100, 60), at(260, 60)}, whole(160)};
    saved.squads[1].position = at(110, 60);
    saved.members[0].position = at(100, 60); saved.members[1].position = at(110, 60);
    saved.squads[0].collision_class = mover; saved.squads[1].collision_class = idle;
    saved.squads[1].order = peer_order;
    if (with_row) {
        auto row = retained(LandContactKind::moving_stopped);
        row.state = LandContactState::repulsion;
        saved.contacts.push_back(row);
    }
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    expect(static_cast<bool>(movement.step(field.occupancy, executor, dt)), "peer-guard ordinary motion");
    return distance(saved.members[0].position, movement.members()[0].position);
}

void peer_guard_reads_both_classes() {
    using units::LandCollisionGroup;
    sim::InlineExecutor serial;
    expect(guard_displacement(LandCollisionGroup::infantry, LandCollisionGroup::infantry, true, serial) > Fixed{},
        "WLPA-82 an Infantry mover steps into an Infantry idle peer (soft)");
    expect(guard_displacement(LandCollisionGroup::infantry, LandCollisionGroup::vehicle, true, serial) == Fixed{},
        "WLPA-82 an Infantry mover is blocked by a Vehicle idle peer (hard)");
    expect(guard_displacement(LandCollisionGroup::vehicle, LandCollisionGroup::infantry, true, serial) == Fixed{},
        "WLPA-82 a Vehicle mover is blocked by an Infantry idle peer (hard)");
}

// WLPA-87: no retained repulsion row is needed. A moving Infantry/Bike member passes an idle Infantry/Bike peer of another
// squad; any other class pairing still vetoes. Each case is equal at 1/2/4/8 workers and with reversed partitions.
void idle_peer_passes_without_a_row() {
    using units::LandCollisionGroup;
    const auto displacement = [](LandCollisionGroup mover, LandCollisionGroup idle, LandMoveOrder peer_order = LandMoveOrder::idle) {
        sim::InlineExecutor serial;
        const auto reference = guard_displacement(mover, idle, false, serial, peer_order);
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            platform::ThreadWorkerAdapter threads(workers);
            expect(guard_displacement(mover, idle, false, threads, peer_order) == reference, "idle-peer pass equals at 1/2/4/8 workers");
            test_support::ReverseOrderExecutor reverse(workers);
            expect(guard_displacement(mover, idle, false, reverse, peer_order) == reference, "idle-peer pass equals with reverse partitions");
        }
        return reference;
    };
    expect(displacement(LandCollisionGroup::infantry, LandCollisionGroup::infantry) > Fixed{},
        "WLPA-87 a moving Infantry member passes an idle Infantry peer with no repulsion row");
    expect(displacement(LandCollisionGroup::bike, LandCollisionGroup::infantry) > Fixed{}
        && displacement(LandCollisionGroup::infantry, LandCollisionGroup::bike) > Fixed{},
        "WLPA-87 Bike and Infantry pass each other the same way");
    // A reached squad's members still recover their slots (WLPA-85) but count as idle: with the veto kept, the three squads
    // of one company sent to one point deadlock (T3 stood still for 575 ticks in the 10-27 15:01 run).
    expect(displacement(LandCollisionGroup::infantry, LandCollisionGroup::infantry, LandMoveOrder::reached) > Fixed{},
        "WLPA-87 a peer of a reached squad (members recovering their slots) is idle for the sweep"); 
    expect(displacement(LandCollisionGroup::infantry, LandCollisionGroup::infantry, LandMoveOrder::dropped) > Fixed{},
        "WLPA-87 a peer of a dropped (stopped) squad is idle"); 
    expect(displacement(LandCollisionGroup::infantry, LandCollisionGroup::vehicle) == Fixed{}
        && displacement(LandCollisionGroup::vehicle, LandCollisionGroup::infantry) == Fixed{}
        && displacement(LandCollisionGroup::vehicle, LandCollisionGroup::vehicle) == Fixed{},
        "WLPA-87 a vehicle on either side keeps the hard sweep veto");
    expect(displacement(LandCollisionGroup::giant_vehicle, LandCollisionGroup::infantry) == Fixed{},
        "WLPA-87 a giant body keeps the hard sweep veto");
    expect(displacement(LandCollisionGroup::none, LandCollisionGroup::none) > Fixed{},
        "WLPA-82 squads without a container class have no body: nothing vetoes them");
}

// WLPA-83 in step(): the pair guard exempts a moving/moving pair of different squads only when both authored classes are
// Infantry or Bike AND the headings are opposed or crossing. Two single-member squads start inside each other's hard disc
// and step toward each other; a soft pair moves, a hard pair is vetoed (displacement zero).
Fixed moving_pair_displacement(units::LandObjectKind kind, units::LandCollisionGroup mover, units::LandCollisionGroup peer,
    bool opposed, const sim::PartitionExecutor& executor, Fixed peer_assigned = whole(20), std::int64_t degrees = -1) {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = seed(field, false);
    saved.squads[0].position = at(100, 60);
    saved.squads[0].path = {LandPathStatus::found, {at(100, 60), at(260, 60)}, whole(160)};
    saved.squads[1].position = at(110, 60);
    saved.squads[1].facing = opposed ? Fixed::from_ratio(1, 2).value() : Fixed{};
    saved.squads[1].path = opposed ? LandPath{LandPathStatus::found, {at(110, 60), at(20, 60)}, whole(90)}
        : LandPath{LandPathStatus::found, {at(110, 60), at(270, 60)}, whole(160)};
    if (degrees >= 0) {
        // The peer heads `degrees` off the mover's east heading: a short leg, up and to the right.
        const auto turn = Fixed::from_ratio(degrees, 360).value();
        const auto heading = sim::math::sin_cos_turn(turn);
        saved.squads[1].facing = turn;
        const auto end = sim::math::Vec2{Fixed::from_raw(at(110, 60).x.raw() + heading.cosine.raw() * 80),
            Fixed::from_raw(at(110, 60).y.raw() + heading.sine.raw() * 80)};
        saved.squads[1].path = LandPath{LandPathStatus::found, {at(110, 60), end}, whole(80)};
    }
    // An unstarted squad has no assigned speed yet; a moving one is assigned its walking speed (zero means stalled).
    saved.squads[0].assigned_speed = whole(20); saved.squads[1].assigned_speed = peer_assigned;
    // Both are already walking: a squad with no collision speed yet reads as stopped (a stalled leader repulses its follower).
    saved.squads[0].collision_speed = saved.squads[1].collision_speed = whole(20);
    saved.members[0].position = at(100, 60); saved.members[1].position = at(110, 60);
    saved.members[1].facing = saved.squads[1].facing;
    // WLPA-82: the squad container carries the class; the soldiers' own authored class is not read.
    saved.squads[0].collision_class = mover; saved.squads[1].collision_class = peer;
    saved.members[0].profile.collision_class = mover; saved.members[1].profile.collision_class = peer;
    saved.members[0].source.kind = kind; saved.members[1].source.kind = kind;
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    expect(static_cast<bool>(movement.step(field.occupancy, executor, dt)), "moving-pair ordinary motion");
    return distance(saved.members[0].position, movement.members()[0].position);
}

void moving_pair_peer_classes() {
    using units::LandCollisionGroup;
    using units::LandObjectKind;
    // Every case runs serially and then at 1/2/4/8 workers and with reversed partitions: the displacement must agree.
    const auto displaced = [](LandObjectKind kind, LandCollisionGroup a, LandCollisionGroup b, bool opposed) {
        sim::InlineExecutor serial;
        const auto reference = moving_pair_displacement(kind, a, b, opposed, serial);
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            platform::ThreadWorkerAdapter threads(workers);
            expect(moving_pair_displacement(kind, a, b, opposed, threads) == reference, "moving-pair displacement equals at 1/2/4/8 workers");
            test_support::ReverseOrderExecutor reverse(workers);
            expect(moving_pair_displacement(kind, a, b, opposed, reverse) == reference, "moving-pair displacement equals with reverse partitions");
        }
        return reference > Fixed{};
    };
    expect(displaced(LandObjectKind::infantry, LandCollisionGroup::infantry, LandCollisionGroup::infantry, true),
        "WLPA-83 opposed Infantry/Infantry moving pair is soft (the guard does not veto)");
    expect(displaced(LandObjectKind::infantry, LandCollisionGroup::bike, LandCollisionGroup::infantry, true)
        && displaced(LandObjectKind::infantry, LandCollisionGroup::infantry, LandCollisionGroup::bike, true)
        && displaced(LandObjectKind::infantry, LandCollisionGroup::bike, LandCollisionGroup::bike, true),
        "WLPA-83 Bike is soft against Infantry and Bike on the moving path");
    expect(!displaced(LandObjectKind::infantry, LandCollisionGroup::infantry, LandCollisionGroup::vehicle, true)
        && !displaced(LandObjectKind::infantry, LandCollisionGroup::vehicle, LandCollisionGroup::infantry, true),
        "WLPA-83 an Infantry mover against a Vehicle peer stays hard on the moving path (both directions)");
    expect(!displaced(LandObjectKind::infantry, LandCollisionGroup::vehicle, LandCollisionGroup::vehicle, true),
        "WLPA-83 an infantry-kind type authored Vehicle stays hard (the class decides, not the kind)");
    expect(displaced(LandObjectKind::vehicle, LandCollisionGroup::infantry, LandCollisionGroup::infantry, true),
        "WLPA-83 a vehicle-kind type authored Infantry is soft (the class decides, not the kind)");
    expect(!displaced(LandObjectKind::infantry, LandCollisionGroup::giant_vehicle, LandCollisionGroup::giant_vehicle, true),
        "WLPA-83 giant moving pairs stay hard");
    expect(displaced(LandObjectKind::infantry, LandCollisionGroup::none, LandCollisionGroup::none, true),
        "WLPA-82 unclassed squads have no body, so no pair veto exists");
    expect(!displaced(LandObjectKind::infantry, LandCollisionGroup::infantry, LandCollisionGroup::infantry, false),
        "WLPA-83 a same-direction Infantry pair keeps the hard veto in the sweep (only opposed or crossing pairs are soft)");
}

// Retail calls two headings the same direction only when their dot exceeds 0.5 (about 60 degrees), and a pair with a stalled
// body is repulsed: a 70 degree crossing and a stalled leader are soft pairs, a 40 degree pair and a moving leader are not.
void same_direction_threshold_and_stalled() {
    using units::LandCollisionGroup;
    using units::LandObjectKind;
    sim::InlineExecutor serial;
    const auto walk = [&](bool opposed, Fixed peer_assigned, std::int64_t degrees) {
        const auto reference = moving_pair_displacement(LandObjectKind::infantry, LandCollisionGroup::infantry,
            LandCollisionGroup::infantry, opposed, serial, peer_assigned, degrees);
        for (const std::size_t workers : {1U, 8U}) {
            platform::ThreadWorkerAdapter threads(workers);
            expect(moving_pair_displacement(LandObjectKind::infantry, LandCollisionGroup::infantry, LandCollisionGroup::infantry,
                opposed, threads, peer_assigned, degrees) == reference, "same-direction threshold displacement equals at 1 and 8 workers");
        }
        return reference > Fixed{};
    };
    expect(walk(false, whole(20), 70), "a 70 degree crossing is soft: the mover is not held by the sweep");
    expect(!walk(false, whole(20), 40), "a 40 degree pair is the same direction: the rear squad is held");
    expect(walk(false, Fixed{}, -1), "a stalled leader (assigned speed zero) makes a same-direction soft pair repulse, not hold");
    expect(!walk(false, whole(20), -1), "a moving same-direction leader keeps the follower held");
}

// WLPA-83: moving Infantry/Bike members of different squads are a stateless soft pair. Two squads of five cross at
// right angles and meet at the crossing point at the same time.
struct CrossingOutcome {
    LandMovement::Checkpoint state;
    bool both_reached{}, maneuvered{}, locked{};
    std::uint64_t ticks{}, longest_standstill{}, overlap_ticks{}, longest_overlap{};
    Fixed minimum_gap{}, resting_gap{}, minimum_squad_gap{};
    std::uint64_t orders_reached_tick{}; // the first tick every squad order is `reached` (members caught up); 0 = never
    std::uint64_t arrival[2]{}, slow_ticks[2]{};
};
CrossingOutcome soft_crossing(const sim::PartitionExecutor& executor, bool restore, units::LandCollisionGroup group,
    bool second_squad = true) {
    auto field = make_field(std::vector<std::string>(20, std::string(30, '.')));
    LandMovement::Checkpoint saved;
    saved.contact_settings = {100000, 5, whole(2), whole(120)};
    constexpr std::size_t per_squad = 5;
    for (std::size_t i = 0; i < (second_squad ? 2U : 1U); ++i) {
        const bool east = i == 0;
        LandMovingSquad squad;
        squad.object = static_cast<sim::EntityId>(1000 + i);
        squad.collision_class = group;
        squad.maximum_speed = whole(30); squad.formation_length = whole(40);
        // A five-member rows squad has a rear extent of 6.56 at the stock spawn (L6 rows figure); the WLPA-30 gate allows that
        // plus 2 of lag. An abreast line with none would be slowed by any sidestep, which no spawned squad is.
        squad.rear_extent = Fixed::from_ratio(656, 100).value();
        squad.position = east ? at(160, 200) : at(300, 60);
        squad.facing = east ? Fixed{} : Fixed::from_ratio(1, 4).value();
        const auto goal = east ? at(440, 200) : at(300, 340);
        squad.path = {LandPathStatus::found, {squad.position, goal}, whole(280)};
        squad.next_node = 1; squad.order = LandMoveOrder::following;
        saved.squads.push_back(squad);
        for (std::size_t j = 0; j < per_squad; ++j) {
            LandMovingMember m;
            m.object = static_cast<sim::EntityId>(1 + i * per_squad + j); m.squad = i;
            m.source.type = "synthetic-member";
            const auto lateral = static_cast<std::int64_t>(j) * 8 - 16;
            m.slot = at(0, lateral);
            m.position = east ? at(160, 200 + lateral) : at(300 - lateral, 60);
            m.facing = squad.facing;
            m.profile = {whole(30), whole(90), whole(90), whole(2), whole(3), false, group};
            m.mask = walker;
            saved.members.push_back(m);
        }
    }
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
        CrossingOutcome out;
    out.minimum_gap = whole(1000); out.resting_gap = whole(1000); out.minimum_squad_gap = whole(1000);
    const auto count = saved.members.size();
    // Summed radii of two crossing members (radius 3 each). Overlap below it is "ghosting"; resting pairs must keep half of it.
    const auto summed = whole(6);
    std::vector<std::uint64_t> still(count), overlap_run(count * count);
    constexpr std::uint64_t limit = 700;
    std::uint64_t settle_until = limit;
    for (std::uint64_t tick = 0; tick < limit; ++tick) {
        expect(static_cast<bool>(movement.step(field.occupancy, executor, dt)), "crossing ordinary motion");
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, executor, tick)), "crossing late contacts");
        const auto members = movement.members();
        if (movement.squads().size() == 2)
            out.minimum_squad_gap = std::min(out.minimum_squad_gap, distance(movement.squads()[0].position, movement.squads()[1].position));
        bool any_overlap = false;
        for (std::size_t i = 0; i < count; ++i) {
            // A member waits for nothing once its parent has walked the whole path: standstill counts only while the parent is under way.
            const auto& parent = movement.squads()[members[i].squad];
            const bool ordered = parent.order == LandMoveOrder::following && parent.next_node < parent.path.nodes.size();
            still[i] = ordered && members[i].speed == Fixed{} ? still[i] + 1 : 0;
            out.longest_standstill = std::max(out.longest_standstill, still[i]);
            for (std::size_t k = i + 1; k < count; ++k) if (members[i].squad != members[k].squad) {
                const auto gap = distance(members[i].position, members[k].position);
                out.minimum_gap = std::min(out.minimum_gap, gap);
                if (members[i].speed == Fixed{} && members[k].speed == Fixed{}) out.resting_gap = std::min(out.resting_gap, gap);
                auto& run = overlap_run[i * count + k];
                run = gap < summed ? run + 1 : 0;
                any_overlap |= gap < summed;
                out.longest_overlap = std::max(out.longest_overlap, run);
            }
        }
        out.overlap_ticks += any_overlap ? 1U : 0U;
        for (const auto& c : movement.contacts())
            out.maneuvered |= c.state == LandContactState::path_around || c.state == LandContactState::pass
                || c.state == LandContactState::deadlocked || c.state == LandContactState::recovery
                || c.state == LandContactState::unresolvable || c.installed;
        for (const auto& s : movement.squads()) out.locked |= s.temporary_first != 0;
        for (const auto& m : members) out.locked |= m.collision_lock != 0;
        if (restore && tick == 120) {
            const auto checkpoint = movement.checkpoint();
            auto resumed = LandMovement::from_checkpoint(checkpoint);
            expect(resumed && resumed->checkpoint() == checkpoint, "crossing checkpoint round trip");
            if (resumed) movement = std::move(*resumed);
        }
        // Arrival of each squad, and the ticks a squad member under way moved below 90% of the squad maximum speed.
        for (std::size_t q = 0; q < movement.squads().size() && q < 2; ++q) {
            if (movement.squads()[q].order == LandMoveOrder::reached && out.arrival[q] == 0) out.arrival[q] = tick + 1;
            for (const auto& m : members) if (m.squad == q && movement.squads()[q].order == LandMoveOrder::following
                && m.speed < whole(27)) { ++out.slow_ticks[q]; break; }
        }
        // The arrival time is the first tick every parent has walked its whole path (independent of when a squad's order is
        // marked reached); the run goes on for 60 settling ticks so that the resting gap between squads is measured on members
        // that have stopped, and until every order is reached.
        bool walked = true, all = true;
        for (const auto& s : movement.squads()) {
            walked &= s.next_node >= s.path.nodes.size();
            all &= s.order == LandMoveOrder::reached;
        }
        if (walked && out.ticks == 0) { out.ticks = tick + 1; settle_until = tick + 61; }
        out.both_reached |= all;
        if (all && out.orders_reached_tick == 0) out.orders_reached_tick = tick + 1;
        if (out.ticks != 0 && out.both_reached && tick + 1 >= settle_until) break;
    }
    out.state = movement.checkpoint();
    return out;
}

void soft_crossing_contracts() {
    using units::LandCollisionGroup;
    sim::InlineExecutor serial;
    const auto open = soft_crossing(serial, false, LandCollisionGroup::infantry, false);
    expect(open.both_reached, "open-ground squad of five reaches its destination");
    const auto crossing = soft_crossing(serial, false, LandCollisionGroup::infantry);
    // Retail figures (rig capture, two companies crossing at right angles): no standstill above 3.0 s (90 ticks),
    // arrival within the open-ground time, soldiers overlapped in 4 of 78 samples, minimum soldier distance 0.4.
    std::cout << "land soft crossing ticks=" << crossing.ticks << " open=" << open.ticks << " standstill=" << crossing.longest_standstill
        << " overlap_ticks=" << crossing.overlap_ticks << " longest_overlap=" << crossing.longest_overlap
        << " min_gap=" << static_cast<double>(crossing.minimum_gap.raw()) / Fixed::scale
        << " resting_gap=" << static_cast<double>(crossing.resting_gap.raw()) / Fixed::scale
        << " orders_reached_tick=" << crossing.orders_reached_tick << " open_orders_reached_tick=" << open.orders_reached_tick
        << " arrival_east=" << crossing.arrival[0] << " arrival_north=" << crossing.arrival[1]
        << " slow_ticks_east=" << crossing.slow_ticks[0] << " slow_ticks_north=" << crossing.slow_ticks[1]
        << " open_slow_ticks=" << open.slow_ticks[0]
        << " maneuvered=" << crossing.maneuvered << '\n';
    expect(crossing.both_reached, "WLPA-83 two infantry squads crossing at right angles both reach their destinations");
    expect(crossing.ticks * 4 <= open.ticks * 5 + 20, "WLPA-83 the crossing costs at most 25% over open ground");
    expect(crossing.longest_standstill <= 120, "WLPA-83 no member of a crossing infantry squad stands still more than 120 ticks (retail 90)");
    expect(!crossing.maneuvered && !crossing.locked,
        "WLPA-83 soft crossing installs no path-around, pass, deadlock escape, temporary route or collision lock");
    // Design bounds (review-5163-design change 8): retail overlapped in 4 of 78 samples. Overlap is a centre distance below
    // the summed radii (6); bounded in both directions so squads can neither stack nor ghost through each other.
    expect(crossing.overlap_ticks * 10 <= crossing.ticks,
        "WLPA-83 crossing squads do not ghost through each other: overlap in at most 10% of ticks");
    expect(crossing.longest_overlap <= 30, "WLPA-83 no crossing pair overlaps for more than 30 ticks");
    expect(crossing.resting_gap >= whole(3), "WLPA-83 no two resting members of different squads sit closer than half the summed radii");
    const auto hard = soft_crossing(serial, false, LandCollisionGroup::vehicle);
    expect(hard.minimum_squad_gap >= whole(38), "WLPA-83 vehicle squads keep the hard pair guard: the two containers never overlap");
    const auto restored = soft_crossing(serial, true, LandCollisionGroup::infantry);
    expect(restored.state == crossing.state, "soft crossing restore equals uninterrupted motion");
    const auto bikes = soft_crossing(serial, false, LandCollisionGroup::bike);
    expect(bikes.both_reached && !bikes.maneuvered && !bikes.locked && bikes.ticks == crossing.ticks,
        "WLPA-83 Bike squads cross exactly like Infantry squads (same authored soft class)");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        expect(soft_crossing(threads, true, LandCollisionGroup::infantry).state == crossing.state,
            "soft crossing equals at 1/2/4/8 workers");
        test_support::ReverseOrderExecutor reverse(workers);
        expect(soft_crossing(reverse, true, LandCollisionGroup::infantry).state == crossing.state,
            "soft crossing equals with reverse partitions");
    }
}

// Work-count budget (owner rule: budgets count work, not wall time): two blocks of 88 five-member infantry squads
// (880 members) walk through each other. Counts are per ordinary step and deterministic.
struct CrowdOutcome {
    LandMovement::Checkpoint state;
    std::uint64_t ticks{}, rows_sum{}, rows_max{}, visits_sum{}, pair_sum{}, members{}, bodies{}, reached_at{};
    bool maneuvered{};
};
// soft_pairs=false is the main-code policy for moving/moving pairs (retained rows, maneuvers); reference_scans makes
// every member sweep every member (the pre-index pair policy). Both only measure baselines.
CrowdOutcome soft_crowd(const sim::PartitionExecutor& executor, std::uint64_t ticks, bool soft_pairs = true,
    bool reference_scans = false) {
    auto field = make_field(std::vector<std::string>(64, std::string(128, '.')));
    LandMovement::Checkpoint saved;
    saved.contact_settings = {100000, 5, whole(2), whole(120)};
    constexpr std::size_t per_squad = 5;
    sim::EntityId next_member = 1;
    for (std::size_t block = 0; block < 2; ++block) for (std::size_t column = 0; column < 8; ++column)
        for (std::size_t row = 0; row < 11; ++row) {
            const bool east = block == 0;
            // The west block starts 880 east of the east block, so both goals (x +- 700) stay inside the field (2560 wide).
            const auto x = east ? 100 + static_cast<std::int64_t>(column) * 60 : 980 + static_cast<std::int64_t>(column) * 60;
            const auto y = (east ? 100 : 130) + static_cast<std::int64_t>(row) * 60;
            LandMovingSquad squad;
            squad.object = static_cast<sim::EntityId>(1000 + saved.squads.size());
            squad.collision_class = units::LandCollisionGroup::infantry;
            squad.maximum_speed = whole(30); squad.formation_length = whole(40);
            squad.position = at(x, y);
            squad.facing = east ? Fixed{} : Fixed::from_ratio(1, 2).value();
            squad.path = {LandPathStatus::found, {squad.position, at(east ? x + 700 : x - 700, y)}, whole(700)};
            squad.next_node = 1; squad.order = LandMoveOrder::following;
            const auto index = saved.squads.size();
            saved.squads.push_back(squad);
            for (std::size_t j = 0; j < per_squad; ++j) {
                LandMovingMember m;
                m.object = next_member++; m.squad = index;
                m.source.type = "synthetic-member";
                const auto lateral = static_cast<std::int64_t>(j) * 8 - 16;
                m.slot = at(0, lateral);
                m.position = at(x, east ? y + lateral : y - lateral);
                m.facing = squad.facing;
                m.profile = {whole(30), whole(90), whole(90), whole(2), whole(3), false, units::LandCollisionGroup::infantry};
                m.mask = walker;
                saved.members.push_back(m);
            }
        }
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    movement.set_reference_pair_scans(reference_scans); movement.set_straggler_repulsion(soft_pairs);
    CrowdOutcome out;
    out.members = saved.members.size(); out.bodies = movement.body_count();
    for (std::uint64_t tick = 0; tick < ticks; ++tick) {
        expect(static_cast<bool>(movement.step(field.occupancy, executor, dt)), "crowd ordinary motion");
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, executor, tick)), "crowd late contacts");
        const auto& work = movement.last_step_work();
        out.rows_sum += work.contact_rows; out.rows_max = std::max(out.rows_max, work.contact_rows);
        out.visits_sum += work.contact_visits; out.pair_sum += work.pair_candidates;
        for (const auto& c : movement.contacts())
            out.maneuvered |= c.state == LandContactState::path_around || c.state == LandContactState::pass
                || c.state == LandContactState::deadlocked || c.state == LandContactState::recovery || c.installed;
        bool all = true;
        for (const auto& s : movement.squads()) all &= s.order == LandMoveOrder::reached;
        if (all) { out.reached_at = tick + 1; ticks = tick + 1; break; }
    }
    out.ticks = ticks;
    out.state = movement.checkpoint();
    return out;
}

void soft_crowd_contracts() {
    sim::InlineExecutor serial;
    constexpr std::uint64_t pass_limit = 1000, window = 300;
    // The full pass: the blocks meet near tick 230 and every squad arrives (700 units at 30 u/s is about 700 ticks).
    const auto crowd = soft_crowd(serial, pass_limit);
    // Baselines measured on the main-code policy over the contact window: retained rows and maneuvers of hard moving/moving
    // pairs, and the all-pairs sweep (reference scans), both on the same fixture.
    const auto soft_window = soft_crowd(serial, window);
    const auto hard_window = soft_crowd(serial, window, false);
    const auto sweep = soft_crowd(serial, 30, true, true);
    const auto sweep_per_tick = sweep.pair_sum / sweep.ticks;
    // The pre-adjacency code visited every retained row for every member in each of the two proposal phases.
    const auto visits_before = 2 * crowd.members * crowd.rows_sum;
    std::cout << "land contacts bodies before=" << crowd.members << " after=" << crowd.bodies << '\n';
    std::cout << "land soft crowd members=" << crowd.members << " reached_at=" << crowd.reached_at << " ticks=" << crowd.ticks
        << " rows_max=" << crowd.rows_max << " rows_sum=" << crowd.rows_sum << " contact_visits=" << crowd.visits_sum
        << " (full-scan equivalent " << visits_before << ") pair_candidates=" << crowd.pair_sum
        << " (all-pairs " << sweep_per_tick * crowd.ticks << ") maneuvered=" << crowd.maneuvered << '\n';
    std::cout << "land soft crowd baseline window=" << window << " main-policy rows_sum=" << hard_window.rows_sum
        << " rows_max=" << hard_window.rows_max << " maneuvered=" << hard_window.maneuvered << " soft rows_sum=" << soft_window.rows_sum
        << " rows_max=" << soft_window.rows_max << '\n';
    expect(crowd.reached_at > 0, "WLPA-83 the 880-member blocks pass through each other and every squad arrives");
    expect(!crowd.maneuvered, "WLPA-83 880 infantry members crossing run no path-around, pass, deadlock escape or installed route");
    expect(crowd.bodies * 5 == crowd.members, "WLPA-82 the 880 soldiers are 176 squad bodies");
    expect(sweep_per_tick == crowd.bodies * crowd.bodies, "the reference scan visits every body from every body");
    expect(hard_window.rows_sum > 0, "the baseline policy retains rows for the same crossing (the fixture does contend)");
    expect(crowd.visits_sum * 50 <= visits_before, "contact adjacency: row visits are at least 50x below rows x members x 2");
    expect(crowd.pair_sum * 8 <= sweep_per_tick * crowd.ticks, "pair-sweep candidates come from the spatial index: at least 8x below all-pairs");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        const auto parallel = soft_crowd(threads, pass_limit);
        expect(parallel.state == crowd.state && parallel.visits_sum == crowd.visits_sum && parallel.pair_sum == crowd.pair_sum,
            "soft crowd and its work counts equal at 1/2/4/8 workers");
    }
    test_support::ReverseOrderExecutor reverse(4);
    const auto reversed = soft_crowd(reverse, pass_limit);
    expect(reversed.state == crowd.state && reversed.visits_sum == crowd.visits_sum, "soft crowd equals with reverse partitions");
}

// WLPA-84: the rows layout is a pure function of the members' extents and offsets. Five members of hard extents 1 x 2 and a
// 4-unit gap make 8-wide, 6-deep cells; ceil(sqrt 5) = 3 per row, front row on the container, the next row one depth behind.
LandRowsInput rows_input(sim::EntityId id, std::int64_t forward, std::int64_t side) {
    return {id, whole(forward), whole(side), whole(1), whole(2), whole(4)};
}
void rows_layout_contract() {
    std::vector<LandRowsInput> inputs;
    for (sim::EntityId id = 1; id <= 5; ++id) inputs.push_back(rows_input(id, 0, static_cast<std::int64_t>(id)));
    const auto slots = land_rows_layout(inputs);
    expect(slots && slots->size() == 5, "WLPA-84 rows layout places every member");
    if (!slots) return;
    expect((*slots)[0] == at(0, -8) && (*slots)[1] == at(0, 0) && (*slots)[2] == at(0, 8),
        "WLPA-84 the front row is centred laterally on the container, one cell per member");
    expect((*slots)[3] == at(-6, -4) && (*slots)[4] == at(-6, 4),
        "WLPA-84 the next row stands one cell depth behind and is centred on its own width");
    // Equal projections are common (a symmetric line): the object id is the tiebreak, so the answer does not depend on input order.
    std::vector<LandRowsInput> reversed(inputs.rbegin(), inputs.rend());
    const auto reordered = land_rows_layout(reversed);
    bool same = reordered && reordered->size() == 5;
    for (std::size_t k = 0; same && k < 5; ++k) same = (*reordered)[4 - k] == (*slots)[k];
    expect(same, "WLPA-84 slot assignment is independent of the member order (id tiebreak)");
    // Members already in front keep the front row: forward offset leads, the side offset only sorts inside a row.
    std::vector<LandRowsInput> ahead = {rows_input(1, 0, 0), rows_input(2, 30, 0), rows_input(3, 20, 0), rows_input(4, -10, 0)};
    const auto ordered = land_rows_layout(ahead);
    expect(ordered && ordered->size() == 4, "WLPA-84 four members form two rows of two");
    if (ordered) expect((*ordered)[1].x == Fixed{} && (*ordered)[2].x == Fixed{} && (*ordered)[0].x < Fixed{} && (*ordered)[3].x < Fixed{},
        "WLPA-84 the members furthest ahead take the front row");
    std::vector<LandRowsInput> huge = {rows_input(1, 0, 0)};
    huge[0].hard_y = Fixed::from_raw(std::numeric_limits<std::int64_t>::max() / 2 + 1);
    expect(!land_rows_layout(huge), "WLPA-84 an overflowing extent is refused, not wrapped");
}

// Formation bounds (#5163 T1-T3). Retail (debug build capture, Naboo lawn, five-soldier teams): soldier-to-container distance at
// most 17.0, team extent 13-16 steady and 27 at the start burst, a company of 15 ends in a 61 x 53 box. The bounds asserted
// below are those figures rounded up by about a quarter (22, 35 and 76 x 66). The speeds and extents are the synthetic
// fixture's (moves at 30 units/s, hard extents 1 x 2, gap 4), so only the shape of the formation is compared with retail.
struct FormationOutcome {
    LandMovement::Checkpoint state;
    int remaps{};
    bool rear_tracks_slots{true}, restore_equal{true}, all_reached{}, in_wall{}, deadlocked{}, locked{};
    Fixed max_parent_distance, max_extent, minimum_distance, box_x, box_y;
    std::uint64_t max_standstill{}, reached_tick{};
    double slot_error{};
};
void add_rows_squad(LandMovement::Checkpoint& saved, sim::EntityId object, sim::math::Vec2 start,
    std::vector<sim::math::Vec2> nodes, Fixed length) {
    const auto index = saved.squads.size();
    LandMovingSquad squad;
    squad.object = object; squad.maximum_speed = whole(30); squad.formation_length = whole(8);
    squad.collision_class = units::LandCollisionGroup::infantry;
    squad.position = start;
    squad.path = {LandPathStatus::found, std::move(nodes), length};
    squad.next_node = 1; squad.order = LandMoveOrder::following;
    saved.squads.push_back(std::move(squad));
    for (std::int64_t i = 0; i < 5; ++i) {
        LandMovingMember m;
        m.object = static_cast<sim::EntityId>(saved.members.size() + 1); m.squad = index;
        m.source.kind = units::LandObjectKind::infantry;
        m.position = {start.x, Fixed::from_raw(start.y.raw() + (i - 2) * 8 * Fixed::scale)};
        m.profile = {whole(30), whole(90), whole(90), whole(2), whole(3), false, eawr::units::LandCollisionGroup::infantry};
        m.mask = walker; m.hard_x = whole(1); m.hard_y = whole(2); m.gap = whole(4);
        saved.members.push_back(std::move(m));
    }
}
FormationOutcome formation_run(const sim::PartitionExecutor& executor, Field& field, const LandMovement::Checkpoint& saved,
    std::uint64_t ticks, bool restore, bool wall_check = false) {
    const auto real = [](Fixed value) { return static_cast<double>(value.raw()) / Fixed::scale; };
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    FormationOutcome out;
    Fixed last_axis;
    bool seen = false;
    std::vector<sim::math::Vec2> previous;
    for (const auto& m : saved.members) previous.push_back(m.position);
    std::vector<std::uint64_t> still(saved.members.size());
    for (std::uint64_t tick = 0; tick < ticks; ++tick) {
        expect(static_cast<bool>(movement.step(field.occupancy, executor, dt)), "formation ordinary motion");
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, executor, tick)), "formation late contacts");
        bool restore_now = false;
        {
            const auto squads = movement.squads();
            const auto members = movement.members();
            const auto& parent = squads[0];
            if (parent.has_mapped && (!seen || parent.mapped_axis != last_axis)) {
                seen = true; last_axis = parent.mapped_axis; ++out.remaps;
                // The new rear extent (WLPA-30) is committed together with the slots on the re-map step.
                Fixed rear;
                for (const auto& m : members) if (m.squad == 0) rear = std::max(rear, Fixed::from_raw(-m.slot.x.raw()));
                out.rear_tracks_slots = out.rear_tracks_slots && parent.rear_extent == rear && rear > Fixed{};
                restore_now = restore && out.remaps == 2;
            }
            for (std::size_t a = 0; a < members.size(); ++a) {
                if (tick >= 30) {
                    out.max_parent_distance = std::max(out.max_parent_distance, distance(members[a].position, squads[members[a].squad].position));
                    for (std::size_t b = a + 1; b < members.size(); ++b) if (members[b].squad == members[a].squad)
                        out.max_extent = std::max(out.max_extent, distance(members[a].position, members[b].position));
                }
                still[a] = squads[members[a].squad].order == LandMoveOrder::following && members[a].position == previous[a] ? still[a] + 1 : 0;
                out.max_standstill = std::max(out.max_standstill, still[a]);
                previous[a] = members[a].position;
                if (wall_check) {
                    const auto x = land_cell_of(members[a].position.x, whole(20), field.columns);
                    const auto y = land_cell_of(members[a].position.y, whole(20), field.rows);
                    out.in_wall = out.in_wall || !x || !y || !field.occupancy.admits(*x, *y, members[a].mask);
                }
            }
            for (const auto& c : movement.contacts())
                out.deadlocked = out.deadlocked || c.state == LandContactState::deadlocked || c.state == LandContactState::unresolvable;
            bool all = true;
            for (const auto& s : squads) all = all && s.order == LandMoveOrder::reached;
            if (all && !out.all_reached) { out.all_reached = true; out.reached_tick = tick; }
        }
        if (restore_now) {
            const auto checkpoint = movement.checkpoint();
            auto resumed = LandMovement::from_checkpoint(checkpoint);
            out.restore_equal = out.restore_equal && resumed && resumed->checkpoint() == checkpoint;
            if (resumed) movement = std::move(*resumed);
        }
    }
    const auto squads = movement.squads();
    const auto members = movement.members();
    bool all = true;
    for (const auto& s : squads) { all = all && s.order == LandMoveOrder::reached; out.locked = out.locked || s.temporary_first != 0; }
    out.all_reached = all;
    Fixed low_x, high_x, low_y, high_y;
    for (std::size_t a = 0; a < members.size(); ++a) {
        out.locked = out.locked || members[a].collision_lock != 0;
        const auto& at_end = members[a].position;
        if (a == 0 || at_end.x < low_x) low_x = at_end.x;
        if (a == 0 || at_end.x > high_x) high_x = at_end.x;
        if (a == 0 || at_end.y < low_y) low_y = at_end.y;
        if (a == 0 || at_end.y > high_y) high_y = at_end.y;
        for (std::size_t b = a + 1; b < members.size(); ++b) {
            const auto d = distance(members[a].position, members[b].position);
            if ((a == 0 && b == 1) || d < out.minimum_distance) out.minimum_distance = d;
        }
        // Own invariant (not a retail figure): at rest a member stands on its slot.
        const auto& s = squads[members[a].squad];
        const auto axis = sim::math::sin_cos_turn(s.facing);
        const double fx = real(axis.cosine), fy = real(axis.sine);
        const double ex = real(s.position.x) + fx * real(members[a].slot.x) - fy * real(members[a].slot.y);
        const double ey = real(s.position.y) + fy * real(members[a].slot.x) + fx * real(members[a].slot.y);
        out.slot_error = std::max(out.slot_error, std::hypot(real(members[a].position.x) - ex, real(members[a].position.y) - ey));
    }
    out.box_x = Fixed::from_raw(high_x.raw() - low_x.raw()); out.box_y = Fixed::from_raw(high_y.raw() - low_y.raw());
    out.state = movement.checkpoint();
    return out;
}

// T1: one five-man squad with authored extents walks 240 units east and then 200 north (440 units): the first order maps the
// placed line into rows, the turn is a second re-map, and nothing else is.
FormationOutcome rows_squad(const sim::PartitionExecutor& executor, bool restore) {
    auto field = make_field(std::vector<std::string>(20, std::string(30, '.')));
    LandMovement::Checkpoint saved;
    saved.contact_settings = {100000, 5, whole(2), whole(120)};
    add_rows_squad(saved, 1000, at(60, 100), {at(60, 100), at(300, 100), at(300, 300)}, whole(440));
    auto stance = LandMovement::from_checkpoint(saved).value();
    expect(stance.rebuild_rows(0, whole(2)) && stance.squads()[0].rear_extent == whole(10)
        && stance.members()[0].slot == at(0, -12) && stance.members()[0].gap == whole(4)
        && !stance.squads()[0].has_mapped, "WLAB-13 spread doubles only the base gap and invalidates the heading");
    expect(stance.rebuild_rows(0, whole(1)) && stance.squads()[0].rear_extent == whole(6)
        && stance.members()[0].slot == at(0, -8) && stance.squads()[0].order == LandMoveOrder::following,
        "WLAB-12 cancelling spread restores compact rows without losing the route");
    return formation_run(executor, field, saved, 900, restore);
}
// T2: the same squad through a 140-unit gap in a two-cell wall.
FormationOutcome gap_squad(const sim::PartitionExecutor& executor) {
    std::vector<std::string> rows(20, std::string(30, '.'));
    for (std::size_t y = 0; y < rows.size(); ++y) if (y < 7 || y > 13) rows[y][14] = rows[y][15] = '#';
    auto field = make_field(rows);
    LandMovement::Checkpoint saved;
    saved.contact_settings = {100000, 5, whole(2), whole(120)};
    add_rows_squad(saved, 1000, at(60, 200), {at(60, 200), at(540, 200)}, whole(480));
    return formation_run(executor, field, saved, 900, false, true);
}
// T3: the three squads of one company are sent to one point.
FormationOutcome company_squads(const sim::PartitionExecutor& executor) {
    auto field = make_field(std::vector<std::string>(20, std::string(30, '.')));
    LandMovement::Checkpoint saved;
    saved.contact_settings = {100000, 5, whole(2), whole(120)};
    for (std::int64_t k = 0; k < 3; ++k)
        add_rows_squad(saved, static_cast<sim::EntityId>(1000 + k), at(60, 160 + 40 * k), {at(60, 160 + 40 * k), at(360, 200)}, whole(305));
    return formation_run(executor, field, saved, 900, false);
}
void rows_remap_contracts() {
    sim::InlineExecutor serial;
    const auto reference = rows_squad(serial, false);
    expect(reference.remaps == 2, "WLPA-84 the squad maps once for the first heading and once for the turn, never in between");
    expect(reference.rear_tracks_slots, "WLPA-84 the rear extent follows the mapped slots on the re-map step");
    expect(reference.all_reached && reference.minimum_distance >= whole(6),
        "WLPA-84 the squad settles in rows without members overlapping (cells are wider than the body)");
    expect(reference.max_parent_distance <= whole(22) && reference.max_extent <= whole(35),
        "T1 on open ground every member stays within 22 of the parent and the team within 35 (retail 17 and 27, rounded up)");
    expect(reference.max_standstill <= 90, "T1 no member stands still for more than 90 ticks while the order is active");
    expect(reference.slot_error <= 1.5, "T1 at arrival every member stands within 1.5 units of its slot (own invariant)");
    std::cout << "land rows T1 remaps=" << reference.remaps << " reached_tick=" << reference.reached_tick
        << " max_parent_distance_raw=" << reference.max_parent_distance.raw() << " max_extent_raw=" << reference.max_extent.raw()
        << " max_standstill=" << reference.max_standstill << " slot_error=" << reference.slot_error
        << " minimum_member_distance_raw=" << reference.minimum_distance.raw()
        << " (retail: soldier-container <= 17.0, extent 13-16 steady / 27 peak)\n";
    const auto restored = rows_squad(serial, true);
    expect(restored.restore_equal && restored.state == reference.state, "WLPA-84 restore on the tick of a re-map equals uninterrupted motion");
    const auto gap = gap_squad(serial);
    expect(gap.all_reached && !gap.in_wall, "T2 the squad passes the 140-unit gap, re-forms and never commits inside the wall");
    expect(gap.max_parent_distance <= whole(22) && gap.max_extent <= whole(35) && gap.max_standstill <= 90,
        "T2 the formation bounds of T1 hold through the gap");
    const auto company = company_squads(serial);
    expect(company.all_reached && !company.deadlocked && !company.locked,
        "T3 the three squads of one company sent to one point all complete, with no deadlock and no collision lock");
    expect(company.box_x <= whole(76) && company.box_y <= whole(66) && company.max_standstill <= 90,
        "T3 the fifteen members end in a box of at most 76 x 66 (retail 61 x 53) and none stands still for more than 90 ticks");
    {
        // Lower bounds: three squads stacked on one point would pass every upper bound above. The containers must stand
        // apart (their boxes may overlap by less than the stopped-pair coefficient) and at least two of them must have had
        // their move cut short, so they stop beside the first one instead of on the common destination.
        const auto goal = at(360, 200);
        Fixed least_gap = whole(1000);
        std::size_t cut_short = 0;
        const auto& finished = company.state.squads;
        for (std::size_t a = 0; a < finished.size(); ++a) {
            if (distance(finished[a].position, goal) > whole(4)) ++cut_short;
            for (std::size_t b = a + 1; b < finished.size(); ++b)
                least_gap = std::min(least_gap, distance(finished[a].position, finished[b].position));
        }
        expect(least_gap >= whole(6), "T3 the three containers stand apart (no two stacked on the destination)");
        expect(cut_short >= 2, "T3 at least two squads had their move cut short by a truncation");
        std::cout << "land company T3 least_container_gap_raw=" << least_gap.raw() << " cut_short=" << cut_short << '\n';
    }
    std::cout << "land company T3 reached_tick=" << company.reached_tick << " box_raw=" << company.box_x.raw() << ',' << company.box_y.raw()
        << " max_standstill=" << company.max_standstill << " (retail: end box 61 x 53)\n";
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        expect(rows_squad(executor, true).state == reference.state, "WLPA-84 re-map is equal at 1/2/4/8 workers");
        expect(company_squads(executor).state == company.state, "T3 company move is equal at 1/2/4/8 workers");
        expect(gap_squad(executor).state == gap.state, "T2 gap squad is equal at 1/2/4/8 workers");
        test_support::ReverseOrderExecutor reverse(workers);
        expect(rows_squad(reverse, true).state == reference.state, "WLPA-84 re-map is equal with reverse partitions");
        expect(company_squads(reverse).state == company.state, "T3 company move is equal with reverse partitions");
        expect(gap_squad(reverse).state == gap.state, "T2 gap squad is equal with reverse partitions");
    }
    // A member without authored extents keeps the slot it was placed with: no re-map, no mapped flag.
    auto field = make_field(std::vector<std::string>(20, std::string(30, '.')));
    LandMovement::Checkpoint saved;
    saved.contact_settings = {100000, 5, whole(2), whole(120)};
    LandMovingSquad squad;
    squad.object = 1000; squad.maximum_speed = whole(30); squad.position = at(60, 100);
    squad.path = {LandPathStatus::found, {squad.position, at(300, 100)}, whole(240)};
    squad.next_node = 1; squad.order = LandMoveOrder::following;
    saved.squads.push_back(squad);
    for (std::size_t i = 0; i < 2; ++i) {
        LandMovingMember m;
        m.object = static_cast<sim::EntityId>(i + 1); m.squad = 0;
        m.slot = at(0, 20 * static_cast<std::int64_t>(i)); m.position = at(60, 100 + 20 * static_cast<std::int64_t>(i));
        m.profile = {whole(30), whole(90), whole(90), whole(2), whole(3), false, eawr::units::LandCollisionGroup::infantry};
        m.mask = walker;
        saved.members.push_back(m);
    }
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    for (int tick = 0; tick < 40; ++tick) expect(static_cast<bool>(movement.step(field.occupancy, serial, dt)), "unmapped ordinary motion");
    expect(!movement.squads()[0].has_mapped && movement.members()[1].slot == at(0, 20),
        "WLPA-84 members without authored extents keep their placed slots");
}

// WLPA-85: the container's move ends when the container arrives; members keep recovering to their slots afterwards.
void reached_on_parent_arrival() {
    sim::InlineExecutor serial;
    auto field = make_field(std::vector<std::string>(10, std::string(20, '.')));
    LandMovement::Checkpoint saved;
    saved.contact_settings = {100000, 5, whole(2), whole(120)};
    LandMovingSquad squad;
    squad.object = 1000; squad.maximum_speed = whole(30); squad.position = at(100, 100);
    squad.path = {LandPathStatus::found, {squad.position, at(110, 100)}, whole(10)};
    squad.next_node = 1; squad.order = LandMoveOrder::following;
    saved.squads.push_back(squad);
    const std::int64_t starts[] = {100, 150};
    for (std::size_t i = 0; i < 2; ++i) {
        LandMovingMember m;
        m.object = static_cast<sim::EntityId>(i + 1); m.squad = 0;
        m.slot = at(0, 8 * static_cast<std::int64_t>(i)); m.position = at(100, starts[i]);
        m.profile = {whole(30), whole(90), whole(90), whole(2), whole(3), false, eawr::units::LandCollisionGroup::infantry};
        m.mask = walker;
        saved.members.push_back(m);
    }
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    bool arrived = false;
    for (std::uint64_t tick = 0; tick < 400 && !arrived; ++tick) {
        expect(static_cast<bool>(movement.step(field.occupancy, serial, dt)), "arrival ordinary motion");
        if (movement.squads()[0].order != LandMoveOrder::reached) continue;
        arrived = true;
        expect(movement.squads()[0].position == at(110, 100), "the order completes with the container on the destination");
        expect(distance(movement.members()[1].position, at(110, 108)) > whole(10),
            "WLPA-85 the order completes before the displaced member is back in its slot");
    }
    expect(arrived, "WLPA-85 the squad reports reached");
    for (int tick = 0; tick < 300; ++tick) expect(static_cast<bool>(movement.step(field.occupancy, serial, dt)), "recovery ordinary motion");
    expect(movement.squads()[0].order == LandMoveOrder::reached && movement.members()[1].position == at(110, 108)
        && movement.members()[1].speed == Fixed{} && movement.members()[1].state == LandWalkState::stopped,
        "WLPA-85 the member keeps recovering after the order completed and stops in its slot");
}

// WLPA-82/95: a formation squad with a class is one collision body, its soldiers are none, and a generic team's members stay
// bodies of their own (vehicle companies are unchanged).
void body_selection_contract() {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = seed(field, false, 2);
    expect(LandMovement::from_checkpoint(saved).value().body_count() == 2, "WLPA-82 each formation squad with a class is one body");
    auto classless = saved;
    classless.squads[1].collision_class = units::LandCollisionGroup::none;
    expect(LandMovement::from_checkpoint(classless).value().body_count() == 1,
        "WLPA-82 a formation squad without a class has no body (mods see that)");
    auto generic = saved;
    generic.squads[1].generic_team = true; generic.squads[1].collision_class = units::LandCollisionGroup::none;
    for (sim::EntityId id = 3; id <= 4; ++id) {
        auto member = generic.members[1];
        member.object = id;
        generic.members.push_back(member);
    }
    expect(LandMovement::from_checkpoint(generic).value().body_count() == 1 + 3,
        "WLPA-82 a generic team keeps one body per member; a formation squad is one body");
    auto refused = saved;
    refused.squads[1].collision_class = units::LandCollisionGroup::none;
    refused.contacts.push_back(retained());
    expect(!LandMovement::from_checkpoint(refused), "a retained contact naming a squad without a body is refused");
}

// #6115: the stock Naboo trace. Two Stormtrooper squads stand 26 units apart (their boxes overlap); the one ordered to move
// has its path search pending ("dropped"), so the idle push (WLPA-57) chooses it. The squad box comes from the members' slots
// and hard extents (WLPA-95), set here by hand to the stock squad's 3 x 3 rows (slots 12 apart).
struct StockPush { bool separated{}; double shortest_route{1e9}; std::uint64_t installs{}; double moved{}; Fixed gap; LandMovement::Checkpoint end; };
StockPush stock_stormtrooper_push(const sim::PartitionExecutor& executor, bool log = false) {
    // Walls east of the pushed squad (the stock squad stands at the edge of closed ground): the point the push desires is closed.
    std::vector<std::string> rows_text(15, std::string(30, '.'));
    for (std::size_t y = 3; y < 9; ++y) rows_text[y][6] = rows_text[y][7] = rows_text[y][8] = '#';
    auto field = make_field(rows_text);
    LandMovement::Checkpoint saved;
    saved.contact_settings = {100000, 5, whole(2), whole(120)};
    const auto facing = Fixed::from_ratio(-372222, 1000000).value();
    const auto axis = sim::math::sin_cos_turn(facing);
    const auto add = [&](sim::EntityId object, sim::math::Vec2 position, std::vector<sim::math::Vec2> slots, Fixed rear, LandMoveOrder order) {
        const auto index = saved.squads.size();
        LandMovingSquad squad;
        squad.object = object; squad.maximum_speed = Fixed::from_ratio(3744, 100).value(); squad.formation_length = whole(24);
        squad.rear_extent = rear; squad.collision_class = units::LandCollisionGroup::infantry;
        squad.position = position; squad.facing = facing; squad.order = order;
        saved.squads.push_back(std::move(squad));
        for (const auto& slot : slots) {
            LandMovingMember m;
            m.object = static_cast<sim::EntityId>(saved.members.size() + 1); m.squad = index;
            m.source.kind = units::LandObjectKind::infantry;
            m.slot = slot; m.facing = facing;
            m.position = {Fixed::from_raw(position.x.raw() + axis.cosine.raw() * slot.x.raw() / Fixed::scale - axis.sine.raw() * slot.y.raw() / Fixed::scale),
                          Fixed::from_raw(position.y.raw() + axis.sine.raw() * slot.x.raw() / Fixed::scale + axis.cosine.raw() * slot.y.raw() / Fixed::scale)};
            m.profile = {Fixed::from_ratio(3744, 100).value(), whole(90), whole(90), Fixed::from_ratio(1, 4).value(), whole(6), false, units::LandCollisionGroup::infantry};
            m.mask = walker; m.hard_x = whole(6); m.hard_y = whole(6); m.gap = whole(12);
            saved.members.push_back(std::move(m));
        }
    };
    std::vector<sim::math::Vec2> rows;
    for (const std::int64_t x : {0, -12, -24}) for (const std::int64_t y : {-12, 0, 12}) rows.push_back({whole(x), whole(y)});
    const sim::math::Vec2 pushed_at{Fixed::from_ratio(9857, 100).value(), Fixed::from_ratio(11137, 100).value()};
    const sim::math::Vec2 other_at{Fixed::from_ratio(7410, 100).value(), Fixed::from_ratio(12005, 100).value()};
    add(1689, pushed_at, rows, whole(24), LandMoveOrder::dropped);
    add(1718, other_at, {{whole(0), whole(-6)}, {whole(0), whole(6)}, {whole(-12), whole(-6)}, {whole(-12), whole(6)}}, Fixed::from_ratio(1570, 100).value(),
        LandMoveOrder::idle);
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    StockPush out;
    std::optional<sim::math::Vec2> landing;
    std::size_t routes = 0;
    bool had_route = false;
    for (std::uint64_t tick = 0; tick < 600; ++tick) {
        expect(static_cast<bool>(movement.step(field.occupancy, executor, dt)), "stock push ordinary motion");
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, executor, tick)), "stock push late contacts");
        const auto& squad = movement.squads()[0];
        if (!squad.temporary_path.nodes.empty()) {
            const auto& nodes = squad.temporary_path.nodes;
            if (!had_route) {
                ++routes;
                if (!landing) landing = nodes.back();
            }
            // This is elapsed time on the first leg, including any held steps.
            if (squad.temporary_next == 1 && nodes.size() >= 2) {
                ++out.installs;
                out.shortest_route = std::min(out.shortest_route, static_cast<double>(distance(nodes.front(), nodes.back()).raw()) / Fixed::scale);
            }
        }
        had_route = !squad.temporary_path.nodes.empty();
        if (log && (tick < 10 || tick % 60 == 0))
            std::printf("stock push tick=%llu pos=(%.3f,%.3f) order=%d tmp=%zu/%zu contacts=%zu\n", static_cast<unsigned long long>(tick),
                static_cast<double>(squad.position.x.raw()) / Fixed::scale, static_cast<double>(squad.position.y.raw()) / Fixed::scale,
                static_cast<int>(squad.order), squad.temporary_next, squad.temporary_path.nodes.size(), movement.contacts().size());
    }
    const auto& squad = movement.squads()[0];
    expect(routes == 1 && landing && squad.position == *landing,
        "an idle push reaches its first landing even when the boxes separate partway through");
    out.moved = static_cast<double>(distance(squad.position, pushed_at).raw()) / Fixed::scale;
    out.gap = distance(squad.position, movement.squads()[1].position);
    out.separated = movement.contacts().empty() && out.gap > whole(40);
    out.end = movement.checkpoint();
    return out;
}

void stock_stormtrooper_push_contracts() {
    sim::InlineExecutor serial;
    const auto run = stock_stormtrooper_push(serial, true);
    std::printf("stock push result installs=%llu shortest_route=%.6f moved=%.3f gap=%.3f\n", static_cast<unsigned long long>(run.installs),
        run.shortest_route, run.moved, static_cast<double>(run.gap.raw()) / Fixed::scale);
    expect(run.shortest_route >= 1.0, "a push never installs an escape route shorter than a unit (the open-position search can return the mover's own spot)");
    expect(run.end.squads[0].rear_extent == whole(24) && run.end.contacts.empty(),
        "WLPA-95: separating idle teams keeps the resting rows and clears the overlap");
    expect(run.installs <= 20, "a pushed stock squad against closed ground is not pushed again and again (the retry release is not fed by rounding steps)");
}

// WLPA-57: two idle overlapping containers separate as whole containers.
LandMovement::Checkpoint idle_overlap(const sim::PartitionExecutor& executor, bool restore, bool& separated, bool& restored_equal) {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = seed(field, true);
    saved.squads[0].order = LandMoveOrder::idle;
    saved.squads[0].collision_class = saved.squads[1].collision_class = units::LandCollisionGroup::infantry;
    saved.members[1].position = at(44, 60); saved.squads[1].position = at(44, 60);
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    bool pushed = false;
    restored_equal = true;
    for (std::uint64_t tick = 0; tick < 300; ++tick) {
        expect(static_cast<bool>(movement.step(field.occupancy, executor, dt)), "idle overlap ordinary motion");
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, executor, tick)), "idle overlap late contacts");
        for (const auto& c : movement.contacts()) pushed |= c.state == LandContactState::infantry_push;
        if (restore && tick == 20) {
            const auto checkpoint = movement.checkpoint();
            auto resumed = LandMovement::from_checkpoint(checkpoint);
            restored_equal = restored_equal && resumed && resumed->checkpoint() == checkpoint;
            if (resumed) movement = std::move(*resumed);
        }
    }
    separated = pushed && movement.contacts().empty()
        && distance(movement.squads()[0].position, movement.squads()[1].position) > whole(12)
        && movement.squads()[1].position == at(44, 60);
    return movement.checkpoint();
}

// A walker under way keeps its whole route clear; one that stands (speed zero, as seeded) only its own place (WLPA-57).
void under_way(LandMovement::Checkpoint& saved, std::size_t squad) {
    saved.squads[squad].speed = whole(20);
    for (auto& member : saved.members) if (member.squad == squad) member.speed = whole(20);
}

// WLPA-57: a walking body pushes an idle one off its way: 45 degrees off its heading or more on the left, at most 45 on the right.
// The place is clear of the way ahead by the walker's half width, the pushed body's hard radius and four units.
void push_steps_off_the_way() {
    sim::InlineExecutor serial;
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    const auto pushed_to = [&](const std::int64_t y, std::span<const LandPushPrediction> predictions = {},
                               bool should_push = true) {
        auto saved = seed(field, true);
        under_way(saved, 0);
        saved.squads[1].position = saved.members[1].position = at(80, y);
        saved.squads[1].path = {}; saved.squads[1].next_node = 0;
        saved.members[0].collision_lock = 99; // the mover may not go round, so it pushes
        saved.contacts.push_back(retained(LandContactKind::moving_stopped));
        auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 1, {}, {}, predictions)), "push off the way service");
        const auto& route = movement.squads()[1].temporary_path.nodes;
        if (should_push)
            expect(!movement.contacts().empty() && movement.contacts()[0].installed && !route.empty(), "the idle body is pushed");
        else
            expect(route.empty() && movement.squads()[1].temporary_first == 0, "a clear place needs no pushed route");
        return route.empty() ? at(80, y) : route.back();
    };
    // The mover walks east along y = 60.
    const auto left = pushed_to(62), right = pushed_to(58);
    // The predicted collision still qualifies, but a short push lane ends at x=60.
    // The authored minimum extends it to x=100 without moving the discovery boundary.
    std::vector<LandPushPrediction> predictions(2, LandPushPrediction{Fixed::from_ratio(1, 2).value(), whole(1)});
    expect(pushed_to(62, predictions, false) == at(80, 62), "a short push lane leaves the current position free");
    predictions[0].minimum_distance = whole(60);
    expect(pushed_to(62, predictions) == left, "the push lane takes the authored minimum into account");
    expect(left.y > whole(74) && left.x.raw() <= whole(80).raw() + left.y.raw() - whole(62).raw() + Fixed::scale / 100
        && left.x >= whole(79), "a body on the left steps to the left, between straight sideways and 45 degrees ahead");
    expect(right.y < whole(46) && right.x > whole(80), "a body on the right steps to the right and ahead");
}

// WLPA-57: a third vehicle stands across the diagonal escape. The spot beyond it
// is open. The pushed vehicle must step off the lane before heading past the third.
void push_around_parked_neighbour() {
    sim::InlineExecutor serial;
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = seed(field, true, 3);
    under_way(saved, 0);
    saved.members[0].collision_lock = 99;
    for (std::size_t i = 1; i < 3; ++i) {
        auto& idle = saved.squads[i];
        idle.position = saved.members[i].position = i == 1 ? at(100, 60) : at(116, 44);
        idle.order = LandMoveOrder::idle;
        idle.path = {}; idle.next_node = 0;
    }
    saved.contacts.push_back(retained(LandContactKind::moving_stopped));
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 1)), "parked neighbour service");
    const auto& route = movement.squads()[1].temporary_path.nodes;
    expect(route.size() == 3 && route[1].x == whole(100) && route[1].y < whole(32)
        && route.back().x > whole(116) && route.back().y == route[1].y,
        "both push legs clear the parked neighbour");
}

void add_line_squad(LandMovement::Checkpoint& saved, sim::EntityId object, sim::math::Vec2 position, bool north,
    std::vector<sim::math::Vec2> nodes) {
    const auto index = saved.squads.size();
    LandMovingSquad squad;
    squad.object = object; squad.collision_class = units::LandCollisionGroup::infantry;
    squad.maximum_speed = whole(30); squad.formation_length = whole(40);
    squad.rear_extent = Fixed::from_ratio(656, 100).value();
    squad.position = position; squad.facing = north ? Fixed::from_ratio(1, 4).value() : Fixed{};
    if (!nodes.empty()) {
        squad.path = {LandPathStatus::found, std::move(nodes), whole(300)};
        squad.next_node = 1; squad.order = LandMoveOrder::following;
    }
    saved.squads.push_back(std::move(squad));
    for (std::size_t j = 0; j < 5; ++j) {
        LandMovingMember m;
        m.object = static_cast<sim::EntityId>(saved.members.size() + 1); m.squad = index;
        m.source.type = "synthetic-member";
        const auto lateral = static_cast<std::int64_t>(j) * 8 - 16;
        m.slot = at(0, lateral);
        m.position = north ? at(position.x.raw() / Fixed::scale - lateral, position.y.raw() / Fixed::scale)
            : at(position.x.raw() / Fixed::scale, position.y.raw() / Fixed::scale + lateral);
        m.facing = saved.squads.back().facing;
        m.profile = {whole(30), whole(90), whole(90), whole(2), whole(3), false, units::LandCollisionGroup::infantry};
        m.mask = walker;
        saved.members.push_back(std::move(m));
    }
}

// #13504: when the initial boxes already overlap, replacing the whole move by
// its start just sends the ordered team back out on an idle push on the next visit.
void overlapping_formation_departure() {
    sim::InlineExecutor serial;
    auto field = make_field(std::vector<std::string>(15, std::string(20, '.')));
    LandMovement::Checkpoint saved;
    saved.contact_settings = {100000, 5, whole(2), whole(120)};
    add_line_squad(saved, 1000, at(100, 100), false, {at(100, 100), at(120, 100)});
    add_line_squad(saved, 1001, at(104, 100), false, {});
    under_way(saved, 0);
    saved.contacts.push_back(retained(LandContactKind::moving_stopped));
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 1)), "overlapping departure service");
    const auto& mover = movement.squads()[0];
    expect(mover.path == saved.squads[0].path && mover.next_node == 1 && !mover.temporary_first,
        "the moving formation keeps its goal when it has no clear stopping point behind it");
    expect(movement.squads()[1].temporary_first == 1000,
        "the idle formation clears the departure instead of displacing the ordered one");

    // WLPA-25/57: turn the moving line into a column with half width 3 and half length 19.
    // The idle line's diagonal is sqrt(370). The first clear ring (37.8) puts its centre
    // about 28.8 from the end of the lane, outside 3 + sqrt(370) + 4 but inside two diagonals.
    for (auto& m : saved.members) if (m.squad == 0) {
        std::swap(m.slot.x, m.slot.y);
        m.position = at(100 + m.slot.x.raw() / Fixed::scale, 100);
    }
    const auto column_landing = [&](bool repel) {
        auto column = LandMovement::from_checkpoint(saved).value();
        column.set_straggler_repulsion(repel);
        publish(field, column);
        expect(static_cast<bool>(column.service_contacts(field.occupancy, serial, 1)), "column push service");
        const auto& route = column.squads()[1].temporary_path.nodes;
        expect(!route.empty(), "the overlapping column pushes the idle line");
        return route.empty() ? Fixed{} : distance(saved.squads[1].position, route.back());
    };
    expect(std::abs(real(column_landing(true)) - 37.8) < 0.01,
        "a moving soft column clears its half width without an extra disc margin");
    expect(column_landing(false) > whole(40), "without repulsion the push still clears the swept discs");
}

// Dantooine/Naboo shape: a squad turns in place and walks past an idle company whose container is within reach of its route.
// The idle company keeps its place and order, the walker arrives, and no path-around, lock or deadlock is ever installed.
LandMovement::Checkpoint turn_beside_idle(const sim::PartitionExecutor& executor, bool restore, bool& arrived, bool& idle_untouched,
    bool& calm, bool& restored_equal) {
    auto field = make_field(std::vector<std::string>(15, std::string(20, '.')));
    LandMovement::Checkpoint saved;
    saved.contact_settings = {100000, 5, whole(2), whole(120)};
    add_line_squad(saved, 1000, at(100, 100), true, {});
    add_line_squad(saved, 1001, at(160, 124), false, {});
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    const LandPath east{LandPathStatus::found, {at(100, 100), at(300, 100)}, whole(200)};
    expect(movement.install_path(0, east, 0) && movement.squads()[0].turning, "the walker turns in place first");
    calm = true; restored_equal = true;
    bool restored = !restore, saw_row = false;
    for (std::uint64_t tick = 0; tick < 900; ++tick) {
        expect(static_cast<bool>(movement.step(field.occupancy, executor, dt)), "beside idle ordinary motion");
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, executor, tick)), "beside idle late contacts");
        for (const auto& c : movement.contacts()) {
            saw_row = true;
            calm = calm && (c.state == LandContactState::initial || c.state == LandContactState::repulsion) && !c.installed
                && !c.first_stopped && !c.second_stopped;
        }
        for (const auto& s : movement.squads()) calm = calm && s.temporary_first == 0;
        for (const auto& m : movement.members()) calm = calm && m.collision_lock == 0;
        if (!restored && !movement.contacts().empty()) {
            const auto checkpoint = movement.checkpoint();
            auto resumed = LandMovement::from_checkpoint(checkpoint);
            restored_equal = restored_equal && resumed && resumed->checkpoint() == checkpoint;
            if (resumed) movement = std::move(*resumed);
            restored = true;
        }
    }
    arrived = saw_row && movement.squads()[0].order == LandMoveOrder::reached && movement.squads()[0].position == at(300, 100);
    idle_untouched = movement.squads()[1].position == at(160, 124) && movement.squads()[1].order == LandMoveOrder::idle;
    for (std::size_t i = 5; i < 10; ++i) idle_untouched = idle_untouched && movement.members()[i].position == saved.members[i].position;
    return movement.checkpoint();
}

void squad_body_contracts() {
    body_selection_contract();
    sim::InlineExecutor serial;
    bool separated = false, equal = false;
    const auto overlap = idle_overlap(serial, false, separated, equal);
    expect(separated, "WLPA-57 two idle overlapping squads separate as whole containers; the other stays put");
    expect(idle_overlap(serial, true, separated, equal) == overlap && equal && separated,
        "idle overlap save/restore equals uninterrupted motion");
    bool arrived = false, untouched = false, calm = false;
    const auto beside = turn_beside_idle(serial, false, arrived, untouched, calm, equal);
    expect(arrived, "WLPA-82 a squad turning beside an idle company walks past it and arrives");
    expect(untouched, "the idle company keeps its position and order");
    expect(calm, "passing an idle company is repulsion only: no path-around, lock, route or stop");
    expect(turn_beside_idle(serial, true, arrived, untouched, calm, equal) == beside && equal,
        "save/restore mid-contact equals uninterrupted motion");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        expect(idle_overlap(threads, true, separated, equal) == overlap, "idle overlap equals at 1/2/4/8 workers");
        expect(turn_beside_idle(threads, true, arrived, untouched, calm, equal) == beside, "squad beside idle company equals at 1/2/4/8 workers");
        test_support::ReverseOrderExecutor reverse(workers);
        expect(idle_overlap(reverse, true, separated, equal) == overlap, "idle overlap equals with reverse partitions");
        expect(turn_beside_idle(reverse, true, arrived, untouched, calm, equal) == beside, "squad beside idle company equals with reverse partitions");
    }
}

// #4840 liveness C4: a leg that runs diagonally through the corner of a blocked cell. The movement refuses the corner step
// (the cell rectangle of its two samples holds the blocked cell); the terrain contact must see the same refusal and route
// round. With a weaker point test the row was cleared without a search, found again from the refused step, cleared again,
// and the squad stood at the corner for ever.
LandMovement::Checkpoint corner_leg(const sim::PartitionExecutor& executor, bool restore, bool& arrived, bool& routed) {
    auto field = make_field({"...............", "...............", "...#...........", "...............",
        "...............", "...............", "..............."});
    auto saved = seed(field, false, 1);
    auto& squad = saved.squads[0];
    squad.position = centre(2, 2); squad.facing = Fixed::from_ratio(1, 8).value();
    squad.path = {LandPathStatus::found, {centre(2, 2), centre(4, 4)}, distance(centre(2, 2), centre(4, 4))};
    squad.next_node = 1;
    saved.members[0].position = squad.position; saved.members[0].facing = squad.facing;
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    routed = false;
    for (std::uint64_t tick = 0; tick < 300; ++tick) {
        expect(static_cast<bool>(movement.step(field.occupancy, executor, dt)), "corner leg ordinary motion");
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, executor, tick)), "corner leg late contacts");
        for (const auto& c : movement.contacts()) routed |= c.kind == LandContactKind::terrain && c.installed;
        if (restore && tick == 60) {
            const auto checkpoint = movement.checkpoint();
            auto resumed = LandMovement::from_checkpoint(checkpoint);
            expect(resumed && resumed->checkpoint() == checkpoint, "corner leg restore round trip");
            if (resumed) movement = std::move(*resumed);
        }
    }
    arrived = movement.squads()[0].order == LandMoveOrder::reached
        && distance(movement.squads()[0].position, centre(4, 4)) < whole(1);
    return movement.checkpoint();
}

void corner_leg_contracts() {
    sim::InlineExecutor serial;
    bool arrived = false, routed = false;
    const auto reference = corner_leg(serial, false, arrived, routed);
    expect(routed, "C4: the terrain contact sees the step's own refusal at the corner and installs a route round it");
    expect(arrived, "C4: the squad reaches the end of its move instead of standing at the corner for ever");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        expect(corner_leg(executor, true, arrived, routed) == reference, "C4 corner leg equals at 1/2/4/8 workers with restore");
        test_support::ReverseOrderExecutor reverse(workers);
        expect(corner_leg(reverse, true, arrived, routed) == reference, "C4 corner leg equals with reverse partitions");
    }
}

// WLPA-36/69: a lone vehicle trails its container round a wall. The container has passed the corner and the straight line
// back to it is closed, so the vehicle's own step is refused. The route must start at the vehicle: one planned from the
// container left the vehicle at the corner while its order ended (stock Naboo mixed detour, AT-ST 1672).
LandMovement::Checkpoint lone_behind_corner(const sim::PartitionExecutor& executor, bool restore, bool& arrived, bool& clear) {
    auto field = make_field({"...............", "...............", "...............", "...##..........", "...##..........",
        "...##..........", "...............", "...............", "...............", "...............", "...............", "..............."});
    auto saved = seed(field, false, 1);
    auto& squad = saved.squads[0];
    squad.has_formation = false;
    squad.position = centre(5, 4); squad.facing = Fixed::from_ratio(1, 4).value();
    squad.path = {LandPathStatus::found, {centre(3, 2), centre(5, 2), centre(5, 9)}, whole(180)};
    squad.next_node = 2;
    saved.members[0].position = centre(3, 2); saved.members[0].facing = Fixed::from_ratio(1, 8).value();
    // A single object is a contact body by its own class (WLPA-82): without one it has no terrain row and no recovery.
    saved.members[0].profile.collision_class = units::LandCollisionGroup::vehicle;
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    bool held = false, routed = false; clear = true;
    for (std::uint64_t tick = 0; tick < 900; ++tick) {
        expect(static_cast<bool>(movement.step(field.occupancy, executor, dt)), "lone corner ordinary motion");
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, executor, tick)), "lone corner late contacts");
        const auto& vehicle = movement.members()[0];
        held |= vehicle.terrain_blocked;
        routed |= !movement.contacts().empty() && movement.contacts()[0].kind == LandContactKind::terrain && movement.contacts()[0].installed;
        const auto x = land_cell_of(vehicle.position.x, whole(20), field.columns);
        const auto y = land_cell_of(vehicle.position.y, whole(20), field.rows);
        clear = clear && x && y && field.occupancy.admits(*x, *y, vehicle.mask);
        if (restore && tick == 60) {
            const auto checkpoint = movement.checkpoint();
            auto resumed = LandMovement::from_checkpoint(checkpoint);
            expect(resumed && resumed->checkpoint() == checkpoint, "lone corner restore round trip");
            if (resumed) movement = std::move(*resumed);
        }
    }
    expect(held && routed, "the wall refuses a step of the lone vehicle and a terrain row routes it, so the case is exercised");
    arrived = movement.squads()[0].order == LandMoveOrder::reached
        && distance(movement.members()[0].position, centre(5, 9)) < whole(2);
    if (!arrived) {
        const auto& end = movement.squads()[0]; const auto& vehicle = movement.members()[0];
        const auto units = [](Fixed value) { return static_cast<double>(value.raw()) / static_cast<double>(Fixed::scale); };
        std::cout << "lone corner end order=" << static_cast<int>(end.order) << " container=(" << units(end.position.x) << ','
                  << units(end.position.y) << ") vehicle=(" << units(vehicle.position.x) << ',' << units(vehicle.position.y)
                  << ") speed=" << units(vehicle.speed) << " held=" << vehicle.terrain_blocked
                  << " contacts=" << movement.contacts().size() << '\n';
    }
    return movement.checkpoint();
}

void lone_behind_corner_contracts() {
    sim::InlineExecutor serial;
    bool arrived = false, clear = false;
    const auto reference = lone_behind_corner(serial, false, arrived, clear);
    expect(arrived, "WLPA-36/69 a lone vehicle held at a corner behind its container is routed from where it stands and arrives");
    expect(clear, "WLPA-69 the recovered vehicle never enters a closed cell");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        expect(lone_behind_corner(executor, true, arrived, clear) == reference, "lone corner equals at 1/2/4/8 workers with restore");
        test_support::ReverseOrderExecutor reverse(workers);
        expect(lone_behind_corner(reverse, true, arrived, clear) == reference, "lone corner equals with reverse partitions");
    }
}

// #6061: the terrain half of WLPA-82's formation squad without a class (mods only). It is no collision body, but its container
// tests its steps like every other one (WLPA-36), so a refused step raises a terrain contact and the squad routes round the
// corner. Without the contact it kept its order and stood at the corner for ever.
LandMovement::Checkpoint classless_corner(const sim::PartitionExecutor& executor, bool restore, bool reference_scans,
    bool& arrived, bool& routed, bool& paired) {
    auto field = make_field({"...............", "...............", "...#...........", "...............",
        "...............", "...............", "..............."});
    auto saved = seed(field, false, 2);
    auto& squad = saved.squads[0];
    squad.collision_class = units::LandCollisionGroup::none;
    squad.position = centre(2, 2); squad.facing = Fixed::from_ratio(1, 8).value();
    squad.path = {LandPathStatus::found, {centre(2, 2), centre(4, 4)}, distance(centre(2, 2), centre(4, 4))};
    saved.members[0].position = squad.position; saved.members[0].facing = squad.facing;
    // A hard squad idles on the destination: the classless squad still meets no body and walks onto it.
    saved.squads[1].position = centre(4, 4); saved.members[1].position = centre(4, 4);
    saved.squads[1].path = {}; saved.squads[1].next_node = 0; saved.squads[1].order = LandMoveOrder::idle;
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    movement.set_reference_pair_scans(reference_scans);
    routed = false; paired = false;
    for (std::uint64_t tick = 0; tick < 300; ++tick) {
        expect(static_cast<bool>(movement.step(field.occupancy, executor, dt)), "classless corner ordinary motion");
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, executor, tick)), "classless corner late contacts");
        bool installed = false;
        for (const auto& c : movement.contacts()) {
            installed |= c.kind == LandContactKind::terrain && c.installed;
            paired |= c.second != 0;
        }
        if (restore && installed && !routed) {
            const auto checkpoint = movement.checkpoint();
            auto resumed = LandMovement::from_checkpoint(checkpoint);
            expect(resumed && resumed->checkpoint() == checkpoint, "a classless squad's terrain contact restores");
            if (resumed) movement = std::move(*resumed);
        }
        routed |= installed;
    }
    expect(movement.body_count() == 1, "WLPA-82 the classless squad is still no collision body");
    expect(movement.squads()[1].position == centre(4, 4), "the idle squad on the destination is not pushed");
    arrived = movement.squads()[0].order == LandMoveOrder::reached && movement.squads()[0].position == centre(4, 4);
    return movement.checkpoint();
}

// The same squad with no way on: its move ends on the terminal rung (WLPA-97) instead of standing with an active order.
void classless_walled_in() {
    sim::InlineExecutor serial;
    auto field = make_field({"....#..........", "....#..........", "....#..........", "....#..........",
        "....#..........", "....#..........", "....#.........."});
    auto saved = seed(field, false, 1);
    auto& squad = saved.squads[0];
    squad.collision_class = units::LandCollisionGroup::none;
    squad.path = {LandPathStatus::found, {squad.position, centre(8, 3)}, distance(squad.position, centre(8, 3))};
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    for (std::uint64_t tick = 0; tick < 300; ++tick) {
        expect(static_cast<bool>(movement.step(field.occupancy, serial, dt)), "classless wall ordinary motion");
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, tick)), "classless wall late contacts");
    }
    expect(movement.squads()[0].order == LandMoveOrder::reached && movement.contacts().empty()
        && movement.squads()[0].position.x < centre(4, 3).x,
        "#6061 / WLPA-97: a classless squad with no way past a wall ends its move in front of it");
}

void classless_terrain_contracts() {
    sim::InlineExecutor serial;
    bool arrived = false, routed = false, paired = false;
    const auto reference = classless_corner(serial, false, false, arrived, routed, paired);
    expect(routed && arrived, "#6061: a formation squad without a class routes round a refused corner and arrives");
    expect(!paired, "WLPA-82: a formation squad without a class meets no other body");
    classless_walled_in();
    expect(classless_corner(serial, false, true, arrived, routed, paired) == reference && !paired,
        "#6061 classless corner equals with reference pair scans");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        expect(classless_corner(executor, true, false, arrived, routed, paired) == reference,
            "#6061 classless corner equals at 1/2/4/8 workers with restore");
        test_support::ReverseOrderExecutor reverse(workers);
        expect(classless_corner(reverse, true, false, arrived, routed, paired) == reference,
            "#6061 classless corner equals with reverse partitions");
    }
}

// #4840 liveness B2 / C2: an escape that the actor's lock refuses is refused before any search, charges nothing, and then
// waits the retry count like any failed escape.
LandMovement::Checkpoint refused_escape(const sim::PartitionExecutor& executor) {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = seed(field); saved.contacts.push_back(retained());
    saved.contact_settings.minimum_prediction_distance = whole(200);
    saved.contact_settings.complexity_quota = 0;
    saved.contacts[0].deadlock_remaining = 1;
    for (auto& m : saved.members) m.collision_lock = 99;
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, executor, 1)), "lock-refused escape service");
    const auto& c = movement.contacts()[0];
    expect(c.state == LandContactState::deadlocked && !c.installed && c.search == LandContactSearch::install_rejected
        && c.charged_nodes == 0 && movement.checkpoint().contact_complexity == 0,
        "B2: a lock-refused escape is refused before the search and charges no quota");
    expect(c.retry_failed && c.retry_remaining == land_contact_retry_visits,
        "B3: the refused escape waits the full retry count before it tries again");
    for (std::uint64_t frame = 2; frame <= 40; ++frame)
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, executor, frame)), "lock-refused escape retries");
    expect(movement.contacts()[0].charged_nodes == 0 && movement.checkpoint().contact_complexity == 0,
        "B2: the refused escape retries after the count and is refused again, still without a search");
    return movement.checkpoint();
}

void refused_escape_charges_nothing() {
    sim::InlineExecutor serial;
    const auto reference = refused_escape(serial);
    for (const std::size_t workers : {1U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        expect(refused_escape(executor) == reference, "B2/B3 refused escape equals at 1 and 8 workers");
        test_support::ReverseOrderExecutor reverse(workers);
        expect(refused_escape(reverse) == reference, "B2/B3 refused escape equals with reverse partitions");
    }
}

// Review #4840 F1: a lock refusal known before the search says nothing about a route, so the push still runs, as on main when
// the search found no route. A hard mover whose squad is locked meets an idle squad in a one-wide corridor: no path round,
// but the idle squad can be pushed into a pocket beside the corridor.
Field corridor_with_pocket() {
    return make_field({"###############", "###############", "######.########", "...............",
        "###############", "###############", "###############", "###############", "###############"});
}
void lock_refused_mover_still_pushes() {
    sim::InlineExecutor serial;
    auto corridor = corridor_with_pocket();
    auto saved = seed(corridor, true);
    under_way(saved, 0);
    saved.squads[1].position = at(100, 60); saved.members[1].position = at(100, 60);
    saved.squads[1].path = {}; saved.squads[1].next_node = 0;
    saved.members[0].collision_lock = 99;
    saved.contacts.push_back(retained(LandContactKind::moving_stopped));
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(corridor, movement);
    expect(static_cast<bool>(movement.service_contacts(corridor.occupancy, serial, 1)), "locked mover corridor service");
    expect(movement.contacts()[0].state == LandContactState::infantry_push && movement.contacts()[0].installed
        && movement.squads()[1].temporary_first == 1000,
        "F1: a mover refused by its lock before the search still pushes the idle squad aside, as on main");
}

// Review #4840 R2-2: with a route around the blocker, a lock refusal (known before the search) still lets the push run. Main
// found the route, was refused by the lock and skipped the push; now every failed path-around tries the alternatives.
LandMovement::Checkpoint lock_refused_route_exists(const sim::PartitionExecutor& executor) {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = seed(field, true);
    under_way(saved, 0);
    saved.squads[1].position = at(100, 60); saved.members[1].position = at(100, 60);
    saved.squads[1].path = {}; saved.squads[1].next_node = 0;
    saved.members[0].collision_lock = 99;
    saved.contacts.push_back(retained(LandContactKind::moving_stopped));
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, executor, 1)), "locked mover open-field service");
    expect(movement.contacts()[0].state == LandContactState::infantry_push && movement.contacts()[0].installed
        && movement.squads()[1].temporary_first == 1000 && movement.squads()[0].temporary_first == 0,
        "R2-2: a mover refused by its lock tries the push even where a route round exists");
    return movement.checkpoint();
}

// A 13-unit radius reaches one cell on either side at pitch 20. The parked vehicle
// occupies column 6, so columns 4..8 and rows 3..7 are closed to the mover's centre.
// From (5,5) every adjacent cell fails, even though a straight step south is clear.
// With `beside_goal` the other parked contact stands 20 from the goal, nearer than the summed radii of 26. It does not block the way,
// so the detour still goes to the goal and passes it no closer than the goal itself lies.
LandMovement::Checkpoint retry_from_closed_start(const sim::PartitionExecutor& executor, bool sealed, bool beside_goal = false) {
    auto picture = std::vector<std::string>(11, std::string(16, '.'));
    if (sealed) {
        picture[4].assign(16, '#');
        picture[6].assign(16, '#');
    }
    auto field = make_field(picture);
    const sim::math::Vec2 starts[]{at(100, 100), at(126, 100), at(100, 60), beside_goal ? at(280, 100) : at(140, 160)};
    auto saved = seed(field, true, 4);
    for (std::size_t i = 0; i < saved.squads.size(); ++i) {
        auto& squad = saved.squads[i];
        auto& member = saved.members[i];
        squad.has_formation = false;
        squad.occupation_width = member.profile.occupation_width = 1;
        member.profile.collision_class = units::LandCollisionGroup::vehicle;
        member.collision_class = static_cast<std::uint32_t>(member.profile.collision_class);
        member.profile.radius = whole(13);
        member.position = squad.position = starts[i];
        squad.order = i == 0 ? LandMoveOrder::following : LandMoveOrder::idle;
        squad.path = {};
        squad.next_node = 0;
    }
    auto& mover = saved.squads[0];
    mover.path = {LandPathStatus::found, {mover.position, at(260, 100)}, whole(160)};
    mover.next_node = 1;
    auto row = retained(LandContactKind::moving_stopped);
    row.state = LandContactState::unresolvable;
    row.retry_failed = true;
    row.retry_remaining = 1;
    row.first_stopped = row.second_stopped = true;
    row.terrain_target = {whole(160), no_gap};
    saved.contacts.push_back(row);
    // The fourth vehicle is clear of the exit leg but occupies the direct
    // continuation. Its row is still present when the nearer pair retries.
    auto parked = retained(LandContactKind::moving_stopped);
    parked.second = saved.squads[3].object;
    saved.contacts.push_back(parked);
    auto movement = LandMovement::from_checkpoint(saved).value();
    publish(field, movement);
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, executor, 1)), "service the closed-start retry");
    const auto& route = movement.squads()[0].temporary_path.nodes;
    if (sealed) {
        expect(route.empty(), "the first step cannot jump a wall to escape the occupation");
    } else {
        expect(route.size() > 2, "a vehicle can leave a closed start on the relaxed retry");
        if (route.size() > 2) {
            expect(route.front() == mover.position && route.back() == mover.path.nodes.back(), "keep the original endpoints");
            expect(route[1].y > whole(140) && route[1].x <= whole(100), "leave on the side clear of both parked bodies");
            for (const auto& point : route)
                expect(distance(point, starts[3]) >= whole(beside_goal ? 20 : 26), "the relaxed continuation avoids the other parked contact");
        }
        expect(movement.checkpoint().contact_complexity == 2 * field.occupancy.cells().size(),
            "leaving the closed start uses the existing two passes");
    }
    return movement.checkpoint();
}

void lock_refused_route_exists_contracts() {
    sim::InlineExecutor serial;
    const auto reference = lock_refused_route_exists(serial);
    const auto exit_checkpoint = retry_from_closed_start(serial, false);
    static_cast<void>(retry_from_closed_start(serial, true));
    const auto beside_goal = retry_from_closed_start(serial, false, true);
    for (const std::size_t workers : {1U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        expect(lock_refused_route_exists(executor) == reference, "R2-2 equals at 1 and 8 workers");
        test_support::ReverseOrderExecutor reverse(workers);
        expect(lock_refused_route_exists(reverse) == reference, "R2-2 equals with reverse partitions");
        expect(retry_from_closed_start(reverse, false) == exit_checkpoint && retry_from_closed_start(reverse, false, true) == beside_goal,
            "closed-start exits agree across partitions");
    }
}

// Review #4840 R2-1: a generic team's route legs are tested with the leader's own profile, which walks them from the request
// start. The narrow leader stands beside a wall cell that only its wide team mate's footprint would touch: the route round the
// idle blocker is installed (as on main), not refused for a radius that never walks that leg.
void generic_leader_profile_walks_the_legs() {
    sim::InlineExecutor serial;
    auto field = make_field({"...............", "...............", "..#............", "...............",
        "...............", "...............", "...............", "...............", "..............."});
    auto saved = seed(field, true);
    saved.squads[0].generic_team = true; saved.squads[0].collision_class = units::LandCollisionGroup::none;
    saved.members[0].next_node = 1;
    auto tail = saved.members[0];
    tail.object = 3; tail.position = centre(2, 6); tail.profile.radius = whole(12);
    saved.members[0].profile.collision_class = tail.profile.collision_class = units::LandCollisionGroup::vehicle;
    saved.members[0].slot = at(0, -10); tail.slot = at(0, 10);
    saved.members.push_back(tail);
    auto row = retained(LandContactKind::moving_stopped); row.first = 1; row.second = 1001;
    saved.contacts.push_back(row);
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 1)), "mixed-radius generic route service");
    bool installed = false;
    for (const auto& c : movement.contacts()) installed |= c.first == 1 && c.second == 1001 && c.installed;
    expect(installed && movement.squads()[0].temporary_first == 1,
        "R2-1: a narrow generic leader beside a wall gets the route round the blocker; the wide member's radius does not refuse it");
}

// #4840 liveness C3 (#5996): a generic team's contact route is released when no member of the team makes progress for the
// retry count (WLPA-96). It used to be kept for ever, because the route ends only when its last member ends it.
LandMovement::Checkpoint generic_route(const sim::PartitionExecutor& serial) {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = seed(field, true);
    saved.squads[0].generic_team = true; saved.squads[0].collision_class = units::LandCollisionGroup::none;
    saved.members[0].next_node = 1; // a generic member walks the team route itself: its tracker is on the first leg
    auto tail = saved.members[0];
    tail.object = 3; tail.position = centre(2, 5);
    saved.members[0].profile.collision_class = tail.profile.collision_class = units::LandCollisionGroup::vehicle;
    saved.members[0].slot = at(0, -10); tail.slot = at(0, 10);
    saved.members.push_back(tail);
    auto row = retained(LandContactKind::moving_stopped); row.first = 1; row.second = 1001;
    saved.contacts.push_back(row);
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 1)), "generic route installation");
    const auto installed_row = [](const LandMovement& moving) {
        for (const auto& c : moving.contacts()) if (c.first == 1 && c.second == 1001) return std::optional<LandContact>{c};
        return std::optional<LandContact>{};
    };
    const auto first = installed_row(movement);
    expect(first && first->installed && movement.squads()[0].generic_team && movement.squads()[0].temporary_first == 1,
        "the generic mover's contact installs a route for its whole team");
    // A member that still walks is progress: the count restarts.
    auto walking_state = movement.checkpoint();
    walking_state.members[2].collision_speed = whole(1);
    for (auto& contact : walking_state.contacts) if (contact.first == 1 && contact.second == 1001) contact.retry_remaining = 1;
    auto walking = LandMovement::from_checkpoint(walking_state).value();
    expect(static_cast<bool>(walking.service_contacts(field.occupancy, serial, 2)), "generic route visit with a walking tail");
    const auto kept = installed_row(walking);
    expect(kept && kept->installed && kept->retry_remaining == land_contact_retry_visits,
        "B4: any member of the routed generic team that still walks restarts the WLPA-96 count");
    // No member moves: the route is released after the retry count.
    for (std::uint64_t frame = 2; frame <= 30; ++frame)
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, frame)), "generic route no-progress visit");
    const auto last = installed_row(movement);
    expect(last && last->installed && last->retry_remaining == 1, "29 visits without progress leave the route installed");
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 31)), "generic route release visit");
    expect(movement.squads()[0].temporary_first == 0 && movement.squads()[0].temporary_path.nodes.empty()
        && movement.members()[0].collision_lock == 0 && movement.members()[2].collision_lock == 0,
        "C3: a generic team's route that no member advances is released after the retry count (WLPA-96, #5996)");
    return movement.checkpoint();
}

void generic_route_released() {
    sim::InlineExecutor serial;
    const auto reference = generic_route(serial);
    for (const std::size_t workers : {1U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        expect(generic_route(executor) == reference, "B4 generic route release equals at 1 and 8 workers");
        test_support::ReverseOrderExecutor reverse(workers);
        expect(generic_route(reverse) == reference, "B4 generic route release equals with reverse partitions");
    }
}

// WLPA-96 (#6083): a lone walker that turns in place on its contact route takes no step, but it is making progress: each such
// visit restarts the retry count. The same walker, standing, counts down and loses the route.
LandMovement::Checkpoint lone_walker_turns_on_route(const sim::PartitionExecutor& executor) {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = seed(field, true);
    saved.squads[0].generic_team = true; saved.squads[0].collision_class = units::LandCollisionGroup::none;
    auto& walker_body = saved.members[0];
    walker_body.next_node = 1;
    walker_body.source.locomotor = "WALK_LOCOMOTOR";
    walker_body.profile.collision_class = units::LandCollisionGroup::vehicle;
    auto row = retained(LandContactKind::moving_stopped); row.first = 1; row.second = 1001;
    saved.contacts.push_back(row);
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, executor, 1)), "lone walker route installation");
    const auto on_route = [](const LandMovement& moving, std::uint32_t remaining) {
        const auto& rows = moving.contacts();
        return rows.size() == 1 && rows[0].installed && rows[0].route_actor == 1 && rows[0].retry_remaining == remaining
            && moving.squads()[0].temporary_first == 1;
    };
    expect(on_route(movement, land_contact_retry_visits), "the lone walker's contact installs its route");
    // One visit before the release, standing: only the walk state differs between the two runs.
    auto last_visit = movement.checkpoint();
    last_visit.contacts[0].retry_remaining = 1;
    expect(last_visit.members[0].collision_speed == Fixed{} && last_visit.members[0].state != LandWalkState::turning,
        "the walker stands on its route");
    auto standing = LandMovement::from_checkpoint(last_visit).value();
    expect(static_cast<bool>(standing.service_contacts(field.occupancy, executor, 2)), "standing walker visit");
    expect(standing.squads()[0].temporary_first == 0 && standing.members()[0].collision_lock == 0,
        "WLPA-96 a lone walker that stands on its route loses it at the end of the count");
    last_visit.members[0].state = LandWalkState::turning;
    auto turning = LandMovement::from_checkpoint(last_visit).value();
    for (std::uint64_t frame = 2; frame <= 2 * land_contact_retry_visits; ++frame) {
        expect(static_cast<bool>(turning.service_contacts(field.occupancy, executor, frame)), "turning walker visit");
        expect(on_route(turning, land_contact_retry_visits), "WLPA-96 a lone walker turning in place restarts the retry count");
    }
    expect(turning.contacts()[0].motion_observed && turning.members()[0].position == last_visit.members[0].position,
        "the turn in place is observed as progress without a step");
    return turning.checkpoint();
}

// The same in ordinary motion for a lone walker with a container of its own. It faces away from its route round infantry and
// turns on the spot for far longer than the retry count, while its container creeps ahead: the route stays.
LandMovement::Checkpoint container_walker_turns_on_route(const sim::PartitionExecutor& executor) {
    auto field = make_field(std::vector<std::string>(15, std::string(20, '.')));
    auto saved = seed(field, true);
    auto& squad = saved.squads[0];
    auto& body = saved.members[0];
    squad.has_formation = false;
    squad.maximum_speed = whole(15);
    squad.position = body.position = at(140, 120);
    squad.facing = body.facing = Fixed::from_ratio(1, 2).value(); // the route leads the other way
    body.source.locomotor = "WALK_LOCOMOTOR";
    body.profile = {whole(15), whole(30), whole(30), Fixed::from_ratio(1, 20).value(), whole(16), true,
        units::LandCollisionGroup::giant_vehicle};
    body.profile.close_enough_angle = Fixed::from_ratio(30, 360).value();
    body.profile.start_clock = true;
    body.profile.start_clip_ticks = 30;
    body.walker.pivot_rate = Fixed::from_ratio(1, 20).value();
    body.walker.frames = {30, 30, 30, 30, 0};
    body.walker.steps = {whole(1), whole(1), whole(1), whole(1), {}};
    body.hard_x = body.hard_y = whole(12);
    saved.squads[1].collision_class = units::LandCollisionGroup::infantry;
    saved.squads[1].position = saved.members[1].position = at(100, 60);
    squad.path = LandPath{LandPathStatus::found, {squad.position, at(240, 120)}, whole(100)};
    squad.temporary_path = squad.path;
    squad.temporary_next = 1;
    squad.temporary_first = 1000;
    squad.temporary_second = 1001;
    body.collision_lock = 1001;
    auto row = retained(LandContactKind::moving_stopped);
    row.installed = row.search_succeeded = true;
    row.search = LandContactSearch::installed;
    row.route_actor = 1000;
    row.state = LandContactState::unresolvable;
    saved.contacts.push_back(row);
    const auto start = body.position;
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    std::uint64_t turned = 0;
    bool kept = true;
    for (std::uint64_t tick = 1; tick <= 290; ++tick) {
        expect(static_cast<bool>(movement.step(field.occupancy, executor, dt)), "turning walker on a route: motion");
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, executor, tick)), "turning walker on a route: contacts");
        const auto& member = movement.members()[0];
        if (member.state != LandWalkState::turning || member.position != start) continue;
        ++turned;
        kept = kept && movement.squads()[0].temporary_first == 1000 && movement.contacts().size() == 1
            && movement.contacts()[0].installed && movement.contacts()[0].retry_remaining == land_contact_retry_visits;
    }
    expect(turned > 2 * land_contact_retry_visits, "the lone walker turns in place well past the retry count");
    expect(kept, "WLPA-96 the route of a lone walker turning in place is kept with a full retry count");
    expect(movement.members()[0].position.x > start.x && movement.squads()[0].temporary_first == 1000,
        "after its turn the walker walks its route");
    return movement.checkpoint();
}

void lone_walker_turns_on_route_contracts() {
    sim::InlineExecutor serial;
    const auto reference = lone_walker_turns_on_route(serial), moving = container_walker_turns_on_route(serial);
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        expect(lone_walker_turns_on_route(executor) == reference && container_walker_turns_on_route(executor) == moving,
            "the turning walker's route equals at 1/2/4/8 workers");
        test_support::ReverseOrderExecutor reverse(workers);
        expect(lone_walker_turns_on_route(reverse) == reference && container_walker_turns_on_route(reverse) == moving,
            "the turning walker's route equals with reverse partitions");
    }
}

// #4840 liveness C1 (#5995): a primary deadlocked against two counterparts has no escape (LR3-12/13). WLPA-97 counts each
// retry count without progress as a failed attempt; the second one takes no_action, so the stopped counterparts are released
// and the primary is no longer held against them.
void multi_source_deadlock_ends() {
    sim::InlineExecutor serial;
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = seed(field, false, 3); saved.contact_settings.minimum_prediction_distance = whole(250);
    saved.members[2].position = at(240, 65); saved.squads[2].position = at(240, 65);
    saved.squads[2].facing = Fixed::from_ratio(1, 2).value();
    saved.squads[2].path = {LandPathStatus::found, {at(240, 65), at(40, 65)}, whole(200)};
    saved.members[2].facing = saved.squads[2].facing;
    saved.squads[0].collision_class = units::LandCollisionGroup::giant_vehicle;
    saved.contacts = {retained(), retained()}; saved.contacts[1].second = 1002;
    for (auto& entry : saved.contacts) { entry.state = LandContactState::deadlocked; entry.deadlock_remaining = 0; }
    std::vector<sim::math::Vec2> start;
    for (const auto& squad : saved.squads) start.push_back(squad.position);
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    bool ended = false;
    for (std::uint64_t tick = 1; tick <= 900; ++tick) {
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, tick)), "multi-source deadlock service");
        for (const auto& c : movement.contacts())
            ended |= c.first == 1000 && (c.second == 1001 || c.second == 1002) && c.state == LandContactState::no_action;
        expect(static_cast<bool>(movement.step(field.occupancy, serial, dt)), "multi-source deadlock motion");
    }
    expect(ended, "C1: a deadlocked row with several sources takes the terminal no_action rung");
    for (std::size_t i = 0; i < 3; ++i)
        expect(distance(start[i], movement.squads()[i].position) > whole(10),
            "C1: the primary and both stopped counterparts move again (#5995)");
}

// WLPA-96 (#12893): a lone walker with a container of its own turns on the spot towards its contact route. Its container
// walks ahead until the lag holds it (WLPA-30), so for the rest of the turn only the walker itself makes progress. That turn
// keeps the route; the same walker, standing behind its held container, still loses it. The values are synthetic.
LandMovement::Checkpoint slow_turn_keeps_route(const sim::PartitionExecutor& executor) {
    auto field = make_field(std::vector<std::string>(15, std::string(20, '.')));
    auto saved = seed(field, true);
    auto& squad = saved.squads[0];
    auto& body = saved.members[0];
    squad.has_formation = false;
    squad.maximum_speed = whole(11);
    squad.position = body.position = at(140, 120);
    squad.facing = body.facing = Fixed::from_ratio(1, 2).value(); // the route leads the other way
    body.source.locomotor = "WALK_LOCOMOTOR";
    body.profile = {whole(11), whole(90), whole(30), Fixed::from_ratio(1, 20).value(), whole(16), true,
        units::LandCollisionGroup::giant_vehicle};
    body.profile.close_enough_angle = Fixed::from_ratio(30, 360).value();
    body.profile.start_clock = true;
    body.profile.start_clip_ticks = 30;
    body.walker.pivot_rate = Fixed::from_ratio(1, 20).value();
    body.walker.frames = {30, 30, 30, 30, 0};
    body.walker.steps = {whole(1), whole(1), whole(1), whole(1), {}};
    body.hard_x = body.hard_y = whole(12);
    saved.squads[1].collision_class = units::LandCollisionGroup::infantry;
    saved.squads[1].position = saved.members[1].position = at(100, 60);
    squad.path = LandPath{LandPathStatus::found, {squad.position, at(240, 120)}, whole(100)};
    squad.temporary_path = squad.path;
    squad.temporary_next = 1;
    squad.temporary_first = 1000;
    squad.temporary_second = 1001;
    body.collision_lock = 1001;
    auto row = retained(LandContactKind::moving_stopped);
    row.installed = row.search_succeeded = true;
    row.search = LandContactSearch::installed;
    row.route_actor = 1000;
    row.state = LandContactState::unresolvable;
    saved.contacts.push_back(row);
    const auto start = body.position;
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    std::optional<LandMovement::Checkpoint> held;
    std::uint32_t held_visits = 0;
    bool kept = true;
    for (std::uint64_t tick = 1; tick <= 330; ++tick) {
        const auto progress = movement.squads()[0].progress;
        expect(static_cast<bool>(movement.step(field.occupancy, executor, dt)), "slow turn on a route: motion");
        const bool turning = movement.members()[0].state == LandWalkState::turning && movement.members()[0].position == start;
        const bool container_held = movement.squads()[0].progress == progress;
        if (turning && container_held) {
            ++held_visits;
            if (!held) held = movement.checkpoint();
        }
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, executor, tick)), "slow turn on a route: contacts");
        if (turning) kept = kept && movement.squads()[0].temporary_first == 1000 && movement.contacts().size() == 1
            && movement.contacts()[0].installed && !movement.contacts()[0].retry_failed;
    }
    expect(held_visits > land_contact_retry_visits, "the walker turns behind its held container for longer than the retry count");
    expect(kept, "WLPA-96 a lone walker keeps its contact route while it turns towards it (#12893)");
    expect(movement.members()[0].position.x > start.x && movement.squads()[0].temporary_first == 1000,
        "after its slow turn the walker walks its route");
    // The turn is what keeps the route: with the same held container and a standing walker the count runs out.
    if (held) {
        held->members[0].state = LandWalkState::stopped;
        auto standing = LandMovement::from_checkpoint(*held).value();
        for (std::uint64_t visit = 0; visit <= land_contact_retry_visits; ++visit)
            expect(static_cast<bool>(standing.service_contacts(field.occupancy, executor, 1000 + visit)), "standing walker visit");
        expect(standing.squads()[0].temporary_first == 0,
            "WLPA-96 a lone walker that stands behind its held container still loses its route");
    }
    return movement.checkpoint();
}

void slow_turn_keeps_route_contracts() {
    sim::InlineExecutor serial;
    const auto reference = slow_turn_keeps_route(serial);
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        expect(slow_turn_keeps_route(executor) == reference, "the slow turner's route equals at 1/2/4/8 workers");
        test_support::ReverseOrderExecutor reverse(workers);
        expect(slow_turn_keeps_route(reverse) == reference, "the slow turner's route equals with reverse partitions");
    }
}

// #4840 liveness C5: a route released by WLPA-96 keeps its row as a failed attempt, so the same route chosen again and
// failing again takes the terminal rung instead of starting over with no history. Against an idle body the terminal rung
// ends the mover's move where it stands.
void released_route_keeps_history() {
    sim::InlineExecutor serial;
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = seed(field, true);
    saved.contacts.push_back(retained(LandContactKind::moving_stopped));
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    bool released_kept = false, ended = false, terminal = false;
    std::uint64_t spent = 0;
    for (std::uint64_t frame = 1; frame <= 120; ++frame) {
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, frame)), "released route service");
        for (const auto& c : movement.contacts()) {
            if (c.first != 1000 || c.second != 1001) continue;
            released_kept |= !c.installed && c.retry_failed && c.state == LandContactState::unresolvable
                && movement.squads()[0].temporary_first == 0;
            terminal |= c.state == LandContactState::no_action;
            spent = std::max(spent, c.charged_nodes);
        }
        ended |= movement.squads()[0].order == LandMoveOrder::reached;
    }
    expect(released_kept, "C5: the WLPA-96 release keeps the row as a failed attempt instead of erasing it");
    expect(ended && !terminal && movement.squads()[0].temporary_first == 0,
        "C5: the second route that cannot advance ends the mover's move in front of the idle body (never no_action)");
    expect(spent == 2 * field.occupancy.cells().size(), "C5: the stuck pair searched exactly twice");
    const auto checkpoint = movement.checkpoint();
    expect(LandMovement::from_checkpoint(checkpoint)->checkpoint() == checkpoint, "a terminal row survives restore");
}

// #4840 liveness C6: a generic mover ordered onto an idle generic vehicle cannot truncate, path round or push it. Its move
// ends in front of the idle body instead of standing at zero speed for ever.
LandMovement::Checkpoint immovable_on_goal(const sim::PartitionExecutor& executor, bool& ended, bool& untouched) {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = seed(field, true);
    for (auto& squad : saved.squads) { squad.generic_team = true; squad.collision_class = units::LandCollisionGroup::none; }
    for (auto& member : saved.members) member.profile.collision_class = units::LandCollisionGroup::vehicle;
    saved.squads[0].path = {LandPathStatus::found, {centre(2, 3), centre(7, 3)}, whole(100)};
    saved.members[0].next_node = 1;
    saved.squads[1].path = {}; saved.squads[1].next_node = 0;
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    for (std::uint64_t tick = 0; tick < 300; ++tick) {
        expect(static_cast<bool>(movement.step(field.occupancy, executor, dt)), "immovable goal motion");
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, executor, tick)), "immovable goal contacts");
    }
    ended = movement.squads()[0].order == LandMoveOrder::reached
        && distance(movement.members()[0].position, movement.members()[1].position) >= whole(11);
    untouched = movement.members()[1].position == centre(7, 3);
    return movement.checkpoint();
}

void immovable_on_goal_contracts() {
    sim::InlineExecutor serial;
    bool ended = false, untouched = false;
    const auto reference = immovable_on_goal(serial, ended, untouched);
    expect(ended, "C6: a move onto an idle body it cannot pass ends in front of it (WLPA-97)");
    expect(untouched, "C6: the idle body is not moved");
    for (const std::size_t workers : {1U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        expect(immovable_on_goal(executor, ended, untouched) == reference, "C6 equals at 1/4/8 workers");
        test_support::ReverseOrderExecutor reverse(workers);
        expect(immovable_on_goal(reverse, ended, untouched) == reference, "C6 equals with reverse partitions");
    }
}

// #4840 liveness C2 scene: two hard bodies head-on in a one-body-wide corridor. No route exists either way; the escape
// fails. They used to stand nose to nose for ever (and search on every admitted tick); now the pair takes no_action after
// two failed escapes and they pass, with a bounded number of searches.
LandMovement::Checkpoint corridor_head_on(const sim::PartitionExecutor& executor, bool restore, bool& passed, std::uint64_t& charged) {
    auto corridor = make_field({"###############", "###############", "###############", "...............",
        "###############", "###############", "###############", "###############", "###############"});
    auto saved = seed(corridor);
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(corridor, movement);
    for (std::uint64_t tick = 0; tick < 900; ++tick) {
        expect(static_cast<bool>(movement.step(corridor.occupancy, executor, dt)), "corridor motion");
        expect(static_cast<bool>(movement.service_contacts(corridor.occupancy, executor, tick)), "corridor contacts");
        if (restore && tick == 150) {
            const auto checkpoint = movement.checkpoint();
            auto resumed = LandMovement::from_checkpoint(checkpoint);
            expect(resumed && resumed->checkpoint() == checkpoint, "corridor restore round trip");
            if (resumed) movement = std::move(*resumed);
        }
    }
    passed = movement.squads()[0].order == LandMoveOrder::reached && movement.squads()[1].order == LandMoveOrder::reached;
    charged = movement.checkpoint().contact_complexity;
    std::uint64_t rows = 0;
    for (const auto& c : movement.contacts()) rows += c.charged_nodes;
    charged = std::max(charged, rows);
    return movement.checkpoint();
}

void corridor_head_on_contracts() {
    sim::InlineExecutor serial;
    bool passed = false;
    std::uint64_t charged = 0;
    const auto reference = corridor_head_on(serial, false, passed, charged);
    expect(passed, "C2: two hard bodies head-on in a one-wide corridor both reach their goals (WLPA-97 no_action)");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        expect(corridor_head_on(executor, true, passed, charged) == reference, "C2 corridor equals at 1/2/4/8 workers with restore");
        test_support::ReverseOrderExecutor reverse(workers);
        expect(corridor_head_on(reverse, true, passed, charged) == reference, "C2 corridor equals with reverse partitions");
    }
}

// Review #6855 F3: only real progress clears a failed attempt. A mover in a one-wide corridor meets an immobile idle body it
// cannot path round or push, with one failed attempt already on the row. If the mover has since come at least one cell
// pitch closer to its goal than at that failure, the attempt is cleared and this failure is the first again (the order goes
// on); a nudge (less than a pitch) or no progress leaves it, and this failure ends the order (WLPA-97). A row saved before
// the baseline existed holds zero there, so it never clears (as before).
LandMovement::Checkpoint corridor_blocked(const Field& corridor) {
    auto saved = seed(corridor, true);
    saved.squads[1].position = at(148, 60); saved.members[1].position = at(148, 60);
    saved.squads[1].path = {}; saved.squads[1].next_node = 0;
    saved.squads[1].maximum_speed = Fixed{}; // an immobile blocker cannot be pushed aside (WLPA-57)
    return saved;
}
Field corridor_field() {
    return make_field({"###############", "###############", "###############", "...............",
        "###############", "###############", "###############", "###############", "###############"});
}
struct ProgressCase { bool ended{}, failed{}; Fixed gap, baseline_after; LandMovement::Checkpoint checkpoint; };
ProgressCase progress_case(const sim::PartitionExecutor& executor, Fixed extra, bool zero_baseline) {
    auto corridor = corridor_field();
    auto saved = corridor_blocked(corridor);
    const auto gap = distance(saved.squads[0].path.nodes.back(), saved.squads[0].position);
    auto row = retained(LandContactKind::moving_stopped);
    row.retry_failed = true;
    row.terrain_target = {zero_baseline ? Fixed{} : Fixed::from_raw(gap.raw() + extra.raw()), no_gap};
    saved.contacts.push_back(row);
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(corridor, movement);
    expect(static_cast<bool>(movement.service_contacts(corridor.occupancy, executor, 1)), "progress case service");
    ProgressCase out;
    out.gap = gap;
    out.ended = movement.squads()[0].order == LandMoveOrder::reached;
    for (const auto& c : movement.contacts()) if (c.first == 1000 && c.second == 1001) {
        out.failed = c.retry_failed && c.state == LandContactState::unresolvable;
        out.baseline_after = c.terrain_target.x;
    }
    out.checkpoint = movement.checkpoint();
    return out;
}

// Review #6855 R1: a body that was idle when the row failed has no baseline yet (not a zero distance). The first visit it
// moves sets its baseline without clearing; once it is a pitch closer to its goal, the failure clears and its next failure
// is the first again. Without that progress the next failure ends its order.
LandMovement::Checkpoint idle_failure_then_move(const sim::PartitionExecutor& executor, bool advance, bool& ended) {
    auto corridor = corridor_field();
    auto saved = corridor_blocked(corridor);
    auto row = retained(LandContactKind::moving_stopped);
    // The row failed while both bodies stood (a stopped/stopped failure); it waits the retry count as unresolvable.
    row.retry_failed = true; row.state = LandContactState::unresolvable; row.terrain_target = {no_gap, no_gap};
    saved.contacts.push_back(row);
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(corridor, movement);
    expect(static_cast<bool>(movement.service_contacts(corridor.occupancy, executor, 1)), "idle failure baseline visit");
    auto moved = movement.checkpoint();
    expect(moved.contacts.size() == 1 && moved.contacts[0].retry_failed && moved.contacts[0].terrain_target.x
        == distance(moved.squads[0].path.nodes.back(), moved.squads[0].position) && moved.contacts[0].terrain_target.y == no_gap,
        "R1: the first visit a body moves sets its baseline and clears nothing; the idle body keeps none");
    if (advance) {
        moved.squads[0].position = centre(4, 3); moved.members[0].position = centre(4, 3);
    }
    moved.contacts[0].retry_remaining = 0;
    movement = LandMovement::from_checkpoint(moved).value(); publish(corridor, movement);
    expect(static_cast<bool>(movement.service_contacts(corridor.occupancy, executor, 2)), "idle failure retry visit");
    ended = movement.squads()[0].order == LandMoveOrder::reached;
    return movement.checkpoint();
}

void real_progress_clears_failure() {
    const auto pitch = whole(20);
    sim::InlineExecutor serial;
    const auto progressed = progress_case(serial, Fixed::from_raw(2 * pitch.raw()), false);
    expect(!progressed.ended && progressed.failed,
        "F3: a mover a pitch or more closer to its goal than at the last failure starts its attempts again; the order goes on");
    const auto restored = LandMovement::from_checkpoint(progressed.checkpoint);
    expect(restored && restored->checkpoint() == progressed.checkpoint, "F3: the failed attempt and its baseline survive restore");
    expect(progressed.baseline_after == progressed.gap,
        "F3: the cleared and failed attempt keeps the mover's new lowest distance to its goal as the baseline");
    expect(progress_case(serial, Fixed::from_raw(pitch.raw() / 2), false).ended,
        "F3: a nudge of less than a pitch is no real progress: the second failure ends the order");
    expect(progress_case(serial, Fixed{}, false).ended, "F3: without progress the second failure ends the order");
    expect(progress_case(serial, Fixed{}, true).ended, "F3: a row saved without a baseline (zero) never clears");
    bool ended = true;
    const auto advanced = idle_failure_then_move(serial, true, ended);
    expect(!ended, "R1: a body idle at the failure that then moves a pitch closer to its goal clears it; the order goes on");
    bool stood_ended = false;
    const auto stood = idle_failure_then_move(serial, false, stood_ended);
    expect(stood_ended, "R1: without that progress the next failure ends the order");
    for (const std::size_t workers : {1U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        test_support::ReverseOrderExecutor reverse(workers);
        expect(progress_case(executor, Fixed::from_raw(2 * pitch.raw()), false).checkpoint == progressed.checkpoint
            && progress_case(reverse, Fixed::from_raw(2 * pitch.raw()), false).checkpoint == progressed.checkpoint,
            "F3 equals at 1 and 8 workers and with reverse partitions");
        bool other = false;
        expect(idle_failure_then_move(executor, true, other) == advanced && idle_failure_then_move(reverse, true, other) == advanced
            && idle_failure_then_move(executor, false, other) == stood && idle_failure_then_move(reverse, false, other) == stood,
            "R1 equals at 1 and 8 workers and with reverse partitions");
    }
}

// Review #6855 F1: no_action is only for two moving bodies. A moving pair on the terminal no_action rung whose partner
// stops becomes a moving/stopped pair: the row starts again with its failed attempt, so its next failure ends the mover's
// move in front of the idle body instead of walking through it.
LandMovement::Checkpoint no_action_partner_stops(const sim::PartitionExecutor& executor, bool& ended, bool& walked_through) {
    auto corridor = corridor_field();
    auto saved = corridor_blocked(corridor);
    auto row = retained(LandContactKind::moving_moving);
    row.state = LandContactState::no_action; row.retry_failed = true;
    saved.contacts.push_back(row);
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(corridor, movement);
    expect(static_cast<bool>(movement.service_contacts(corridor.occupancy, executor, 1)), "no_action kind change service");
    walked_through = false;
    for (const auto& c : movement.contacts()) walked_through |= c.state == LandContactState::no_action;
    ended = movement.squads()[0].order == LandMoveOrder::reached && movement.squads()[1].position == at(148, 60);
    return movement.checkpoint();
}

// Review #6855 F1 (sweep half): the movement step releases a no_action pair only while both bodies move. Two hard bodies on
// one lane with a no_action row: head-on they pass through each other; against the same body standing idle the mover is
// held apart, whatever the row says.
LandMovement::Checkpoint no_action_sweep(const sim::PartitionExecutor& executor, bool partner_moves, Fixed& closest) {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = seed(field, !partner_moves);
    saved.squads[0].position = centre(5, 3); saved.members[0].position = centre(5, 3);
    if (partner_moves) { saved.squads[1].position = centre(8, 3); saved.members[1].position = centre(8, 3); }
    auto row = retained(LandContactKind::moving_moving);
    row.state = LandContactState::no_action; row.retry_failed = true;
    saved.contacts.push_back(row);
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    closest = whole(1000);
    for (int tick = 0; tick < 90; ++tick) {
        expect(static_cast<bool>(movement.step(field.occupancy, executor, dt)), "no_action sweep motion");
        closest = std::min(closest, distance(movement.squads()[0].position, movement.squads()[1].position));
    }
    return movement.checkpoint();
}

void no_action_ends_when_partner_stops() {
    sim::InlineExecutor serial;
    bool ended = false, walked = true;
    const auto reference = no_action_partner_stops(serial, ended, walked);
    expect(!walked && ended,
        "F1: a no_action pair whose partner stopped does not keep no_action; the mover's move ends in front of the idle body");
    Fixed passing, held;
    const auto pass_reference = no_action_sweep(serial, true, passing);
    const auto hold_reference = no_action_sweep(serial, false, held);
    expect(passing < whole(6), "F1: the sweep releases a no_action pair while both bodies move (they pass through)");
    expect(held >= whole(11), "F1: the sweep holds the mover against an idle body even on a no_action row");
    for (const std::size_t workers : {1U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        test_support::ReverseOrderExecutor reverse(workers);
        bool e = false, w = false;
        Fixed ignored;
        expect(no_action_partner_stops(executor, e, w) == reference && no_action_partner_stops(reverse, e, w) == reference,
            "F1 equals at 1 and 8 workers and with reverse partitions");
        expect(no_action_sweep(executor, true, ignored) == pass_reference && no_action_sweep(reverse, true, ignored) == pass_reference
            && no_action_sweep(executor, false, ignored) == hold_reference && no_action_sweep(reverse, false, ignored) == hold_reference,
            "F1 sweep equals at 1 and 8 workers and with reverse partitions");
    }
}

// #4840 liveness property: small seeded scenes of two to four hard and soft single bodies with wall stubs and crossing
// goals. No body may keep an active order without moving for 600 ticks (20 s), and no row may run more than 16 search passes.
// The bound is the longest ladder of a moving pair, each step a 30-visit stall or wait plus its walk: a path-around, the
// retry wait, the deadlock entry, an escape, the retry wait and a second escape (the waiting body stands through them all).
void contact_liveness_sweep() {
    std::uint64_t state = 0x4840;
    const auto next = [&](std::uint64_t bound) {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        return (state >> 33) % bound;
    };
    std::size_t scenes = 0, frozen = 0, overspent = 0;
    std::uint64_t longest_stand = 0;
    int longest_scene = -1;
    for (int scene = 0; scene < 48; ++scene) {
        std::vector<std::string> picture(11, std::string(17, '.'));
        for (int stub = 0; stub < 6; ++stub) picture[1 + next(9)][1 + next(15)] = '#';
        auto field = make_field(picture);
        const auto count = static_cast<std::size_t>(2 + next(3));
        auto saved = seed(field, false, count);
        bool usable = true;
        for (std::size_t i = 0; i < count && usable; ++i) {
            std::int64_t sx = 0, sy = 0, gx = 0, gy = 0;
            for (int attempt = 0; attempt < 20; ++attempt) {
                sx = static_cast<std::int64_t>(1 + next(15)); sy = static_cast<std::int64_t>(1 + next(9));
                gx = static_cast<std::int64_t>(1 + next(15)); gy = static_cast<std::int64_t>(1 + next(9));
                if (picture[sy][sx] == '.' && picture[gy][gx] == '.' && (sx != gx || sy != gy)) break;
            }
            auto& squad = saved.squads[i];
            squad.position = centre(sx, sy);
            squad.path = plan(field, request(*field.terrain, sx, sy, gx, gy));
            usable = squad.path.status == LandPathStatus::found && squad.path.nodes.size() > 1;
            if (!usable) break;
            const auto delta = sim::math::Vec2{Fixed::from_raw(squad.path.nodes[1].x.raw() - squad.position.x.raw()),
                Fixed::from_raw(squad.path.nodes[1].y.raw() - squad.position.y.raw())};
            const auto heading = sim::math::atan2_turn(delta.y, delta.x);
            squad.facing = heading ? heading.value() : Fixed{};
            squad.next_node = 1;
            squad.collision_class = next(3) == 0 ? units::LandCollisionGroup::infantry : units::LandCollisionGroup::vehicle;
            saved.members[i].position = squad.position; saved.members[i].facing = squad.facing;
        }
        for (std::size_t i = 0; usable && i < count; ++i)
            for (std::size_t j = i + 1; j < count; ++j) usable &= saved.squads[i].position != saved.squads[j].position;
        if (!usable) continue;
        ++scenes;
        sim::InlineExecutor serial;
        auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
        std::vector<std::uint64_t> still(count, 0);
        std::vector<sim::math::Vec2> last(count);
        std::vector<Fixed> last_facing(count);
        for (std::size_t i = 0; i < count; ++i) { last[i] = movement.squads()[i].position; last_facing[i] = movement.squads()[i].facing; }
        bool scene_frozen = false;
        // Freeze history: one line whenever a contact row changes, and the positions every 30 ticks (last 60 lines).
        std::vector<std::string> history;
        std::string last_signature;
        for (std::uint64_t tick = 0; tick < 1800 && !scene_frozen; ++tick) {
            expect(static_cast<bool>(movement.step(field.occupancy, serial, dt)), "liveness sweep motion");
            expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, tick)), "liveness sweep contacts");
            {
                std::string signature;
                for (const auto& c : movement.contacts())
                    signature += std::to_string(c.first) + ',' + std::to_string(c.second) + " k" + std::to_string(static_cast<int>(c.kind))
                        + " s" + std::to_string(static_cast<int>(c.state)) + " q" + std::to_string(static_cast<int>(c.search))
                        + " f" + std::to_string(c.retry_failed) + " i" + std::to_string(c.installed) + " p" + std::to_string(c.primary)
                        + " st" + std::to_string(c.first_stopped) + std::to_string(c.second_stopped) + "; ";
                if (signature != last_signature || tick % 30 == 0) {
                    std::string line = "    t" + std::to_string(tick) + ' ' + signature + '|';
                    for (std::size_t k = 0; k < count; ++k) {
                        const auto& row = movement.squads()[k];
                        line += ' ' + std::to_string(row.object) + '@' + std::to_string(row.position.x.raw() / Fixed::scale) + ','
                            + std::to_string(row.position.y.raw() / Fixed::scale) + " o" + std::to_string(static_cast<int>(row.order))
                            + " v" + std::to_string(row.collision_speed.raw() / Fixed::scale) + " tmp" + std::to_string(row.temporary_first)
                            + '/' + std::to_string(row.temporary_next) + '/' + std::to_string(row.temporary_path.nodes.size());
                    }
                    history.push_back(std::move(line));
                    if (history.size() > 60) history.erase(history.begin());
                    last_signature = std::move(signature);
                }
            }
            for (std::size_t i = 0; i < count; ++i) {
                const auto& squad = movement.squads()[i];
                const bool active = squad.order == LandMoveOrder::following || squad.order == LandMoveOrder::recovering;
                if (!active || squad.position != last[i] || squad.facing != last_facing[i]) still[i] = 0;
                else if (++still[i] > 600) {
                    scene_frozen = true;
                    const auto real = [](Fixed value) { return static_cast<double>(value.raw()) / Fixed::scale; };
                    std::cout << "liveness sweep scene " << scene << " squad " << squad.object << " frozen at tick " << tick
                        << " order=" << static_cast<int>(squad.order) << '\n';
                    for (std::size_t k = 0; k < count; ++k) {
                        const auto& row = movement.squads()[k];
                        std::cout << "  squad " << row.object << " class=" << static_cast<int>(row.collision_class)
                            << " pos=" << real(row.position.x) << ',' << real(row.position.y) << " facing=" << real(row.facing)
                            << " order=" << static_cast<int>(row.order) << " speed=" << real(row.speed)
                            << " assigned=" << real(row.assigned_speed) << " collision=" << real(row.collision_speed)
                            << " next=" << row.next_node << '/' << row.path.nodes.size() << " temporary=" << row.temporary_first
                            << ',' << row.temporary_second << " tnext=" << row.temporary_next << '/' << row.temporary_path.nodes.size()
                            << " terrain=" << row.terrain_blocked << " straggler=" << static_cast<int>(row.straggler_wait_remaining)
                            << " turning=" << row.turning << '\n';
                        for (const auto& node : row.path.nodes) std::cout << "    node=" << real(node.x) << ',' << real(node.y) << '\n';
                    }
                    for (const auto& c : movement.contacts())
                        std::cout << "  contact " << c.first << ',' << c.second << " kind=" << static_cast<int>(c.kind)
                            << " state=" << static_cast<int>(c.state) << " search=" << static_cast<int>(c.search)
                            << " stopped=" << c.first_stopped << ',' << c.second_stopped << " retry=" << static_cast<int>(c.retry_remaining)
                            << " failed=" << c.retry_failed << " deadlock=" << static_cast<int>(c.deadlock_remaining)
                            << " installed=" << c.installed << " primary=" << c.primary << '\n';
                    for (std::size_t r = 0; r < picture.size(); ++r) std::cout << "    map " << picture[r] << '\n';
                    std::cout << "  history (row changes, positions every 30 ticks):\n";
                    for (const auto& line : history) std::cout << line << '\n';
                }
                if (still[i] > longest_stand) { longest_stand = still[i]; longest_scene = scene; }
                last[i] = squad.position; last_facing[i] = squad.facing;
            }
        }
        frozen += scene_frozen;
        for (const auto& c : movement.contacts())
            if (c.charged_nodes > 16 * field.occupancy.cells().size()) {
                ++overspent;
                std::cout << "liveness sweep scene " << scene << " row " << c.first << ',' << c.second << " charged "
                    << c.charged_nodes / field.occupancy.cells().size() << " passes\n";
            }
    }
    std::cout << "contact liveness sweep: " << scenes << " scenes, frozen " << frozen << ", over budget " << overspent << '\n';
    std::cout << "contact liveness sweep: longest stand " << longest_stand << " ticks (scene " << longest_scene << ")\n";
    expect(scenes >= 24, "the liveness sweep builds enough usable scenes");
    expect(frozen == 0, "WLPA-97: no body keeps an active order without moving for 600 ticks");
    expect(overspent == 0, "WLPA-97: no contact row runs more than 16 search passes");
}

// #6062 (WLPA-57): a moving body never pushes a hostile idle body aside. A hard mover in a one-wide corridor meets an idle
// squad it cannot path round: a friendly or neutral one is pushed into a pocket beside the corridor, a hostile one is not, and
// after the second failed attempt (WLPA-97) the mover's move ends in front of it instead of passing through.
void hostile_idle_is_not_pushed() {
    sim::InlineExecutor serial;
    auto corridor = corridor_with_pocket();
    auto saved = seed(corridor, true);
    under_way(saved, 0);
    saved.squads[1].position = at(100, 60); saved.members[1].position = at(100, 60);
    saved.squads[1].path = {}; saved.squads[1].next_node = 0;
    saved.contacts.push_back(retained(LandContactKind::moving_stopped));
    const auto first_service = [&](const std::vector<std::int64_t>& sides) {
        auto movement = LandMovement::from_checkpoint(saved).value(); publish(corridor, movement);
        expect(static_cast<bool>(movement.service_contacts(corridor.occupancy, serial, 1, sides)), "corridor push service");
        return movement;
    };
    auto friendly = first_service({1, 1});
    expect(friendly.contacts()[0].state == LandContactState::infantry_push && friendly.contacts()[0].installed,
        "a friendly idle squad that blocks the corridor is pushed into the pocket");
    // Keep both bodies still, as when another contact prevents the pushed squad from walking.
    // Its temporary recovery must not turn a failed push into a new moving pair with a fresh budget.
    for (std::uint64_t frame = 2; frame <= 1 + 3 * land_contact_retry_visits; ++frame) {
        expect(static_cast<bool>(friendly.service_contacts(corridor.occupancy, serial, frame)), "blocked push service");
        if (frame == 1 + land_contact_retry_visits)
            expect(!friendly.contacts().empty() && friendly.contacts()[0].retry_failed && !friendly.contacts()[0].installed,
                "WLPA-97: retain the first blocked push");
    }
    expect(friendly.squads()[0].order == LandMoveOrder::reached && friendly.squads()[1].temporary_first == 0,
        "WLPA-97: a second blocked push ends the pusher's move and releases the idle squad");
    const auto neutral = first_service({-1, 1});
    expect(neutral.contacts()[0].state == LandContactState::infantry_push, "a neutral idle squad is pushed too (WHZ-51)");
    const auto unsided = first_service({});
    expect(unsided.contacts()[0].state == LandContactState::infantry_push, "no sides given: no pair is hostile");
    auto hostile = first_service({0, 1});
    expect(hostile.contacts()[0].state == LandContactState::unresolvable && !hostile.contacts()[0].installed
        && hostile.squads()[1].temporary_first == 0, "#6062: a hostile idle squad is never pushed");
    for (std::uint64_t frame = 2; frame <= 40; ++frame)
        expect(static_cast<bool>(hostile.service_contacts(corridor.occupancy, serial, frame, std::vector<std::int64_t>{0, 1})),
            "hostile corridor retry service");
    expect(hostile.squads()[0].order == LandMoveOrder::reached && hostile.squads()[1].position == at(100, 60)
        && hostile.squads()[1].order == LandMoveOrder::idle,
        "#6062 / WLPA-97: after the second failed attempt the mover's move ends in front of the hostile body");
    auto mismatch = LandMovement::from_checkpoint(saved).value();
    expect(!mismatch.service_contacts(corridor.occupancy, serial, 1, std::vector<std::int64_t>{0}),
        "contact sides that do not match the squads are refused");
}

// LR1-09/LR3-09: distinguish an injected prediction from one refreshed after motion.
void refreshed_idle_prediction() {
    sim::InlineExecutor serial;
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = seed(field, true);
    auto& mover = saved.squads[0];
    mover.position = saved.members[0].position = at(77, 60);
    mover.path = {LandPathStatus::found, {mover.position, centre(12, 3)}, whole(163)};
    mover.following_start = 10;
    saved.squads[1].position = saved.members[1].position = at(100, 60);
    saved.squads[1].path = {}; saved.squads[1].next_node = 0;
    for (auto& m : saved.members) m.hard_x = m.hard_y = whole(8);
    saved.members[0].collision_lock = 99; // no detour, so a stale prediction would push
    for (const bool seen : {false, true}) {
        auto start = saved;
        if (seen) start.contacts.push_back(retained(LandContactKind::moving_stopped));
        auto movement = LandMovement::from_checkpoint(start).value(); publish(field, movement);
        for (std::uint64_t tick = 0; tick < 2; ++tick) {
            expect(static_cast<bool>(movement.step(field.occupancy, serial, dt)), "waiting mover takes a motion sample");
            expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, tick)), "waiting mover checks the idle peer");
            expect(movement.contacts().empty() && movement.squads()[1].temporary_first == 0
                && movement.squads()[1].position == at(100, 60), "a stationary prediction 23 apart neither finds nor pushes the peer");
        }
    }
}

// WLPA-57: a friendly idle squad in a corridor without a pocket that closes behind it. Before a mover under way every place it could
// take lies on the mover's way ahead: it stays, and after the second attempt the mover's move ends (WLPA-97). A mover that stands
// close behind it keeps only its own place clear, here 8 + 11.3 + 4 = 23.3 around it. From 23 behind, the squad's own place is
// refused and the first ring has one open: a unit out, 45 degrees to the right of the mover's heading, 23.7 from the mover.
void idle_in_a_closed_corridor() {
    sim::InlineExecutor serial;
    auto corridor = make_field({"###############", "###############", "###############", ".........######",
        "###############", "###############", "###############", "###############", "###############"});
    const std::vector<std::int64_t> friends{1, 1};
    const auto meet = [&](const std::int64_t mover_x, const bool walks, const bool locked = false) {
        auto saved = seed(corridor, true);
        saved.squads[0].position = saved.members[0].position = at(mover_x, 60);
        saved.squads[0].path = {LandPathStatus::found, {at(mover_x, 60), centre(8, 3)}, whole(160 - mover_x)};
        if (walks) under_way(saved, 0);
        saved.squads[1].position = at(100, 60); saved.members[1].position = at(100, 60);
        saved.squads[1].path = {}; saved.squads[1].next_node = 0;
        if (locked) saved.members[1].collision_lock = 99;
        for (auto& member : saved.members) member.hard_x = member.hard_y = whole(8);
        saved.contacts.push_back(retained(LandContactKind::moving_stopped));
        auto movement = LandMovement::from_checkpoint(saved).value(); publish(corridor, movement);
        expect(static_cast<bool>(movement.service_contacts(corridor.occupancy, serial, 1, friends)), "closed corridor service");
        return movement;
    };
    for (const std::int64_t mover_x : {40, 77}) {
        auto movement = meet(mover_x, true);
        expect(!movement.contacts().empty() && movement.contacts()[0].state == LandContactState::unresolvable && !movement.contacts()[0].installed
            && movement.squads()[1].temporary_first == 0, "WLPA-57: a friendly idle squad with no place off the way ahead is not pushed");
        for (std::uint64_t frame = 2; frame <= 40; ++frame)
            expect(static_cast<bool>(movement.service_contacts(corridor.occupancy, serial, frame, friends)), "closed corridor retry service");
        expect(movement.squads()[0].order == LandMoveOrder::reached && movement.squads()[1].position == at(100, 60),
            "WLPA-97: the mover's move ends in front of it");
    }
    const auto close = meet(77, false);
    const auto& pushed = close.squads()[1];
    const sim::math::Vec2 step{Fixed::from_ratio(100707, 1000).value(), Fixed::from_ratio(59293, 1000).value()};
    expect(!close.contacts().empty() && close.contacts()[0].state == LandContactState::infantry_push && close.contacts()[0].installed
        && !pushed.temporary_path.nodes.empty() && distance(pushed.temporary_path.nodes.back(), step) < Fixed::from_ratio(1, 100).value(),
        "WLPA-57: before a mover that stands close behind it the idle squad takes the first open place along the corridor");
    const auto distant = meet(40, false);
    // A new prediction can already have rediscovered the pair in the same service.
    expect(distant.squads()[0].order == LandMoveOrder::following && distant.squads()[1].temporary_first == 0
        && distant.squads()[1].position == at(100, 60) && std::all_of(distant.contacts().begin(), distant.contacts().end(),
            [](const LandContact& row) {
                return row.state == LandContactState::initial && !row.retry_failed && !row.installed && row.search_passes == 0
                    && !row.first_stopped && !row.second_stopped && !row.first_speed_limit && !row.second_speed_limit;
            }), "WLPA-57: a clear place releases both bodies without a failure and the mover keeps its order");
    const auto locked = meet(40, false, true);
    expect(!locked.contacts().empty() && locked.contacts()[0].search == LandContactSearch::install_rejected
        && locked.contacts()[0].retry_failed, "WLPA-57: a clear place still needs the idle unit's lock");
}

// WLPA-57: the half width of a standing mover grows to its larger half extent with a quarter turn left to its next heading. Boxes of
// 12 by 4 and a hard radius of 6: 14 in all while it faces its route, 22 across it. The squad stands 19 ahead. The mover's lock
// keeps the way round out of it.
void standing_mover_widens_with_its_turn() {
    sim::InlineExecutor serial;
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    const auto meet = [&](const Fixed facing) {
        auto saved = seed(field, true);
        saved.squads[0].position = saved.members[0].position = at(81, 60);
        saved.squads[0].facing = saved.members[0].facing = facing;
        saved.squads[0].path = {LandPathStatus::found, {at(81, 60), centre(12, 3)}, whole(159)};
        saved.members[0].hard_x = whole(12); saved.members[0].hard_y = whole(4);
        saved.members[0].collision_lock = 99;
        saved.squads[1].position = at(100, 60); saved.members[1].position = at(100, 60);
        saved.squads[1].path = {}; saved.squads[1].next_node = 0;
        saved.contacts.push_back(retained(LandContactKind::moving_stopped));
        auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 1)), "standing mover service");
        return movement;
    };
    expect(meet({}).squads()[1].temporary_first == 0, "WLPA-57: a standing mover that faces its route is as wide as its half width");
    const auto across = meet(Fixed::from_ratio(1, 4).value());
    const auto& pushed = across.squads()[1];
    const sim::math::Vec2 spot{Fixed::from_ratio(103818, 1000).value(), Fixed::from_ratio(56182, 1000).value()};
    expect(!across.contacts().empty() && across.contacts()[0].installed && !pushed.temporary_path.nodes.empty()
        && distance(pushed.temporary_path.nodes.back(), spot) < Fixed::from_ratio(1, 100).value(),
        "WLPA-57: with a quarter turn left it is as wide as its larger half extent and pushes to the right of its route");
}

// Review #6856: a hostile soft pair (two infantry bodies) whose move ends on the idle enemy, with no truncate (a generic
// mover), no route round and no push, does not fall through to repulsion and walk on through it: the move ends in front of
// it (WLPA-57/97, #6062). The early soft repulsion for a move that does not end on the idle body is retail's and is kept.
// The same pair with friendly sides does fall through: path-around and push fail, the soldiers steer and the mover walks on.
LandMovement::Checkpoint soft_pair_on_idle(const sim::PartitionExecutor& executor, const std::vector<std::int64_t>& sides,
    bool& ended, bool& untouched, bool& repulsed) {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = seed(field, true);
    for (auto& squad : saved.squads) { squad.generic_team = true; squad.collision_class = units::LandCollisionGroup::none; }
    for (auto& member : saved.members) member.profile.collision_class = units::LandCollisionGroup::infantry;
    saved.squads[0].path = {LandPathStatus::found, {centre(2, 3), centre(7, 3)}, whole(100)};
    saved.members[0].next_node = 1;
    saved.squads[1].path = {}; saved.squads[1].next_node = 0;
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    repulsed = false;
    for (std::uint64_t tick = 0; tick < 300; ++tick) {
        expect(static_cast<bool>(movement.step(field.occupancy, executor, dt)), "hostile soft motion");
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, executor, tick, sides)), "hostile soft contacts");
        for (const auto& c : movement.contacts()) repulsed |= c.second && c.state == LandContactState::repulsion;
    }
    ended = movement.squads()[0].order == LandMoveOrder::reached;
    untouched = movement.members()[1].position == centre(7, 3);
    return movement.checkpoint();
}
LandMovement::Checkpoint hostile_soft(const sim::PartitionExecutor& executor, bool& ended, bool& untouched, bool& repulsed) {
    return soft_pair_on_idle(executor, {0, 1}, ended, untouched, repulsed);
}

void hostile_soft_pair_ends_in_front() {
    sim::InlineExecutor serial;
    bool ended = false, untouched = false, repulsed = false;
    const auto reference = hostile_soft(serial, ended, untouched, repulsed);
    expect(!repulsed, "#6062: a hostile soft pair whose move ends on the idle enemy never takes repulsion");
    expect(ended && untouched, "#6062 / WLPA-97: the soft mover's move ends in front of the hostile idle body, which is not moved");
    for (const std::size_t workers : {1U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        expect(hostile_soft(executor, ended, untouched, repulsed) == reference, "hostile soft pair equals at 1 and 8 workers");
        test_support::ReverseOrderExecutor reverse(workers);
        expect(hostile_soft(reverse, ended, untouched, repulsed) == reference, "hostile soft pair equals with reverse partitions");
    }
    // #6083 F7: the friendly pair takes the fallthrough the hostile one is refused.
    const auto friendly = soft_pair_on_idle(serial, {1, 1}, ended, untouched, repulsed);
    expect(repulsed, "WLPA-57: a friendly soft pair falls through to repulsion after path-around and push fail");
    expect(untouched && friendly.members[0].position != reference.members[0].position,
        "WLPA-57: the friendly mover walks on where the hostile one stopped, and the idle body stays");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        test_support::ReverseOrderExecutor reverse(workers);
        expect(soft_pair_on_idle(executor, {1, 1}, ended, untouched, repulsed) == friendly
            && soft_pair_on_idle(reverse, {1, 1}, ended, untouched, repulsed) == friendly,
            "friendly soft pair equals at 1/2/4/8 workers and with reverse partitions");
    }
}

// #6083 F6 (WLPA-57): what counts as a move that ends on the idle body. Two soft bodies with boxes of half extent 4.243: a move
// that ends on the body is cut short, any other one repulses with its path untouched. The square at the destination meets the
// body's box up to 8.486 away, on either side, and only while the destination is not behind the mover.
void move_end_contracts() {
    sim::InlineExecutor serial;
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    const auto cut = [&](const std::int64_t mover_x, const bool east, const Fixed goal_x, const std::int64_t body_x) {
        auto saved = seed(field, true);
        for (auto& squad : saved.squads) squad.collision_class = units::LandCollisionGroup::infantry;
        auto& mover = saved.squads[0];
        mover.position = at(mover_x, 60); mover.facing = east ? Fixed{} : Fixed::from_ratio(1, 2).value();
        saved.members[0].position = mover.position; saved.members[0].facing = mover.facing;
        mover.path = {LandPathStatus::found, {mover.position, {goal_x, whole(60)}}, distance(mover.position, {goal_x, whole(60)})};
        saved.squads[1].position = at(body_x, 60); saved.members[1].position = at(body_x, 60);
        saved.squads[1].path = {}; saved.squads[1].next_node = 0;
        saved.contacts.push_back(retained(LandContactKind::moving_stopped));
        const auto before = mover.path;
        auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 1)), "move end service");
        const auto& after = movement.squads()[0].path;
        const bool repulsed = std::any_of(movement.contacts().begin(), movement.contacts().end(),
            [](const auto& c) { return c.state == LandContactState::repulsion; });
        expect(repulsed == (after == before), "a soft move is either cut short or repulses with its path untouched");
        return after != before;
    };
    const auto near_edge = Fixed::from_ratio(84, 10).value(), far_edge = Fixed::from_ratio(86, 10).value();
    const auto from_body = [](const Fixed offset, const int side) { return Fixed::from_raw(whole(140).raw() + side * offset.raw()); };
    expect(cut(60, true, from_body(near_edge, -1), 140) && cut(60, true, from_body(near_edge, 1), 140),
        "F6: a move that ends just inside the box reach, before or past the body, ends on it");
    expect(!cut(60, true, from_body(far_edge, -1), 140) && !cut(60, true, from_body(far_edge, 1), 140),
        "F6: a move that ends just outside the box reach does not end on the body");
    expect(cut(100, false, whole(92), 90), "F6: a destination ahead of the mover on the body ends on it");
    expect(!cut(100, true, whole(92), 90), "F6: the same destination behind the mover does not");
}

// WLPA-57: after a detour the remaining straight leg can start anywhere between
// cells. The debug build checks back from the end every five units with
// five extra units at each end of the moving box. Two 4.243 half lengths
// need 13.486 units, so the first clear sample is 15 short of the goal.
void vehicle_stop_after_detour() {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    sim::InlineExecutor serial;
    const auto stop = [&](std::int64_t start, bool neighbour = false) {
        auto saved = seed(field, true, neighbour ? 3 : 2);
        for (auto& squad : saved.squads) squad.has_formation = false;
        for (auto& member : saved.members) member.profile.collision_class = units::LandCollisionGroup::vehicle;
        auto& mover = saved.squads[0];
        mover.position = saved.members[0].position = at(start, 60);
        const auto goal = saved.squads[1].position;
        mover.path = {LandPathStatus::found, {centre(2, 3), goal}, whole(100)};
        saved.squads[1].path = {}; saved.squads[1].next_node = 0;
        if (neighbour) {
            mover.path.nodes.insert(mover.path.nodes.begin() + 1, at(133, 60)); // stride crosses a seven-unit leg
            auto& parked = saved.squads[2];
            parked.order = LandMoveOrder::reached;
            parked.path = {}; parked.next_node = 0;
            parked.position = saved.members[2].position = at(119, 60);
        }
        saved.contacts.push_back(retained(LandContactKind::moving_stopped));
        auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 1)), "vehicle stop service");
        const auto end = movement.squads()[0].path.nodes.back();
        expect(end.y == goal.y && end.x < goal.x && distance(end, goal) >= whole(12),
            "a vehicle stops on the approach side outside the two six-unit radii");
        return end;
    };
    for (const auto start : {40, 43, 124})
        expect(stop(start) == at(125, 60), "the stop is measured back from the goal regardless of the previous detour");
    expect(stop(40, true) == at(105, 60), "the next parked box also blocks samples, even without a contact row");

    // The lateral gap of ten clears the boxes but lies inside the two six-unit
    // radii. The prediction and the physical step must both admit the approach.
    auto saved = seed(field, true);
    for (auto& squad : saved.squads) squad.has_formation = false;
    for (auto& member : saved.members) member.profile.collision_class = units::LandCollisionGroup::vehicle;
    const auto start = at(40, 70), end = at(140, 70);
    saved.squads[0].position = saved.members[0].position = start;
    saved.squads[0].path = {LandPathStatus::found, {start, end}, whole(100)};
    saved.squads[1].path = {}; saved.squads[1].next_node = 0;
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    for (std::uint64_t tick = 1; tick <= 300 && movement.squads()[0].order != LandMoveOrder::reached; ++tick) {
        expect(static_cast<bool>(movement.step(field.occupancy, serial, dt)), "step beside the parked vehicle");
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, tick)), "service the clear approach");
    }
    expect(movement.squads()[0].order == LandMoveOrder::reached && movement.squads()[0].position == end
        && movement.squads()[1].position == at(140, 60), "a box-clear stop inside disc reach needs no push");
}

// #6083 (WLPA-57): a mover that also holds a moving/moving contact may not cut its move short on an idle body.
void truncate_refused_beside_moving_pair() {
    sim::InlineExecutor serial;
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    const auto path_after = [&](const bool holds_moving_pair) {
        auto saved = seed(field, true, 3);
        saved.squads[0].path = {LandPathStatus::found, {centre(2, 3), centre(7, 3)}, whole(100)};
        saved.squads[1].path = {}; saved.squads[1].next_node = 0;
        // The third squad walks beside the mover, inside the summed radii, so their row is live.
        saved.squads[2].position = at(40, 70); saved.members[2].position = at(40, 70);
        saved.squads[2].path = {LandPathStatus::found, {at(40, 70), at(240, 70)}, whole(200)};
        saved.contacts.push_back(retained(LandContactKind::moving_stopped));
        if (holds_moving_pair) { saved.contacts.push_back(retained()); saved.contacts.back().second = 1002; }
        auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 1)), "truncate beside a moving pair service");
        return movement.squads()[0].path.nodes;
    };
    const std::vector<sim::math::Vec2> whole_path{centre(2, 3), centre(7, 3)};
    const auto alone = path_after(false);
    expect(alone.size() == 2 && distance(alone.back(), centre(7, 3)) >= whole(12), "WLPA-57: a move onto an idle body is cut short");
    expect(path_after(true) == whole_path, "WLPA-57: a mover that holds a moving/moving contact keeps its whole path");
}

// #6083 F8/F9: a deadlocked pair nose to nose inside one cell. The planner exempts the actor's start cell, so its first leg
// runs through the blocker; the escape steps sideways first: left of the actor, else right, else it has no route.
void escape_sidestep_contracts() {
    const auto escape = [](const sim::PartitionExecutor& executor, const bool left_closed, const bool right_closed) {
        std::vector<std::string> picture(9, std::string(15, '.'));
        if (left_closed) picture[2][12] = '#';
        if (right_closed) picture[4][12] = '#';
        auto field = make_field(picture);
        auto saved = seed(field);
        // 1001 is the primary, which escapes. It faces west, so its left is south (lower y).
        const auto put = [&](const std::size_t i, const std::int64_t x, const std::int64_t goal) {
            saved.squads[i].position = at(x, 60); saved.members[i].position = at(x, 60);
            saved.squads[i].path = {LandPathStatus::found, {at(x, 60), at(goal, 60)}, whole(std::abs(goal - x))};
        };
        put(0, 232, 280); put(1, 240, 40);
        saved.contacts.push_back(retained()); saved.contacts[0].deadlock_remaining = 1;
        auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, executor, 1)), "sidestep escape service");
        return movement.checkpoint();
    };
    sim::InlineExecutor serial;
    const auto left = escape(serial, false, false), right = escape(serial, true, false), none = escape(serial, true, true);
    // One pitch plus the summed radii: 20 + 12, and the fixture's radii are a hair over 6.
    const auto steps_to = [](const LandMovement::Checkpoint& state, const std::int64_t y) {
        const auto& nodes = state.squads[1].temporary_path.nodes;
        return state.contacts[0].installed && state.contacts[0].route_actor == 1001 && nodes.size() > 2
            && nodes[0] == at(240, 60) && distance(nodes[1], at(240, y)) < whole(1);
    };
    expect(steps_to(left, 28), "F9: the escape steps to the actor's left first");
    expect(steps_to(right, 92), "F9: with the left closed it steps to the right");
    // The first search pass found a route (a planner failure takes both passes), so it is the sidestep that refuses.
    expect(!none.contacts[0].installed && none.contacts[0].search == LandContactSearch::no_route
        && none.contacts[0].search_passes == 1 && none.squads[1].temporary_first == 0,
        "F9: with both sides closed the escape has no route");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        test_support::ReverseOrderExecutor reverse(workers);
        expect(escape(threads, true, false) == right && escape(reverse, true, false) == right,
            "the sidestep equals at 1/2/4/8 workers and with reverse partitions");
    }
}


// #6845 ladder length: how long a body with an active order stands still (position and facing unchanged) in the scenes
// whose resolution ladders are the longest. The counts are exact and deterministic; they are pinned below (a change that
// lengthens a ladder must say so here). Restoring from a checkpoint inside the ladder must continue byte-equal.
struct Stands {
    std::vector<std::uint64_t> longest;
    LandMovement::Checkpoint end;
    bool operator==(const Stands&) const = default;
};
Stands measure_stands(Field& field, const LandMovement::Checkpoint& saved, std::uint64_t ticks,
    const sim::PartitionExecutor& executor, std::uint64_t restore_at = 0) {
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    const auto count = movement.squads().size();
    Stands out; out.longest.assign(count, 0);
    std::vector<std::uint64_t> still(count, 0);
    std::vector<sim::math::Vec2> last(count);
    std::vector<Fixed> last_facing(count);
    for (std::size_t i = 0; i < count; ++i) { last[i] = movement.squads()[i].position; last_facing[i] = movement.squads()[i].facing; }
    for (std::uint64_t tick = 0; tick < ticks; ++tick) {
        expect(static_cast<bool>(movement.step(field.occupancy, executor, dt)), "stand measurement motion");
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, executor, tick)), "stand measurement contacts");
        if (restore_at != 0 && tick == restore_at) {
            const auto checkpoint = movement.checkpoint();
            auto resumed = LandMovement::from_checkpoint(checkpoint);
            expect(resumed && resumed->checkpoint() == checkpoint, "stand measurement restore round trip");
            if (resumed) movement = std::move(*resumed);
        }
        for (std::size_t i = 0; i < count; ++i) {
            const auto& squad = movement.squads()[i];
            const bool active = squad.order == LandMoveOrder::following || squad.order == LandMoveOrder::recovering;
            if (!active || squad.position != last[i] || squad.facing != last_facing[i]) still[i] = 0;
            else out.longest[i] = std::max(out.longest[i], ++still[i]);
            last[i] = squad.position; last_facing[i] = squad.facing;
        }
    }
    out.end = movement.checkpoint();
    return out;
}

void expect_stands(const char* name, Field& field, const LandMovement::Checkpoint& saved, std::uint64_t ticks,
    const std::vector<std::uint64_t>& pinned, std::uint64_t restore_at) {
    sim::InlineExecutor serial;
    const auto reference = measure_stands(field, saved, ticks, serial);
    if (reference.longest != pinned) {
        std::cerr << "stand " << name << ": measured";
        for (const auto n : reference.longest) std::cerr << ' ' << n;
        std::cerr << "\n";
    }
    expect(reference.longest == pinned, name);
    expect(measure_stands(field, saved, ticks, serial, restore_at) == reference, "ladder restored inside the ladder equals the uninterrupted run");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        expect(measure_stands(field, saved, ticks, threads) == reference, "ladder stand equals at 1/2/4/8 workers");
        test_support::ReverseOrderExecutor reverse(workers);
        expect(measure_stands(field, saved, ticks, reverse) == reference, "ladder stand equals with reverse partitions");
    }
}

// Two hard bodies head-on in a one-wide corridor (the search fails first): one retry count, then the escape fails at the
// deadlock entry and the pair takes the terminal rung. The deadlock entry keeps the earlier failure (#6845), so there is no
// second wait and no second escape: 30 ticks standing (was about 120).
// A primary against two counterparts (C1): the fixture starts the pair already deadlocked, so the primary walks on for its own
// approach before the counts run; the stands are the counts plus that approach and the walk of the escape.
// C7: a hard follower behind a leader whose path turns back through it. The same-direction row does not hold for ever: the
// leader turns, the pair is no longer the same direction and joins the ladder (path-around stall, retry wait, deadlock entry,
// escape stall, terminal rung): about 60 ticks standing for containers and for generic members alike.
void ladder_stands_pinned() {
    auto corridor = make_field({"###############", "###############", "###############", "...............",
        "###############", "###############", "###############", "###############", "###############"});
    expect_stands("corridor head-on stands 30 ticks (was about 120)", corridor, seed(corridor), 400, {30, 30}, 20);
    auto open = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = seed(open, false, 3); saved.contact_settings.minimum_prediction_distance = whole(250);
    saved.members[2].position = at(240, 65); saved.squads[2].position = at(240, 65);
    saved.squads[2].facing = Fixed::from_ratio(1, 2).value();
    saved.squads[2].path = {LandPathStatus::found, {at(240, 65), at(40, 65)}, whole(200)};
    saved.members[2].facing = saved.squads[2].facing;
    saved.squads[0].collision_class = units::LandCollisionGroup::giant_vehicle;
    saved.contacts = {retained(), retained()}; saved.contacts[1].second = 1002;
    for (auto& entry : saved.contacts) { entry.state = LandContactState::deadlocked; entry.deadlock_remaining = 0; }
    expect_stands("C1 crossroads stands are pinned", open, saved, 900, {60, 347, 410}, 330);
    for (const bool generic : {false, true}) {
        auto nose = seed(open, false, 2);
        nose.contact_settings.minimum_prediction_distance = whole(40);
        const auto put = [&](std::size_t i, std::int64_t column, std::vector<sim::math::Vec2> nodes) {
            auto& squad = nose.squads[i];
            squad.position = centre(column, 3); squad.facing = Fixed{};
            squad.path = {LandPathStatus::found, std::move(nodes), whole(400)}; squad.next_node = 1;
            squad.generic_team = generic;
            if (generic) squad.collision_class = units::LandCollisionGroup::none;
            nose.members[i].position = squad.position; nose.members[i].facing = Fixed{}; nose.members[i].next_node = 1;
            if (generic) nose.members[i].profile.collision_class = units::LandCollisionGroup::vehicle;
        };
        put(0, 2, {centre(2, 3), centre(13, 3)});
        put(1, 4, {centre(4, 3), centre(6, 3), centre(1, 3)});
        expect_stands(generic ? "C7 nose to tail (generic members) ends within about 60 ticks"
                              : "C7 nose to tail (containers) ends within about 60 ticks",
            open, nose, 600, generic ? std::vector<std::uint64_t>{62, 60} : std::vector<std::uint64_t>{61, 63}, 150);
    }
}

// WLPA-97 (#12344): a mover that turns away in front of its partner is neither held nor predicted to meet it for some ticks.
// The row keeps what the pair has spent; once the budget is gone the failed attempt and the terminal rung stay too. Before, the
// row was dropped and found again without its history (stock Naboo mixed choke: an AT-ST escaped 50 times and never left).
constexpr auto budget = static_cast<std::int64_t>(land_contact_search_budget);
std::vector<LandContact> turned_away(LandContactState state, bool failed, std::int64_t gap, bool partner_moves,
    std::int64_t passes, std::int64_t baseline = 0) {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = seed(field, !partner_moves);
    saved.contact_settings.minimum_prediction_distance = whole(2);
    const auto start = centre(5, 3);
    const auto partner = at(100 + gap, 60);
    saved.squads[0].position = saved.members[0].position = start;
    saved.squads[0].path = {LandPathStatus::found, {start, centre(2, 3)}, whole(60)};
    saved.squads[1].position = saved.members[1].position = partner;
    saved.squads[1].path = {LandPathStatus::found, {partner, centre(13, 3)}, whole(200)};
    auto row = retained(partner_moves ? LandContactKind::moving_moving : LandContactKind::moving_stopped);
    row.state = state; row.retry_failed = failed; row.first_stopped = true; row.terrain_target.x = whole(baseline);
    row.charged_nodes = static_cast<std::uint64_t>(passes) * field.occupancy.cells().size();
    saved.contacts.push_back(row);
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    sim::InlineExecutor serial;
    for (std::uint64_t frame = 1; frame <= 5; ++frame)
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, frame)), "turned-away service");
    const auto checkpoint = movement.checkpoint();
    const auto restored = LandMovement::from_checkpoint(checkpoint);
    expect(restored && restored->checkpoint() == checkpoint, "a waiting row survives restore");
    return {movement.contacts().begin(), movement.contacts().end()};
}

void failed_row_outlives_a_turn() {
    const auto kept = turned_away(LandContactState::unresolvable, true, 13, false, budget);
    expect(kept.size() == 1 && kept[0].retry_failed && !kept[0].first_stopped && !kept[0].second_stopped,
        "a failed attempt stays with a pair that stands together, without holding it");
    expect(turned_away(LandContactState::unresolvable, true, 90, false, budget).size() == 1,
        "a failed attempt also stays when a third body holds the mover far from this one");
    expect(turned_away(LandContactState::unresolvable, true, 13, false, budget, 200).empty(), "real progress ends the waiting row");
    const auto passing = turned_away(LandContactState::no_action, true, 13, true, budget);
    expect(passing.size() == 1 && passing[0].state == LandContactState::no_action,
        "the terminal rung lasts until the pair has parted");
    expect(turned_away(LandContactState::no_action, true, 40, true, budget).empty(), "a passing pair a cell apart loses its row");
    const auto early = turned_away(LandContactState::unresolvable, true, 13, false, 2);
    expect(early.size() == 1 && !early[0].retry_failed && early[0].charged_nodes == kept[0].charged_nodes / land_contact_search_budget * 2,
        "within the budget the pair starts afresh and keeps its account");
    expect(turned_away(LandContactState::unresolvable, true, 13, false, 0).empty(), "a row that never searched ends as before");
}

// WLPA-97 (#12344): a push that fails again after the budget is spent. A pusher with an order ends it in front of the squad; two
// idle squads stay as they stand and search no more (stock Endor and Tatooine mixed choke pushed for ever).
void second_failed_push_ends() {
    for (const bool ordered : {true, false}) {
        auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
        auto saved = seed(field, true);
        const auto stand = at(106, 60);
        saved.squads[0].position = saved.members[0].position = centre(5, 3);
        saved.squads[0].path = {LandPathStatus::found, {centre(5, 3), centre(12, 3)}, whole(140)};
        if (!ordered) { saved.squads[0].order = LandMoveOrder::idle; saved.squads[0].next_node = 2; }
        auto& pushed = saved.squads[1];
        pushed.position = saved.members[1].position = stand;
        pushed.path = {LandPathStatus::found, {centre(2, 3), stand}, whole(66)}; pushed.next_node = 2;
        pushed.order = LandMoveOrder::recovering;
        pushed.temporary_path = {LandPathStatus::found, {stand, centre(8, 3)}, whole(54)}; pushed.temporary_next = 1;
        pushed.temporary_first = 1000; pushed.temporary_second = 1001;
        auto row = retained(LandContactKind::moving_stopped);
        if (ordered) row.kind = LandContactKind::moving_moving;
        row.state = LandContactState::infantry_push; row.primary = 1001; row.route_actor = 1001;
        row.search = LandContactSearch::installed; row.search_succeeded = true; row.installed = true;
        row.retry_failed = true; row.retry_remaining = 1;
        const auto account = land_contact_search_budget * field.occupancy.cells().size();
        row.charged_nodes = account;
        saved.contacts.push_back(row);
        auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
        sim::InlineExecutor serial;
        // The pusher case ends in one visit; the idle pair must stay quiet well past the retry count.
        for (std::uint64_t frame = 1; frame <= (ordered ? 1U : 100U); ++frame)
            expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, frame)), "failed push service");
        expect(movement.squads()[1].order == LandMoveOrder::reached && movement.squads()[1].temporary_first == 0,
            "the pushed squad is idle again");
        if (ordered) {
            expect(movement.squads()[0].order == LandMoveOrder::reached, "the second failed push ends the pusher's move");
        } else {
            expect(movement.contacts().size() == 1 && movement.contacts()[0].state == LandContactState::no_action
                && movement.contacts()[0].charged_nodes == account, "two idle squads that cannot part stop pushing");
        }
    }
}

// An idle walker as a contact body (single object, hard box of half extent 24, radius 29) and an idle squad of nine soldiers
// (container box of half extent about 16), lined up along their facing. Each replaces squad `i` of a seeded state.
void idle_walker(LandMovement::Checkpoint& saved, std::size_t i, sim::math::Vec2 spot, std::int64_t speed) {
    auto& squad = saved.squads[i];
    auto& body = saved.members[i];
    squad.order = LandMoveOrder::idle; squad.path = {}; squad.next_node = 0; squad.facing = body.facing = Fixed{};
    squad.has_formation = false;
    squad.collision_class = units::LandCollisionGroup::large_vehicle;
    squad.position = body.position = spot;
    squad.maximum_speed = body.profile.maximum_speed = whole(speed);
    body.source.locomotor = "WALK_LOCOMOTOR";
    body.profile.collision_class = units::LandCollisionGroup::large_vehicle;
    body.profile.close_enough_angle = Fixed::from_ratio(45, 360).value();
    body.profile.radius = whole(29);
    body.hard_x = body.hard_y = whole(24);
}
void idle_infantry(LandMovement::Checkpoint& saved, std::size_t i, sim::math::Vec2 spot) {
    auto& squad = saved.squads[i];
    squad.order = LandMoveOrder::idle; squad.path = {}; squad.next_node = 0; squad.facing = saved.members[i].facing = Fixed{};
    squad.collision_class = units::LandCollisionGroup::infantry;
    squad.position = saved.members[i].position = spot;
    squad.maximum_speed = whole(40);
    squad.has_mapped = true; squad.mapped_axis = squad.facing; squad.rear_extent = whole(24);
    saved.members[i].profile = {whole(40), whole(80), whole(80), Fixed::from_ratio(1, 2).value(), whole(4), false,
        units::LandCollisionGroup::infantry};
    for (std::int64_t k = 1; k < 9; ++k) {
        auto soldier = saved.members[i];
        soldier.object = static_cast<sim::EntityId>(100 * (i + 1) + static_cast<std::size_t>(k));
        soldier.slot = {whole(-12 * (k / 3)), whole(12 * (k % 3 == 0 ? 0 : k % 3 == 1 ? 1 : -1))};
        soldier.position = {Fixed::from_raw(spot.x.raw() + soldier.slot.x.raw()),
            Fixed::from_raw(spot.y.raw() + soldier.slot.y.raw())};
        saved.members.push_back(soldier);
    }
}

// #12317: an idle squad between two standing walkers. The push away from the one must not lead into the other: the pair sweep
// held the squad there, the same push ran again until its budget was spent, and the soldiers walked about all that time.
struct IdleSquadRun {
    LandMovement::Checkpoint state;
    double longest_walk{};
    int last_motion{};
    bool operator==(const IdleSquadRun&) const = default;
};
IdleSquadRun idle_squad_between_walkers(const sim::PartitionExecutor& executor) {
    auto field = make_field(std::vector<std::string>(21, std::string(25, '.')));
    auto saved = seed(field, true, 3);
    idle_walker(saved, 1, at(200, 200), 20);
    idle_walker(saved, 2, at(265, 200), 20);
    idle_infantry(saved, 0, at(235, 206));
    auto movement = LandMovement::from_checkpoint(saved).value();
    publish(field, movement);
    IdleSquadRun run;
    std::vector<double> walked(saved.members.size());
    for (int tick = 0; tick < 900; ++tick) {
        std::vector<sim::math::Vec2> before;
        for (const auto& member : movement.members()) before.push_back(member.position);
        expect(static_cast<bool>(movement.step(field.occupancy, executor, dt)), "idle squad between walkers steps");
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, executor, static_cast<std::uint64_t>(tick))),
            "idle squad between walkers contacts");
        for (std::size_t i = 0; i < before.size(); ++i) {
            const auto step = real(distance(before[i], movement.members()[i].position));
            walked[i] += step;
            if (step > 0) run.last_motion = tick;
        }
    }
    run.longest_walk = *std::max_element(walked.begin(), walked.end());
    run.state = movement.checkpoint();
    return run;
}
void idle_squad_leaves_two_walkers() {
    sim::InlineExecutor serial;
    const auto run = idle_squad_between_walkers(serial);
    const auto& squads = run.state.squads;
    std::cout << "idle squad between two walkers: longest soldier walk " << run.longest_walk << ", last motion at tick " << run.last_motion
              << ", squad moved " << real(distance(squads[0].position, at(235, 206))) << '\n';
    expect(squads[0].order == LandMoveOrder::reached && squads[0].temporary_first == 0 && run.state.contacts.empty()
        && distance(squads[0].position, at(200, 200)) > whole(45) && distance(squads[0].position, at(265, 200)) > whole(45),
        "the idle squad leaves both walkers and has nothing left to resolve");
    // 405 units and no way out before #12317; 143 when only the soldiers of the standing container walk on their old heading.
    expect(run.longest_walk < 100 && run.last_motion < 200, "the soldiers of the idle squad settle without walking about");
    expect(squads[1].position == at(200, 200) && squads[2].position == at(265, 200), "the standing walkers keep their places");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        test_support::ReverseOrderExecutor reverse(workers);
        expect(idle_squad_between_walkers(threads) == run && idle_squad_between_walkers(reverse) == run,
            "the idle squad equals at 1/2/4/8 workers and with reverse partitions");
    }
}

// WLPA-25: the open spot of a push is clear of every other body, whatever its class and whether it walks. An idle body S
// (1000) overlaps an idle walker W (1001) and is pushed off it. With nothing else there it backs straight away from W, to
// (248, 200) for a squad and (260.4, 200) for a vehicle; each case puts a third body near that point.
LandContact push_row(sim::EntityId second, LandContactKind kind, LandContactState state) {
    auto row = retained(kind);
    row.second = second; row.state = state;
    return row;
}
sim::math::Vec2 pushed_spot(Field& field, const LandMovement::Checkpoint& saved, const std::vector<Fixed>& team_gaps = {}) {
    auto movement = LandMovement::from_checkpoint(saved).value();
    publish(field, movement);
    sim::InlineExecutor serial;
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 1, {}, team_gaps)), "open spot push service");
    const auto& squad = movement.squads()[0];
    expect(squad.temporary_first == 1000 && squad.temporary_path.nodes.size() > 1, "the overlapping idle body is pushed");
    return squad.temporary_path.nodes.empty() ? squad.position : squad.temporary_path.nodes.back();
}
void push_spot_is_clear_of_every_body() {
    const auto open = std::vector<std::string>(21, std::string(25, '.'));
    { // An idle squad on the point: a soft body covers it as a hard one does.
        auto field = make_field(open);
        auto saved = seed(field, true, 3);
        idle_infantry(saved, 0, at(230, 200));
        idle_walker(saved, 1, at(200, 200), 20);
        idle_infantry(saved, 2, at(270, 200));
        saved.contacts = {push_row(1001, LandContactKind::stopped_stopped, LandContactState::initial)};
        const auto spot = pushed_spot(field, saved);
        std::cout << "push beside an idle squad: spot " << real(spot.x) << ' ' << real(spot.y) << '\n';
        expect(distance(spot, at(270, 200)) > whole(39) && distance(spot, at(200, 200)) > whole(46),
            "WLPA-25: the spot is on neither the idle squad nor the walker");
        // The rings go by the hard radius of the squad's box, 23: the ring of 37.8 has 11 places. The soft radius of one soldier
        // is 4, which gives other rings and many more places, and (240.7, 227.8).
        expect(distance(spot, {Fixed::from_ratio(24570, 100).value(), Fixed::from_ratio(23438, 100).value()}) < Fixed::from_ratio(1, 4).value(),
            "LP-21: a pushed squad searches with the hard radius of its container");
    }
    { // The test is a distance, not a square: an idle squad diagonally beside the point is 45 from it, 32 along each axis. The
        // two bodies need 39, so the point stays open.
        auto field = make_field(open);
        auto saved = seed(field, true, 3);
        idle_infantry(saved, 0, at(230, 200));
        idle_walker(saved, 1, at(200, 200), 20);
        idle_infantry(saved, 2, at(280, 232));
        saved.contacts = {push_row(1001, LandContactKind::stopped_stopped, LandContactState::initial)};
        const auto spot = pushed_spot(field, saved);
        std::cout << "push diagonally beside an idle squad: spot " << real(spot.x) << ' ' << real(spot.y) << '\n';
        expect(distance(spot, at(248, 200)) < whole(1), "WLPA-25: a body diagonally beside the point does not cover it");
    }
    { // A team's padding comes from its container type: a quarter of its gap, 5 units here. The idle squad stands 41 from the
        // point, clear of it without the padding (39) and covering it with it (44).
        auto field = make_field(open);
        auto saved = seed(field, true, 3);
        idle_infantry(saved, 0, at(230, 200));
        idle_walker(saved, 1, at(200, 200), 20);
        idle_infantry(saved, 2, at(289, 200));
        saved.contacts = {push_row(1001, LandContactKind::stopped_stopped, LandContactState::initial)};
        const auto bare = pushed_spot(field, saved);
        const auto padded = pushed_spot(field, saved, {whole(20), Fixed{}, whole(20)});
        std::cout << "push with and without the team's padding: " << real(bare.x) << ' ' << real(bare.y) << " and "
                  << real(padded.x) << ' ' << real(padded.y) << '\n';
        expect(distance(bare, at(289, 200)) < whole(43) && distance(padded, at(289, 200)) > whole(43),
            "WLPA-25: the team container's formation spacing pads the spot");
    }
    { // A vehicle is pushed under the same test.
        auto field = make_field(open);
        auto saved = seed(field, true, 3);
        idle_walker(saved, 0, at(230, 200), 40);
        idle_walker(saved, 1, at(200, 200), 20);
        idle_walker(saved, 2, at(295, 200), 20);
        saved.contacts = {push_row(1001, LandContactKind::stopped_stopped, LandContactState::initial)};
        const auto spot = pushed_spot(field, saved);
        std::cout << "push beside an idle vehicle: spot " << real(spot.x) << ' ' << real(spot.y) << '\n';
        expect(distance(spot, at(295, 200)) > whole(57) && distance(spot, at(200, 200)) > whole(57),
            "WLPA-25: a pushed vehicle takes no spot on a standing vehicle either");
    }
    { // A trooper that walks north past the squad and already meets it: its predicted path covers the point.
        auto field = make_field(open);
        auto saved = seed(field, true, 3);
        idle_infantry(saved, 0, at(230, 200));
        idle_walker(saved, 1, at(200, 200), 20);
        auto& walk = saved.squads[2];
        auto& body = saved.members[2];
        walk.has_formation = false;
        walk.collision_class = body.profile.collision_class = units::LandCollisionGroup::infantry;
        walk.position = body.position = at(255, 120);
        walk.facing = body.facing = Fixed::from_ratio(1, 4).value();
        walk.path = {LandPathStatus::found, {at(255, 120), at(255, 320)}, whole(200)};
        walk.next_node = 1; walk.order = LandMoveOrder::following;
        under_way(saved, 2);
        saved.contacts = {push_row(1001, LandContactKind::stopped_stopped, LandContactState::initial),
            push_row(1002, LandContactKind::moving_stopped, LandContactState::repulsion)};
        const auto spot = pushed_spot(field, saved);
        std::cout << "push beside a walking trooper: spot " << real(spot.x) << ' ' << real(spot.y) << '\n';
        const auto along = std::clamp(spot.y, whole(120), whole(240));
        expect(distance(spot, {whole(255), along}) > whole(30) && distance(spot, at(200, 200)) > whole(46),
            "WLPA-25: the spot is off the predicted path of the walking trooper");
    }
}

// The settle rule of a push (WLPA-58) leaves a squad that runs from a crusher (LC-110) alone: its soldiers, facing away from
// their slots while the container is held, walk off on their old heading as before, where pushed soldiers turn in place.
double held_route_walk(LandContactState state) {
    auto field = make_field(std::vector<std::string>(21, std::string(25, '.')));
    auto saved = seed(field, true, 2);
    idle_infantry(saved, 0, at(300, 200));
    idle_walker(saved, 1, at(100, 100), 20);
    for (auto& member : saved.members) if (member.squad == 0) member.position.x = Fixed::from_raw(member.position.x.raw() + whole(20).raw());
    auto& squad = saved.squads[0];
    squad.maximum_speed = Fixed{}; // held: the container stands on its route
    squad.order = LandMoveOrder::recovering;
    squad.temporary_path = {LandPathStatus::found, {at(300, 200), at(400, 200)}, whole(100)};
    squad.temporary_next = 1; squad.temporary_first = 1000; squad.temporary_second = 1001;
    auto row = push_row(1001, LandContactKind::moving_stopped, state);
    row.installed = true; row.route_actor = 1000; row.search_succeeded = true; row.search = LandContactSearch::installed;
    saved.contacts = {row};
    auto movement = LandMovement::from_checkpoint(saved).value();
    publish(field, movement);
    sim::InlineExecutor serial;
    for (int tick = 0; tick < 5; ++tick)
        expect(static_cast<bool>(movement.step(field.occupancy, serial, dt)), "held route step");
    double walked = 0;
    for (std::size_t i = 0; i < saved.members.size(); ++i)
        if (saved.members[i].squad == 0) walked += real(distance(saved.members[i].position, movement.members()[i].position));
    return walked;
}
void settle_is_for_pushed_squads_only() {
    const auto pushed = held_route_walk(LandContactState::infantry_push);
    const auto fleeing = held_route_walk(LandContactState::fleeing);
    std::cout << "held route, soldiers facing away: pushed walk " << pushed << ", fleeing walk " << fleeing << '\n';
    expect(pushed == 0, "WLPA-58: the soldiers of a pushed squad turn in place");
    expect(fleeing > 0, "a fleeing squad is not under the push settle rule");
}

// WLPA-97: a detour round closed ground on which another body stands. The squad stands before closed ground at (7, 3) and its
// detour leads through the partner in front of it.
LandMovement::Checkpoint before_closed_ground(const Field& field, std::int64_t passes) {
    auto saved = seed(field, true);
    const auto start = centre(5, 3);
    saved.squads[0].position = saved.members[0].position = start;
    saved.squads[0].path = {LandPathStatus::found, {start, centre(12, 3)}, whole(140)};
    saved.squads[1].position = saved.members[1].position = at(113, 60);
    LandContact row; row.first = 1000; row.kind = LandContactKind::terrain; row.terrain_target = centre(8, 3);
    row.charged_nodes = static_cast<std::uint64_t>(passes) * field.occupancy.cells().size();
    saved.contacts.push_back(row);
    return saved;
}

// The stall is no failure of the ground search while the budget lasts (stock Endor and Naboo mixed group orders: tanks gave up
// about 300 from their slot on a detour that other vehicles held, and the squads behind them stopped there too).
LandContact held_detour(const sim::PartitionExecutor& executor, std::int64_t passes) {
    auto field = make_field({"...............", "...............", "...............", ".......#.......",
        "...............", "...............", "...............", "...............", "..............."});
    auto saved = before_closed_ground(field, passes);
    auto& row = saved.contacts[0];
    row.state = LandContactState::resolving; row.route_actor = 1000;
    row.search = LandContactSearch::installed; row.search_succeeded = true; row.installed = true;
    auto& squad = saved.squads[0];
    squad.temporary_path = {LandPathStatus::found, {squad.position, centre(9, 3)}, whole(80)}; squad.temporary_next = 1;
    squad.temporary_first = 1000; squad.temporary_second = 0;
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    for (std::uint64_t tick = 1; tick <= 90; ++tick) {
        expect(static_cast<bool>(movement.step(field.occupancy, executor, dt)), "held detour motion");
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, executor, tick)), "held detour service");
        for (const auto& c : movement.contacts()) if (c.kind == LandContactKind::terrain && !c.installed) return c;
    }
    return {};
}

void detour_held_by_a_body() {
    sim::InlineExecutor serial;
    const auto early = held_detour(serial, 2), late = held_detour(serial, budget);
    expect(early.first == 1000 && early.state == LandContactState::unresolvable && !early.retry_failed,
        "a detour that a body holds is released without a failed attempt");
    expect(late.first == 1000 && late.state == LandContactState::unresolvable && late.retry_failed,
        "after the budget is spent a held detour counts as a failed attempt");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        test_support::ReverseOrderExecutor reverse(workers);
        expect(held_detour(threads, 2) == early && held_detour(reverse, 2) == early,
            "a held detour equals at 1/2/4/8 workers and with reverse partitions");
    }

    // The ground row's second try while the squad walks the route of the pair row: the move goes on.
    auto field = make_field({"...............", "...............", "...............", ".......#.......",
        "...............", "...............", "...............", "...............", "..............."});
    auto saved = before_closed_ground(field, 2);
    saved.contacts[0].state = LandContactState::unresolvable; saved.contacts[0].retry_failed = true;
    saved.contacts[0].retry_remaining = 1;
    auto pair = retained(LandContactKind::moving_stopped);
    pair.state = LandContactState::path_around; pair.primary = 1001; pair.route_actor = 1000;
    pair.search = LandContactSearch::installed; pair.search_succeeded = true; pair.installed = true;
    saved.contacts.push_back(pair);
    auto& squad = saved.squads[0];
    squad.temporary_path = {LandPathStatus::found, {squad.position, centre(5, 5), centre(9, 5)}, whole(120)};
    squad.temporary_next = 1; squad.temporary_first = 1000; squad.temporary_second = 1001;
    saved.members[0].collision_lock = 1001;
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 1)), "refused ground search service");
    expect(movement.contacts().size() == 2 && movement.contacts()[0].search == LandContactSearch::install_rejected
        && movement.contacts()[0].charged_nodes == saved.contacts[0].charged_nodes, "the ground search is refused before it is charged");
    expect(movement.squads()[0].order == LandMoveOrder::following && movement.squads()[0].temporary_second == 1001,
        "a ground search refused by another contact's route does not end the move");
}

// WLPA-97: a detour has passed a waypoint around one idle body and now stands before another.
// Exercise the first detour separately from a route installed after a failure.
enum class DetourAttempt { retry, first, infantry };
LandMoveOrder detour_before_a_third_body(const sim::PartitionExecutor& executor, std::int64_t passes,
    DetourAttempt attempt = DetourAttempt::retry) {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = seed(field, true, 3);
    auto& mover = saved.squads[0];
    mover.position = saved.members[0].position = centre(5, 3);
    mover.path = {LandPathStatus::found, {centre(5, 3), centre(12, 3)}, whole(140)};
    mover.temporary_path = {LandPathStatus::found, {centre(4, 3), centre(5, 3), centre(9, 3)}, whole(100)};
    mover.temporary_next = 2; mover.temporary_first = 1000; mover.temporary_second = 1001;
    saved.members[0].collision_lock = 1001;
    saved.squads[1].position = saved.members[1].position = centre(7, 6);
    saved.squads[2].position = saved.members[2].position = at(113, 60);
    saved.squads[2].order = LandMoveOrder::idle;
    auto row = retained(LandContactKind::moving_stopped);
    row.state = LandContactState::path_around; row.primary = 1001; row.route_actor = 1000;
    row.search = LandContactSearch::installed; row.search_succeeded = true; row.installed = true;
    if (attempt == DetourAttempt::infantry) mover.collision_class = units::LandCollisionGroup::infantry;
    else { row.retry_failed = attempt == DetourAttempt::retry; row.terrain_target = {whole(140), no_gap}; }
    row.charged_nodes = static_cast<std::uint64_t>(passes) * field.occupancy.cells().size();
    saved.contacts.push_back(row);
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    for (std::uint64_t tick = 1; tick <= 90; ++tick) {
        expect(static_cast<bool>(movement.step(field.occupancy, executor, dt)), "third body motion");
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, executor, tick)), "third body service");
        if (movement.squads()[0].temporary_second == 1001) continue;
        const auto rows = movement.contacts();
        const auto kept = std::find_if(rows.begin(), rows.end(), [](const auto& c) { return c.first == 1000 && c.second == 1001; });
        if (passes < budget) expect(kept != rows.end() && kept->charged_nodes >= row.charged_nodes && !kept->first_stopped && !kept->second_stopped,
            "the pair keeps what it has spent, without a hold");
        else expect(attempt == DetourAttempt::retry || kept == rows.end() || kept->retry_failed,
            "past the budget a released detour is a failed attempt");
        if (attempt == DetourAttempt::first && passes < budget)
            expect(kept != rows.end() && !kept->retry_failed && kept->state == LandContactState::initial,
                "a third body holding the first detour does not force a retry against the old obstacle");
        return movement.squads()[0].order;
    }
    expect(false, "a detour that a third body holds is released");
    return LandMoveOrder::idle;
}

// Within the budget the next blocker gets its own attempt. After that the move ends: two idle vehicles used to hand the mover to
// each other, each time with a new budget (stock Naboo mixed order: a tank drove between them until the run ended).
void idle_bodies_do_not_renew_the_budget() {
    sim::InlineExecutor serial;
    expect(detour_before_a_third_body(serial, 2, DetourAttempt::first) == LandMoveOrder::following,
        "the first detour hands off to the body blocking the step");
    static_cast<void>(detour_before_a_third_body(serial, budget, DetourAttempt::first));
    expect(detour_before_a_third_body(serial, 2) == LandMoveOrder::following, "within the budget the mover goes on to the next blocker");
    expect(detour_before_a_third_body(serial, budget) == LandMoveOrder::reached, "after the budget is spent the mover's order ends");
    expect(detour_before_a_third_body(serial, 2, DetourAttempt::infantry) == LandMoveOrder::following, "infantry goes on to the next blocker too");
    static_cast<void>(detour_before_a_third_body(serial, budget, DetourAttempt::infantry)); // the failed attempt is checked inside
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        test_support::ReverseOrderExecutor reverse(workers);
        expect(detour_before_a_third_body(threads, 2, DetourAttempt::first) == LandMoveOrder::following
            && detour_before_a_third_body(reverse, 2, DetourAttempt::first) == LandMoveOrder::following,
            "the first detour hands off at 1/2/4/8 workers and with reverse partitions");
        expect(detour_before_a_third_body(threads, budget) == LandMoveOrder::reached
            && detour_before_a_third_body(reverse, budget) == LandMoveOrder::reached,
            "the ended order equals at 1/2/4/8 workers and with reverse partitions");
    }
}

// WLPA-96 (#12624): a tank drives up behind an idle walker it has to push. It is faster than the walker, so in one step it closes
// more of the gap than the walker opens. The walker must still leave, and its order is open as long as its push route is.
struct PushedAway {
    LandMovement::Checkpoint end;
    Fixed left{}, closest{whole(1000)};
    bool installed{}, held_open{true};
    friend bool operator==(const PushedAway&, const PushedAway&) = default;
};
PushedAway pushed_away(const sim::PartitionExecutor& executor, bool serviced) {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = seed(field, true);
    saved.squads[0].position = saved.members[0].position = centre(5, 3);
    saved.squads[0].path = {LandPathStatus::found, {centre(5, 3), centre(12, 3)}, whole(140)};
    saved.squads[0].maximum_speed = saved.members[0].profile.maximum_speed = whole(40);
    auto& pushed = saved.squads[1];
    // The summed radii are 12. One step of the tank is 1.33 and one of the walker 0.33, so the sweep sees them meet.
    const sim::math::Vec2 stand{Fixed::from_ratio(225, 2).value(), whole(60)};
    pushed.position = saved.members[1].position = stand;
    pushed.facing = saved.members[1].facing = Fixed{};
    pushed.path = {LandPathStatus::found, {centre(2, 3), stand}, whole(72)}; pushed.next_node = 2;
    pushed.order = LandMoveOrder::recovering;
    pushed.temporary_path = {LandPathStatus::found, {stand, centre(8, 3)}, whole(48)}; pushed.temporary_next = 1;
    pushed.temporary_first = 1000; pushed.temporary_second = 1001;
    pushed.maximum_speed = saved.members[1].profile.maximum_speed = whole(10);
    auto row = retained(LandContactKind::moving_moving);
    row.state = LandContactState::infantry_push; row.primary = 1001; row.route_actor = 1001;
    row.search = LandContactSearch::installed; row.search_succeeded = true; row.installed = true;
    saved.contacts.push_back(row);
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    PushedAway result;
    for (std::uint64_t tick = 1; tick <= 20; ++tick) {
        expect(static_cast<bool>(movement.step(field.occupancy, executor, dt)), "pushed body motion");
        if (serviced) expect(static_cast<bool>(movement.service_contacts(field.occupancy, executor, tick)), "pushed body service");
        const auto& body = movement.squads()[1];
        const bool open = body.temporary_first != 0 && body.temporary_next < body.temporary_path.nodes.size();
        result.held_open = result.held_open && open && body.order == LandMoveOrder::recovering;
        result.closest = std::min(result.closest, distance(movement.squads()[0].position, body.position));
    }
    result.left = distance(movement.squads()[1].position, stand);
    result.end = movement.checkpoint();
    return result;
}

// The same from the start, with every contact made by the service: a one-wide corridor, an idle vehicle in it and a faster one
// that has to go through and cannot drive round it (WLPA-57). With a pocket beside the corridor the idle one is pushed into it.
// Without a pocket the faster one stops and tries again standing. From far away it accepts the idle one's own place and
// drives closer. From close behind it pushes the idle one a step along the corridor, follows and pushes again.
PushedAway pushed_in_a_corridor(const sim::PartitionExecutor& executor, std::int64_t idle_speed, bool pocket, bool close = false) {
    const std::string wall(20, '#');
    auto beside = wall;
    if (pocket) beside[6] = '.';
    const auto corridor = pocket ? std::string(20, '.') : std::string(10, '.') + std::string(10, '#');
    auto field = make_field({wall, wall, beside, corridor, wall, wall, wall});
    auto saved = seed(field, true);
    saved.squads[0].path = {LandPathStatus::found, {centre(2, 3), centre(pocket ? 12 : 9, 3)}, whole(pocket ? 200 : 140)};
    saved.squads[0].maximum_speed = saved.members[0].profile.maximum_speed = whole(40);
    auto& idle = saved.squads[1];
    idle.position = saved.members[1].position = centre(5, 3); idle.facing = saved.members[1].facing = Fixed{};
    idle.path = {}; idle.next_node = 0;
    idle.maximum_speed = saved.members[1].profile.maximum_speed = whole(idle_speed);
    // Without the pocket the summed radii are 22.6, more than a cell, so the two never stand in one cell.
    if (!pocket) for (auto& member : saved.members) member.hard_x = member.hard_y = whole(8);
    if (close) {
        saved.squads[0].position = saved.members[0].position = at(77, 60);
        saved.squads[0].path = {LandPathStatus::found, {at(77, 60), centre(9, 3)}, whole(103)};
    }
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    PushedAway result;
    // From far away there may be only a few steps of acceleration between retry waits. Observe two pushes while
    // there is still ample open ground ahead, well before the closed end can bring the order to a stop.
    const std::uint64_t limit = pocket ? 1500 : 30000;
    unsigned pushes = 0;
    for (std::uint64_t tick = 1; tick <= limit; ++tick) {
        expect(static_cast<bool>(movement.step(field.occupancy, executor, dt)), "corridor push motion");
        const auto& body = movement.squads()[1];
        const bool pushing = body.temporary_first != 0;
        if (pushing && body.temporary_next < body.temporary_path.nodes.size())
            result.held_open = result.held_open && body.order == LandMoveOrder::recovering;
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, executor, tick)), "corridor push service");
        result.installed |= movement.squads()[1].temporary_first != 0;
        result.closest = std::min(result.closest, distance(movement.squads()[0].position, movement.squads()[1].position));
        if (!pocket) {
            if (!pushing && movement.squads()[1].temporary_first != 0) ++pushes;
            const auto order = movement.squads()[0].order;
            if (order != LandMoveOrder::following && order != LandMoveOrder::recovering) break;
            if (pushes >= 2 && movement.squads()[1].position.x > whole(101)) break;
        }
    }
    if (!pocket) {
        const auto& mover = movement.squads()[0];
        expect(pushes >= 2 && movement.squads()[1].position.x > whole(101) && mover.position.x > saved.squads[0].position.x,
            "WLPA-57: the mover pushes the idle unit along the closed corridor, follows and pushes again");
        expect(mover.order == LandMoveOrder::following || mover.order == LandMoveOrder::recovering,
            "the order stays active while there is room to push");
        const auto radius = distance({}, at(8, 8));
        expect(result.closest >= Fixed::from_raw(2 * radius.raw()), "the two vehicles stay at least their summed radii apart");
    }
    result.left = distance(movement.squads()[1].position, centre(5, 3));
    result.end = movement.checkpoint();
    return result;
}

void pushed_body_leaves_a_faster_pusher() {
    sim::InlineExecutor serial;
    for (const std::int64_t idle_speed : {10, 20}) {
        const auto aside = pushed_in_a_corridor(serial, idle_speed, true);
        expect(aside.installed && aside.held_open, "a unit pushed out of a corridor has not arrived while its push route is open");
        expect(aside.end.squads[1].position.y < whole(50) && aside.left > whole(14), "the idle unit is pushed into the pocket");
        expect(aside.end.squads[0].order == LandMoveOrder::reached && aside.end.squads[0].position.x > whole(230),
            "the pusher drives past it to its goal");
        expect(aside.closest >= Fixed::from_ratio(119, 10).value(), "the pusher does not drive into the unit it pushes");
        const auto closed = pushed_in_a_corridor(serial, idle_speed, false);
        const auto behind = pushed_in_a_corridor(serial, idle_speed, false, true);
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            platform::ThreadWorkerAdapter threads(workers);
            expect(pushed_in_a_corridor(threads, idle_speed, true) == aside && pushed_in_a_corridor(threads, idle_speed, false) == closed
                    && pushed_in_a_corridor(threads, idle_speed, false, true) == behind,
                "a corridor push equals at 1/2/4/8 workers");
        }
    }
    for (const bool serviced : {false, true}) {
        const auto result = pushed_away(serial, serviced);
        expect(result.held_open, "a pushed body has not arrived while its push route is open");
        expect(result.left > whole(1), "the pushed body leaves the faster body behind it");
        expect(result.closest >= Fixed::from_ratio(119, 10).value(), "the pusher still waits behind the body it pushes");
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            platform::ThreadWorkerAdapter threads(workers);
            test_support::ReverseOrderExecutor reverse(workers);
            expect(pushed_away(threads, serviced) == result && pushed_away(reverse, serviced) == result,
                "a push equals at 1/2/4/8 workers and with reverse partitions");
        }
    }
}

// WLPA-70: a detour past an idle vehicle in a corridor while the mover also has a contact with a second idle vehicle on other
// ground. The wide search finds nothing, the tight one passes the first vehicle three cells to the side.
LandMovement::Checkpoint past_two_idle_vehicles(const sim::PartitionExecutor& executor) {
    std::vector<std::string> picture(14, std::string(20, '#'));
    for (const std::size_t row : {0U, 1U, 2U, 3U, 7U, 8U, 9U, 10U, 11U, 12U}) picture[row] = std::string(20, '.');
    auto field = make_field(picture);
    auto saved = seed(field, true, 3);
    const sim::math::Vec2 places[] = {centre(4, 8), centre(9, 8), centre(9, 2)};
    for (std::size_t i = 0; i < 3; ++i) {
        auto& squad = saved.squads[i]; auto& member = saved.members[i];
        squad.position = member.position = places[i];
        squad.facing = member.facing = Fixed{};
        // The boxes sum to 53.7, so the cells up to two rows beside an idle vehicle are closed.
        member.hard_x = member.hard_y = whole(19);
        member.profile.radius = whole(i ? 1 : 12);
        if (!i) { squad.path = {LandPathStatus::found, {centre(4, 8), centre(16, 8)}, whole(240)}; continue; }
        squad.order = LandMoveOrder::idle; squad.path = {}; squad.next_node = 0;
        auto row = retained(LandContactKind::moving_stopped);
        row.second = squad.object;
        if (i == 2) row.charged_nodes = field.occupancy.cells().size(); // it has searched, so the row stays
        saved.contacts.push_back(row);
    }
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, executor, 1)), "service past two idle vehicles");
    return movement.checkpoint();
}

// The closed cells of the second vehicle lie before those of the first in the grid. Kept in the order of the vehicles, the
// search missed the first vehicle's cells and planned the detour 40 from it.
void two_idle_vehicles_both_close_ground() {
    sim::InlineExecutor serial;
    const auto after = past_two_idle_vehicles(serial);
    const auto& row = after.contacts.front();
    expect(after.contacts.size() == 2 && row.second == 1001 && row.installed && row.search_passes == 2,
        "the tight search finds a detour past the idle vehicle");
    const auto& nodes = after.squads[0].temporary_path.nodes;
    expect(nodes.size() > 2 && nodes.back() == centre(16, 8), "the detour leads to the end of the order");
    auto nearest = whole(1000);
    for (std::size_t i = 1; i < nodes.size(); ++i) for (std::int64_t step = 0; step <= 40; ++step) {
        const auto part = [&](Fixed from, Fixed to) { return Fixed::from_raw(from.raw() + (to.raw() - from.raw()) * step / 40); };
        nearest = std::min(nearest, distance({part(nodes[i - 1].x, nodes[i].x), part(nodes[i - 1].y, nodes[i].y)}, centre(9, 8)));
    }
    expect(nearest >= whole(50), "the detour keeps clear of the first idle vehicle");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        test_support::ReverseOrderExecutor reverse(workers);
        expect(past_two_idle_vehicles(threads) == after && past_two_idle_vehicles(reverse) == after,
            "the detour equals at 1/2/4/8 workers and with reverse partitions");
    }
}

// WLPA-90 (#12344): a lone vehicle at full speed beside its standing anchor, which lies inside its turning circle. It must come
// to rest on the anchor instead of circling it for ever (stock Naboo mixed choke: a finished speeder circled for 5000 ticks).
LandMovement::Checkpoint beside_its_anchor(const sim::PartitionExecutor& executor) {
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = seed(field, false, 1);
    auto& squad = saved.squads[0]; auto& member = saved.members[0];
    const auto anchor = centre(5, 3);
    squad.has_formation = false; squad.position = anchor; squad.order = LandMoveOrder::reached;
    squad.path = {LandPathStatus::found, {centre(2, 3), anchor}, whole(60)}; squad.next_node = 2;
    // Top speed 20 and one turn a second: a circle of radius 20 / (2 pi) around the anchor.
    member.position = {Fixed::from_raw(anchor.x.raw() + Fixed::from_ratio(3183, 1000).value().raw()), anchor.y};
    member.facing = Fixed::from_ratio(1, 4).value(); member.speed = whole(20); member.state = LandWalkState::moving;
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    for (std::uint64_t tick = 0; tick < 300; ++tick)
        expect(static_cast<bool>(movement.step(field.occupancy, executor, dt)), "lone vehicle beside its anchor");
    return movement.checkpoint();
}

void lone_vehicle_reaches_its_anchor() {
    sim::InlineExecutor serial;
    const auto reference = beside_its_anchor(serial);
    expect(reference.members[0].position == centre(5, 3) && reference.members[0].speed == Fixed{},
        "a finished lone vehicle comes to rest on its anchor");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        test_support::ReverseOrderExecutor reverse(workers);
        expect(beside_its_anchor(threads) == reference && beside_its_anchor(reverse) == reference,
            "the lone vehicle equals at 1/2/4/8 workers and with reverse partitions");
    }
}

// WLPA-97 / LR3-11: a same-direction moving pair that the swept guard holds still counts down to the deadlock escape like
// any other moving pair (stock Naboo/Endor mixed group orders froze M1s and AT-STs at the start for ever). Observed progress
// still never counts (deadlock()).
void held_same_direction_pair_escapes() {
    sim::InlineExecutor serial;
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    const auto run = [&]() {
        auto saved = seed(field);
        saved.contact_settings.minimum_prediction_distance = whole(250);
        saved.contact_settings.complexity_quota = 0;
        saved.squads[1].facing = Fixed{}; saved.members[1].facing = Fixed{};
        auto row = retained(); row.state = LandContactState::same_direction_speed;
        saved.contacts.push_back(row);
        auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
        bool deadlocked = false;
        std::uint8_t lowest = 30;
        for (std::uint64_t frame = 1; frame <= 40 && !movement.contacts().empty(); ++frame) {
            expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, frame)), "held same-direction service");
            if (movement.contacts().empty()) break;
            const auto& c = movement.contacts()[0];
            lowest = std::min(lowest, c.deadlock_remaining);
            deadlocked |= c.state == LandContactState::deadlocked || c.state == LandContactState::recovery || c.installed;
        }
        return std::pair{deadlocked, lowest};
    };
    const auto held = run();
    expect(held.first && held.second == 0, "a held still same-direction pair counts down and escapes");
}

// A contact route released before its end (its row resolved while the squad was still on it: the partner is gone, or the
// pair no longer meets) hands the squad back to its base route at the base segment it now stands nearest to, ahead of the
// waypoint it held when the route began. It used to walk back to that waypoint, into the same blocker, and take the same
// route again (stock Naboo vehicle order: an AT-ST circled an idle M1 43 times). A step the ground refuses keeps the old
// waypoint.
std::size_t next_after_early_release(const std::vector<std::string>& picture, sim::math::Vec2 at) {
    sim::InlineExecutor serial;
    auto field = make_field(picture);
    auto saved = seed(field, false, 1);
    auto& squad = saved.squads[0];
    squad.path = {LandPathStatus::found, {centre(2, 3), centre(4, 3), centre(6, 3), centre(8, 3), centre(10, 3), centre(12, 3)},
        whole(200)};
    squad.next_node = 1;
    squad.position = at; saved.members[0].position = at;
    squad.temporary_first = 1000; squad.temporary_second = 1001;
    squad.temporary_path = {LandPathStatus::found, {centre(4, 5), at, centre(12, 5)}, whole(200)};
    squad.temporary_next = 2;
    auto row = retained(LandContactKind::moving_moving); // its partner 1001 is gone: the row resolves
    row.installed = true; row.search_succeeded = true; row.search = LandContactSearch::installed;
    row.route_actor = squad.object; row.state = LandContactState::path_around;
    saved.contacts.push_back(row);
    auto movement = LandMovement::from_checkpoint(saved);
    expect(movement.has_value(), "the early-release route has a valid owner");
    if (!movement) return 0;
    publish(field, *movement);
    expect(static_cast<bool>(movement->service_contacts(field.occupancy, serial, 1)), "early release service");
    expect(movement->squads()[0].temporary_first == 0, "the early-released route is gone");
    return movement->squads()[0].next_node;
}

void early_release_resumes_ahead() {
    const std::vector<std::string> open(9, std::string(15, '.'));
    expect(next_after_early_release(open, centre(8, 5)) == 3,
        "a route released early resumes the base route at the nearest segment ahead, not at the old waypoint");
    auto walled = open;
    walled[4] = "...#####.......";
    expect(next_after_early_release(walled, centre(6, 5)) == 1,
        "a refused step to the nearest base segment keeps the old waypoint");
}

// WLPA-105: a new order path keeps what the debug build keeps. A squad its contact route holds keeps the route under a new
// order to the same end. Any other squad keeps its rows; a moving pair whose route goes round it starts again two ticks
// later, and a later change moves that on. A Stop still drops the routes at once.
void replacement_keeps_contacts() {
    sim::InlineExecutor serial;
    auto field = make_field(std::vector<std::string>(9, std::string(15, '.')));
    auto saved = seed(field);
    saved.contact_settings.minimum_prediction_distance = whole(200);
    saved.contacts.push_back(retained());
    {
        auto fresh = LandMovement::from_checkpoint(saved).value();
        expect(fresh.drop_order(1, true) && fresh.contacts().size() == 1
            && fresh.contacts()[0].state == LandContactState::initial,
            "WLPA-105 a squad no route holds keeps an unserviced row when its order is replaced");
        expect(fresh.drop_order(1) && fresh.contacts()[0].state == LandContactState::resolved,
            "WLPA-45 a Stop still resolves the squad's rows at once");
    }
    auto movement = LandMovement::from_checkpoint(saved).value(); publish(field, movement);
    expect(static_cast<bool>(movement.service_contacts(field.occupancy, serial, 1)), "replacement fixture service");
    const auto routed = movement.checkpoint();
    expect(routed.contacts.size() == 1 && routed.contacts[0].installed
        && routed.contacts[0].state == LandContactState::path_around && routed.contacts[0].route_actor == 1000
        && routed.squads[0].temporary_first == 1000 && routed.members[0].collision_lock == 1001,
        "WLPA-105 fixture: squad 1000 walks a contact route round squad 1001");
    {
        auto held = LandMovement::from_checkpoint(routed).value();
        const LandPath same{LandPathStatus::found, {routed.squads[0].position, routed.squads[0].path.nodes.back()}, whole(100)};
        expect(held.held_by_contact(0) && !held.held_by_contact(1) && held.place_under_route(0, same),
            "WLPA-105 a held squad takes its new order path under its route");
        const auto after = held.checkpoint();
        expect(after.contacts == routed.contacts && after.squads[0].temporary_path == routed.squads[0].temporary_path
            && after.squads[0].temporary_first == 1000 && after.members[0].collision_lock == 1001
            && after.squads[0].path == same && after.squads[0].next_node == 1 && after.squads[1] == routed.squads[1],
            "WLPA-105 the route, its row and its lock stay; the new path is the order path below the route");
        expect(!held.place_under_route(1, same), "a squad no route holds has no route to place a path under");
        expect(held.drop_order(0, true) && !held.squads()[0].temporary_first && !held.members()[0].collision_lock,
            "WLPA-105 a held squad whose order goes to another end gives its route up (it was planned to the old end)");
    }
    {
        auto stopped = LandMovement::from_checkpoint(routed).value();
        expect(stopped.drop_order(1) && !stopped.squads()[0].temporary_first,
            "WLPA-45 a Stop of the body the route goes round drops that route at once");
    }
    {
        auto short_stop = routed;
        short_stop.squads[1].has_formation = false;
        short_stop.members[1].profile.collision_class = units::LandCollisionGroup::vehicle;
        short_stop.members[1].position = centre(11, 3);
        auto retry = LandMovement::from_checkpoint(short_stop).value();
        retry.settle(1, true);
        expect(retry.squads()[1].position == short_stop.members[1].position && retry.drop_order(1, true)
            && retry.held_by_contact(0) && retry.contacts()[0] == routed.contacts[0],
            "WLPA-105 an attack retry starts at the stopped body and preserves its neighbour's detour");
    }
    auto changed = routed; changed.tick = 1;
    auto other = LandMovement::from_checkpoint(changed).value(); publish(field, other);
    const LandPath turn{LandPathStatus::found, {routed.squads[1].position, centre(12, 7)}, whole(100)};
    expect(other.install_path(1, turn, 1) && other.contacts().size() == 1 && other.contacts()[0].restart_tick == 3
        && other.contacts()[0].installed && other.squads()[0].temporary_first == 1000,
        "WLPA-105 a new path for the body a moving pair routes round keeps the route; its restart is due two ticks on");
    {
        const auto saved_restart = other.checkpoint();
        auto restored = LandMovement::from_checkpoint(saved_restart);
        expect(restored && restored->checkpoint() == saved_restart, "WLPA-105 the restart tick survives a checkpoint");
        auto late = saved_restart; late.contacts[0].restart_tick = 4;
        expect(!LandMovement::from_checkpoint(late), "a restart more than two ticks after the saved tick is refused");
    }
    expect(static_cast<bool>(other.service_contacts(field.occupancy, serial, 2)) && other.contacts().size() == 1
        && other.contacts()[0].installed && other.squads()[0].temporary_first == 1000,
        "WLPA-105 the route stays until its restart is due");
    auto later = other.checkpoint(); later.tick = 2;
    other = LandMovement::from_checkpoint(later).value(); publish(field, other);
    const LandPath again{LandPathStatus::found, {other.squads()[1].position, centre(12, 1)}, whole(100)};
    expect(other.install_path(1, again, 2) && other.contacts()[0].restart_tick == 4,
        "WLPA-105 a later new path moves the restart on");
    expect(static_cast<bool>(other.service_contacts(field.occupancy, serial, 3)) && other.contacts()[0].installed
        && other.squads()[0].temporary_first == 1000, "the moved restart is not due a tick early");
    later = other.checkpoint(); later.contact_settings.complexity_quota = 0;
    other = LandMovement::from_checkpoint(later).value(); publish(field, other);
    expect(static_cast<bool>(other.service_contacts(field.occupancy, serial, 4)) && !other.squads()[0].temporary_first
        && !other.members()[0].collision_lock
        && std::all_of(other.contacts().begin(), other.contacts().end(), [](const auto& c) { return !c.installed && !c.restart_tick; }),
        "WLPA-105 at its restart the row drops the route and its lock and starts its resolution again");
}

// LC-110..112. A crusher walks along a line; one infantry body of another side stands or walks near it. The boxes are those of
// the stock AT-AT (half 49 x 17.5) and a trooper (half 3 x 3) with their scale factors: 25.74 of room beside the line.
struct ScatterCase {
    std::int64_t ahead{150}, left{};     // the infantry from the crusher, along and beside its heading
    Fixed heading{};                     // the crusher's, in turns
    bool scatters{true}, walks{}, resume{}, generic{}, full_scan{};
    std::int64_t corner{};               // above zero: the crusher turns left there and walks 200 further
};
struct ScatterRun {
    LandMovement::Checkpoint end;
    std::vector<sim::math::Vec2> crusher; // its position on every tick
    Fixed along, left, top_speed, farthest, last_limit, start; // start: from the crusher, when the run began
    Fixed nearest{whole(1000)}; // the smallest distance between the two centres
    bool touched{}, crusher_checked{}, crusher_ended{}, any_row{}, ran{};
};
ScatterRun scatter_run(const sim::PartitionExecutor& executor, const ScatterCase& input) {
    auto field = make_field(std::vector<std::string>(41, std::string(41, '.')));
    const auto axis = sim::math::sin_cos_turn(input.heading);
    const auto product = [](Fixed a, Fixed b) { Fixed r; static_cast<void>(sim::math::try_multiply(a, b, r)); return r; };
    const auto start = at(400, 400);
    const auto place = [&](std::int64_t along, std::int64_t left) {
        return sim::math::Vec2{
            Fixed::from_raw(start.x.raw() + product(axis.cosine, whole(along)).raw() - product(axis.sine, whole(left)).raw()),
            Fixed::from_raw(start.y.raw() + product(axis.sine, whole(along)).raw() + product(axis.cosine, whole(left)).raw())};
    };
    // The coordinates of a point beside the crusher's line.
    const auto local = [&](sim::math::Vec2 point) {
        const auto x = Fixed::from_raw(point.x.raw() - start.x.raw()), y = Fixed::from_raw(point.y.raw() - start.y.raw());
        return sim::math::Vec2{Fixed::from_raw(product(x, axis.cosine).raw() + product(y, axis.sine).raw()),
            Fixed::from_raw(product(y, axis.cosine).raw() - product(x, axis.sine).raw())};
    };
    auto saved = seed(field, true);
    saved.contact_settings = {100000, 5, Fixed::from_ratio(1, 3).value(), whole(1)}; // the ordinary look-ahead stays short
    const auto walk = [&](std::size_t index, sim::math::Vec2 from, sim::math::Vec2 to, Fixed facing) {
        LandPathRequest order;
        order.entity = saved.squads[index].object; order.mask = walker; order.start = from; order.end = to;
        auto& squad = saved.squads[index];
        squad.path = plan(field, order); squad.next_node = 1; squad.order = LandMoveOrder::following;
        squad.position = from; squad.facing = facing;
        saved.members[index].position = from; saved.members[index].facing = facing;
    };
    const auto group = [&](std::size_t index, units::LandCollisionGroup value) {
        saved.squads[index].has_formation = false;
        saved.squads[index].collision_class = value;
        saved.members[index].profile.collision_class = value;
        saved.members[index].collision_class = static_cast<std::uint32_t>(value);
    };
    group(0, units::LandCollisionGroup::giant_vehicle); group(1, units::LandCollisionGroup::infantry);
    const auto crusher_end = input.corner > 0 ? place(input.corner, 200) : place(300, 0);
    walk(0, start, crusher_end, input.heading);
    if (input.corner > 0) {
        auto& path = saved.squads[0].path;
        path.nodes = {start, place(input.corner, 0), crusher_end};
        path.length = whole(input.corner + 200);
    }
    saved.squads[0].maximum_speed = whole(23); saved.members[0].profile.maximum_speed = whole(23);
    saved.members[0].profile.radius = whole(28); saved.members[0].hard_x = whole(49);
    saved.members[0].hard_y = Fixed::from_ratio(35, 2).value();
    const auto stand = place(input.ahead, input.left);
    const auto back = sim::math::wrap_turn(Fixed::from_raw(input.heading.raw() + Fixed::scale / 2));
    if (input.walks) walk(1, stand, place(-120, input.left), back);
    else {
        auto& squad = saved.squads[1];
        squad.path = {}; squad.next_node = 0; squad.order = LandMoveOrder::idle; squad.position = stand; squad.facing = back;
        saved.members[1].position = stand; saved.members[1].facing = back;
    }
    saved.squads[1].maximum_speed = whole(25); saved.members[1].profile.maximum_speed = whole(25);
    saved.members[1].profile.radius = whole(3); saved.members[1].hard_x = whole(3); saved.members[1].hard_y = whole(3);
    if (input.generic) { saved.squads[1].generic_team = true; saved.squads[1].collision_class = units::LandCollisionGroup::none; }

    const std::vector<std::int64_t> sides{0, 1};
    const auto prepare = [&](LandMovement& movement) {
        std::vector<LandMovement::CrushPolicy> policy(2);
        policy[0] = {0, true, false, false, false, false};
        policy[1] = {1, false, false, true, false, input.scatters};
        movement.set_crush_policy(std::move(policy));
        movement.set_fleeing_speed(whole(2));
        movement.set_crusher_prediction(whole(60));
    };
    auto made = LandMovement::from_checkpoint(saved);
    testing::require(made.has_value(), "the crusher fixture is a valid movement state");
    auto movement = std::move(*made);
    prepare(movement);
    movement.set_reference_pair_scans(input.full_scan);
    ScatterRun result;
    result.crusher_checked = true;
    bool resumed = false;
    for (std::uint64_t tick = 0; tick < 600; ++tick) {
        // A save in the middle of the run: the factor is not part of it and is bound again from the data.
        if (input.resume && !resumed && ((input.walks || input.generic || !input.scatters) ? tick == 90 : result.ran)) {
            auto state = movement.checkpoint();
            for (auto& squad : state.squads) squad.fleeing = whole(1);
            for (auto& member : state.members) member.fleeing = whole(1);
            LandMovement::bind_fleeing(state, whole(2));
            auto loaded = LandMovement::from_checkpoint(std::move(state));
            testing::require(loaded.has_value(), "a state saved during the run loads");
            const auto before = movement.checkpoint();
            movement = std::move(*loaded);
            prepare(movement);
            expect(movement.checkpoint() == before, "LC-112: the fleeing limit is derived again after a load");
            resumed = true;
        }
        expect(static_cast<bool>(movement.step(field.occupancy, executor, dt)), "crusher scene motion");
        expect(static_cast<bool>(movement.service_contacts(field.occupancy, executor, tick, sides)), "crusher scene contacts");
        const auto& crusher = movement.squads()[0];
        const auto& prey = movement.squads()[1];
        result.crusher.push_back(crusher.position);
        result.top_speed = std::max({result.top_speed, prey.speed, movement.members()[1].speed});
        const auto spot = local(prey.position), hull = local(crusher.position);
        const auto beside = Fixed::from_raw(std::abs(spot.y.raw() - hull.y.raw()));
        result.farthest = std::max(result.farthest, beside);
        result.nearest = std::min(result.nearest, distance(prey.position, crusher.position));
        result.touched |= std::abs(spot.x.raw() - hull.x.raw()) < whole(30).raw() && beside < whole(17); // where the feet are
        for (const auto& row : movement.contacts()) if (row.second) {
            result.any_row = true;
            const bool runs = row.state == LandContactState::fleeing && row.installed;
            if (runs && !result.ran) result.start = Fixed::from_raw(spot.x.raw() - hull.x.raw());
            result.ran |= runs;
            result.crusher_checked &= !row.first_stopped && !row.second_stopped && !row.first_speed_limit && !row.second_speed_limit;
        }
    }
    expect(!input.resume || resumed, "the restore happened");
    const auto rest = local(movement.squads()[1].position);
    result.along = Fixed::from_raw(rest.x.raw() - whole(input.ahead).raw());
    result.left = rest.y;
    result.last_limit = movement.squads()[1].speed_limit();
    result.crusher_ended = distance(movement.squads()[0].position, crusher_end) < whole(3);
    result.end = movement.checkpoint();
    return result;
}

void crusher_scatter() {
    sim::InlineExecutor serial;
    const auto near_to = [](Fixed value, double wanted) {
        return std::abs(static_cast<double>(value.raw()) / static_cast<double>(Fixed::scale) - wanted) < 1;
    };
    const auto show = [](const char* name, const ScatterRun& run) {
        const auto units = [](Fixed value) { return static_cast<double>(value.raw()) / static_cast<double>(Fixed::scale); };
        std::cout << "scatter " << name << ": along " << units(run.along) << " left " << units(run.left) << " top speed "
                  << units(run.top_speed) << " farthest beside " << units(run.farthest) << " started at " << units(run.start) << '\n';
    };
    const auto stoic = scatter_run(serial, {.scatters = false});
    show("stoic", stoic);
    expect(!stoic.any_row && !stoic.ran && near_to(stoic.along, 0) && near_to(stoic.left, 0) && stoic.touched,
        "LC-110: infantry of a faction that does not scatter stands, and the pair has no row");
    // Rings of 1, 2.8, 5.4 ... until 25.74 beside the line is clear. The numbers follow from LC-111, not from a run of ours. In the
    // debug build a trooper before an AT-AT first stopped at (26, -26), (22, -28), (1.5, 25.6) and (6, 27) from these places.
    struct Spot { const char* name; std::int64_t left; double along, beside; };
    for (const auto& spot : {Spot{"on the line", 0, 25.8, -25.8}, Spot{"right of it", -8, 21.3, -29.3}, Spot{"left of it", 8, 0.5, 26},
             Spot{"far left of it", 15, 5.9, 26.6}}) {
        for (const auto turn : {Fixed{}, Fixed::from_ratio(1, 4).value(), Fixed::from_ratio(1, 2).value()}) {
            const auto run = scatter_run(serial, {.left = spot.left, .heading = turn});
            show(spot.name, run);
            expect(run.ran && !run.touched, "LC-110: idle infantry runs clear of the crusher");
            expect(near_to(run.along, spot.along) && near_to(run.left, spot.beside),
                "LC-111: it stops on the first clear ring, 45 degrees to the right or, left of the line, counter-clockwise");
            // 60, half the crusher's width and the trooper's own radius: 81.74.
            expect(run.start <= whole(82) && run.start > whole(79), "LC-110: the run starts with the crusher 82 away");
            expect(run.top_speed > whole(30) && run.top_speed <= whole(50), "LC-112: it runs above its own top speed, up to the authored factor");
            expect(run.last_limit == whole(25), "LC-112: the factor ends with the run");
            expect(run.crusher_checked && run.crusher_ended, "LC-110: the crusher is never stopped or slowed for it");
            if (turn == Fixed{}) expect(run.crusher == stoic.crusher, "the crusher walks exactly as when nobody runs");
        }
    }
    const auto passed = scatter_run(serial, {.ahead = -20});
    show("behind it", passed);
    expect(!passed.ran && near_to(passed.along, 0) && near_to(passed.left, 0), "LC-110: infantry the crusher has passed stays");
    const auto close = scatter_run(serial, {.ahead = 60});
    show("close", close);
    expect(close.ran, "LC-110: a crusher that sets off 60 away still makes it run");
    const auto aside = scatter_run(serial, {.left = 60});
    expect(!aside.ran && near_to(aside.left, 60), "LC-111: infantry clear of the line stays");
    // A crusher with two legs: 28 beside the first one is clear of it (25.74) but within reach of the pair test (31), and it is
    // on the second one. Standing clear is no answer for good: the run starts when the crusher turns onto that leg.
    const auto run_over = scatter_run(serial, {.ahead = 100, .left = 28, .scatters = false, .corner = 100});
    const auto corner = scatter_run(serial, {.ahead = 100, .left = 28, .corner = 100});
    show("behind a corner", corner);
    std::cout << "scatter behind a corner: nearest " << static_cast<double>(corner.nearest.raw()) / static_cast<double>(Fixed::scale)
              << ", standing " << static_cast<double>(run_over.nearest.raw()) / static_cast<double>(Fixed::scale) << '\n';
    expect(run_over.nearest < whole(10) && run_over.crusher_ended, "the crusher's second leg runs over a trooper that stands");
    expect(corner.ran && std::abs(corner.start.raw()) < whole(8).raw(), "LC-111: whoever is clear of one leg runs when the crusher turns onto the next");
    expect(std::abs(corner.along.raw()) > whole(25).raw() && corner.nearest > whole(8), "LC-111: and ends clear of that leg");
    expect(corner.crusher == run_over.crusher, "LC-110: the crusher takes the corner as if alone");
    expect(scatter_run(serial, {.ahead = 100, .left = 28, .resume = true, .corner = 100}).end == corner.end, "a save after the corner continues the run");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        expect(scatter_run(executor, {.ahead = 100, .left = 28, .corner = 100}).end == corner.end, "the corner equals at 1/2/4/8 workers");
    }
    const auto vehicles = scatter_run(serial, {.generic = true});
    expect(!vehicles.any_row && near_to(vehicles.left, 0), "a generic team's bodies share one route and stay (known gap)");
    const auto walking = scatter_run(serial, {.walks = true});
    show("walking", walking);
    expect(!walking.ran && !walking.touched && walking.farthest >= whole(24), "LC-111: a walking squad goes round the crusher");
    expect(walking.top_speed <= whole(25), "LC-112: at its ordinary speed");
    expect(near_to(walking.along, -270) && near_to(walking.left, 0), "LC-110: and then finishes its own order");
    expect(walking.crusher_checked && walking.crusher == stoic.crusher, "LC-110: the crusher walks on as if alone");

    for (const bool walks : {false, true}) {
        const auto& reference = walks ? walking : scatter_run(serial, {});
        expect(scatter_run(serial, {.walks = walks, .resume = true}).end == reference.end, "a save during the scatter continues it");
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            platform::ThreadWorkerAdapter executor(workers);
            expect(scatter_run(executor, {.walks = walks}).end == reference.end, "the scatter equals at 1/2/4/8 workers");
        }
        expect(scatter_run(serial, {.walks = walks, .full_scan = true}).end == reference.end, "the pair index finds what the full scan finds");
        test_support::ReverseOrderExecutor reverse(4);
        expect(scatter_run(reverse, {.walks = walks}).end == reference.end, "the scatter equals with reverse partitions");
    }
}

int main() {
    ladder_stands_pinned(); early_release_resumes_ahead();
    quota_and_states(); roles_and_prediction(); terrain_and_dynamic_inputs(); live_subtype_and_bounded_escape_retries();
    deadlock(); head_on(); pushed_squad_pusher_dies(); detour_body_leaves();
    infantry_meets_idle_walker(units::LandCollisionGroup::giant_vehicle, 30);
    infantry_meets_idle_walker(units::LandCollisionGroup::large_vehicle, 45);
    infantry_meets_idle_walker(units::LandCollisionGroup::vehicle, 60);
    walker_after_push(); stopped_path_around(); squad_turning_state(); rotating_pair_is_not_deadlocked(); member_terrain_detours();
    authored_class_eligibility(); peer_guard_reads_both_classes(); idle_peer_passes_without_a_row(); moving_pair_peer_classes(); same_direction_threshold_and_stalled(); held_same_direction_pair_escapes(); failed_row_outlives_a_turn(); second_failed_push_ends(); pushed_body_leaves_a_faster_pusher(); idle_squad_leaves_two_walkers(); push_spot_is_clear_of_every_body(); settle_is_for_pushed_squads_only(); detour_held_by_a_body(); idle_bodies_do_not_renew_the_budget(); two_idle_vehicles_both_close_ground(); lone_vehicle_reaches_its_anchor(); soft_crossing_contracts(); soft_crowd_contracts();
    rows_layout_contract(); rows_remap_contracts(); reached_on_parent_arrival(); squad_body_contracts(); push_steps_off_the_way(); push_around_parked_neighbour(); overlapping_formation_departure(); stock_stormtrooper_push_contracts();
    corner_leg_contracts(); lone_behind_corner_contracts(); classless_terrain_contracts(); refused_escape_charges_nothing(); lock_refused_mover_still_pushes(); generic_route_released(); lone_walker_turns_on_route_contracts();
    lock_refused_route_exists_contracts(); generic_leader_profile_walks_the_legs();
    multi_source_deadlock_ends(); released_route_keeps_history(); slow_turn_keeps_route_contracts(); immovable_on_goal_contracts(); corridor_head_on_contracts();
    contact_liveness_sweep(); real_progress_clears_failure(); no_action_ends_when_partner_stops();
    hostile_idle_is_not_pushed(); refreshed_idle_prediction(); idle_in_a_closed_corridor(); standing_mover_widens_with_its_turn(); hostile_soft_pair_ends_in_front(); crusher_scatter();
    move_end_contracts(); vehicle_stop_after_detour(); truncate_refused_beside_moving_pair(); escape_sidestep_contracts();
    replacement_keeps_contacts();
    sim::InlineExecutor serial;
    const auto stragglers = straggler_contact(serial, false, true);
    const auto wedge = straggler_contact(serial, false, true, true);
    expect(straggler_contact(serial, true, false, true) == wedge, "two-peer infantry wedge restore equals uninterrupted motion");
    expect(straggler_contact(serial, true) == stragglers, "straggler restore equals uninterrupted motion");
    const auto reference = crowd(serial, false, 0, true);
    const auto loaded = crowd(serial, true, 0);
    expect(loaded.state == reference.state && loaded.trace == reference.trace, "crowd restore matches uninterrupted poses and contact outcomes");
    for (std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        expect(straggler_contact(executor, true) == stragglers, "straggler repulsion equals at 1/2/4/8 workers");
        expect(straggler_contact(executor, true, false, true) == wedge, "two-peer infantry wedge equals at 1/2/4/8 workers");
        const auto result = crowd(executor, true, workers);
        expect(result.state == reference.state && result.trace == reference.trace, "multi-squad chokepoint equals at 1/2/4/8 workers");
    }
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        test_support::ReverseOrderExecutor reverse(workers);
        expect(straggler_contact(reverse, true) == stragglers, "straggler repulsion equals with reverse partitions");
        expect(straggler_contact(reverse, true, false, true) == wedge, "two-peer infantry wedge equals with reverse partitions");
        const auto reversed = crowd(reverse, true, workers);
        expect(reversed.state == reference.state && reversed.trace == reference.trace,
            "indexed crowd equals full scans with reverse partitions at 1/2/4/8 workers");
    }
    return checks.finish();
}
