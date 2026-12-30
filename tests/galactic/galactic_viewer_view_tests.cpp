// The galactic mode's view model (apps/viewer/src/galactic/galaxy_view.cpp):
// my seat and my faction stay separate (ADR-020), ownership colours follow the
// faction, fleets group per faction in orbit, the overview frames the galaxy and
// panning stays inside the WGUI-58 box.
#include "galactic/galaxy_snapshot_stub.hpp"
#include "galactic/galaxy_view.hpp"
#include "galactic/transit_reveal.hpp"
#include "eawr/presentation/ui/fleet_pathfinder.hpp"
#include "galactic/corruption_visuals.hpp"
#include "../presentation/galactic/fleet_hud_fixture.hpp"
#include "galactic/galactic_reveal.hpp"
#include "no_fog_option.hpp"
#include "galactic/map_input.hpp"
#include "galactic/orbit_landing_view.hpp"
#include "galactic/native_ai_flag.hpp"
#include "galactic/planet_hud.hpp"
#include "galactic/ground_stack.hpp"
#include "eawr/core/diagnostic.hpp"
#include <iostream>
#include "eawr/sim/galactic/ground_intelligence.hpp"
#include "eawr/sim/galactic/session.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "../presentation/galactic/ground_hud_fixture.hpp"
#include "eawr/platform/live_game_session.hpp"
#include "eawr/presentation/galactic_pause.hpp"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <array>
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace eawr::viewer::galactic;
// #10794: the console reveal is free in single player and needs the host's permission with other humans; off always works.
static_assert(console_reveal_allowed(true, false, false) && console_reveal_allowed(true, true, true)
    && !console_reveal_allowed(true, true, false) && console_reveal_allowed(false, true, false));

namespace {

// These cases need a tick, not a speed: on a starved host the session thread may not run for many seconds (#11291). The bound
// only stops a hung session. A failed or ended session returns at once, and the line says which of the two it was.
[[nodiscard]] bool reached(const eawr::platform::LiveGameSession& game, const std::uint64_t tick) {
    if (game.wait_for(tick, std::chrono::minutes(2))) return true;
    const auto failure = game.failure();
    std::cerr << "tick " << tick << " not reached, session at tick " << game.frame().session_tick << ": "
              << (failure ? eawr::core::format_diagnostic(*failure) : std::string("no failure reported")) << std::endl;
    return false;
}

void invading_transports_leave_the_orbit_card_until_resolution() {
    namespace gc = eawr::sim::galactic;
    auto setup = synthetic_live_setup();
    std::vector<gc::FleetDisplayType> traits;
    std::vector<gc::FleetDisplayVisibility> visibility;
    std::map<gc::TypeId, std::string> names;
    configure_ground_fixture(setup, 1, "ground-invasion", traits, visibility, names);
    const auto make = [&](std::vector<gc::GalacticEvent> events) {
        return std::make_shared<const gc::GalacticSnapshot>(gc::GalacticSnapshot(0, {}, setup.players,
            setup.planets, setup.routes, setup.fleets, std::move(events), {}, setup.fleet_control,
            {}, {}, {}, {}, {}, setup.control, {}, {}, setup.observer));
    };
    eawr::platform::LiveGameFrame frame;
    frame.latest = make({{0, gc::GalacticEventKind::land_conflict_requested, {}, 601, 1, 101}});
    auto pending = std::make_shared<eawr::campaign::PendingConflictView>();
    pending->conflict.id = 9000; pending->conflict.planet = 101;
    pending->conflict.invader = 1; pending->conflict.defender = 2;
    pending->conflict.layer = eawr::campaign::BattleLayer::land;
    frame.pending_conflict = pending;
    OrbitLandingView view;
    const auto before = frame.latest->canonical_bytes();
    const auto hidden = view.observe(frame);
    assert((hidden == std::vector<eawr::sim::EntityId>{7001, 7002}));
    const auto cards = gc::observed_fleets(*frame.latest, 1, traits, 32, visibility, {}, {}, {}, hidden);
    const auto ship = std::find_if(cards.cards.begin(), cards.cards.end(), [](const auto& row) { return row.fleet == 601; });
    assert(ship != cards.cards.end() && ship->count == 1 && ship->groups.size() == 1
        && ship->groups.front().representative == 7003);
    assert(frame.latest->canonical_bytes() == before);
    frame.latest = make({});
    assert(view.observe(frame) == hidden); // Request event has expired; prompt remains.
    OrbitLandingView loaded;
    assert(loaded.observe(frame).empty()); // Documented mid-prompt reload seam.
    eawr::platform::LiveGalacticEvent retained;
    retained.cursor = 1;
    retained.event = {0, gc::GalacticEventKind::land_conflict_requested, {}, 601, 1, 101};
    const std::array retained_events{retained};
    OrbitLandingView skipped_frame;
    assert(skipped_frame.observe(frame, retained_events) == hidden);
    frame.conflict = std::make_shared<const eawr::campaign::ConflictRecord>(pending->conflict);
    frame.pending_conflict.reset();
    assert(view.observe(frame) == hidden);
    frame.conflict.reset();
    assert(view.observe(frame).empty()); // Surviving transports return with the next ordinary card projection.
    // A one-unit invasion is a separate fleet sharing its source's slot; the source's other members stay.
    setup.fleets.front().members.erase(setup.fleets.front().members.begin());
    setup.fleets.push_back({605, 1, 101, {{7001, 1000}}, 0});
    frame.latest = make({{0, gc::GalacticEventKind::land_conflict_requested, {}, 605, 2, 101}});
    frame.pending_conflict = pending;
    const auto subset = view.observe(frame);
    assert((subset == std::vector<eawr::sim::EntityId>{7001}));
    const auto remaining = gc::observed_fleets(*frame.latest, 1, traits, 32, visibility, {}, {}, {}, subset);
    const auto source = std::find_if(remaining.cards.begin(), remaining.cards.end(), [](const auto& row) { return row.fleet == 601; });
    assert(source != remaining.cards.end() && source->count == 2);
    assert(std::none_of(remaining.cards.begin(), remaining.cards.end(), [](const auto& row) { return row.fleet == 605; }));
    {   // #7530: two landings of one tick open two conflicts; the second waits behind the first and stays hidden.
        const auto ids = [](std::initializer_list<eawr::sim::EntityId> rows) { return std::vector<eawr::sim::EntityId>(rows); };
        const auto second_planet = setup.planets.at(1).id;
        assert(second_planet != 101);
        auto elsewhere = setup.fleets.back();
        elsewhere.id = 606; elsewhere.orbit = second_planet;
        elsewhere.members = {{7002, 1000}};
        std::erase_if(setup.fleets.front().members, [](const auto& row) { return row.id == 7002; });
        setup.fleets.push_back(elsewhere);
        const auto view_of = [](eawr::sim::EntityId id, gc::PlanetId planet) {
            auto row = std::make_shared<eawr::campaign::PendingConflictView>();
            row->conflict.id = id; row->conflict.planet = planet;
            row->conflict.invader = 1; row->conflict.defender = 2;
            row->conflict.layer = eawr::campaign::BattleLayer::land;
            return row;
        };
        using Kind = gc::GalacticEventKind;
        const std::vector<gc::GalacticEvent> both{{0, Kind::land_conflict_requested, {}, 605, 2, 101},
            {0, Kind::land_conflict_requested, {}, 606, 3, second_planet},
            {0, Kind::planet_combat_begin, {}, 101, 0, 9001}, {0, Kind::planet_combat_begin, {}, second_planet, 0, 9002}};
        OrbitLandingView queue;
        eawr::platform::LiveGameFrame ticks;
        ticks.latest = make(both);
        ticks.pending_conflict = view_of(9001, 101);
        assert(queue.observe(ticks) == ids({7001, 7002}));
        ticks.latest = make({});
        assert(queue.observe(ticks) == ids({7001, 7002})); // the request events have expired
        ticks.pending_conflict.reset();
        assert(queue.observe(ticks).empty()); // nothing is open between the two
        ticks.pending_conflict = view_of(9002, second_planet);
        assert(queue.observe(ticks) == ids({7002})); // the first one's survivors are back
        ticks.pending_conflict.reset();
        assert(queue.observe(ticks).empty());
        ticks.pending_conflict = view_of(9003, second_planet);
        assert(queue.observe(ticks).empty()); // an answered request never hides anything in a later conflict
        // A landing that opened no conflict is forgotten at once, also when its planet sees a later one.
        OrbitLandingView refused;
        ticks.latest = make({both[0], both[1], both[2]});
        ticks.pending_conflict = view_of(9001, 101);
        assert(refused.observe(ticks) == ids({7001}));
        ticks.latest = make({});
        ticks.pending_conflict = view_of(9002, second_planet);
        assert(refused.observe(ticks).empty());
    }
}

[[nodiscard]] bool same(float a, float b);

void ggs_02_known_ground_counts_and_ggs_04_local_launches() {
    namespace gc = eawr::sim::galactic;
    {   // GFDH-04 (#8553): which empty allied ground controls are receivers, and lit, while a ground stack is held.
        EmptyReceiverInput held; held.ground_stack_held = true; held.allied = true; held.reachable = true;
        assert(ground_empty_receiver_shown(held) && ground_empty_receiver_lit(held)); // a reachable allied surface is lit
        auto no_path = held; no_path.reachable = false;
        assert(!ground_empty_receiver_shown(no_path));               // an unreachable allied surface shows no receiver
        auto neutral = held; neutral.allied = false; neutral.reachable = false;
        assert(ground_empty_receiver_shown(neutral) && !ground_empty_receiver_lit(neutral)); // neutral empty: GGS-05 project rule, unlit
        EmptyReceiverInput free_hand; free_hand.allied = true;       // no ground stack held (a fleet, or nothing)
        assert(ground_empty_receiver_shown(free_hand) && !ground_empty_receiver_lit(free_hand)); // nothing changes for them
    }
    for (const auto fixture : {"ground-contents", "ground-count", "ground-foreign", "ground-inaccessible"}) {
        auto setup = synthetic_live_setup();
        std::vector<gc::FleetDisplayType> traits;
        std::vector<gc::FleetDisplayVisibility> visibility;
        std::map<gc::TypeId, std::string> names;
        configure_ground_fixture(setup, 1, fixture, traits, visibility, names);
        const gc::GalacticSnapshot snapshot(0, {}, setup.players, setup.planets, setup.routes, setup.fleets,
            {}, {}, setup.fleet_control, {}, {}, {}, {}, {}, setup.control, {}, {}, setup.observer);
        const auto before = snapshot.canonical_bytes();
        const auto stack = ground_stack(snapshot, 1, 101, 6);
        assert(!ground_stack(snapshot, 1, 999, 6));
        assert(!ground_stack(snapshot, 99, 101, 6));
        assert(!ground_stack(snapshot, 1, 102, 6)); // Empty surface never draws a stack.
        if (std::string_view(fixture) == "ground-inaccessible") { assert(!stack); continue; }
        assert(stack && stack->count == 2 && stack->texture == 1); // Pending deletion omitted.
        if (std::string_view(fixture) == "ground-count") {
            // GGS-02 permits a known enemy count. GGS-03 withholds its typed contents;
            // GGS-04 never turns this count-only enemy badge into a local launch source.
            assert(!stack->contents_known && stack->companies.empty());
            assert(stack->contents.size() == 1 && !stack->contents.front().type);
            assert(stack->contents.front().unknown == 0U && stack->contents.front().count == 2);
            assert(ground_stack_units(*stack).empty());
        } else if (std::string_view(fixture) == "ground-foreign") {
            assert(stack->contents_known && ground_stack_units(*stack).empty());
        } else {
            assert(stack->contents_known && stack->contents.size() == 1 && stack->contents[0].count == 2);
            const auto units = ground_stack_units(*stack);
            assert((units == std::vector<ObjectId>{8001, 8002}));
            const auto launch = ground_stack_launch(snapshot, 1, 101, units, 601, 0);
            assert(launch && launch->kind == DropKind::launch && launch->members == units && launch->target == 601);
            MapInput input;
            const std::vector<InputPlanet> planets{{101, {}, 1, true}, {102, {}, 1, true}};
            const auto order = input.command(*launch, planets);
            assert(order && std::holds_alternative<gc::LaunchFromSurface>(*order));
            assert(std::get<gc::LaunchFromSurface>(*order).units == units);
            assert(ground_stack_launch(snapshot, 1, 101, units, 0, 2));
            assert(!ground_stack_launch(snapshot, 1, 102, units, 0, 0));
            assert(!ground_stack_launch(snapshot, 1, 101, units, 999, 0));
            assert(!ground_stack_launch(snapshot, 1, 101, units, 601, 1));
            assert(!ground_stack_launch(snapshot, 1, 101, units, 0, 3));
            assert(!ground_stack_launch(snapshot, 1, 101, std::vector<ObjectId>{8001, 8001}, 0, 0));
            assert(!ground_stack_launch(snapshot, 1, 101, std::vector<ObjectId>{8001, 8003}, 0, 0));
            const auto travel = ground_stack_launch(snapshot, 1, 101, units, 0, 2, {101, 102}, std::uint8_t{1});
            assert(travel && travel->path.back() == 102 && travel->destination_slot == 1);
            const auto move = input.command(*travel, planets);
            assert(move && std::holds_alternative<gc::LaunchFleet>(*move));
            assert(std::get<gc::LaunchFleet>(*move).units == units);
            const auto transfer = ground_stack_launch(snapshot, 1, 101, units, 0, 2, {101, 102}, {}, true);
            assert(transfer && transfer->land_on_arrival);
            const auto combined = input.command(*transfer, planets);
            assert(combined && std::holds_alternative<gc::TransferSurface>(*combined));
            assert((std::get<gc::TransferSurface>(*combined) == gc::TransferSurface{units, {101, 102}}));
            assert(!ground_stack_launch(snapshot, 1, 101, units, 0, 2, {}, {}, true));
            assert(!ground_stack_launch(snapshot, 1, 101, units, 0, 2, {101, 102}, std::uint8_t{1}, true));
            assert(!ground_stack_launch(snapshot, 1, 101, units, 0, 2, {101, 999}, {}, true));
        }
        assert(snapshot.canonical_bytes() == before);
    }
}

// GHUD-S104: a ground force known by its size alone gives one unknown unit per company type on the hover card and one per
// company on the pads. The type and the company's identity stay behind.
void unknown_ground_companies_are_counted_per_type() {
    namespace gc = eawr::sim::galactic;
    auto setup = synthetic_live_setup();
    std::vector<gc::FleetDisplayType> traits;
    std::vector<gc::FleetDisplayVisibility> visibility;
    std::map<gc::TypeId, std::string> names;
    configure_ground_fixture(setup, 1, "ground-unknown", traits, visibility, names);
    const gc::GalacticSnapshot snapshot(0, {}, setup.players, setup.planets, setup.routes, setup.fleets,
        {}, {}, setup.fleet_control, {}, {}, {}, {}, {}, setup.control, {}, {}, setup.observer);
    const gc::UnknownUnitLookup look = [](const gc::TypeId type) {
        gc::UnknownUnitLook result; result.no_icon = type == 1002;
        return result;
    };
    const auto roster = ground_roster(snapshot, 1, 101, nullptr, look);
    assert(roster.count_known && !roster.contents_known && roster.companies.empty() && roster.count == 3U);
    assert(roster.unknown.size() == 3 && roster.unknown[0].kind == 0 && roster.unknown[1].kind == 1 && roster.unknown[2].kind == 0);
    assert(!roster.unknown[0].look.no_icon && roster.unknown[1].look.no_icon);
    const auto stack = ground_stack(snapshot, 1, 101, 6, false, false, nullptr, look);
    assert(stack && stack->count == 3 && stack->companies.empty() && stack->contents.size() == 2);
    assert(!stack->contents[0].type && stack->contents[0].unknown == 0U && stack->contents[0].count == 2);
    assert(!stack->contents[1].type && stack->contents[1].unknown == 1U && stack->contents[1].count == 1 && stack->contents[1].look.no_icon);
    assert(ground_stack_units(*stack).empty());
    // Known contents: companies, and nothing unknown.
    auto known = synthetic_live_setup();
    configure_ground_fixture(known, 1, "ground-contents", traits, visibility, names);
    const gc::GalacticSnapshot open(0, {}, known.players, known.planets, known.routes, known.fleets,
        {}, {}, known.fleet_control, {}, {}, {}, {}, {}, known.control, {}, {}, known.observer);
    const auto seen = ground_roster(open, 1, 101, nullptr, look);
    assert(seen.contents_known && seen.companies.size() == 2 && seen.unknown.empty());
}

// #10790: the index a pass over every planet uses answers exactly as the scans do, for every seat's player and planet.
void indexed_ground_rosters_match_the_scans(const eawr::sim::galactic::GalacticSnapshot& snapshot) {
    for (const auto& player : snapshot.players()) {
        const auto index = ground_roster_index(snapshot, player.player_id);
        for (const auto& planet : snapshot.planets()) {
            const auto scanned = ground_roster(snapshot, player.player_id, planet.id);
            const auto indexed = ground_roster(snapshot, player.player_id, planet.id, &index);
            assert(indexed.accessible == scanned.accessible && indexed.contents_known == scanned.contents_known);
            assert(indexed.count_known == scanned.count_known && indexed.allied == scanned.allied);
            assert(indexed.destroyed == scanned.destroyed && indexed.size_known == scanned.size_known);
            assert(indexed.count == scanned.count && indexed.structure_capacity == scanned.structure_capacity);
            assert(indexed.structures_known == scanned.structures_known);
            assert(indexed.structures.size() == scanned.structures.size() && indexed.companies.size() == scanned.companies.size());
            for (std::size_t at = 0; at < scanned.companies.size(); ++at)
                assert(indexed.companies[at].id == scanned.companies[at].id && indexed.companies[at].type == scanned.companies[at].type
                    && indexed.companies[at].owner == scanned.companies[at].owner);
            assert(indexed.unknown == scanned.unknown);
            const auto stack = ground_stack(snapshot, player.player_id, planet.id, 6, true);
            const auto from_index = ground_stack(snapshot, player.player_id, planet.id, 6, true, false, &index);
            assert(bool(stack) == bool(from_index));
            if (stack) assert(stack->count == from_index->count && stack->owner == from_index->owner
                && stack->allied == from_index->allied && stack->companies.size() == from_index->companies.size());
        }
    }
}

// GGS-05 (owner rule 2026-11-16): while a local orbit fleet holding landable ground units is dragged, its planet's
// ground control is the drop target whoever holds the surface and whatever is known of it; an unknown enemy surface
// shows an empty stack (nothing revealed) and is never a launch source.
void hostile_ground_slot_shows_while_a_landing_fleet_is_held() {
    namespace gc = eawr::sim::galactic;
    auto setup = synthetic_live_setup();
    configure_synthetic_hud_clock(setup);
    std::vector<gc::FleetDisplayType> traits;
    std::vector<gc::FleetDisplayVisibility> visibility;
    std::map<gc::TypeId, std::string> names;
    configure_ground_fixture(setup, 1, "ground-invasion", traits, visibility, names);
    for (auto& record : setup.observer->records) if (record.player == 1 && record.planet == 101)
        record.mask &= ~(gc::bit(gc::Intelligence::ground_contents) | gc::bit(gc::Intelligence::ground_count));
    const gc::GalacticSnapshot snapshot(0, {}, setup.players, setup.planets, setup.routes,
        setup.fleets, {}, {}, setup.fleet_control, {}, {}, {}, {}, {}, setup.control,
        {}, {}, setup.observer);
    indexed_ground_rosters_match_the_scans(snapshot);
    const auto roster = ground_roster(snapshot, 1, 101);
    assert(roster.accessible && !roster.allied && !roster.contents_known && !roster.count_known);
    assert(!ground_stack(snapshot, 1, 101, 6));           // unknown enemy ground: no stack at rest
    assert(!ground_drop_stack(snapshot, 1, 101, 6, 0));   // nor without a dragged fleet
    assert(fleet_can_land(snapshot, 1, 601));
    const auto target = ground_drop_stack(snapshot, 1, 101, 6, 601);
    assert(target && target->count == 0 && target->texture == 0 && !target->allied);
    assert(target->contents.empty() && ground_stack_units(*target).empty());
    assert(!ground_drop_stack(snapshot, 1, 102, 6, 601)); // Same-planet landing only.
    const std::array<gc::FleetMemberRef, 1> ship{{{601, 7003}}};
    assert(!ground_drop_stack(snapshot, 1, 101, 6, 601, {}, false, ship)); // a space unit exposes no ground target
}

void empty_ground_slot_returns_only_while_ground_units_are_held() {
    namespace gc = eawr::sim::galactic;
    auto setup = synthetic_live_setup();
    configure_synthetic_hud_clock(setup);
    std::vector<gc::FleetDisplayType> traits;
    std::vector<gc::FleetDisplayVisibility> visibility;
    std::map<gc::TypeId, std::string> names;
    configure_ground_fixture(setup, 1, "ground-slot-return", traits, visibility, names);
    auto count_only = setup;
    for (auto& planet : count_only.control->planets) if (planet.planet == 101) planet.landed.clear();
    for (auto& planet : count_only.observer->planets) if (planet.planet == 101) planet.landed_transports.clear();
    for (auto& record : count_only.observer->records) if (record.player == 1 && record.planet == 101)
        record.mask &= ~gc::bit(gc::Intelligence::ground_contents);
    const gc::GalacticSnapshot empty_count(0, {}, count_only.players, count_only.planets, count_only.routes,
        count_only.fleets, {}, {}, count_only.fleet_control, {}, {}, {}, {}, {}, count_only.control,
        {}, {}, count_only.observer);
    const auto anonymous_target = ground_stack(empty_count, 1, 101, 6, true);
    assert(anonymous_target && !anonymous_target->contents_known && anonymous_target->contents.empty());
    eawr::platform::LiveGameSession::Options options;
    options.pacing = eawr::platform::LiveGameSession::Pacing::driven;
    auto started = eawr::platform::LiveGameSession::start(setup, options);
    assert(started);
    auto game = std::move(started).value();
    const auto submit = [&](auto order, std::uint64_t tick) {
        game->submit(eawr::platform::LiveGameOrder{gc::SeatId{1}, order, {}});
        game->advance_to(tick);
        assert(reached(*game, tick));
        assert(game->rejected_orders().empty());
    };
    submit(gc::LaunchFromSurface{{8001, 8002}, 601, 0}, 1);
    const auto orbit = game->frame(gc::SeatId{1}).latest;
    assert(!ground_stack(*orbit, 1, 101, 6));
    assert(!ground_drop_stack(*orbit, 1, 101, 6, 0));
    assert(!ground_drop_stack(*orbit, 1, 101, 6, 602)); // Space-only fleet.
    indexed_ground_rosters_match_the_scans(*orbit);
    const auto roster = ground_roster(*orbit, 1, 101);
    assert(roster.accessible);
    assert(roster.allied);
    assert(roster.contents_known || roster.count_known);
    assert(fleet_can_land(*orbit, 1, 601));
    const auto target = ground_drop_stack(*orbit, 1, 101, 6, 601);
    assert(target);
    assert(target->count == 0);
    assert(target->texture == 0);
    assert(target->contents.empty());
    assert(ground_stack_units(*target).empty()); // Receiver never becomes a launch source.
    const std::array<gc::FleetMemberRef, 1> space_member{{{601, 7003}}};
    const std::array<gc::FleetMemberRef, 1> ground_member{{{601, 8001}}};
    assert(!ground_drop_stack(*orbit, 1, 101, 6, 601, {}, false, space_member));
    assert(ground_drop_stack(*orbit, 1, 101, 6, 601, {}, false, ground_member));
    assert(!ground_drop_stack(*orbit, 1, 102, 6, 601)); // Same-planet landing only.
    assert(ground_drop_stack(*orbit, 1, 106, 6, 0, {}, true)); // Surface transfer.
    MapInput input;
    const std::vector<InputPlanet> planets{{101, {}, 1, true}};
    const DropIntent drop{DropKind::land, 601, 0, 101, {}, 0, {}, {}};
    const auto order = input.command(drop, planets);
    assert(order && fleet_stack_orders(*orbit, 1, drop, {}, *order, {}));
    submit(std::get<gc::LandFleet>(*order), 2);
    const auto returned = ground_stack(*game->frame(gc::SeatId{1}).latest, 1, 101, 6);
    assert(returned && returned->count >= 2);
    const auto units = ground_stack_units(*returned);
    assert(std::find(units.begin(), units.end(), 8001) != units.end());
    assert(std::find(units.begin(), units.end(), 8002) != units.end());
    game->stop();
}

// #6934: a planet that holds no troops and no base has no allegiance (the political model has no base or residual
// controller for it), so it is not "allied" even when the local player owns it. The slot must still return as a drop
// target while ground units are held, from every source the overview offers (same planet's stack, another planet's
// stack, an orbit fleet that can land), because the session admits a landing on an uncontested empty surface.
void empty_owned_planet_without_a_base_is_a_ground_receiver() {
    namespace gc = eawr::sim::galactic;
    auto setup = synthetic_live_setup();
    configure_synthetic_hud_clock(setup);
    std::vector<gc::FleetDisplayType> traits;
    std::vector<gc::FleetDisplayVisibility> visibility;
    std::map<gc::TypeId, std::string> names;
    configure_ground_fixture(setup, 1, "ground-slot-return", traits, visibility, names);
    for (auto& planet : setup.control->planets) {
        if (planet.planet == 101 || planet.planet == 106) planet.ground_base = {};
        if (planet.planet == 101) planet.landed.clear();
    }
    for (auto& planet : setup.observer->planets) if (planet.planet == 101) planet.landed_transports.clear();
    // The landed companies are gone from the planet, so their (empty) payload rows go too.
    std::erase_if(setup.movement->contents, [](const auto& row) { return row.container == 8001 || row.container == 8002 || row.container == 8003; });
    eawr::platform::LiveGameSession::Options options;
    options.pacing = eawr::platform::LiveGameSession::Pacing::driven;
    auto started = eawr::platform::LiveGameSession::start(setup, options);
    if (!started) std::cerr << "owned planet without a base: " << eawr::core::format_diagnostic(started.error()) << '\n';
    assert(started);
    auto game = std::move(started).value();
    game->advance_to(2);
    assert(reached(*game, 2));
    const auto snapshot = game->frame(gc::SeatId{1}).latest;
    assert(snapshot);
    indexed_ground_rosters_match_the_scans(*snapshot);
    const auto roster = ground_roster(*snapshot, 1, 101);
    assert(roster.accessible);
    assert(!ground_stack(*snapshot, 1, 101, 6));                       // nothing landed: no slot at rest
    assert(roster.count_known && roster.count && *roster.count == 0);   // known empty; no base, so no allegiance either
    assert(ground_drop_stack(*snapshot, 1, 101, 6, 0, {}, true));       // held surface units: another planet's or this stack
    assert(ground_drop_stack(*snapshot, 1, 101, 6, 601));               // an orbit fleet that can land
    game->stop();
}

void ggs_09_native_fixture_qualifies_all_live_combat_queries() {
    namespace gc = eawr::sim::galactic;
    auto setup = synthetic_live_setup();
    configure_synthetic_hud_clock(setup);
    std::vector<gc::FleetDisplayType> traits;
    std::vector<gc::FleetDisplayVisibility> visibility;
    std::map<gc::TypeId, std::string> names;
    configure_ground_fixture(setup, 1, "ground-representative", traits, visibility, names);
    auto created = gc::GalacticSession::create(setup);
    assert(created);
    const auto snapshot = created.value().snapshot();
    for (const auto& fleet : snapshot->fleets()) {
        assert(snapshot->fleet_combat_skip(fleet.id));
        for (const auto& member : fleet.members) assert(snapshot->actor_combat_skip(member.id));
    }
    for (const auto& planet : snapshot->control()->planets)
        for (const auto& force : planet.landed) assert(snapshot->actor_combat_skip(force.id));
    const auto stack = ground_stack(*snapshot, 1, 101, 6);
    assert(stack && stack->count == 2 && !stack->contents_known && stack->companies.empty());
}

// GHUD-S102: the ground popup's row carries the mark of its type's first landed company that skips space combat.
void ghud_s102_ground_popup_rows_mark_stealth_companies() {
    namespace gc = eawr::sim::galactic;
    for (const eawr::sim::EntityId cloaked : {8101U, 8201U}) {
        auto setup = synthetic_live_setup();
        configure_synthetic_hud_clock(setup);
        std::vector<gc::FleetDisplayType> traits;
        std::vector<gc::FleetDisplayVisibility> visibility;
        std::map<gc::TypeId, std::string> names;
        configure_ground_fixture(setup, 1, "ground-representative", traits, visibility, names);
        for (auto& player : setup.observer->players)
            player.default_intelligence |= gc::bit(gc::Intelligence::ground_contents);
        for (auto& row : setup.observer->records) row.mask |= gc::bit(gc::Intelligence::ground_contents);
        // The passenger of company 8001 (8101) or of company 8002 (8201) skips space combat.
        for (auto& actor : setup.census->objects)
            if (actor.id == cloaked) actor.abilities.present = actor.abilities.combat_skip = true;
        auto created = gc::GalacticSession::create(setup);
        assert(created);
        const auto stack = ground_stack(*created.value().snapshot(), 1, 101, 6);
        assert(stack && stack->contents_known && stack->contents.size() == 1 && stack->contents[0].count == 2);
        assert(stack->contents[0].stealth == (cloaked == 8101U));
    }
}

// GGS-09: count-only art is a narrow permission, never a typed contents row.
void ggs_09_sanitized_ground_representatives() {
    namespace gc = eawr::sim::galactic;
    auto setup = synthetic_live_setup();
    std::vector<gc::FleetDisplayType> fleet_traits;
    std::vector<gc::FleetDisplayVisibility> visibility;
    std::map<gc::TypeId, std::string> names;
    configure_ground_fixture(setup, 1, "ground-count", fleet_traits, visibility, names);
    // Synthetic mod faction IDs deliberately share neither stock names nor ordinals.
    for (auto& player : setup.players) player.faction_id = player.player_id == 2 ? 707U : 909U;
    auto movement = std::make_shared<gc::MovementSetup>();
    movement->contents = {{8001, {{8102, 2002}, {8101, 2001}, {8103, 2003}}},
        {8002, {{8201, 2004}}}};
    auto actors = std::make_shared<std::vector<gc::CensusObject>>();
    actors->push_back({8001, 1000, 2, 101, 101, false, false, 1000});
    actors->push_back({8002, 1000, 2, 101, 101, false, false, 1000});
    actors->push_back({8101, 2001, 2, 101, 8001, false, false, 2001});
    actors->push_back({8102, 2002, 2, 101, 8001, false, false, 2002});
    actors->push_back({8103, 2003, 2, 101, 8001, false, true, 2003});
    actors->push_back({8201, 2004, 2, 101, 8002, false, false, 2004});
    std::map<gc::TypeId, gc::GroundDisplayType> traits{
        {1000, {1, false, false, true, 25}},
        {2001, {100, false, false, true, 25}},
        {2002, {200, false, false, true, 25}},
        {2003, {900, true, false, true, 0}},
        {2004, {150, false, false, true, 25}}};
    const auto display_traits = [&](gc::TypeId type) -> std::optional<gc::GroundDisplayType> {
        const auto at = traits.find(type);
        return at == traits.end() ? std::nullopt : std::optional{at->second};
    };
    const auto snapshot = [&] {
        gc::NativeSnapshotChanges changes;
        changes.movement = movement; changes.actors = actors;
        auto base = std::make_shared<const gc::GalacticSnapshot>(0, gc::GalacticClock{}, setup.players,
            setup.planets, setup.routes, setup.fleets, std::vector<gc::GalacticEvent>{},
            std::nullopt, setup.fleet_control, nullptr, std::nullopt, std::vector<gc::Seat>{},
            std::nullopt, std::nullopt, setup.control, std::vector<gc::PoliticalControlEffect>{},
            std::vector<gc::PopulationTotal>{}, setup.observer);
        return gc::GalacticSnapshot::native_view(base, std::move(changes));
    };
    const auto check = [&](gc::TypeId strongest, std::optional<gc::TypeId> hero) {
        const auto published = snapshot();
        const auto before = published->canonical_bytes();
        const auto rows = gc::observed_ground_display(*published, 1, display_traits);
        assert(rows.size() == 1 && rows.front().count == 2 && rows.front().owner == 2);
        assert(rows.front().strongest == strongest && rows.front().hero == hero);
        assert(rows.front().image(false) == strongest);
        assert(rows.front().image(true) == (hero ? hero : std::optional{strongest}));
        const auto stack = ground_stack(*published, 1, 101, 6);
        assert(stack && !stack->contents_known && stack->companies.empty());
        assert(stack->contents.size() == 1 && !stack->contents.front().type);
        assert(ground_stack_units(*stack).empty());
        assert(gc::observed_ground_display(*published, 2, display_traits).empty());
        assert(gc::observed_ground_display(*published, 99, display_traits).empty());
        assert(published->canonical_bytes() == before);
        return rows;
    };
    // A copied membership without its live actor row cannot disclose its type.
    const auto unpublished = actors->at(3);
    actors->erase(actors->begin() + 3);
    check(2004, {});
    actors->insert(actors->begin() + 3, unpublished);
    const auto roots_and_payload = *actors;
    actors->clear();
    const auto count_only = gc::observed_ground_display(*snapshot(), 1, display_traits);
    assert(count_only.size() == 1 && count_only.front().count == 2);
    assert(!count_only.front().strongest && !count_only.front().hero);
    *actors = roots_and_payload;
    const auto expected = check(2002, {}); // Live payload health, ignoring deleted high-health hero.
    const auto immutable = snapshot();
    const auto canonical = immutable->canonical_bytes();
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter pool(workers);
        std::vector<std::vector<gc::ObservedGroundDisplay>> results(16);
        assert(pool.execute(results.size(), [&](std::size_t index) {
            results[index] = gc::observed_ground_display(*immutable, 1, display_traits);
        }));
        for (const auto& result : results) assert(result == expected);
        assert(immutable->canonical_bytes() == canonical);
    }
    traits[2001].named_hero = true; traits[2001].hero_rank = 9;
    traits[2004].named_hero = true; traits[2004].hero_rank = 2;
    check(2004, 2004); // First transport's named hero takes its hero branch, not its heavy payload.
    traits[2001].health = 250;
    check(2001, 2004); // Filter preference differs from the health winner.
    traits[2004].hero_rank = 9;
    check(2001, 2001); // Equal rank retains the first transport's hero.
    traits[2004].health = 250;
    check(2004, 2001); // Equal hero health replaces, independently of rank.
    traits[2002].named_hero = true; traits[2002].hero_rank = 20;
    check(2004, 2004); // Within a transport membership order, not actor ID/rank, chooses the named hero.
    traits[2002].named_hero = false;
    traits[2001].named_hero = traits[2004].named_hero = false;
    traits[1000].generic_hero = true; traits[1000].health = 300;
    check(1000, 1000);
    traits[1000].generic_hero = false;
    traits[3000] = {400, true, false, true, -3};
    actors->push_back({8301, 3000, 2, 101, 8101, false, false, 3000});
    movement->contents.push_back({8101, {{8301, 3000}}});
    check(3000, 3000); // Recursively contained named hero, not a template member.
    actors->back().delete_pending = true;
    check(2001, {}); // Deleted nested hero is excluded; ordinary equal health retains first.
    (*actors)[0].combat_role = gc::ActorCombatRole::ordinary;
    (*actors)[0].current_type = 4000;
    traits[4000] = {500, false, false, true, 25};
    check(4000, {}); // Direct ordinary actors use their current type, not original company art.
    (*actors)[0].combat_role = gc::ActorCombatRole::fleet;
    check(1000, {}); // A fleet container's health branch uses its original type.
    for (auto& player : setup.observer->players) player.default_intelligence = 0;
    for (auto& row : setup.observer->records) row.mask = 0;
    assert(gc::observed_ground_display(*snapshot(), 1, display_traits).empty());
    for (auto& player : setup.observer->players) player.default_intelligence = gc::bit(gc::Intelligence::ground_count);
    for (auto& row : setup.observer->records) row.mask = gc::bit(gc::Intelligence::ground_count);
    for (auto& row : setup.control->planets) row.surface_accessible = false;
    assert(gc::observed_ground_display(*snapshot(), 1, display_traits).empty());
}

void pause_preview_matches_published_policy_and_holds() {
    namespace gc = eawr::sim::galactic;
    using Action = eawr::presentation::GalacticPausedAction;
    const auto setup = synthetic_live_setup();
    for (unsigned mask = 0; mask != 8; ++mask) for (const auto depth : {0U, 1U, 2U}) {
        gc::FleetControlSetup control;
        control.pause = {mask & 1 ? gc::PausedAdmission::admit : gc::PausedAdmission::refuse,
            mask & 2 ? gc::PausedAdmission::admit : gc::PausedAdmission::refuse,
            mask & 4 ? gc::PausedAdmission::admit : gc::PausedAdmission::refuse};
        gc::GalacticClock clock; clock.pause_depth = depth;
        const std::vector<gc::Seat> seats{{gc::SeatId{1}, 1}, {gc::SeatId{2}, 1, gc::SeatKind::ai},
            {gc::SeatId{3}, 1, gc::SeatKind::human, 0, false}};
        const gc::GalacticSnapshot snapshot(0, clock, setup.players, setup.planets, setup.routes,
            setup.fleets, {}, {}, control, {}, {}, seats);
        const auto before = snapshot.canonical_bytes();
        for (const bool hold : {false, true}) for (unsigned kind = 0; kind != 4; ++kind) {
            const auto action = static_cast<Action>(kind);
            const bool expected = depth == 0 || (!hold && kind < 3 && (mask & (1U << kind)));
            assert(eawr::presentation::galactic_pause_allows(snapshot, gc::SeatId{1}, action, hold) == expected);
            for (const auto issuer : {2U, 3U, 99U})
                assert(eawr::presentation::galactic_pause_allows(snapshot, gc::SeatId{issuer}, action, hold) == (depth == 0));
        }
        assert(snapshot.canonical_bytes() == before); // Presentation never writes replay state.
    }
    gc::GalacticClock clock; clock.pause_depth = 1;
    const gc::GalacticSnapshot no_control(0, clock, setup.players, setup.planets, setup.routes, setup.fleets, {});
    assert(!eawr::presentation::galactic_pause_allows(no_control, gc::SeatId{1}, Action::fleet_move, false));
}

// WGCH-221: the slot release under both pause settings (the project's admit-all and retail's all-refuse).
void paused_slot_release_follows_the_pause_policy() {
    namespace gc = eawr::sim::galactic;
    using Order = eawr::presentation::GalacticSlotOrder;
    const auto setup = synthetic_live_setup();
    const std::vector<gc::Seat> seats{{gc::SeatId{1}, 1}};
    for (const bool admits : {true, false}) for (const auto depth : {0U, 1U}) {
        gc::FleetControlSetup control;
        if (admits) control.pause = gc::PausePolicy::admit_all();
        gc::GalacticClock clock; clock.pause_depth = depth;
        const gc::GalacticSnapshot snapshot(0, clock, setup.players, setup.planets, setup.routes,
            setup.fleets, {}, {}, control, {}, {}, seats);
        for (const bool hold : {false, true}) for (const bool stacked : {false, true}) {
            const auto allows = [&](Order order) {
                return eawr::presentation::galactic_slot_release_allows(snapshot, gc::SeatId{1}, order, stacked, hold);
            };
            const bool travels = depth == 0 || (admits && !hold);
            assert(allows(Order::move) == travels);
            assert(allows(Order::launch) == travels);
            assert(allows(Order::deploy_here) == (depth == 0)); // a deployment on the spot never runs during a pause
        }
    }
    // Each order reads its own entries: a move needs the movement entry, a launch the surface entry too, a stack the
    // management entry too.
    gc::FleetControlSetup movement_only;
    movement_only.pause = {gc::PausedAdmission::refuse, gc::PausedAdmission::refuse, gc::PausedAdmission::admit};
    gc::GalacticClock clock; clock.pause_depth = 1;
    const gc::GalacticSnapshot snapshot(0, clock, setup.players, setup.planets, setup.routes, setup.fleets, {}, {},
        movement_only, {}, {}, seats);
    const auto allows = [&](Order order, bool stacked) {
        return eawr::presentation::galactic_slot_release_allows(snapshot, gc::SeatId{1}, order, stacked, false);
    };
    assert(allows(Order::move, false));
    assert(!allows(Order::move, true));
    assert(!allows(Order::launch, false));
}

void paused_departure_is_transit_at_route_start_until_resume() {
    namespace gc = eawr::sim::galactic;
    auto setup = synthetic_live_setup();
    std::vector<gc::FleetDisplayType> traits;
    std::vector<gc::FleetDisplayVisibility> visibility;
    std::map<gc::TypeId, std::string> names;
    configure_fleet_hud_fixture(setup, 1, "fleet-drag", traits, visibility, names);
    setup.fleet_control->pause = gc::PausePolicy::admit_all();
    eawr::platform::LiveGameSession::Options options;
    options.pacing = eawr::platform::LiveGameSession::Pacing::driven;
    auto started = eawr::platform::LiveGameSession::start(setup, options);
    assert(started);
    auto game = std::move(started).value();
    const auto submit = [&](auto order, std::uint64_t tick) {
        game->submit(eawr::platform::LiveGameOrder{gc::SeatId{1}, order, {}});
        game->advance_to(tick);
        assert(reached(*game, tick));
    };
    submit(gc::PauseGalaxy{}, 1);
    submit(gc::MoveFleet{601, {101,102}, std::nullopt}, 2);
    assert(game->rejected_orders().empty());
    const auto paused = game->frame().latest;
    const auto fleet = std::find_if(paused->fleets().begin(), paused->fleets().end(), [](const auto& row) { return row.id == 601; });
    assert(fleet != paused->fleets().end() && !fleet->orbit && fleet->motion.transit);
    assert(eawr::presentation::galactic_departure_ready(*paused, *fleet));
    assert(paused->clock().galactic_frame == 0);
    const auto view = build_live_view(*paused, synthetic_galaxy(), 1, synthetic_neutral_owner,
        {}, {visibility, {}, false});
    assert(view.view);
    const auto marker = std::find_if(view.view->fleets.begin(), view.view->fleets.end(), [](const auto& row) { return row.fleet == 601; });
    assert(marker != view.view->fleets.end() && marker->transit && !marker->planet && marker->destination == 102);
    submit(gc::ResumeGalaxy{}, 3);
    // WGM-29 may spend the first service setting its heading, without translation.
    game->advance_to(4);
    assert(reached(*game, 4));
    const auto resumed = game->frame().latest;
    const auto moving = std::find_if(resumed->fleets().begin(), resumed->fleets().end(), [](const auto& row) { return row.id == 601; });
    assert(moving != resumed->fleets().end());
    assert(!eawr::presentation::galactic_departure_ready(*resumed, *moving));
    assert(moving->motion.position != fleet->motion.position);
    submit(gc::PauseGalaxy{}, 5);
    const auto repaused = game->frame().latest;
    const auto underway = std::find_if(repaused->fleets().begin(), repaused->fleets().end(), [](const auto& row) { return row.id == 601; });
    assert(underway != repaused->fleets().end());
    assert(!eawr::presentation::galactic_departure_ready(*repaused, *underway));
    game->stop();
}

void planet_bonus_metadata_survives_view_projection() {
    auto metadata = synthetic_galaxy();
    metadata.planets.front().name = "ArbitraryModPlanet";
    metadata.planets.front().ability = {"KEY_A", "KEY_B", "mod_bonus.tga", "Authored title",
        "Authored body", "Popup title", "Popup body"};
    const auto view = build_view(metadata, 1);
    assert(view.view);
    const auto planet = std::find_if(view.view->planets.begin(), view.view->planets.end(),
        [&](const auto& row) { return row.id == metadata.planets.front().id; });
    assert(planet != view.view->planets.end());
    assert(planet->name == "ArbitraryModPlanet" && planet->ability.name_key == "KEY_A");
    assert(planet->ability.icon == "mod_bonus.tga" && planet->ability.title == "Popup title"
        && planet->ability.description == "Popup body");
    const auto setup = synthetic_live_setup();
    const eawr::sim::galactic::GalacticSnapshot snapshot(1, {}, setup.players, setup.planets,
        setup.routes, setup.fleets, {});
    const auto live = build_live_view(snapshot, metadata, 1, synthetic_neutral_owner);
    assert(live.view);
    const auto projected = std::find_if(live.view->planets.begin(), live.view->planets.end(),
        [&](const auto& row) { return row.id == metadata.planets.front().id; });
    assert(projected != live.view->planets.end() && projected->ability.title == "Popup title"
        && projected->ability.description_key == "KEY_B");
}

// #10492: the synthetic galaxy publishes no observer, so nothing decides which fleets are known. Only the fixture flag
// draws them; a snapshot without an observer stays empty without it, and an observer keeps its filter with it.
void synthetic_fleets_draw_without_an_observer_only_for_the_fixture() {
    namespace gc = eawr::sim::galactic;
    auto setup = synthetic_live_setup();
    const auto metadata = synthetic_galaxy();
    const gc::GalacticSnapshot unobserved(1, {}, setup.players, setup.planets, setup.routes, setup.fleets, {});
    assert(!unobserved.observer());
    const auto hidden = build_live_view(unobserved, metadata, 1, synthetic_neutral_owner);
    assert(hidden.view && hidden.view->fleets.empty());
    FleetMapVisibility fixture;
    fixture.unobserved_fixture = true;
    const auto drawn = build_live_view(unobserved, metadata, 1, synthetic_neutral_owner, {}, fixture);
    assert(drawn.view && drawn.view->fleets.size() == 6);
    std::size_t fleets = 0, members = 0, setup_members = 0; // a marker groups the fleets of one owner at one planet
    for (const auto& marker : drawn.view->fleets) { fleets += marker.fleets; members += marker.members; }
    for (const auto& fleet : setup.fleets) setup_members += fleet.members.size();
    assert(fleets == setup.fleets.size() && members == setup_members);
    const gc::GalacticSnapshot observed(1, {}, setup.players, setup.planets, setup.routes, setup.fleets,
        {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, gc::ObserverSetup{});
    assert(observed.observer());
    const auto filtered = build_live_view(observed, metadata, 1, synthetic_neutral_owner, {}, fixture);
    assert(filtered.view && filtered.view->fleets.empty());
}

// #7187 / WGCH-143: a destroyed planet is drawn with the destroyed-state model its type authors; an intact planet, and a
// destroyed planet whose type authors none (it is the asteroid field already), keep the ordinary model.
void destroyed_planet_selects_its_authored_destroyed_model() {
    namespace gc = eawr::sim::galactic;
    auto setup = synthetic_live_setup();
    configure_synthetic_hud_clock(setup);
    std::vector<gc::FleetDisplayType> traits;
    std::vector<gc::FleetDisplayVisibility> visibility;
    std::map<gc::TypeId, std::string> names;
    configure_ground_fixture(setup, 1, "ground-count", traits, visibility, names);
    auto metadata = synthetic_galaxy();
    for (auto& planet : metadata.planets) { planet.model = "data/art/models/planet_" + std::to_string(planet.id) + ".alo"; planet.destroyed_model.clear(); }
    metadata.planets[0].destroyed_model = "data/art/models/field.alo";
    metadata.planets[1].destroyed_model = "data/art/models/field.alo";
    const auto id_a = metadata.planets[0].id, id_b = metadata.planets[1].id;
    for (const bool destroy_second : {false, true}) {
        auto copy = setup;
        for (auto& row : copy.control->planets) if (row.planet == id_a || (destroy_second && row.planet == id_b)) row.destroyed = true;
        const gc::GalacticSnapshot snapshot(0, {}, copy.players, copy.planets, copy.routes, copy.fleets,
            {}, {}, copy.fleet_control, {}, {}, {}, {}, {}, copy.control, {}, {}, copy.observer);
        const auto view = build_live_view(snapshot, metadata, 1, synthetic_neutral_owner);
        assert(view.view);
        const auto model_of = [&](const ObjectId id) {
            const auto row = std::find_if(view.view->planets.begin(), view.view->planets.end(), [&](const auto& item) { return item.id == id; });
            assert(row != view.view->planets.end());
            return row->model;
        };
        assert(model_of(id_a) == "data/art/models/field.alo");
        assert(model_of(id_b) == (destroy_second ? "data/art/models/field.alo" : metadata.planets[1].model));
        for (const auto& planet : metadata.planets)
            if (planet.id != id_a && planet.id != id_b) assert(model_of(planet.id) == planet.model);
        // A planet type that authors no destroyed model keeps its own even when destroyed.
        metadata.planets[0].destroyed_model.clear();
        const auto kept = build_live_view(snapshot, metadata, 1, synthetic_neutral_owner);
        assert(kept.view);
        assert(std::find_if(kept.view->planets.begin(), kept.view->planets.end(), [&](const auto& item) {
            return item.id == id_a && item.model == metadata.planets[0].model; }) != kept.view->planets.end());
        metadata.planets[0].destroyed_model = "data/art/models/field.alo";
    }
}

void corruption_attachment_edges_and_events_follow_admitted_facts() {
    GalaxyView view;
    view.local.seat = 1;
    PlanetView a; a.id = 101; a.position = {1, 2, 3};
    PlanetView b; b.id = 102;
    view.planets = {a, b};
    RouteView route; route.from = a.id; route.to = b.id;
    view.routes = {route, route}; // No duplicate particles on duplicate routes.
    CorruptionPublication facts;
    facts.seat = 1;
    CorruptionPlanetFact first;
    first.planet = a.id; first.corrupted = true; first.particle_type = "particle-a";
    CorruptionPlanetFact second = first; second.planet = b.id;
    facts.planets = {first, second};
    CorruptionVisuals visuals;
    visuals.update(view, facts);
    assert(visuals.attachments.size() == 2 && visuals.connections.size() == 1);
    assert(!visuals.connections[0].path);
    const auto generation = visuals.attachments[0].generation;
    facts.planets[0].brightness = 0.3F;
    visuals.update(view, facts);
    assert(visuals.attachments[0].generation == generation);
    assert(visuals.attachments[0].fact.brightness == 0.3F);
    facts.planets[0].particle_type = "particle-b";
    visuals.update(view, facts);
    assert(visuals.attachments[0].generation != generation);
    assert((visuals.attachments[0].position == Vec3{1, 2, 3}));
    facts.planets[0].corrupted = false;
    facts.planets[0].transitioning = true;
    facts.planets[0].increasing = true;
    visuals.update(view, facts);
    assert(visuals.attachments.size() == 2 && visuals.connections.size() == 1);
    assert(visuals.connections[0].path);
    facts.planets[0].corrupted = true;
    visuals.update(view, facts);
    assert(visuals.connections.size() == 2); // Settled neighbour adds a line as well.
    facts.planets[0].transitioning = false;
    visuals.update(view, facts);
    assert(visuals.connections.size() == 1 && !visuals.connections[0].path);
    facts.planets[0].corrupted = false; facts.planets[0].increasing = false;
    visuals.update(view, facts);
    assert(visuals.attachments.size() == 1 && visuals.connections.empty());
    facts.effects = {{1, a.id, GalacticEffectKind::sabotage, "explosion", {}, {}, {}},
        {2, b.id, GalacticEffectKind::planet_destruction, "explosion", {}, {}, {}},
        {3, b.id, GalacticEffectKind::superweapon_hack, "hack", {}, {}, {}}};
    visuals.update(view, facts);
    assert(visuals.one_shots.size() == 3);
    visuals.update(view, facts);
    assert(visuals.one_shots.empty());
    facts.seat = 2;
    visuals.update(view, facts);
    assert(visuals.attachments.empty() && visuals.connections.empty() && visuals.one_shots.empty());
    facts.seat = 1; facts.planets.clear(); facts.effects.clear();
    visuals.update(view, facts);
    assert(visuals.attachments.empty()); // Unpublished state never supplies a guessed particle.
}

// WGP-22/50 (legacy #3888): a carried-out sabotage or super weapon hack leaves its authored effect on the planet, once.
void ability_map_effects() {
    using Notice = eawr::sim::galactic::GalacticFeedbackNotice;
    using Ability = eawr::sim::galactic::AbilityKind;
    const AbilityEffectTypes types{"Mod_Sabotage", "Mod_Hack"};
    const auto notice = [](const Ability ability, const std::uint32_t player, const eawr::sim::galactic::PlanetId planet) {
        Notice row{}; row.kind = Notice::Kind::ability_effect; row.ability = ability; row.player = player; row.planet = planet;
        return row;
    };
    const auto sabotage = ability_effect(notice(Ability::structure_sabotage, 1, 7), 1, types);
    assert(sabotage && sabotage->kind == GalacticEffectKind::sabotage && sabotage->particle_type == "Mod_Sabotage");
    const auto hack = ability_effect(notice(Ability::superweapon_hack, 1, 7), 1, types);
    assert(hack && hack->kind == GalacticEffectKind::superweapon_hack && hack->particle_type == "Mod_Hack");
    assert(!ability_effect(notice(Ability::structure_sabotage, 2, 7), 1, types)); // addressed to another player's map
    assert(!ability_effect(notice(Ability::structure_sabotage, 1, 0), 1, types)); // no planet
    for (const auto other : {Ability::technology_theft, Ability::credit_siphon, Ability::corruption}) // abilities without a map effect
        assert(!ability_effect(notice(other, 1, 7), 1, types));
    for (const auto other : {Notice::Kind::sabotage_success, Notice::Kind::hack_success, Notice::Kind::planet_destroyed})
        assert(!ability_effect({other, 1, 7}, 1, types)); // the cue notices show nothing
    assert(!ability_effect(notice(Ability::structure_sabotage, 1, 7), 1, {})); // a mod that authors none
    assert(!ability_effect(notice(Ability::superweapon_hack, 1, 7), 1, {}));
}

void corruption_parameters_and_retained_pairs() {
    using namespace eawr::sim::galactic;
    corruption_fixture::Transition transition;
    transition.start = 10; transition.end = 30;
    assert(corruption_fraction(transition, 5) == 0 && corruption_fraction(transition, 10) == 0);
    assert(corruption_fraction(transition, 20) == 0.5F && corruption_fraction(transition, 100) == 1);
    transition.end = 0; assert(corruption_fraction(transition, 20) == 1);
    transition.end = transition.start; assert(corruption_fraction(transition, 0) == 1);
    transition.end = 9; assert(corruption_fraction(transition, 100) == 0);
    CorruptionParameters parameters;
    parameters.brightness = {0.2F, 1.4F}; parameters.scale = {2, 4}; parameters.energy = {0, 0.8F};
    CorruptionPlanetFact fact; fact.target_nonempty = true; fact.fraction = 0.25F;
    configure_corruption(fact, parameters);
    assert(same(*fact.brightness, 0.5F) && same(*fact.scale, 2.5F) && same(*fact.energy, 0.2F));
    fact.source_nonempty = true; fact.target_nonempty = false; fact.fraction = 0.75F;
    configure_corruption(fact, parameters);
    assert(same(*fact.brightness, 0.5F) && same(*fact.scale, 2.5F));
    CorruptionStyle style; style.path_colour = {37, 53, 11, 0};
    fact.transitioning = true; fact.fraction = 0.5F;
    const auto colour = corruption_path_colour(style, fact);
    assert(same(colour[0], 18.0F/255) && same(colour[1], 26.0F/255) && same(colour[2], 5.0F/255) && colour[3] == 1);
    style.radius = 5; style.endpoint_offset = 17;
    const auto geometry = corruption_line_geometry({0,0,0}, {100,0,0}, style);
    assert(geometry && geometry->origin.x == 17 && geometry->height == 66 && geometry->z.x == 1);
    assert(!corruption_line_geometry({0,0,0}, {30,0,0}, style));
    assert(!corruption_line_geometry({0,0,0}, {0,0,0}, style));
    style.endpoint_offset = -17;
    const auto extended = corruption_line_geometry({0,0,0}, {100,0,0}, style);
    assert(extended && extended->origin.x == -17 && extended->height == 134);
    CorruptionLineGrowth growth;
    assert(growth.service(10, 7) == 0);
    assert(growth.service(10, 7) == 0); // A second drawn frame is not a logical update.
    assert(same(growth.service(11, 7), 1.0F/210));
    assert(same(growth.service(115, 7), 0.5F));
    assert(same(growth.service(1000, 7), 1));
    CorruptionLineGrowth overshoot;
    assert(overshoot.service(0, 0.1F) == 0);
    assert(same(overshoot.service(1, 0.1F), 1.0F/3));
    CorruptionLineGrowth short_growth;
    assert(short_growth.service(0, 0.02F) == 0);
    assert(short_growth.service(1, 0.02F) > 1); // Submit the preceding overshoot, then clamp.
    assert(short_growth.service(2, 0.02F) == 1);
    GalaxyView view; view.local.seat = 1;
    PlanetView a; a.id = 1; PlanetView b; b.id = 2; view.planets = {a, b};
    RouteView route; route.from = 2; route.to = 1; view.routes = {route};
    CorruptionPublication publication; publication.seat = 1;
    CorruptionPlanetFact one; one.planet = 1; one.corrupted = true; one.particle_type = "mod";
    auto two = one; two.planet = 2; publication.planets = {one, two};
    CorruptionVisuals visuals; visuals.update(view, publication);
    assert(visuals.connections.size() == 1);
    const auto line = visuals.connections.front();
    const auto attachment_generation = visuals.attachments.front().generation;
    view.local.player = 2; visuals.update(view, publication);
    assert(visuals.attachments.front().generation > attachment_generation);
    assert(visuals.connections.front().generation != line.generation);
    const auto retained = visuals.connections.front();
    publication.planets[0].transitioning = publication.planets[1].transitioning = true;
    visuals.update(view, publication);
    assert(visuals.connections.size() == 1 && visuals.connections.front() == retained);
    publication.planets[1].corrupted = false;
    visuals.update(view, publication);
    assert(visuals.connections.empty()); // Both reciprocal records remove the one emitter.
    visuals.reset(); visuals.update(view, publication);
    assert(visuals.connections.empty());
}

void corruption_projection_rejects_undiscovered_and_other_observers() {
    auto setup = synthetic_live_setup();
    setup.observer.emplace();
    auto& observer = *setup.observer;
    observer.human_observers = {1}; observer.solo_reference_human = 1;
    observer.players.push_back({1, false, false, 0, 0, {}});
    for (const auto& planet : setup.planets) {
        eawr::sim::galactic::ObserverPlanet row; row.planet = planet.id; row.corrupted = true;
        observer.planets.push_back(row);
        observer.records.push_back({1, planet.id, planet.id == 101});
    }
    const eawr::sim::galactic::GalacticSnapshot snapshot(10, {}, setup.players,
        setup.planets, setup.routes, setup.fleets, {}, {}, {}, {}, {}, {},
        {}, {}, {}, {}, {}, setup.observer);
    auto view = *build_view(synthetic_galaxy(), 1).view;
    const auto bytes = snapshot.canonical_bytes();
    const auto admitted = observed_corruption(snapshot, view, "authored-particle");
    assert(admitted.planets.size() == 1 && admitted.planets[0].planet == 101);
    assert(admitted.planets[0].corrupted && admitted.planets[0].particle_type == "authored-particle");
    view.local.player = 2;
    assert(observed_corruption(snapshot, view, "authored-particle").planets.empty());
    assert(snapshot.canonical_bytes() == bytes);
}

// WGP-20 / WGM-16: corruption links follow the planet graph, which joins every pair within the authored movement distance
// as well as every routed pair, so two nearby corrupted planets are linked without a drawn lane.
void corruption_links_follow_the_planet_graph_not_only_drawn_routes() {
    GalaxyView view; view.local.seat = 1;
    const auto planet = [](const ObjectId id, const float x) {
        PlanetView value; value.id = id; value.position = {x, 0, 0}; return value;
    };
    view.planets = {planet(1, 0), planet(2, 60), planet(3, 400), planet(4, 470)};
    CorruptionPublication publication; publication.seat = 1;
    for (const ObjectId id : {1U, 2U, 3U, 4U}) {
        CorruptionPlanetFact fact; fact.planet = id; fact.corrupted = true; fact.particle_type = "particle";
        publication.planets.push_back(fact);
    }
    const auto pairs = [](const CorruptionVisuals& visuals) {
        std::set<std::pair<ObjectId, ObjectId>> result;
        for (const auto& line : visuals.connections)
            result.emplace(std::min(line.from, line.to), std::max(line.from, line.to));
        return result;
    };
    using Pairs = std::set<std::pair<ObjectId, ObjectId>>;
    // No distance and no route: nothing is linked (the earlier route-only rule).
    CorruptionVisuals none; none.update(view, publication);
    assert(none.connections.empty());
    // With the authored limit, the two close pairs link and no far pair does; a pair exactly at the limit counts (at most).
    CorruptionVisuals near; near.update(view, publication, 100.0);
    assert((pairs(near) == Pairs{{1, 2}, {3, 4}}));
    assert(near.work().pair_tests == 6 && near.work().adjacency_rebuilds == 1);
    CorruptionVisuals exact; exact.update(view, publication, 60.0);
    assert((pairs(exact) == Pairs{{1, 2}}));
    // A route joins planets beyond the limit, and a pair that is both close and routed is one link.
    RouteView far; far.from = 2; far.to = 3;
    RouteView both; both.from = 1; both.to = 2;
    view.routes = {far, both};
    CorruptionVisuals routed; routed.update(view, publication, 100.0);
    assert((pairs(routed) == Pairs{{1, 2}, {2, 3}, {3, 4}}));
    assert(routed.connections.size() == 3);
    // The pair test reruns only when the planets, routes or limit change, never per presented frame.
    routed.update(view, publication, 100.0);
    assert(routed.work().adjacency_rebuilds == 0 && routed.work().pair_tests == 0);
    routed.update(view, publication, 70.0);
    assert(routed.work().adjacency_rebuilds == 1 && routed.work().pair_tests == 6);
    view.planets[1].position = {500, 0, 0};
    routed.update(view, publication, 70.0);
    assert(routed.work().adjacency_rebuilds == 1);
    // A neighbour that is not corrupted gets no settled line, however near it is.
    publication.planets[1].corrupted = false;
    CorruptionVisuals partial; partial.update(view, publication, 1000.0);
    assert(!partial.connections.empty());
    for (const auto& line : partial.connections) assert(line.from != 2 && line.to != 2);
}

void corruption_connection_work_follows_edges() {
    for (const ObjectId count : {32U, 1024U}) {
        GalaxyView view; view.local.seat = 1;
        CorruptionPublication publication; publication.seat = 1;
        for (ObjectId id = 1; id <= count; ++id) {
            PlanetView planet; planet.id = id; view.planets.push_back(planet);
            CorruptionPlanetFact fact; fact.planet = id; fact.transitioning = fact.increasing = true;
            publication.planets.push_back(fact);
            if (id > 1) { RouteView route; route.from = id-1; route.to = id; view.routes.push_back(route); }
        }
        CorruptionVisuals visuals;
        for (int repeat = 0; repeat < 2; ++repeat) {
            visuals.update(view, publication);
            assert(visuals.connections.size() == count-1);
            assert(visuals.work().route_visits == view.routes.size());
            assert(visuals.work().neighbor_visits == 2*view.routes.size());
            assert(visuals.work().adjacency_rebuilds == (repeat == 0 ? 1U : 0U));
        }
        view.routes.pop_back();
        visuals.update(view, publication);
        assert(visuals.work().adjacency_rebuilds == 1 && visuals.connections.size() == count-2);
    }
}

void transit_fixture_moves_before_repausing() {
    auto setup = synthetic_live_setup();
    std::vector<eawr::sim::galactic::FleetDisplayType> traits;
    std::vector<eawr::sim::galactic::FleetDisplayVisibility> visibility;
    std::map<eawr::sim::galactic::TypeId, std::string> names;
    configure_fleet_hud_fixture(setup, 1, "fleet-transit", traits, visibility, names);
    eawr::platform::LiveGameSession::Options options;
    options.pacing = eawr::platform::LiveGameSession::Pacing::driven;
    auto started = eawr::platform::LiveGameSession::start(setup, options);
    assert(started);
    auto game = std::move(started).value();
    game->submit(eawr::platform::LiveGameOrder{eawr::sim::SeatId{1}, eawr::sim::galactic::PauseGalaxy{}, {}});
    game->advance_to(1);
    assert(reached(*game, 1));
    game->submit(eawr::platform::LiveGameOrder{eawr::sim::SeatId{1}, eawr::sim::galactic::ResumeGalaxy{}, {}});
    game->advance_to(2);
    assert(reached(*game, 2));
    assert(game->frame().latest->clock().pause_depth == 0);
    const auto target = game->frame().session_tick + 1;
    game->submit(eawr::platform::LiveGameOrder{eawr::sim::SeatId{1},
        eawr::sim::galactic::MoveFleet{601, {101,102}, std::nullopt}, {}});
    game->advance_to(target);
    assert(reached(*game, target));
    game->submit(eawr::platform::LiveGameOrder{eawr::sim::SeatId{1}, eawr::sim::galactic::PauseGalaxy{}, {}});
    game->advance_to(target + 1);
    assert(reached(*game, target + 1));
    const auto frame = game->frame();
    assert(frame.session_tick == target + 1 && frame.latest->clock().pause_depth == 1);
    assert(game->rejected_orders().empty());
    const auto moving = std::find_if(frame.latest->fleets().begin(), frame.latest->fleets().end(),
        [](const auto& fleet) { return fleet.id == 601; });
    assert(moving != frame.latest->fleets().end() && moving->motion.transit);
    const auto view = build_live_view(*frame.latest, synthetic_galaxy(), 1, synthetic_neutral_owner,
        {}, {visibility, {}, false});
    assert(view.view && std::any_of(view.view->fleets.begin(), view.view->fleets.end(),
        [](const auto& fleet) { return fleet.fleet == 601 && fleet.transit && fleet.destination == 102; }));
    game->stop();
}

void live_transit_overrides_orbit_and_synthetic_interpolation() {
    auto setup = synthetic_live_setup();
    const auto whole = [](std::int64_t value) { return eawr::sim::math::Fixed::from_raw(value * eawr::sim::math::Fixed::scale); };
    auto& motion = setup.fleets.front().motion;
    motion.position = {whole(-37), whole(22), whole(180)};
    motion.facing = {whole(1), whole(2), whole(0)};
    motion.transit.emplace(); motion.transit->path = {101,102,104}; motion.transit->hop = 1;
    setup.observer.emplace();
    setup.observer->human_observers = {1}; setup.observer->solo_reference_human = 1;
    setup.observer->players.push_back({1,false,false,0,0,{}});
    setup.observer->types.push_back({1,false,false,false});
    for (const auto& planet : setup.planets) {
        eawr::sim::galactic::ObserverPlanet row; row.planet = planet.id;
        setup.observer->planets.push_back(row);
        setup.observer->records.push_back({1,planet.id,true});
    }
    const eawr::sim::galactic::GalacticSnapshot snapshot(10, {}, setup.players,
        setup.planets, setup.routes, setup.fleets, {},
        {}, {}, {}, {}, {}, // movement/control/seat publication inputs
        {}, {}, {}, {}, {}, setup.observer);
    const auto view = build_live_view(snapshot, synthetic_galaxy(), 1, synthetic_neutral_owner,
        {}, {live_fleet_visibility(snapshot), {}, false});
    assert(view.view);
    const auto moving = std::find_if(view.view->fleets.begin(), view.view->fleets.end(),
        [](const auto& fleet) { return fleet.fleet == 301; });
    assert(moving != view.view->fleets.end() && moving->transit && moving->planet == 0);
    assert(moving->destination == 104 && moving->position.x == -37 && moving->position.y == 22 && moving->position.z == 180);
    assert(moving->facing.x == 1 && moving->facing.y == 2 && moving->facing.z == 0);
    assert(std::any_of(view.view->fleets.begin(), view.view->fleets.end(),
        [](const auto& fleet) { return fleet.fleet == 302 && !fleet.transit && fleet.planet == 101; }));
}

// WGUI-31/32/110/111: range and path context of the local observer's transit reveal.
void transit_reveal_range_and_path_context() {
    const RevealCandidate vader{{0, 0, 0}, 75};
    const RevealCandidate scanner{{500, 0, 0}, 0};
    const auto discovered = [](std::uint64_t planet) { return planet == 11 || planet == 21; };
    std::vector<RevealTransit> fleets;
    fleets.push_back({1, {74.9, 0, 0}, false, 0, 11, 12});   // human, previous discovered, in range
    fleets.push_back({2, {75, 0, 0}, false, 0, 11, 12});     // exactly at range: strict, hidden
    fleets.push_back({3, {0, 40, 60}, false, 0, 12, 13});    // 3D distance 72.1 in range, no known path planet
    fleets.push_back({4, {10, 0, 0}, true, 21, 12, 13});     // AI: enroute discovered
    fleets.push_back({5, {10, 0, 0}, true, 22, 11, 21});     // AI: enroute undiscovered, path planets ignored
    fleets.push_back({6, {500, 0, 0}, false, 0, 11, 21});    // only a zero-range candidate covers it
    fleets.push_back({7, {10, 0, 0}, false, 0, 0, 21});      // human, next discovered
    const std::vector<RevealCandidate> candidates{scanner, vader};
    const auto rows = transit_reveal(fleets, candidates, discovered);
    assert(rows.size() == fleets.size());
    const std::vector<bool> expected{true, false, false, true, false, false, true};
    for (std::size_t index = 0; index < rows.size(); ++index)
        assert(rows[index].fleet == fleets[index].fleet && rows[index].visible == expected[index]);
    assert(!within_reveal_range({0, 0, 0}, {0, 0, 0}, 0)); // WGUI-110: zero range reveals nothing, even coincident
    assert(within_reveal_range({0, 0, 0}, {0, 0, 1}, 1.0000001) && !within_reveal_range({0, 0, 0}, {0, 0, 1}, 1));
    assert(transit_reveal(fleets, {}, discovered).size() == fleets.size()); // no candidate: rows, all hidden
    for (const auto& row : transit_reveal(fleets, {}, discovered)) assert(!row.visible);

    // A production-built Vader fleet orbits planet P at (500,0,0) with its travel position still unset (0,0,0): the
    // candidate sits at P, so an enemy passing P is revealed and one passing the galaxy origin is not.
    const RevealPoint unset{0, 0, 0}, planet{500, 0, 0};
    const auto orbiting = fleet_reveal_point(false, unset, planet);
    assert(orbiting.x == 500 && orbiting.y == 0 && orbiting.z == 0);
    const auto moving = fleet_reveal_point(true, {250, 5, 0}, planet); // in transit: the travel position
    assert(moving.x == 250 && moving.y == 5);
    const auto lost = fleet_reveal_point(false, {7, 0, 0}, std::nullopt); // orbit planet unknown: the travel position
    assert(lost.x == 7);
    const std::vector<RevealTransit> passing{{8, {520, 0, 0}, false, 0, 11, 12}, {9, {10, 0, 0}, false, 0, 11, 12}};
    const auto produced = transit_reveal(passing, std::vector<RevealCandidate>{{orbiting, 75}}, discovered);
    assert(produced.size() == 2 && produced[0].visible && !produced[1].visible);
}
void live_fleets_follow_observer_presence_and_transit_visibility() {
    namespace gc = eawr::sim::galactic;
    auto setup = synthetic_live_setup();
    std::vector<gc::FleetDisplayType> display;
    std::vector<gc::FleetDisplayVisibility> sight;
    std::map<gc::TypeId, std::string> names;
    configure_fleet_hud_fixture(setup, 1, "fleet-presence", display, sight, names);
    setup.fleets.push_back({605,2,103,{{7010,1000}}});
    const auto snapshot = [&] {
        return gc::GalacticSnapshot(10, {}, setup.players, setup.planets, setup.routes, setup.fleets,
            {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, setup.observer);
    };
    const auto has = [](const GalaxyView& view, ObjectId id) {
        return std::any_of(view.fleets.begin(), view.fleets.end(),
            [id](const auto& row) { return row.fleet == id; });
    };
    const auto orbit = snapshot();
    const auto before = orbit.canonical_bytes();
    const auto view = build_live_view(orbit, synthetic_galaxy(), 2, synthetic_neutral_owner,
        {}, {sight, {}, false}); // coop seat 2 commands player 1
    assert(view.view && has(*view.view, 601) && has(*view.view, 603));
    assert(!has(*view.view, 604) && !has(*view.view, 605));
    const auto enemy = std::find_if(view.view->fleets.begin(), view.view->fleets.end(),
        [](const auto& row) { return row.fleet == 603; });
    assert(enemy->members == 0); // presence alone never publishes a count
    assert(orbit.canonical_bytes() == before);
    // The console names the map's own set (gc-list-fleets-fog-1209): every fleet a marker stands for, nothing the map hides.
    const auto shown_ids = [](const GalaxyView& map) {
        std::vector<ObjectId> ids;
        for (const auto& row : map.shown_fleets) ids.push_back(row.fleet);
        return ids;
    };
    const auto contains = [&](const GalaxyView& map, ObjectId id) {
        const auto ids = shown_ids(map);
        return std::find(ids.begin(), ids.end(), id) != ids.end();
    };
    const auto marker_fleets = [](const GalaxyView& map) {
        std::size_t total = 0;
        for (const auto& row : map.fleets) total += row.fleets;
        return total;
    };
    assert(contains(*view.view, 601) && contains(*view.view, 603));
    assert(!contains(*view.view, 604) && !contains(*view.view, 605)); // stealthed and fogged enemy fleets: not listed
    assert(marker_fleets(*view.view) == view.view->shown_fleets.size());
    assert(std::is_sorted(view.view->shown_fleets.begin(), view.view->shown_fleets.end(),
        [](const auto& a, const auto& b) { return a.fleet < b.fleet; }));
    for (const auto& row : view.view->shown_fleets) { // #10012: the planet the map shows it at, and only a count the map knows
        const auto fleet = std::find_if(setup.fleets.begin(), setup.fleets.end(), [&](const auto& item) { return item.id == row.fleet; });
        assert(fleet != setup.fleets.end() && row.orbit == std::optional<ObjectId>(fleet->orbit));
        assert(row.members == (row.fleet == 603 ? 0U : fleet->members.size()));
    }
    {
        // An empty own fleet is a hidden object: the map groups it into its orbit marker, the console never names it.
        auto hidden = setup;
        hidden.fleets.push_back({608, 1, 101, {}});
        const gc::GalacticSnapshot with_empty(10, {}, hidden.players, hidden.planets, hidden.routes, hidden.fleets,
            {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, hidden.observer);
        const auto grouped = build_live_view(with_empty, synthetic_galaxy(), 2, synthetic_neutral_owner, {}, {sight, {}, false});
        assert(grouped.view && !contains(*grouped.view, 608) && contains(*grouped.view, 601));
        assert(marker_fleets(*grouped.view) == grouped.view->shown_fleets.size() + 1);
    }
    const auto live_sight = live_fleet_visibility(orbit);
    const auto cards = gc::observed_fleets(orbit, 1, display, 8, live_sight);
    assert(std::any_of(cards.cards.begin(), cards.cards.end(), [](const auto& row) { return row.fleet == 601; }));
    assert(std::any_of(cards.presence.begin(), cards.presence.end(), [](const auto& row) { return row.planet == 103; }));
    // WGUI-06: undiscovered planet 103 is currently visible, independently of discovery.
    assert(build_live_view(orbit, synthetic_galaxy(), 1, synthetic_neutral_owner).view->fleets.empty());
    assert(build_live_view(orbit, synthetic_galaxy(), 3, synthetic_neutral_owner,
        {}, {live_sight, {}, false}).view->fleets.empty()); // no foreign observer projection

    for (auto& planet : setup.planets) if (planet.id == 102) planet.owner = 2;
    for (auto& fleet : setup.fleets) if (fleet.id == 603) fleet.members = {{7005,1000}};
    setup.fleets.push_back({606,2,101,{{7011,1003}}});
    setup.fleets.push_back({607,2,102,{{7012,1000}}});
    setup.observer->types.back().stealth_object = true; // superweapon bypasses stealth
    for (auto& fleet : setup.fleets) {
        fleet.motion.transit.emplace();
        fleet.motion.transit->path = fleet.id == 607 ? std::vector<gc::PlanetId>{102,101}
            : std::vector<gc::PlanetId>{101,102};
    }
    const auto moving = snapshot();
    const std::array<TransitVisibility,3> transit{{{603,true},{604,true},{605,false}}};
    const auto projected = build_live_view(moving, synthetic_galaxy(), 1, synthetic_neutral_owner,
        {}, {sight, transit, false});
    assert(projected.view && has(*projected.view, 601) && has(*projected.view, 602));
    assert(has(*projected.view, 603) && !has(*projected.view, 604) && !has(*projected.view, 605));
    assert(has(*projected.view, 606) && has(*projected.view, 607));
    assert(std::all_of(projected.view->fleets.begin(), projected.view->fleets.end(), [](const auto& row) { return row.transit; }));
    const auto missing = build_live_view(moving, synthetic_galaxy(), 1, synthetic_neutral_owner,
        {}, {sight, {}, false});
    assert(missing.view && !has(*missing.view, 603) && !has(*missing.view, 605));
    const auto all = build_live_view(moving, synthetic_galaxy(), 1, synthetic_neutral_owner,
        {}, {sight, {}, true});
    assert(all.view && has(*all.view, 604) && has(*all.view, 605));
}

// #3931: the reveal flag is a draw-only observer swap. It shows a stealthed and a fogged
// enemy fleet and their counts, and leaves the truth publication (what commands read and
// what the simulation, saves and digests are made of) untouched.
void galaxy_reveal_is_a_draw_only_omniscient_view() {
    namespace gc = eawr::sim::galactic;
    auto setup = synthetic_live_setup();
    std::vector<gc::FleetDisplayType> display;
    std::vector<gc::FleetDisplayVisibility> sight;
    std::map<gc::TypeId, std::string> names;
    configure_fleet_hud_fixture(setup, 1, "fleet-presence", display, sight, names);
    setup.fleets.push_back({605,2,103,{{7010,1000}}}); // enemy fleet in the undiscovered system
    // The AI faction (player 2) is building a Star Destroyer, half done, over planet 102.
    const auto whole = [](std::int64_t value) { return eawr::sim::math::Fixed::from_raw(value * eawr::sim::math::Fixed::scale); };
    gc::ProductionSetup production;
    production.maximum_human_queue = 5;
    gc::PlanetProduction enemy_production;
    enemy_production.planet = 102;
    enemy_production.surface_accessible = true;
    gc::ProductionEntry queued;
    queued.type = 1000; queued.builder = 2; queued.build_id = 9001;
    queued.full_seconds = whole(60); queued.last_remaining = whole(30);
    enemy_production.queues[1].push_back(queued);
    production.planets.push_back(enemy_production);
    const std::shared_ptr<const gc::GalacticSnapshot> truth(new gc::GalacticSnapshot(10, {}, setup.players,
        setup.planets, setup.routes, setup.fleets, {}, {}, {}, {}, {}, {}, {}, production, {}, {}, {}, setup.observer));
    const auto bytes = truth->canonical_bytes();
    const auto digest = truth->sha256();
    const auto observer_before = *truth->observer();
    const auto observations_before = std::vector<gc::ObservedPlanet>(truth->observations().begin(), truth->observations().end());
    const auto has = [](const GalaxyView& view, ObjectId id) {
        return std::any_of(view.fleets.begin(), view.fleets.end(), [id](const auto& row) { return row.fleet == id; });
    };
    const auto members = [](const GalaxyView& view, ObjectId id) {
        const auto row = std::find_if(view.fleets.begin(), view.fleets.end(), [id](const auto& item) { return item.fleet == id; });
        return row == view.fleets.end() ? std::uint32_t{999} : row->members;
    };

    // Retail fog: the enemy fleet in the unexplored system, the stealthed one and every enemy count stay hidden.
    const auto fogged = build_live_view(*truth, synthetic_galaxy(), 1, synthetic_neutral_owner, {}, {sight, {}, false});
    assert(fogged.view && has(*fogged.view, 603) && !has(*fogged.view, 604) && !has(*fogged.view, 605));
    assert(members(*fogged.view, 603) == 0);
    const auto fogged_cards = gc::observed_fleets(*truth, 1, display, 8, sight);
    assert(std::none_of(fogged_cards.cards.begin(), fogged_cards.cards.end(), [](const auto& row) { return row.planet == 103; }));
    assert(observer_discovery(*truth, 1, 103) == std::optional<bool>(false));

    const auto revealed = reveal_snapshot(truth);
    assert(revealed && revealed != truth && revealed->observer() && revealed->observer()->solo_reference_human == 1);
    const auto reveal_sight = live_fleet_visibility(*revealed);
    const auto shown = build_live_view(*revealed, synthetic_galaxy(), 1, synthetic_neutral_owner, {},
        {reveal_sight, {}, true, true});
    // Fleets of one owner at one planet draw as one marker (lowest fleet id): 603 stands for 603 + the stealthed 604.
    assert(shown.view && has(*shown.view, 603) && has(*shown.view, 605));
    assert(members(*shown.view, 603) == 5 && members(*shown.view, 605) == 1);
    // The console's set follows the reveal: fogged and stealthed enemy fleets are named only while the map draws them.
    const auto named = [](const GalaxyView& map, ObjectId id) {
        return std::any_of(map.shown_fleets.begin(), map.shown_fleets.end(), [id](const auto& row) { return row.fleet == id; });
    };
    assert(named(*fogged.view, 603) && !named(*fogged.view, 604) && !named(*fogged.view, 605));
    assert(named(*shown.view, 603) && named(*shown.view, 604) && named(*shown.view, 605));
    // The fleet HUD and radar read the same view: the fogged system now has a card and is discovered.
    const auto cards = gc::observed_fleets(*revealed, 1, display, 8, reveal_sight);
    assert(std::any_of(cards.cards.begin(), cards.cards.end(),
        [](const auto& row) { return row.planet == 103 && row.owner == 2 && row.count == 1; }));
    assert(std::any_of(cards.presence.begin(), cards.presence.end(),
        [](const auto& row) { return row.planet == 103 && row.owner == 2; }));
    assert(observer_discovery(*revealed, 1, 103) == std::optional<bool>(true));
    const auto owner = std::find_if(revealed->observations().begin(), revealed->observations().end(),
        [](const auto& row) { return row.player == 1 && row.planet == 102; });
    assert(owner != revealed->observations().end() && owner->known_owner == std::optional<gc::PlayerId>(2));
    // An AI faction's build queue reaches the planet HUD only through the reveal, read-only.
    const auto row_of = [](const gc::GalacticSnapshot& snapshot) -> const gc::ObservedPlanet& {
        const auto row = std::find_if(snapshot.observations().begin(), snapshot.observations().end(),
            [](const auto& item) { return item.player == 1 && item.planet == 102; });
        assert(row != snapshot.observations().end());
        return *row;
    };
    const auto describe = [](gc::TypeId type) {
        return std::pair<std::string, std::string>{type == 1000 ? "Star_Destroyer" : "", "star_destroyer_icon"};
    };
    const auto& queue_planet = truth->production()->planets.front();
    auto fogged_facts = observed_hud_facts(row_of(*truth), nullptr, &queue_planet, 1);
    assert(!publish_production_queue(fogged_facts, row_of(*truth), &queue_planet, false, describe));
    assert(!planet_hud_view(&fogged_facts, true, 3, 3).queues_enabled);
    {
        // GPD-13: known counts and maxima are shown together, unknown counts stay blank.
        PlanetHudFacts caps; caps.unit_capacity = 10; caps.ground_capacity = 5;
        caps.landed_companies = 3; caps.structures = 2;
        assert(advanced_map_capacity_text(&caps, false) == "3/10");
        assert(advanced_map_capacity_text(&caps, true) == "2/5");
        caps.unit_capacity = 0; caps.ground_capacity = 0;
        assert(advanced_map_capacity_text(&caps, false).empty() && advanced_map_capacity_text(&caps, true).empty());
        caps.landed_companies.reset(); caps.ground_capacity.reset();
        assert(advanced_map_capacity_text(&caps, false).empty() && advanced_map_capacity_text(&caps, true).empty());
        assert(advanced_map_capacity_text(nullptr, false).empty());
        // Planet Info title: the localized display name, never the campaign location id.
        PlanetHudFacts named, unnamed; named.display_name = "Coruscant";
        assert(planet_info_title("Planet Info", &named) == "Planet Info Coruscant");
        assert(planet_info_title("Planet Info", &unnamed) == "Planet Info" && planet_info_title("Planet Info", nullptr) == "Planet Info");
        // #5854: the dialog is 40-60% of the window wide, fits it, and CLOSE keeps a non-empty hit area.
        const std::array sizes{std::pair{1280.0F, 720.0F}, std::pair{1920.0F, 1080.0F}};
        for (const auto& [w, h] : sizes) {
            const auto fit = planet_info_layout(w, h);
            assert(fit.panel_width >= w * 0.4F && fit.panel_width <= w * 0.6F && fit.panel_height <= h);
            assert(fit.panel_x * 2.0F + fit.panel_width == w && fit.panel_y * 2.0F + fit.panel_height == h);
            assert(fit.close_width > 0.0F && fit.close_height > 0.0F);
        }
        const auto before_resize = planet_info_layout(1280.0F, 720.0F);
        const auto after_resize = planet_info_layout(1920.0F, 1080.0F);
        assert(after_resize.panel_width > before_resize.panel_width && after_resize.panel_x > before_resize.panel_x);
    }
    auto queue_facts = observed_hud_facts(row_of(*revealed), nullptr, &queue_planet, 1);
    assert(!queue_facts.locally_controlled);
    assert(!publish_production_queue(queue_facts, row_of(*revealed), &queue_planet, false, describe)); // flag off
    assert(publish_production_queue(queue_facts, row_of(*revealed), &queue_planet, true, describe));
    assert(queue_facts.queue_revealed && queue_facts.space_queue && queue_facts.space_queue->size() == 1);
    const auto& item = queue_facts.space_queue->front();
    assert(item.type == "Star_Destroyer" && item.type_id == 1000 && item.build_id == 9001 && item.progress_percent == 50);
    const auto queue_view = planet_hud_view(&queue_facts, true, 3, 3);
    assert(queue_view.queues_enabled && !queue_view.accepts_queue && queue_view.choices.empty());
    assert(std::count_if(queue_view.queues.begin(), queue_view.queues.end(), [](const auto& row) { return row.visible; }) == 1);
    assert(production_activity(queue_facts) && !production_activity(fogged_facts));

    // An enemy fleet in transit (origin, destination) is drawn only with the reveal.
    auto moving_planets = setup.planets;
    for (auto& planet : moving_planets) if (planet.id == 102) planet.owner = 2;
    auto moving_fleets = setup.fleets;
    for (auto& fleet : moving_fleets) if (fleet.id == 605) {
        fleet.motion.transit.emplace();
        fleet.motion.transit->path = {103, 102};
    }
    const std::shared_ptr<const gc::GalacticSnapshot> moving(new gc::GalacticSnapshot(10, {}, setup.players,
        moving_planets, setup.routes, moving_fleets, {}, {}, {}, {}, {}, {}, {}, production, {}, {}, {}, setup.observer));
    const auto moving_fogged = build_live_view(*moving, synthetic_galaxy(), 1, synthetic_neutral_owner, {},
        {live_fleet_visibility(*moving), {}, false});
    assert(moving_fogged.view && !has(*moving_fogged.view, 605));
    const auto moving_revealed = reveal_snapshot(moving);
    const auto moving_shown = build_live_view(*moving_revealed, synthetic_galaxy(), 1, synthetic_neutral_owner, {},
        {live_fleet_visibility(*moving_revealed), {}, true, true});
    assert(moving_shown.view && std::any_of(moving_shown.view->fleets.begin(), moving_shown.view->fleets.end(),
        [](const auto& row) { return row.fleet == 605 && row.transit && row.destination == 102; }));

    // Only the observer column moves: the world itself is the truth publication's.
    assert(std::equal(revealed->planets().begin(), revealed->planets().end(), truth->planets().begin(), truth->planets().end()));
    assert(std::equal(revealed->fleets().begin(), revealed->fleets().end(), truth->fleets().begin(), truth->fleets().end()));

    // Command contract: move/land intents are decided from the truth publication and the truth discovery,
    // so the reveal view yields the same intent as truth for every destination, and a fog-hidden planet is refused.
    std::vector<InputPlanet> command_planets;
    for (const auto& planet : truth->planets())
        command_planets.push_back({planet.id, {}, 0, observer_discovery(*truth, 1, planet.id).value_or(false)});
    assert(std::any_of(command_planets.begin(), command_planets.end(), [](const auto& row) { return row.id == 103 && !row.discovered; }));
    std::size_t local_fleets = 0;
    for (const auto& fleet : truth->fleets()) {
        if (fleet.owner != 1 || fleet.motion.transit) continue;
        ++local_fleets;
        for (const auto& planet : command_planets) {
            const auto from_truth = fleet_destination_intent(*truth, 1, fleet.id, planet.id, command_planets, {});
            const auto from_reveal = fleet_destination_intent(*revealed, 1, fleet.id, planet.id, command_planets, {});
            assert(from_truth.has_value() == from_reveal.has_value());
            if (from_truth) assert(from_truth->kind == from_reveal->kind && from_truth->planet == from_reveal->planet
                && from_truth->path == from_reveal->path);
            if (!planet.discovered) assert(!from_reveal);
        }
    }
    assert(local_fleets > 0);

    // The truth publication is unchanged, so commands and digests keep the player's real knowledge.
    assert(truth->canonical_bytes() == bytes && truth->sha256() == digest);
    assert(*truth->observer() == observer_before);
    assert(std::equal(truth->observations().begin(), truth->observations().end(),
        observations_before.begin(), observations_before.end()));
    assert(observer_discovery(*truth, 1, 103) == std::optional<bool>(false));
    // A publication without an observer has nothing to reveal.
    const std::shared_ptr<const gc::GalacticSnapshot> bare(new gc::GalacticSnapshot(1, {}, setup.players,
        setup.planets, setup.routes, setup.fleets, {}));
    assert(reveal_snapshot(bare) == bare);
    // The reveal is single-human only: one seat would see what the other humans hide.
    assert(!reveal_refusal(true, 0) && !reveal_refusal(true, 1));
    assert(reveal_refusal(true, 2) && reveal_refusal(true, 4));
    assert(!reveal_refusal(false, 2));

    // --eawr-no-fog (the launcher's "Fog of war: off"): the one flag behind this reveal. Without it the enemy
    // orbiting the undiscovered system is hidden; with it every enemy fleet of the galaxy has a marker.
    using eawr::viewer::no_fog_requested;
    const std::vector<std::string> with_flag{"--eawr-game-root", "game", "--eawr-no-fog", "--eawr-report", "r.json"};
    const std::vector<std::string> without_flag{"--eawr-game-root", "game", "--eawr-no-fog-later", "--eawr-report", "r.json"};
    assert(no_fog_requested(with_flag) && !no_fog_requested(without_flag) && !no_fog_requested({}));
    const auto enemy_planets_shown = [&](bool flag) {
        const auto view = flag ? reveal_snapshot(truth) : truth;
        const auto drawn = flag ? build_live_view(*view, synthetic_galaxy(), 1, synthetic_neutral_owner, {},
                                      {live_fleet_visibility(*view), {}, true, true})
                                : build_live_view(*view, synthetic_galaxy(), 1, synthetic_neutral_owner, {}, {sight, {}, false});
        std::size_t shown = 0, enemy = 0;
        std::set<gc::PlanetId> planets;
        for (const auto& fleet : setup.fleets) if (fleet.owner != 1 && !fleet.members.empty()) planets.insert(fleet.orbit);
        for (const auto planet : planets) {
            ++enemy;
            shown += drawn.view && std::any_of(drawn.view->fleets.begin(), drawn.view->fleets.end(),
                [&](const auto& row) { return row.owner != 1 && row.planet == planet; });
        }
        return std::pair{shown, enemy};
    };
    const auto [fogged_planets, enemy_planets] = enemy_planets_shown(no_fog_requested(without_flag));
    const auto [open_planets, same_enemy_planets] = enemy_planets_shown(no_fog_requested(with_flag));
    assert(enemy_planets == same_enemy_planets && enemy_planets >= 2);
    assert(fogged_planets < enemy_planets);
    assert(open_planets == enemy_planets);
    // Single player only: a lobby campaign refuses it with the launch option's own wording, even with one human seat.
    assert(!reveal_refusal(true, 1, true, false));
    assert(reveal_refusal(true, 1, true, true) && reveal_refusal(true, 2, true, false));
    assert(std::string(reveal_refusal(true, 2, true, false)).find("--eawr-no-fog") != std::string::npos);
    assert(std::string(reveal_refusal(true, 2, false, false)).find("--eawr-galactic-reveal") != std::string::npos);
    assert(!reveal_refusal(false, 2, true, true));
    assert(!eawr::viewer::no_fog_refusal(true, false) && !eawr::viewer::no_fog_refusal(false, true));
    assert(std::string(eawr::viewer::no_fog_refusal(true, true)).find("single-player only") != std::string::npos);
}

// The reveal runs on every published tick in the viewer. Driving the same seeded session with
// and without it must give the same simulation state, save bytes and digest.
void galaxy_reveal_leaves_a_seeded_session_untouched() {
    namespace gc = eawr::sim::galactic;
    const auto run = [](bool reveal) {
        auto setup = synthetic_live_setup();
        std::vector<gc::FleetDisplayType> display;
        std::vector<gc::FleetDisplayVisibility> sight;
        std::map<gc::TypeId, std::string> names;
        configure_fleet_hud_fixture(setup, 1, "fleet-transit", display, sight, names);
        eawr::platform::LiveGameSession::Options options;
        options.pacing = eawr::platform::LiveGameSession::Pacing::driven;
        auto started = eawr::platform::LiveGameSession::start(setup, options);
        assert(started);
        auto game = std::move(started).value();
        game->submit(eawr::platform::LiveGameOrder{eawr::sim::SeatId{1},
            eawr::sim::galactic::MoveFleet{601, {101,102}, std::nullopt}, {}});
        std::size_t revealed_fleets = 0;
        for (std::uint64_t tick = 1; tick <= 90; ++tick) {
            game->advance_to(tick);
            assert(reached(*game, tick));
            if (!reveal) continue;
            const auto shown = reveal_snapshot(game->frame().latest);
            const auto built = build_live_view(*shown, synthetic_galaxy(), 1, synthetic_neutral_owner, {},
                {live_fleet_visibility(*shown), {}, true, true});
            assert(built.view);
            revealed_fleets += built.view->fleets.size();
        }
        assert(!reveal || revealed_fleets > 0);
        const auto latest = game->frame().latest;
        auto result = std::pair{latest->canonical_bytes(), latest->sha256()};
        game->stop();
        return result;
    };
    const auto plain = run(false);
    const auto drawn = run(true);
    assert(plain.first == drawn.first && plain.second == drawn.second);
}

void live_snapshots_replace_dynamic_fixture_fields() {
    auto setup = synthetic_live_setup();
    setup.debug_commands = true;
    assert(eawr::sim::galactic::validate_setup(setup));
    eawr::platform::LiveGameSession::Options options;
    options.pacing = eawr::platform::LiveGameSession::Pacing::driven;
    auto started = eawr::platform::LiveGameSession::start(setup, options);
    assert(started);
    auto game = std::move(started).value();
    const auto before = game->frame().latest;
    game->submit(eawr::platform::LiveGameOrder{eawr::sim::SeatId{2}, eawr::sim::galactic::PauseGalaxy{}, {}});
    game->advance_to(1);
    assert(reached(*game, 1));
    const auto paused = game->frame().latest;
    assert(paused->clock().pause_depth == 1 && paused->clock().galactic_frame == 0);
    assert(!paused->events().empty());
    game->submit(eawr::platform::LiveGameOrder{eawr::sim::SeatId{2},
        eawr::sim::galactic::DebugSetPlanetOwner{101, 2}, {}});
    assert(reached(*game, 2));
    const auto changed = game->frame().latest;
    const auto metadata = synthetic_galaxy();
    const auto first = build_live_view(*changed, metadata, 1, synthetic_neutral_owner);
    const auto second = build_live_view(*changed, metadata, 2, synthetic_neutral_owner);
    assert(first.view && second.view && first.view->tick == 2);
    assert(first.view->planets.front().owner == 2U && first.view->planets.front().owner_faction == "Empire");
    assert(first.view->planets.front().relation == Relation::other);
    assert(first.view->planets.front().model == metadata.planets.front().model);
    assert(first.view->local.player == second.view->local.player);
    assert(std::none_of(first.view->fleets.begin(), first.view->fleets.end(), [](const auto& fleet) { return fleet.transit; }));
    assert(before->planets().front().owner == 1); // retained publication never mutates
    game->submit(eawr::platform::LiveGameOrder{eawr::sim::SeatId{2}, eawr::sim::galactic::ResumeGalaxy{}, {}});
    game->advance_to(12);
    assert(reached(*game, 12));
    assert(game->frame().latest->clock().pause_depth == 0);
    assert(game->frame().latest->clock().galactic_frame > 0);
    game->stop();
}

[[nodiscard]] const PlanetView& planet(const GalaxyView& view, const ObjectId id) {
    const auto found = std::find_if(view.planets.begin(), view.planets.end(),
                                    [&](const PlanetView& item) { return item.id == id; });
    assert(found != view.planets.end());
    return *found;
}

[[nodiscard]] bool same(const float a, const float b) { return std::abs(a - b) < 1.0e-3F; }

void coop_seats_share_the_faction_view() {
    const GalaxySnapshotStub galaxy = synthetic_galaxy();
    const ViewResult first = build_view(galaxy, 1);
    const ViewResult second = build_view(galaxy, 2);
    assert(first.view && second.view);
    // Two seats, one faction: the seat differs, the faction and its seats do not.
    assert(first.view->local.seat == 1 && second.view->local.seat == 2);
    assert(first.view->local.player == 1 && second.view->local.player == 1);
    assert(first.view->local.faction == "Rebel" && second.view->local.faction == "Rebel");
    assert((first.view->local.faction_seats == std::vector<SeatId>{1, 2}));
    assert(first.view->local.faction_seats == second.view->local.faction_seats);
    // Everything faction-derived is identical for both seats.
    for (std::size_t index = 0; index < first.view->planets.size(); ++index) {
        assert(first.view->planets[index].colour == second.view->planets[index].colour);
        assert(first.view->planets[index].relation == second.view->planets[index].relation);
    }
    // Seat IDs are not player IDs: seats 3 and 5 command player 2, the other party.
    const ViewResult empire = build_view(galaxy, 5);
    assert(empire.view && empire.view->local.player == 2 && empire.view->local.faction == "Empire");
    assert((empire.view->local.faction_seats == std::vector<SeatId>{3, 5}));
    const ViewResult ai = build_view(galaxy, 4);
    assert(ai.view && ai.view->local.faction == "Underworld" && (ai.view->local.faction_seats == std::vector<SeatId>{4}));
    assert(planet(*empire.view, 107).relation == Relation::own);
    assert(planet(*first.view, 107).relation == Relation::other);
}

void colours_follow_the_owning_faction() {
    const ViewResult built = build_view(synthetic_galaxy(), 1);
    assert(built.view);
    const GalaxyView& view = *built.view;
    assert(view.planets.size() == 9);
    // Rebel 185,40,39; Empire 54,134,242; neutral 100,100,100.
    assert(same(planet(view, 101).colour.r, 185.0F / 255.0F) && same(planet(view, 101).colour.b, 39.0F / 255.0F));
    assert(planet(view, 101).relation == Relation::own && planet(view, 101).owner_faction == "Rebel");
    assert(same(planet(view, 107).colour.b, 242.0F / 255.0F));
    assert(!planet(view, 103).owner && planet(view, 103).relation == Relation::neutral);
    assert(same(planet(view, 103).colour.g, 100.0F / 255.0F));
    // WGP-11: a route is typed only between two planets of the same faction.
    for (const RouteView& route : view.routes) {
        const PlanetView& a = planet(view, route.from);
        const PlanetView& b = planet(view, route.to);
        assert(route.typed == (a.owner && b.owner && *a.owner == *b.owner));
        assert(route.colour == (route.typed ? a.colour : planet(view, 103).colour));
    }
    assert(std::count_if(view.routes.begin(), view.routes.end(), [](const RouteView& r) { return r.typed; }) == 3);
}

void fleets_group_per_faction_in_orbit() {
    const ViewResult built = build_view(synthetic_galaxy(), 1);
    assert(built.view);
    const auto& fleets = built.view->fleets;
    // Two Rebel fleets at planet 101 become one marker; two fleets in transit.
    assert(fleets.size() == 6);
    const auto rebel = std::find_if(fleets.begin(), fleets.end(),
                                    [](const FleetMarker& m) { return m.planet == 101 && m.owner == 1; });
    assert(rebel != fleets.end() && rebel->fleets == 2 && rebel->members == 6 && rebel->fleet == 301);
    assert(rebel->relation == Relation::own);
    assert(std::count_if(fleets.begin(), fleets.end(), [](const FleetMarker& m) { return m.transit; }) == 2);
    const auto moving = std::find_if(fleets.begin(), fleets.end(), [](const FleetMarker& m) { return m.fleet == 306; });
    assert(moving != fleets.end() && moving->transit);
    // 40% of the hop from 103 (-60, 60) to 105 (30, -40).
    assert(same(moving->position.x, -24.0F) && same(moving->position.y, 20.0F));
    for (const FleetMarker& marker : fleets) {
        if (marker.transit) continue;
        const PlanetView& at = planet(*built.view, marker.planet);
        const float dx = marker.position.x - at.position.x;
        const float dy = marker.position.y - at.position.y;
        assert(same(std::sqrt(dx * dx + dy * dy), skeleton_orbit_offset * at.scale));
    }
}

void bad_snapshots_and_seats_are_refused() {
    GalaxySnapshotStub galaxy = synthetic_galaxy();
    assert(!build_view(galaxy, 9).view);
    galaxy.seats[1].active = false;
    const ViewResult inactive = build_view(galaxy, 2);
    assert(!inactive.view && inactive.failure.find("not active") != std::string::npos);
    const ViewResult remaining = build_view(galaxy, 1);
    assert(remaining.view && (remaining.view->local.faction_seats == std::vector<SeatId>{1}));
    GalaxySnapshotStub dangling = synthetic_galaxy();
    dangling.routes.push_back({299, 101, 999});
    assert(!build_view(dangling, 1).view);
    GalaxySnapshotStub repeated = synthetic_galaxy();
    repeated.planets.push_back(repeated.planets.front());
    assert(!build_view(repeated, 1).view);
}

void the_camera_frames_and_clamps() {
    const ViewResult built = build_view(synthetic_galaxy(), 1);
    assert(built.view);
    const GalaxyView& view = *built.view;
    OrbitCamera camera = overview_camera(view, 16.0F / 9.0F, 45.0F);
    assert(camera.distance > orbit_min_distance && camera.distance < orbit_max_distance);
    // WGUI-58: the box pads each side by 0.15 x the half-size.
    const Bounds box = pan_bounds(view);
    assert(same(box.max.x - view.bounds.max.x, 0.15F * (view.bounds.max.x - view.bounds.min.x) * 0.5F));
    pan(camera, view, 100000.0F, -100000.0F);
    assert(same(camera.target.x, box.max.x) && same(camera.target.y, box.min.y));
    orbit(camera, 0.0F, 1000.0F);
    assert(same(camera.pitch_degrees, orbit_max_pitch));
    zoom(camera, 0.0F);
    zoom(camera, 1.0e9F);
    assert(same(camera.distance, orbit_max_distance));
    // Render basis (x, y, z) -> (x, z, -y): a top-down eye sits above the target.
    OrbitCamera top = overview_camera(view, 1.0F, 45.0F);
    top.pitch_degrees = 89.0F;
    const auto fixed = fixed_camera(top, 1280, 720, 45.0F);
    assert(fixed.width == 1280 && fixed.height == 720);
    assert(fixed.eye[1] > fixed.target[1]);
    assert(same(fixed.target[2], -top.target.y));
}

void ctrl_middle_drag_tilts_and_yaws_clamped_inverted_and_fades_in_the_focused_view() {
    const auto view = *build_view(synthetic_galaxy(), 1).view;
    const auto& selected = planet(view, 101);
    PlanetCamera camera;
    static_assert(orbit_min_pitch == 10.0F && orbit_max_pitch == 89.0F);
    assert(same(camera.tilt_offset(), 0.0F) && same(camera.yaw_offset(), 0.0F));
    // Inverted vertical drag (#5617): dragging down raises the pitch, up lowers it.
    assert(camera.tilt(0.04F)); // down 4 units of 1.25 degrees: pitch 30 -> 35
    assert(same(camera.pose().pitch_degrees, 35.0F) && same(camera.pose().yaw_degrees, 0.0F));
    assert(camera.tilt(-0.08F)); // up 8 units: 35 -> 25
    assert(same(camera.pose().pitch_degrees, 25.0F));
    // Clamp truth table: far below the floor, far above the ceiling, exactly on each bound.
    assert(camera.tilt(-5.0F));
    assert(same(camera.pose().pitch_degrees, orbit_min_pitch));
    assert(camera.tilt(-0.01F)); // stays pinned at the floor
    assert(same(camera.pose().pitch_degrees, orbit_min_pitch));
    assert(camera.tilt(5.0F));
    assert(same(camera.pose().pitch_degrees, orbit_max_pitch));
    assert(camera.tilt(0.01F));
    assert(same(camera.pose().pitch_degrees, orbit_max_pitch));
    assert(camera.tilt(-0.16F)); // 89 -> 69
    assert(same(camera.pose().pitch_degrees, 69.0F));
    assert(!camera.tilt(std::numeric_limits<float>::quiet_NaN()));
    assert(!camera.yaw(std::numeric_limits<float>::infinity()));
    // Yaw: right drag turns right, wraps, never clamps.
    assert(camera.yaw(0.08F));
    assert(same(camera.pose().yaw_degrees, 10.0F));
    assert(camera.yaw(-0.16F));
    assert(same(camera.pose().yaw_degrees, -10.0F));
    assert(camera.yaw(3.0F)); // 375 degrees of drag from -10 wraps to 5
    assert(same(camera.pose().yaw_degrees, 5.0F));
    camera.reset_tilt(); // plain middle-click resets both
    assert(same(camera.pose().pitch_degrees, 30.0F) && same(camera.pose().yaw_degrees, 0.0F));
    assert(camera.tilt(-0.04F) && camera.yaw(0.04F)); // pitch 25, yaw 5
    const float tilted = camera.pose().pitch_degrees;
    assert(same(tilted, 25.0F) && same(camera.pose().yaw_degrees, 5.0F));
    assert(camera.zoom_in(selected, true));
    assert(!camera.tilt(0.1F) && !camera.yaw(0.1F)); // no drag input during the flight
    camera.service(0);
    camera.service(325);
    const float mid = camera.pose().pitch_degrees;
    const float mid_yaw = camera.pose().yaw_degrees;
    assert(mid > tilted && mid < 35.0F); // fading toward the authored focus pitch
    assert(mid_yaw > 0.0F && mid_yaw < 5.0F); // yaw fades too
    camera.service(100000);
    assert(camera.state() == CameraState::focused);
    assert(same(camera.pose().pitch_degrees, 35.0F) && same(camera.pose().yaw_degrees, 0.0F)); // never tilted
    assert(camera.zoom_out());
    camera.service(0);
    camera.service(100000);
    assert(camera.state() == CameraState::overview);
    assert(same(camera.pose().pitch_degrees, tilted) && same(camera.pose().yaw_degrees, 5.0F)); // kept across zoom levels
}

void overview_wheel_zoom_out_extends_the_pullback_and_keeps_the_zoom_in_limit() {
    const auto view = *build_view(synthetic_galaxy(), 1).view;
    const auto& selected = planet(view, 101);
    PlanetCamera camera;
    const float home = camera.pose().distance;
    assert(same(camera.overview_zoom(), 1.0F));
    assert(!camera.zoom_overview(1.0F)); // zoom-in limit unchanged: refused, so the caller starts the planet zoom
    assert(same(camera.pose().distance, home));
    assert(camera.zoom_overview(-1.0F));
    assert(same(camera.pose().distance, home * overview_zoom_step));
    for (int i = 0; i < 100; ++i) assert(camera.zoom_overview(-1.0F));
    assert(same(camera.pose().distance, home * overview_zoom_out_max_factor));
    assert(camera.pose().distance <= overview_zoom_max_distance);
    // Back in: each notch undoes one step, and the last one lands exactly on the old limit.
    int notches = 0;
    while (camera.zoom_overview(1.0F)) assert(++notches < 100);
    assert(same(camera.overview_zoom(), 1.0F) && same(camera.pose().distance, home));
    assert(!camera.zoom_overview(1.0F)); // limit: the planet zoom triggers from here exactly as before
    assert(camera.zoom_overview(-1.0F));
    assert(camera.zoom_in(selected, true));
    assert(!camera.zoom_overview(-1.0F) && !camera.zoom_overview(1.0F)); // not during the flight
    // A large authored pullback is capped by the far-plane-safe distance.
    CameraConstants wide;
    wide.initial_pullback = 6000.0F;
    PlanetCamera far_camera(wide);
    for (int i = 0; i < 100; ++i) far_camera.zoom_overview(-1.0F);
    assert(same(far_camera.pose().distance, overview_zoom_max_distance)); // 6000 * 1.8 is capped at 8000
    assert(far_camera.zoom_overview(1.0F) && far_camera.pose().distance < overview_zoom_max_distance);
}

void overview_pan_follows_the_yaw() {
    const auto view = *build_view(synthetic_galaxy(), 1).view;
    PlanetCamera camera;
    camera.position({0.0F, 0.0F, 0.0F});
    camera.pan(view, 1.0F, 0.0F);
    const Vec3 base = camera.pose().target;
    PlanetCamera turned;
    turned.position({0.0F, 0.0F, 0.0F});
    assert(turned.yaw(0.72F)); // 90 degrees
    turned.pan(view, 1.0F, 0.0F);
    const Vec3 after = turned.pose().target;
    assert(base.x > 0.0F && std::fabs(base.y) < 1e-3F);
    assert(std::fabs(after.x) < 1e-3F && after.y < 0.0F); // screen-right is now galaxy -y
}

void planet_flights_follow_wall_time_and_stock_transforms() {
    const auto view = *build_view(synthetic_galaxy(), 1).view;
    const auto& selected = planet(view, 101);
    PlanetCamera camera;
    assert(same(camera.pose().target.z, 10.0F));
    assert(same(camera.pose().pitch_degrees, 30.0F) && same(camera.pose().distance, 700.0F));
    assert(!camera.zoom_in(selected, true, {false, false, false}));
    PlanetCamera locked_selection;
    assert(locked_selection.zoom_in(selected, true, {true, true, false}));
    assert(!camera.zoom_in(selected, true, {true, false, true}));
    assert(camera.zoom_in(selected, true));
    assert(camera.state() == CameraState::inward && camera.alternate_model());
    camera.service(10000); // First service, not command time, starts the clock.
    assert(same(camera.alpha(), 0.0F));
    assert(!camera.zoom_in(selected, true));
    camera.pan(view, 100.0F, 100.0F);
    camera.service(10130); // alpha .2 -> smoothstep .104, light linear .2.
    assert(same(camera.alpha(), 0.2F));
    const auto partial = camera.pose();
    const float radius = 4.92F * selected.scale;
    assert(same(partial.target.x, selected.position.x * 0.104F));
    assert(same(partial.distance, 700.0F + (3.0F * radius - 700.0F) * 0.104F));
    assert(same(camera.lighting().angles.y, 175.0F));
    camera.service(10325);
    assert(same(camera.alpha(), 0.5F));
    assert(same(camera.pose().pitch_degrees, 32.5F));
    camera.service(10650);
    assert(camera.state() == CameraState::focused && same(camera.alpha(), 1.0F));
    assert(same(camera.pose().distance, 3.0F * radius));
    assert(same(camera.pose().target.z, selected.position.z + radius * 1.05F));
    assert(camera.zoom_in(selected, true, {true, false, true}) && camera.advanced_map());
    assert(!camera.zoom_in(selected, true));
    assert(camera.zoom_out({true, false, true}) && !camera.advanced_map() && camera.state() == CameraState::focused);
    assert(!camera.zoom_out({true, false, true}) && camera.state() == CameraState::focused);
    assert(camera.refocus(planet(view, 107), true));
    assert(camera.planet() == 107);
    assert(camera.zoom_out());
    camera.service(20000);
    camera.service(20325);
    assert(camera.state() == CameraState::outward && same(camera.alpha(), 0.5F));
    camera.service(20650);
    assert(camera.state() == CameraState::overview && !camera.alternate_model() && camera.planet() == 0);
    assert(same(camera.pose().target.x, 0.0F) && same(camera.pose().distance, 700.0F));
    // Tick zero is a valid first timestamp; coop cameras hold independent state.
    PlanetCamera other;
    assert(other.toggle(selected, true) && same(other.radar_rate(), 1.0F));
    other.service(0);
    other.service(650);
    assert(other.state() == CameraState::focused && camera.state() == CameraState::overview);
    assert(other.zoom_in(selected, true) && other.advanced_map());
    assert(other.toggle(selected, true) && !other.advanced_map() && other.state() == CameraState::outward);
    assert(same(other.radar_rate(), 1.0F));
    PlanetCamera missing;
    assert(missing.zoom_in(selected, false));
    missing.service(0); missing.service(650);
    assert(same(missing.pose().distance, 0.0F)); // No model/renderable -> radius zero (WGUI-60).
}

void battle_zoom_follows_wgui_129() {
    // #9377 / WGUI-129: the conflict zoom-in scroll: 1.6a through a=0.25, then (-1+32a-16a^2)/15; pullback and pitch end at
    // 0.25x their start; the camera reaches the planet; the fade starts at zoom time - fade time and lasts 0.75x the fade time.
    assert(same(PlanetCamera::battle_progress(0.0F), 0.0F) && same(PlanetCamera::battle_progress(0.25F), 0.4F)
        && same(PlanetCamera::battle_progress(1.0F), 1.0F) && same(PlanetCamera::battle_progress(2.0F), 1.0F));
    const auto view = *build_view(synthetic_galaxy(), 1).view;
    const auto& selected = planet(view, 101);
    PlanetCamera camera;
    const auto start = camera.pose();
    assert(!camera.battle_zoom_active() && !camera.battle_zoom_done() && same(camera.battle_fade(), 0.0F));
    camera.begin_battle_zoom(selected);
    assert(camera.battle_zoom_active() && camera.zoom_flights() == 1);
    camera.service(0);
    assert(same(camera.pose().distance, start.distance) && !camera.battle_zoom_done());
    camera.service(250);
    assert(!camera.battle_zoom_done());
    camera.service(1000);
    const auto end = camera.pose();
    assert(camera.battle_zoom_done() && same(end.distance, 0.25F * start.distance) && same(end.pitch_degrees, 0.25F * start.pitch_degrees));
    assert(same(end.target.x, selected.position.x) && same(end.target.y, selected.position.y));
    assert(camera.battle_fade() > 0.99F);
    camera.end_battle_zoom();
    // The scroll moved the overview itself: it stays over the planet, back at the overview pullback.
    assert(!camera.battle_zoom_active() && same(camera.pose().distance, start.distance));
    assert(same(camera.pose().target.x, selected.position.x) && same(camera.pose().target.y, selected.position.y));
}

CameraConstants stock_battle_constants() {
    CameraConstants constants; // stock GMC_Battle_Zoom_Time and GMC_Battle_Fade_Time
    constants.battle_zoom_seconds = 1.0F;
    constants.battle_fade_seconds = 0.75F;
    return constants;
}

void battle_fade_runs_on_the_doubled_clock() {
    // #10158 / WGUI-189: the 0.5625 s fade starts at 0.25 s and is advanced twice a frame, so it is black at 0.53 s; an
    // animating galactic pause adds a third advance.
    const auto view = *build_view(synthetic_galaxy(), 1).view;
    const auto& selected = planet(view, 101);
    PlanetCamera camera(stock_battle_constants());
    camera.begin_battle_zoom(selected);
    camera.service(0);
    camera.service(250);
    assert(same(camera.battle_fade(), 0.0F));
    camera.service(390);
    assert(same(camera.battle_fade(), 2.0F * 0.14F / 0.5625F));
    camera.service(500);
    assert(camera.battle_fade() < 0.9F);
    camera.service(540);
    assert(same(camera.battle_fade(), 1.0F) && !camera.battle_zoom_done()); // black while the planet is still off centre
    PlanetCamera animating(stock_battle_constants());
    animating.begin_battle_zoom(selected, true);
    animating.service(0);
    animating.service(390);
    assert(same(animating.battle_fade(), 3.0F * 0.14F / 0.5625F));
}

void battle_zoom_ends_within_the_arrival_distance() {
    // #10158 / WGUI-126: the scroll snaps and ends at 5 world units or less of remaining travel, and its pose stops there.
    const auto view = *build_view(synthetic_galaxy(), 1).view;
    const auto& selected = planet(view, 101); // (-220, 120)
    PlanetCamera distant(stock_battle_constants());
    distant.begin_battle_zoom(selected);
    distant.service(0);
    distant.service(850);
    assert(!distant.battle_zoom_done());
    distant.service(880);
    assert(distant.battle_zoom_done() && same(distant.pose().target.x, selected.position.x));
    const float ended = distant.pose().distance;
    distant.service(1000);
    assert(same(distant.pose().distance, ended) && ended > 0.25F * 700.0F);

    // A view already on the planet (here 5 units off) ends at once: no zoom, no fade, no zoom cue.
    PlanetCamera centred(stock_battle_constants());
    centred.position({selected.position.x + 3.0F, selected.position.y - 4.0F, 10.0F});
    const auto before = centred.pose();
    centred.begin_battle_zoom(selected);
    assert(!centred.battle_zoom_done() && centred.zoom_flights() == 0);
    centred.service(0);
    assert(centred.battle_zoom_done() && same(centred.pose().target.x, selected.position.x)
        && same(centred.pose().distance, before.distance) && same(centred.pose().pitch_degrees, before.pitch_degrees));
    centred.service(2000);
    assert(same(centred.battle_fade(), 0.0F) && same(centred.pose().distance, before.distance));

    // A short travel ends before the fade is due, so there is none.
    PlanetCamera short_hop(stock_battle_constants());
    short_hop.position({selected.position.x + 6.0F, selected.position.y, 10.0F});
    short_hop.begin_battle_zoom(selected);
    short_hop.service(0);
    short_hop.service(100);
    assert(!short_hop.battle_zoom_done());
    short_hop.service(110);
    assert(short_hop.battle_zoom_done());
    short_hop.service(900);
    assert(same(short_hop.battle_fade(), 0.0F));
}

void battle_zoom_keeps_a_planet_view() {
    // #10158 / WGUI-124/129: from a planet view the pose stays the planet view's, refocused on the conflict planet, while the
    // scroll and fade run underneath; leaving the view later lands over that planet.
    const auto view = *build_view(synthetic_galaxy(), 1).view;
    const auto& selected = planet(view, 101);
    const auto& conflict = planet(view, 107);
    PlanetCamera camera(stock_battle_constants());
    assert(camera.zoom_in(selected, true));
    camera.service(0);
    camera.service(650);
    camera.begin_battle_zoom(conflict);
    assert(camera.refocus(conflict, true) && camera.battle_zoom_active() && camera.zoom_flights() == 1);
    const auto close = camera.pose();
    camera.service(1000);
    camera.service(1600);
    assert(same(camera.battle_fade(), 1.0F) && !camera.battle_zoom_done());
    assert(camera.state() == CameraState::focused && same(camera.pose().distance, close.distance)
        && same(camera.pose().pitch_degrees, close.pitch_degrees) && same(camera.pose().target.x, close.target.x)
        && same(camera.pose().target.y, close.target.y));
    camera.service(2000);
    assert(camera.battle_zoom_done());
    camera.end_battle_zoom();
    assert(camera.zoom_out());
    camera.service(3000);
    camera.service(3650);
    assert(same(camera.pose().target.x, conflict.position.x) && same(camera.pose().target.y, conflict.position.y));

    // The scroll starts where the view's look ray meets the planet's Z: in the planet view of the conflict planet itself
    // that is 1.05 radius / tan(35) = 13.3 units past it, short of 5 units until 0.41 s.
    PlanetCamera own(stock_battle_constants());
    assert(own.zoom_in(selected, true));
    own.service(0);
    own.service(650);
    own.begin_battle_zoom(selected);
    own.service(1000);
    own.service(1390);
    assert(!own.battle_zoom_done());
    own.service(1420);
    assert(own.battle_zoom_done() && own.battle_fade() > 0.0F && own.state() == CameraState::focused);

    // The player's own zoom does not end the scroll, and an ordinary flight keeps running beside it.
    PlanetCamera busy(stock_battle_constants());
    busy.begin_battle_zoom(conflict);
    busy.service(0);
    busy.pan(view, 50.0F, 0.0F);
    const float scrolling = busy.pose().target.x;
    assert(same(scrolling, 0.0F));
    assert(busy.zoom_in(selected, true) && busy.battle_zoom_active());
    busy.service(100);
    busy.service(750);
    assert(busy.state() == CameraState::focused && !busy.battle_zoom_done());
    busy.service(1000);
    assert(busy.battle_zoom_done());
}

void planet_flights_are_counted_for_the_cue() {
    // #4440 / WGP-194: the presenter plays the zoom cue once for each new flight, in or out, from any input.
    const auto view = *build_view(synthetic_galaxy(), 1).view;
    const auto& selected = planet(view, 101);
    assert(planet_zoom_cue == "GUI_Zoom" && planet_select_cue == "Planet_Dialog_Appears");
    PlanetCamera camera;
    assert(camera.zoom_flights() == 0);
    assert(!camera.zoom_in(selected, true, {false, false, false}) && camera.zoom_flights() == 0); // refused
    assert(!camera.zoom_out() && camera.zoom_flights() == 0);                                      // nothing to leave
    assert(camera.zoom_in(selected, true) && camera.zoom_flights() == 1);
    assert(!camera.zoom_in(selected, true) && camera.zoom_flights() == 1);                         // already flying
    camera.service(0); camera.service(650);
    assert(camera.state() == CameraState::focused);
    assert(camera.zoom_in(selected, true) && camera.advanced_map() && camera.zoom_flights() == 1); // the map panel opening is no flight
    assert(camera.zoom_out() && !camera.advanced_map() && camera.zoom_flights() == 1);
    assert(camera.refocus(selected, true) && camera.zoom_flights() == 1);
    assert(camera.zoom_out() && camera.zoom_flights() == 2);
    camera.service(1000); camera.service(1650);
    assert(camera.toggle(selected, true) && camera.zoom_flights() == 3); // the button toggle is one flight too
    camera.service(2000); camera.service(2650);
    assert(camera.toggle(selected, true) && camera.state() == CameraState::outward && camera.zoom_flights() == 4);
}

void radar_camera_rectangle_follows_zoom_and_pan() {
    // Analytic top-down camera: at height 100 and full FOV 90, source footprint
    // is 400 by 200 for a 2:1 viewport, independently of the radar dimensions.
    eawr::presentation::FixedCamera camera{
        .width = 200, .height = 100, .vertical_fov_degrees = 90,
        .near_plane = 1, .far_plane = 1000,
        .eye = {0,100,0}, .target = {0,0,0}, .up = {0,0,-1}};
    const auto bounds = radar_camera_bounds(camera);
    assert(bounds);
    const auto close = [](float a, float b) { return std::abs(a-b) < 0.0001F; };
    assert(close(bounds->min.x, -200.0F/380) && close(bounds->max.x, 200.0F/380));
    assert(close(bounds->min.y, -100.0F/460) && close(bounds->max.y, 100.0F/460));
    camera.eye[1] = 200;
    const auto zoomed = radar_camera_bounds(camera);
    assert(zoomed && close(zoomed->max.x-zoomed->min.x, 2*(bounds->max.x-bounds->min.x)));
    assert(close(zoomed->max.y-zoomed->min.y, 2*(bounds->max.y-bounds->min.y)));
    camera.eye[0] = camera.target[0] = 76;
    camera.eye[2] = camera.target[2] = -92;
    const auto panned = radar_camera_bounds(camera);
    assert(panned && close(panned->min.x-zoomed->min.x, 0.2F));
    assert(close(panned->max.y-zoomed->max.y, 0.2F));
    assert(close(panned->max.x-panned->min.x, zoomed->max.x-zoomed->min.x));
    const auto fitted = radar_camera_bounds(camera, {760,920});
    assert(fitted && close(fitted->min.x, panned->min.x/2) && close(fitted->max.y, panned->max.y/2));
    camera.width = 100;
    const auto square = radar_camera_bounds(camera);
    assert(square && close(square->max.x-square->min.x, (panned->max.x-panned->min.x)/2));
    assert(close(square->max.y-square->min.y, panned->max.y-panned->min.y));
    camera.width = 0;
    assert(!radar_camera_bounds(camera));
    camera.width = 200; camera.vertical_fov_degrees = 0;
    assert(!radar_camera_bounds(camera));
    camera.vertical_fov_degrees = 90; camera.target = camera.eye;
    assert(!radar_camera_bounds(camera));

    // Exercise the live galactic pose conversion, including a tilted, yawed view.
    OrbitCamera orbit; orbit.distance = 300; orbit.pitch_degrees = 60; orbit.yaw_degrees = 25;
    const auto first = radar_camera_bounds(fixed_camera(orbit, 1280, 720, galactic_vertical_fov(1280,720)));
    orbit.distance *= 2;
    const auto second = radar_camera_bounds(fixed_camera(orbit, 1280, 720, galactic_vertical_fov(1280,720)));
    assert(first && second && second->max.x-second->min.x > first->max.x-first->min.x);
    orbit.target.x += 38;
    const auto third = radar_camera_bounds(fixed_camera(orbit, 1280, 720, galactic_vertical_fov(1280,720)));
    assert(third && close(third->min.x-second->min.x, 0.1F));
    // Upper rays beyond the horizon use the skirmish far-face cut, staying finite.
    orbit.pitch_degrees = 5;
    const auto horizon = radar_camera_bounds(fixed_camera(orbit, 1280, 720, galactic_vertical_fov(1280,720)));
    assert(horizon && std::isfinite(horizon->min.x) && std::isfinite(horizon->max.y));
}

void radar_fit_keeps_the_default_and_expands_only_when_requested() {
    const std::array<Vec3, 6> positions{{
        {0,0,10}, {-379,459,10}, {380,-460,10},
        {850,0,10}, {0,-920,10}, {-760,1380,10}}};
    GalaxyView galaxy;
    for (const auto& position : positions) {
        PlanetView planet;
        planet.position = position;
        galaxy.planets.push_back(planet);
    }
    const RadarExtents retail;
    const auto off = radar_extents(galaxy, false);
    const auto fitted = radar_extents(galaxy, true);
    assert(off == retail);
    assert(same(fitted.x, 850.0F/0.95F) && same(fitted.y, 1380.0F/0.95F));
    unsigned outside{};
    for (const auto& planet : galaxy.planets) {
        const auto position = planet.position;
        if (std::abs(position.x) > 380 || std::abs(position.y) > 460) ++outside;
        for (const auto size : {std::array<float, 2>{175,175}, {320,120}}) {
            const auto default_point = world_to_radar(position, size[0], size[1]);
            const auto off_point = world_to_radar(position, size[0], size[1], off);
            const Vec3 expected{position.x/380.0F*size[0]*0.5F, position.y/460.0F*size[1]*0.5F, 0};
            assert(default_point && off_point && *default_point == expected && *off_point == expected);
            const auto on_point = world_to_radar(position, size[0], size[1], fitted);
            assert(on_point && std::abs(on_point->x) <= size[0]*0.475F+0.001F);
            assert(std::abs(on_point->y) <= size[1]*0.475F+0.001F);
        }
    }
    // Synthetic positions cover inside, exact-edge, one-axis and two-axis overflow.
    assert(outside == 3);
}

void fitted_radar_uses_loaded_galaxy_positions() {
    auto galaxy = *build_view(synthetic_galaxy(), 1).view;
    const RadarExtents retail;
    assert(radar_extents(galaxy, false) == retail);
    assert(radar_extents(galaxy, true) == retail);
    galaxy.planets[0].position = {-380.0F, 460.0F, 10.0F};
    assert(radar_extents(galaxy, true) == retail);
    galaxy.planets[0].position.x = -760.0F;
    const auto one_axis = radar_extents(galaxy, true);
    assert(one_axis.x > 760.0F && one_axis.y == retail.y);
    // Synthetic authored positions extend both axes, including an offset galaxy.
    galaxy.planets[0].position = {-900.0F, -700.0F, 10.0F};
    galaxy.planets[1].position = {1200.0F, 1500.0F, 10.0F};
    assert(radar_extents(galaxy, false) == retail);
    const auto fitted = radar_extents(galaxy, true);
    assert(fitted.x > 1200.0F && fitted.y > 1500.0F);
    for (const auto size : {std::array<float, 2>{175,175}, {320,120}}) {
        for (const auto& planet : galaxy.planets) {
            const auto point = world_to_radar(planet.position, size[0], size[1], fitted);
            assert(point && std::abs(point->x) <= size[0] * 0.475F + 0.001F);
            assert(std::abs(point->y) <= size[1] * 0.475F + 0.001F);
            const auto world = radar_to_world(*point, size[0], size[1], fitted);
            assert(world && std::abs(world->x - planet.position.x) < 0.001F);
            assert(std::abs(world->y - planet.position.y) < 0.001F);
            MapInput input;
            const auto clicked = input.radar({point->x, point->y}, size[0], size[1], fitted);
            assert(clicked && std::abs(clicked->x - planet.position.x) < 0.001F);
            input.gates.tutorial_scroll = false;
            assert(!input.radar({point->x, point->y}, size[0], size[1], fitted));
        }
        const auto outside = world_to_radar(galaxy.planets[1].position, size[0], size[1]);
        assert(outside && outside->x > size[0] * 0.5F && outside->y > size[1] * 0.5F);
    }
    assert((radar_extents(GalaxyView{}, true) == retail));
    galaxy.planets.resize(1);
    galaxy.planets[0].position = {0,0,0};
    assert(radar_extents(galaxy, true) == retail);
    galaxy.planets[0].position.x = std::numeric_limits<float>::quiet_NaN();
    assert(radar_extents(galaxy, true) == retail);
    assert(!world_to_radar({}, 175, 175, {0,460}));
    assert(!radar_to_world({}, 175, 175, {380,std::numeric_limits<float>::infinity()}));
}

// Regression (#9688 crash): a planet drawn by a mod's own compiled Planet.fx (a legacy-effect material) has no planet light
// uniforms, so the galactic light update must leave it to the scene light; only the planned planet material takes them.
void planet_light_uniforms_only_go_to_surfaces_that_carry_them() {
    assert(planet_surface_takes_effect_light(true, false));   // stock Planet.fx, planned material
    assert(!planet_surface_takes_effect_light(true, true));   // mod Planet.fx alias, legacy selector material
    assert(!planet_surface_takes_effect_light(false, false)); // a non-planet surface
    assert(!planet_surface_takes_effect_light(false, true));
}

// legacy #10032: the galaxy gives light 0 to the surfaces on a mode-6 (sunlight glow) bone, and only to those: the low nibble of
// the bone's billboard value is the mode, as the renderer reads it.
void sunlight_glow_light_goes_to_mode_six_bones_only() {
    assert(billboard_takes_sunlight(6U));
    assert(billboard_takes_sunlight(0x16U)); // the renderer masks the mode to the low nibble
    assert(!billboard_takes_sunlight(0U));   // an ordinary bone
    assert(!billboard_takes_sunlight(1U));   // parallel
    assert(!billboard_takes_sunlight(2U));   // face
    assert(!billboard_takes_sunlight(7U));   // sun: placed relative to the camera, not by this rule
}

void pan_drag_and_radar_are_separate_transforms() {
    const auto light = source_light_direction({99.0F, 90.0F, 0.0F});
    assert(same(light.x, 1.0F) && same(light.y, 0.0F) && same(light.z, 0.0F));
    const auto focused_light = source_light_direction(CameraConstants{}.in_angles);
    assert(focused_light.x < -0.77F && focused_light.y > 0.54F && focused_light.z > 0.30F);
    const auto view = *build_view(synthetic_galaxy(), 1).view;
    PlanetCamera mouse_up;
    assert(mouse_up.right_drag(view, 0.0F, -0.02F, true, false));
    assert(mouse_up.pose().target.y > 0.0F); // Screen-up moves forward, as in tactical space.
    PlanetCamera regular;
    assert(!regular.right_drag(view, 0.01F, 0.02F, false, false));
    assert(regular.right_drag(view, 0.01F, 0.02F, true, false));
    assert(same(regular.pose().target.x, 10.0F) && same(regular.pose().target.y, -20.0F));
    PlanetCamera slow;
    assert(slow.right_drag(view, 0.01F, 0.02F, true, true));
    assert(same(slow.pose().target.x, 2.5F) && same(slow.pose().target.y, -5.0F));
    slow.pan(view, 100.0F, 100.0F, true);
    assert(same(slow.pose().target.x, 2.5F));
    slow.pan(view, 1.0e6F, 1.0e6F);
    const auto bounds = pan_bounds(view);
    assert(same(slow.pose().target.x, bounds.max.x) && same(slow.pose().target.y, bounds.min.y));
    assert(same(slow.pose().target.z, 10.0F));
    for (const auto size : {std::array<float, 2>{200.0F, 100.0F}, {640.0F, 480.0F}}) {
        const Vec3 local{size[0] * 0.5F, -size[1] * 0.5F, 123.0F};
        const auto world = radar_to_world(local, size[0], size[1]);
        assert(world && (*world == Vec3{380.0F, -460.0F, 10.0F}));
        const auto back = world_to_radar(*world, size[0], size[1]);
        assert(back && same(back->x, local.x) && same(back->y, local.y) && back->z == 0.0F);
    }
    assert(!radar_to_world({}, 0, 100));
    assert(!world_to_radar({}, 100, std::numeric_limits<float>::infinity()));
    CameraConstants changed;
    changed.zoom_seconds = 2.0F; changed.initial_pullback = 1000.0F; changed.focused_light = 0.9F;
    PlanetCamera custom(changed);
    assert(custom.zoom_in(planet(view, 101), true));
    custom.service(0); custom.service(1000);
    assert(same(custom.alpha(), 0.5F) && same(custom.lighting().level, 0.7F));
}

void wide_windows_keep_the_16_9_vertical_extent() {
    // #5600: Hor+ above 16:9; WGP-43's fixed horizontal angle below it.
    const float reference = galactic_vertical_fov(1920, 1080);
    const float legacy = 2.0F * std::atan(std::tan(std::atan(0.5F) * 0.5F) / (16.0F / 9.0F)) * 180.0F /
                         std::numbers::pi_v<float>;
    assert(reference == legacy && galactic_vertical_fov(1280, 720) == legacy);
    for (const auto& size : {std::pair{2560U, 1080U}, std::pair{3440U, 1440U}, std::pair{5120U, 1440U},
                            std::pair{3840U, 1080U}}) {
        assert(galactic_vertical_fov(size.first, size.second) == reference);
    }
    // 4:3 and 1:1 are unchanged: the horizontal full angle stays atan(.5).
    const float tangent = std::tan(std::atan(0.5F) * 0.5F);
    for (const auto& size : {std::pair{1024U, 768U}, std::pair{720U, 720U}}) {
        const float vertical = galactic_vertical_fov(size.first, size.second);
        const float focal = static_cast<float>(size.second) * 0.5F / std::tan(vertical * std::numbers::pi_v<float> / 360.0F);
        assert(std::abs(focal - static_cast<float>(size.first) * 0.5F / tangent) < 0.001F);
    }
    // The galaxy fit is the same at every aspect from 16:9 up and stays inside the zoom limits.
    const ViewResult built = build_view(synthetic_galaxy(), 1);
    assert(built.view);
    const OrbitCamera base = overview_camera(*built.view, 16.0F / 9.0F, reference);
    for (const float aspect : {21.0F / 9.0F, 32.0F / 9.0F}) {
        const OrbitCamera wide = overview_camera(*built.view, aspect, reference);
        assert(same(wide.distance, base.distance));
        assert(wide.distance >= orbit_min_distance && wide.distance <= orbit_max_distance);
    }
}

// #9053: while a galaxy layer waits for its new target size it draws with a covering camera of its old size. Scaled by
// stale_layer_scale its picture must land exactly where the common camera of the new window size (which the HUD and
// picking use) puts the same point, at any aspect, never leave an edge of the window uncovered, and along the layer chain.
void a_stale_galaxy_layer_lands_where_the_common_camera_projects_it() {
    using Size = std::array<std::uint32_t, 2>;
    const auto ndc = [](const Size size, const float vertical_fov, const float x, const float y, const float depth) {
        const float tangent = std::tan(vertical_fov * std::numbers::pi_v<float> / 360.0F);
        const float aspect = static_cast<float>(size[0]) / static_cast<float>(size[1]);
        return std::array<float, 2>{x / (depth * tangent * aspect), y / (depth * tangent)};
    };
    // Aspect-changing resizes (1280x720 to 1280x1024 and 1280x760, maximise, a settled drag size, a tall window), DPI-like
    // scale changes and shrinking.
    const std::array<std::pair<Size, Size>, 14> changes{{
        {{1280, 720}, {1280, 1024}}, {{1280, 720}, {1280, 760}}, {{1280, 720}, {1366, 768}}, {{1280, 720}, {1280, 700}},
        {{1280, 720}, {1920, 1080}}, {{1920, 1080}, {2560, 1080}}, {{2560, 1080}, {1024, 768}}, {{3840, 2160}, {1280, 720}},
        {{1280, 1024}, {1280, 720}}, {{1280, 720}, {720, 1280}}, {{1280, 720}, {3440, 1440}}, {{1600, 900}, {1600, 1000}},
        {{1920, 1080}, {1920, 1017}}, {{1280, 720}, {1279, 721}}}};
    for (const auto& [own, common] : changes) {
        const auto scale = stale_layer_scale(own[0], own[1], common[0], common[1]);
        const float own_fov = stale_layer_vertical_fov(own[0], own[1], common[0], common[1]);
        // Covering: the picture is never smaller than the window in either axis (an uncovered edge needs < 1).
        assert(scale[0] >= 1.0F - 1e-5F && scale[1] >= 1.0F - 1e-5F);
        for (const auto& point : {std::array<float, 3>{120.0F, -80.0F, 900.0F}, {-1500.0F, 700.0F, 4000.0F},
                                  {30.0F, 900.0F, 200.0F}}) {
            const auto from_own = ndc(own, own_fov, point[0], point[1], point[2]);
            const auto from_common = ndc(common, galactic_vertical_fov(common[0], common[1]), point[0], point[1], point[2]);
            assert(std::abs(from_own[0] * scale[0] - from_common[0]) < 1e-4F * std::max(1.0F, std::abs(from_common[0])));
            assert(std::abs(from_own[1] * scale[1] - from_common[1]) < 1e-4F * std::max(1.0F, std::abs(from_common[1])));
        }
    }
    const auto same_size = stale_layer_scale(1920, 1080, 1920, 1080);
    assert(same_size[0] == 1.0F && same_size[1] == 1.0F);
    assert(stale_layer_vertical_fov(1920, 1080, 1920, 1080) == galactic_vertical_fov(1920, 1080));
    // The intermediate aspect of the review (16:9 to 1280x760): the old picture grows by a few percent, it does not shrink.
    const auto small_jump = stale_layer_scale(1280, 720, 1280, 760);
    assert(small_jump[0] > 1.0F && small_jump[1] >= 1.0F && small_jump[0] < 1.1F);
    // The chain: a layer's picture is drawn into the next layer's target (1 -> 2 -> 3 -> 0 -> window), so the product
    // of the scales along the chain from a layer to the window is that layer's own scale, whichever layers are stale.
    const Size old_size{1280, 720}, new_size{1280, 1024};
    constexpr std::array<std::size_t, 4> above{0, 2, 3, 0};
    for (unsigned mask = 0; mask < 16; ++mask) {
        std::array<Size, 4> sizes{};
        for (std::size_t index = 0; index < 4; ++index) sizes[index] = (mask >> index) & 1U ? new_size : old_size;
        const auto scales = layer_picture_scales(sizes, new_size[0], new_size[1]);
        for (std::size_t index = 0; index < 4; ++index) {
            std::array<float, 2> product{1.0F, 1.0F};
            for (std::size_t at = index;; at = above[at]) {
                product[0] *= scales[at][0];
                product[1] *= scales[at][1];
                if (at == 0) break;
            }
            const auto own = stale_layer_scale(sizes[index][0], sizes[index][1], new_size[0], new_size[1]);
            assert(std::abs(product[0] - own[0]) < 1e-5F && std::abs(product[1] - own[1]) < 1e-5F);
        }
        if (mask == 15) for (const auto& scale : scales) assert(scale[0] == 1.0F && scale[1] == 1.0F);
    }
}

void campaign_start_uses_authored_home_transform() {
    // WGP-41/42: Equal Footing Underworld's authored Hypori position.
    PlanetCamera camera;
    camera.position({160.0F, -320.0F, 999.0F});
    const auto pose = camera.pose();
    assert(pose.target.x == 160.0F && pose.target.y == -320.0F && pose.target.z == 10.0F);
    assert(pose.yaw_degrees == 0.0F && pose.pitch_degrees == 30.0F && pose.distance == 700.0F);
    const auto rendered = fixed_camera(pose, 1280, 720, galactic_vertical_fov(1280, 720));
    assert(std::abs(rendered.eye[0] - 160.0F) < 0.001F);
    assert(std::abs(rendered.eye[1] - 360.0F) < 0.001F);
    assert(std::abs(rendered.eye[2] - (320.0F + std::sqrt(3.0F) * 350.0F)) < 0.001F);
    assert(rendered.near_plane == 10.0F && rendered.far_plane == 10000.0F);
    // WGP-43: resize preserves horizontal full angle, converting only the aspect.
    const float tangent = std::tan(std::atan(0.5F) * 0.5F);
    for (const auto width : {960U, 1280U}) {
        const float vertical = galactic_vertical_fov(width, 720);
        const float focal = 360.0F / std::tan(vertical * std::numbers::pi_v<float> / 360.0F);
        assert(std::abs(focal - static_cast<float>(width) * 0.5F / tangent) < 0.001F);
    }
    // Positioning does not apply the ordinary drag bounds or a distance clamp.
    CameraConstants authored;
    authored.initial_pullback = 1234.0F;
    authored.initial_pitch = -20.0F;
    authored.scroll_plane = 25.0F;
    PlanetCamera custom(authored);
    custom.position({9000.0F, -8000.0F, -99.0F});
    const auto changed = custom.pose();
    assert(changed.target.x == 9000.0F && changed.target.y == -8000.0F && changed.target.z == 25.0F);
    assert(changed.distance == 1234.0F && changed.pitch_degrees == 20.0F && changed.yaw_degrees == 0.0F);
}

void native_ai_is_on_by_default_and_off_disables_it() {
    NativeAiFlag flag;
    assert(flag.enabled && !flag.invalid);
    apply_native_ai_flag(flag, "off");
    assert(!flag.enabled && !flag.invalid);
    apply_native_ai_flag(flag, "on");
    assert(flag.enabled && !flag.invalid);
    apply_native_ai_flag(flag, "maybe");
    assert(flag.invalid);
}

// WST-142: while a plot has switched fleet combining off, the owner's merge, launch into the same planet's orbit and
// landing on an own planet are refused; a landing on another player's planet, a launch towards another planet and every
// other player's drop are not.
void fleet_combine_off_refuses_merges_and_own_landings() {
    namespace gc = eawr::sim::galactic;
    MapInput input;
    const std::vector<InputPlanet> planets{{101, {}, 1, true}, {102, {}, 2, true}};
    const DropIntent merge{DropKind::merge, 601, 602, 101, {}, 0, {}, {}};
    const DropIntent own_land{DropKind::land, 601, 0, 101, {}, 0, {}, {}};
    const DropIntent enemy_land{DropKind::land, 601, 0, 102, {}, 0, {}, {}};
    const DropIntent lift{DropKind::launch, 8001, 601, 101, {}, 0, {}, {}};
    const DropIntent away{DropKind::launch, 8001, 0, 101, {101, 102}, 2, {}, {}};
    for (const auto* drop : {&merge, &own_land, &enemy_land, &lift, &away}) assert(input.command(*drop, planets));
    input.combine_off_for = 1;
    assert(!input.command(merge, planets));
    assert(!input.command(own_land, planets));
    assert(!input.command(lift, planets));
    assert(input.command(enemy_land, planets) && std::holds_alternative<gc::LandFleet>(*input.command(enemy_land, planets)));
    assert(input.command(away, planets) && std::holds_alternative<gc::LaunchFleet>(*input.command(away, planets)));
    input.combine_off_for = 2;
    assert(!input.command(merge, planets) && input.command(own_land, planets) && !input.command(enemy_land, planets));
    input.combine_off_for.reset();
    assert(input.command(merge, planets) && input.command(own_land, planets) && input.command(lift, planets));
}

} // namespace

void pathfinder_slot_contracts() {
    namespace gc = eawr::sim::galactic;
    namespace ui = eawr::presentation::ui;
    gc::FleetControlSetup control;
    control.types = {{10, false, true, false, true}, {11, false, true, false, false}, {12, true, true, false, true}};
    std::vector<gc::Fleet> fleets{{1, 1, 101, {{20,10}, {21,10}, {22,11}, {23,12}}, 0}, {2, 2, 101, {{30,10}}, 1}};
    std::vector<gc::Seat> seats{{eawr::sim::SeatId{1}, 1}};
    gc::GalacticClock clock;
    const auto snapshot = [&] { return gc::GalacticSnapshot(0, clock, {}, {}, {}, fleets, {}, {}, control, {}, {}, seats); };
    const auto order = [&](gc::FleetId fleet, eawr::sim::EntityId member) { return ui::fleet_pathfinder_order(snapshot(), eawr::sim::SeatId{1}, fleet, member); };
    const std::array<std::uint8_t, 1> slots{0};
    assert(!ui::fleet_pathfinder(snapshot(), 1, 101, slots));
    assert(order(1,20) && order(1,23) && order(1,0));
    assert(!order(1,22) && !order(1,999) && !order(2,30) && !order(999,0));
    seats[0].active = false; assert(!order(1,20)); seats[0].active = true;
    seats[0].kind = gc::SeatKind::ai; assert(!order(1,20)); seats[0].kind = gc::SeatKind::human;
    fleets[0].motion.transit.emplace(); assert(!order(1,20) && !order(1,0)); fleets[0].motion.transit.reset();
    fleets[0].orbit = 0; assert(!order(1,20)); fleets[0].orbit = 101;
    clock.pause_depth = 1; assert(!order(1,20));
    control.pause = gc::PausePolicy::admit_all(); assert(order(1,20));
    assert(!ui::fleet_pathfinder_order(snapshot(), eawr::sim::SeatId{1}, 1, 20, true));
    clock.pause_depth = 0;
    control.gates.queued_campaign_conflict = true;
    assert(!ui::fleet_pathfinder_order(snapshot(), eawr::sim::SeatId{1}, 1, 20, false, true));
    assert(!ui::fleet_pathfinder_order(snapshot(), eawr::sim::SeatId{1}, 1, 0, false, true));
    control.gates.queued_campaign_conflict = false; control.gates.active_speech = true;
    assert(!ui::fleet_pathfinder_order(snapshot(), eawr::sim::SeatId{1}, 1, 20, true, true));
    seats.push_back({eawr::sim::SeatId{2}, 1});
    assert(ui::fleet_pathfinder_order(snapshot(), eawr::sim::SeatId{1}, 1, 20, true, true));
    seats.pop_back(); control.gates.active_speech = false;
    fleets[0].members[0].pathfinder = true;
    const auto shown = snapshot(); const auto before = shown.canonical_bytes();
    const auto selected = ui::fleet_pathfinder(shown, 1, 101, slots);
    assert(selected && selected->fleet == 1 && selected->member.id == 20);
    assert(!ui::fleet_pathfinder(shown, 2, 101, slots) && !ui::fleet_pathfinder(shown, 1, 102, slots));
    gc::ObservedFleet card; card.local = true; card.owner = 1; card.planet = 101; card.orbit_slot = std::uint8_t{0}; card.count = 4;
    gc::ObservedFleetGroup group; group.count = 2; group.type = 10; group.representative = 20; group.fleet = 1;
    card.groups.push_back(group);
    // GHUD-S105: the box member and the remaining ship need not have the same saved cell.
    card.groups[0].gui_index = 7;
    ui::separate_pathfinder(card, shown, 20);
    assert(card.count == 4 && card.groups.size() == 1 && card.groups[0].count == 1 && card.groups[0].representative == 21);
    card.orbit_slot.reset(); card.groups = {group};
    ui::separate_pathfinder(card, shown, 20, slots);
    assert(card.groups[0].count == 1 && card.groups[0].representative == 21);
    card.groups = {group};
    ui::separate_pathfinder(card, shown, 30, slots); // same type, different owner
    assert(card.groups[0].count == 2);
    card.groups[0].count = 1; card.groups[0].type = 11; card.groups[0].representative = 22;
    ui::separate_pathfinder(card, shown, 22, slots);
    assert(card.groups.empty() && card.count == 4);
    assert(shown.canonical_bytes() == before); // UI-07: view/offer/packing leave publication bytes unchanged.
    fleets[0].members[0].pathfinder = false;
    assert(!ui::fleet_pathfinder(snapshot(), 1, 101, slots));
}

// Owner decision B (11-25): fog off (the reveal view) shows an enemy planet's ACTUAL income; fog on keeps the
// observer filter (basic only unless the faction knows the income). Own planets show actual in both.
void fog_off_reveals_enemy_actual_income_fog_on_does_not() {
    namespace gc = eawr::sim::galactic;
    const auto whole = [](std::int64_t value) { return eawr::sim::math::Fixed::from_raw(value * eawr::sim::math::Fixed::scale); };
    auto setup = synthetic_live_setup();
    for (auto& planet : setup.planets) if (planet.id == 102) planet.owner = 2;
    setup.observer.emplace();
    setup.observer->human_observers = {1}; setup.observer->solo_reference_human = 1;
    setup.observer->players.push_back({1, false, false, 0, 0, {}});
    setup.observer->types.push_back({1, false, false, false});
    for (const auto& planet : setup.planets) {
        gc::ObserverPlanet row; row.planet = planet.id;
        setup.observer->planets.push_back(row);
        gc::ObserverRecord record{1, planet.id, planet.id == 101 || planet.id == 102};
        // The own planet knows its income; the enemy planet is discovered without income knowledge.
        if (planet.id == 101) record.mask |= gc::bit(gc::Intelligence::income);
        setup.observer->records.push_back(record);
    }
    gc::EconomyForecast forecast;
    forecast.player = 1; forecast.credit_multiplier = whole(2);
    for (const gc::PlanetId id : {gc::PlanetId{101}, gc::PlanetId{102}}) {
        gc::PlanetIncomeForecast row;
        row.planet = id; row.basic = whole(40); row.actual = whole(190);
        // The sim's breakdown of that figure: the basic income plus the planet's structure sources.
        row.breakdown = std::vector<gc::PlanetIncomeForecast::Line>{
            {gc::PlanetIncomeForecast::Line::Kind::base, 0, whole(40)},
            {gc::PlanetIncomeForecast::Line::Kind::source, 7, whole(150)}};
        forecast.planets.push_back(row);
    }
    // The constructor derives observations for player 0 when none are given, so hand it the view player's.
    const auto observations = std::make_shared<const std::vector<gc::ObservedPlanet>>(
        gc::observed_planets(*setup.observer, setup.fleets, {1}));
    const std::shared_ptr<const gc::GalacticSnapshot> truth(new gc::GalacticSnapshot(10, {}, setup.players,
        setup.planets, setup.routes, setup.fleets, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, setup.observer, {}, {},
        {}, observations, forecast));
    const auto row_of = [](const gc::GalacticSnapshot& snapshot, gc::PlanetId id) -> const gc::PlanetIncomeForecast* {
        const auto* value = snapshot.economy_forecast();
        if (!value) return nullptr;
        const auto row = std::find_if(value->planets.begin(), value->planets.end(), [id](const auto& item) { return item.planet == id; });
        return row == value->planets.end() ? nullptr : &*row;
    };
    // Fog on: the enemy planet shows its basic income only, the own planet its actual income.
    const auto* fogged_enemy = row_of(*truth, 102);
    assert(fogged_enemy && fogged_enemy->basic == whole(40) && !fogged_enemy->actual && !fogged_enemy->breakdown);
    const auto* fogged_own = row_of(*truth, 101);
    assert(fogged_own && fogged_own->actual && *fogged_own->actual == whole(190));
    // Fog off: both planets carry the actual figure, and the truth publication is untouched.
    const auto revealed = reveal_snapshot(truth);
    const auto* open_enemy = row_of(*revealed, 102);
    assert(open_enemy && open_enemy->basic == whole(40) && open_enemy->actual && *open_enemy->actual == whole(190));
    // The enemy row equals the owner's own row (actual and breakdown), and its breakdown rows sum to the actual figure.
    assert(open_enemy->breakdown && open_enemy->breakdown->size() == 2);
    assert((*open_enemy->breakdown)[0].income.raw() + (*open_enemy->breakdown)[1].income.raw() == open_enemy->actual->raw());
    assert(open_enemy->actual == row_of(*revealed, 101)->actual && open_enemy->breakdown == row_of(*revealed, 101)->breakdown);
    const auto* open_own = row_of(*revealed, 101);
    assert(open_own && open_own->actual && *open_own->actual == whole(190));
    assert(row_of(*truth, 102) && !row_of(*truth, 102)->actual);
    // The reveal view reads the publication's own rows, however often it is derived; the rest of the forecast is the same.
    assert(revealed->economy_forecast() == truth->unfiltered_economy_forecast().get());
    assert(reveal_snapshot(truth)->economy_forecast() == revealed->economy_forecast());
    assert(revealed->economy_forecast()->credit_multiplier == whole(2) && truth->economy_forecast()->credit_multiplier == whole(2));
    // The multiplier is the view player's: the enemy's figure is the one before the owner's multiplier (DEV-31).
    assert(row_of(*revealed, 102)->actual == whole(190));
}

int main() {
    fleet_combine_off_refuses_merges_and_own_landings();
    planet_light_uniforms_only_go_to_surfaces_that_carry_them();
    sunlight_glow_light_goes_to_mode_six_bones_only();
    invading_transports_leave_the_orbit_card_until_resolution();
    ggs_02_known_ground_counts_and_ggs_04_local_launches();
    empty_ground_slot_returns_only_while_ground_units_are_held();
    hostile_ground_slot_shows_while_a_landing_fleet_is_held();
    empty_owned_planet_without_a_base_is_a_ground_receiver();
    ggs_09_sanitized_ground_representatives();
    unknown_ground_companies_are_counted_per_type();
    ggs_09_native_fixture_qualifies_all_live_combat_queries();
    ghud_s102_ground_popup_rows_mark_stealth_companies();
    pause_preview_matches_published_policy_and_holds();
    paused_slot_release_follows_the_pause_policy();
    paused_departure_is_transit_at_route_start_until_resume();
    pathfinder_slot_contracts();
    native_ai_is_on_by_default_and_off_disables_it();
    planet_bonus_metadata_survives_view_projection();
    synthetic_fleets_draw_without_an_observer_only_for_the_fixture();
    destroyed_planet_selects_its_authored_destroyed_model();
    corruption_attachment_edges_and_events_follow_admitted_facts();
    ability_map_effects();
    corruption_parameters_and_retained_pairs();
    corruption_projection_rejects_undiscovered_and_other_observers();
    corruption_links_follow_the_planet_graph_not_only_drawn_routes();
    corruption_connection_work_follows_edges();
    live_fleets_follow_observer_presence_and_transit_visibility();
    transit_reveal_range_and_path_context();
    galaxy_reveal_is_a_draw_only_omniscient_view();
    fog_off_reveals_enemy_actual_income_fog_on_does_not();
    galaxy_reveal_leaves_a_seeded_session_untouched();
    transit_fixture_moves_before_repausing();
    live_transit_overrides_orbit_and_synthetic_interpolation();
    live_snapshots_replace_dynamic_fixture_fields();
    coop_seats_share_the_faction_view();
    colours_follow_the_owning_faction();
    fleets_group_per_faction_in_orbit();
    bad_snapshots_and_seats_are_refused();
    the_camera_frames_and_clamps();
    ctrl_middle_drag_tilts_and_yaws_clamped_inverted_and_fades_in_the_focused_view();
    overview_wheel_zoom_out_extends_the_pullback_and_keeps_the_zoom_in_limit();
    overview_pan_follows_the_yaw();
    planet_flights_follow_wall_time_and_stock_transforms();
    battle_zoom_follows_wgui_129();
    battle_fade_runs_on_the_doubled_clock();
    battle_zoom_ends_within_the_arrival_distance();
    battle_zoom_keeps_a_planet_view();
    planet_flights_are_counted_for_the_cue();
    radar_camera_rectangle_follows_zoom_and_pan();
    radar_fit_keeps_the_default_and_expands_only_when_requested();
    fitted_radar_uses_loaded_galaxy_positions();
    pan_drag_and_radar_are_separate_transforms();
    campaign_start_uses_authored_home_transform();
    wide_windows_keep_the_16_9_vertical_extent();
    a_stale_galaxy_layer_lands_where_the_common_camera_projects_it();
    return 0;
}
