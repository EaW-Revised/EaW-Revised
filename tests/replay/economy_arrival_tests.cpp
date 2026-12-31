#include "economy_support.hpp"
#include "eawr/checkpoint/checkpoint.hpp"
#include "eawr/checkpoint/tactical.hpp"
#include "eawr/platform/live_session.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace economy_test_support {

// FL-01..07, FL-12: reinforced carriers use the same hangar, only after hyperspace.
static void reinforced_carrier_contract(const bool hero) {
    constexpr tactical::TypeId bomber = 80;
    const tactical::TypeId deployed = hero ? 99 : ship_type;
    auto economy = rules();
    if (hero) {
        economy.heroes = {{ship_type, deployed, {}}};
        auto footprint = economy.footprints.front();
        footprint.type = deployed;
        economy.footprints.push_back(footprint);
    }
    auto table = motion();
    auto bombing = table.squadrons.squadrons.front();
    bombing.type_id = bomber;
    table.squadrons.squadrons.push_back(bombing);
    table.squadrons.spawners = {{deployed, {{squadron_type, 2, 0}, {bomber, 1, 0}}, 150,
        {{0, at(15, 0, -9), at(1, 0, -1)}}, true}};
    auto initial = setup();
    initial.units.push_back({3, deployed, human, at(-3000, -1000), math::identity_quat(), {}});
    const tactical::TacticalReplay replay{initial, 1100,
        {buy(0, human, 0, human_station, ship_type), reinforce(451, human, 1, ship_type, at(-2000, 1000))}};
    std::vector<std::string> expected;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto created = tactical::TacticalSession::from_replay(replay, sensors, {}, table, std::nullopt,
            {}, {}, {}, economy);
        expect(static_cast<bool>(created), "carrier arrival fixture starts");
        if (!created) return;
        auto world = std::move(created).value();
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        sim::EntityId carrier{};
        std::map<sim::EntityId, std::vector<std::uint64_t>> launches;
        std::map<sim::EntityId, std::map<tactical::TypeId, int>> counts;
        std::set<sim::EntityId> seen_containers;
        std::vector<std::string> hashes;
        while (world.completed_tick() < replay.final_tick_count) {
            if (workers != 1) world.scramble_storage_for_testing();
            const auto stepped = world.step(executor);
            expect(static_cast<bool>(stepped), "carrier arrival step succeeds");
            if (!stepped) return;
            for (const auto& event : stepped.value().snapshot->events()) {
                if (event.kind == tactical::EventKind::order_accepted && event.order == tactical::OrderKind::reinforce)
                    carrier = event.unit;
            }
            for (const auto& squadron : world.squadrons()) {
                const auto state = world.squadron_state(squadron.container);
                if (!state || (state->spawner != 3 && state->spawner != carrier)) continue;
                const auto* container = instance(*world.snapshot(), squadron.container);
                expect(container == nullptr || container->launched_by == state->spawner,
                    "#10110: the snapshot names the carrier that launched the squadron, from the launch tick on");
                if (!seen_containers.insert(squadron.container).second) continue;
                auto& seen = counts[state->spawner];
                expect(container != nullptr, "launched squadron has its container");
                if (container == nullptr) return;
                ++seen[state->squadron_type];
                launches[state->spawner].push_back(world.completed_tick());
                if (state->spawner == carrier) {
                    expect(world.completed_tick() >= 602, "FL-12: no squadron launches during arrival");
                    const auto units_now = world.units();
                    const auto found = std::find_if(units_now.begin(), units_now.end(), [&](const auto& value) {
                        return value.entity_id == squadron.container;
                    });
                    expect(found != units_now.end() && found->position == at(-1985, 1000, -99),
                        "FL-06: launch at transformed bay attachment");
                    expect(state->escorted == carrier, "FL-07: launched squadron escorts bought carrier");
                }
            }
            hashes.push_back(stepped.value().state_sha256 + ',' + stepped.value().snapshot->sha256());
        }
        expect(carrier != sim::invalid_entity_id, "carrier was bought and reinforced");
        for (const auto id : {sim::EntityId{3}, carrier}) {
            expect(counts[id][squadron_type] == 2 && counts[id][bomber] == 1,
                "FL-02/11: starting and bought carriers launch two interceptor and one bomber squads once");
            const auto& frames = launches[id];
            if (frames.size() == 3) {
                auto first_service = tactical::initial_spawner(initial.seed, id == 3 ? 1 : 452, id).next_service_frame;
                if (id != 3) while (first_service < 602) first_service += 30;
                expect(frames[0] == first_service, "FL-01/12: first eligible service launches, with no extra delay");
                expect(frames[1] - frames[0] == 150 && frames[2] - frames[1] == 150,
                    "FL-05: subsequent squads are five seconds apart");
            }
        }
        const auto final_units = world.units();
        const auto bought = std::find_if(final_units.begin(), final_units.end(), [carrier](const auto& unit) {
            return unit.entity_id == carrier;
        });
        expect(bought != final_units.end() && bought->type_id == deployed,
            "FL-12: hangar follows the deployed carrier, including a converted hero company");
        expect(ledger(world, human)->pool.empty() && world.snapshot()->economy().front().population == 2,
            "FL-12: carrier consumes population, its launched squadrons are free");
        if (expected.empty()) expected = hashes;
        expect(hashes == expected, "carrier launch hashes/snapshots agree on 1/2/4/8 workers and scrambled storage");
    }
}

void test_reinforced_carrier() {
    reinforced_carrier_contract(false);
    reinforced_carrier_contract(true);
}

void test_arrival_table() {
    const auto ease = [](const double t) { return t <= 0.5 ? 4 * t / 3 : 2.0 / 3 + 8.0 / 3 * (t - t * t / 2 - 3.0 / 8); };
    double lane = 7500;
    for (int j = 1; j <= 10; ++j) lane += 750 - 741.875 * ease(j / 10.0);
    lane += 75 * 8.125;
    for (int j = 1; j <= 30; ++j) lane += 8.125 * (1 - ease(j / 30.0));
    expect(std::abs(real(tactical::arrival_tail(0)) - lane) < 1e-4, "PU-35: the lane is the sum of the table");
    expect(tactical::arrival_tail(0) == tactical::arrival_tail(24), "PU-35: nothing moves before frame 25");
    expect(tactical::arrival_tail(24).raw() - tactical::arrival_tail(25).raw() == units(750).raw(), "PU-35: frame 25 flies 750");
    expect(tactical::arrival_tail(44).raw() - tactical::arrival_tail(45).raw() == Fixed::from_raw(one * 65 / 8).raw(),
        "PU-35: frame 45 flies 8.125");
    expect(std::abs(real(Fixed::from_raw(tactical::arrival_tail(38).raw() - tactical::arrival_tail(39).raw()))
               - (750 - 741.875 * 2.0 / 3)) < 1e-6,
        "PU-35: frame 39 flies 750 - 741.875 E(1/2)");
    expect(tactical::arrival_tail(149).raw() == 0 && tactical::arrival_tail(150).raw() == 0, "PU-35: the lane ends at frame 149");
    bool falling = true;
    for (std::uint32_t frame = 1; frame < tactical::arrival_frames; ++frame) {
        falling = falling && tactical::arrival_tail(frame) <= tactical::arrival_tail(frame - 1);
    }
    expect(falling, "PU-35: the unit only ever flies forward");
    expect(tactical::population_count(0) == 0 && tactical::population_count(1) == 1
            && tactical::population_count(tactical::population_share_scale) == 1
            && tactical::population_count(tactical::population_share_scale + 1) == 2,
        "PU-21: a fraction rounds up");
    expect(3 * tactical::population_share(1, 3) == tactical::population_share_scale, "PU-21: three craft share one exactly");
    // #753: a squadron too large for exact shares still counts its own value, and a partial one its rounded-up fraction.
    for (const std::uint32_t members : {17U, 19U, 34U, 186U, 1000U}) for (const std::uint32_t value : {1U, 2U, 5U}) {
        const auto share = tactical::population_share(value, members);
        bool exact = true;
        for (std::uint32_t left = 0; left <= members; ++left)
            exact = exact && tactical::population_count(left * share) == (left * value + members - 1) / members;
        expect(exact, "WPR-41: every surviving part of a large squadron counts its exact fraction, rounded up");
        expect(tactical::population_count(members * share, units(1)) == value
                && tactical::population_count(3 * tactical::population_share_scale + members * share) == value + 3,
            "WPR-41: a whole large squadron counts whole under any allowance and beside other units");
    }
    // WR-04: only a fraction strictly above the authored allowance rounds up.
    const auto half = Fixed::from_raw(Fixed::scale / 2);
    expect(tactical::population_count(tactical::population_share(1, 2), half) == 0
            && tactical::population_count(tactical::population_share(1, 2) + 1, half) == 1
            && tactical::population_count(tactical::population_share_scale + 2 * tactical::population_share(1, 3), half) == 2
            && tactical::population_count(tactical::population_share_scale + tactical::population_share(1, 3), half) == 1,
        "WR-04: a fraction at the allowance stays down, one above it rounds up");
}
void hero_deployment() {
    // WHE-06/07: both containment branches, parent validation and team-member setup.
    tactical::UnitState carrier;
    carrier.entity_id = 1;
    tactical::CarriedObject team;
    team.entity_id = 2;
    tactical::CarriedObject member;
    member.entity_id = 3;
    member.model_visible = member.collidable = member.selected = member.movement_coordinated = true;
    team.members.push_back(member);
    expect(tactical::contain_object(carrier, team, true) && team.parent == 1
        && team.members[0].parent == 2 && team.members[0].limbo && team.members[0].combat_preserved
        && !team.members[0].model_visible && !team.members[0].collidable && !team.members[0].selected,
        "WHE-06/07: contained team members enter limbo first, with preserved combat");
    expect(!tactical::contain_object(carrier, team, false) && carrier.contained.size() == 1,
        "WHE-06: an already parented object is rejected without adding another rider");

    std::vector<std::string> reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        for (const auto deployed : {ship_type, squadron_type, craft_type}) {
            auto economy = rules();
            economy.heroes = {{ship_type, deployed, {{101, true, false}, {102, false, true}}}};
            for (auto& menu : economy.menus) menu.options[0].requirements.current_player = 1;
            tactical::DurabilityTable health;
            health.profiles = {{ship_type, units(100), std::nullopt, false, {}}};
            auto flight = motion();
            if (deployed == squadron_type) {
                auto& team_profile = flight.squadrons.squadrons.front();
                team_profile.members.resize(7, craft_type);
                team_profile.offsets.resize(7, at(0, 0));
            }
            if (deployed == craft_type) {
                flight.squadrons.squadrons.insert(flight.squadrons.squadrons.begin(),
                    {craft_type, {craft_type}, {at(0, 0)}, units(1000), units(200), units(300), units(20)});
            }
            auto made = tactical::TacticalSession::create(setup(), sensors, health, flight, std::nullopt, {}, {}, {}, economy);
            expect(static_cast<bool>(made), "WHE-49: converted hero session is valid");
            if (!made) continue;
            auto world = std::move(made).value();
            eawr::platform::ThreadWorkerAdapter executor(workers);
            expect(static_cast<bool>(world.submit(buy(0, human, 0, human_station, ship_type))), "buy logical company");
            expect(static_cast<bool>(world.submit(reinforce(451, human, 1, ship_type, at(-2000, 1000)))), "deploy logical company");
            expect(static_cast<bool>(world.submit(buy(452, human, 2, human_station, ship_type))), "attempt second company purchase");
            std::vector<std::string> hashes;
            while (world.completed_tick() < 454) {
                const auto stepped = world.step(executor);
                expect(static_cast<bool>(stepped), "hero frame succeeds");
                if (!stepped) break;
                if (world.completed_tick() >= 451) hashes.push_back(stepped.value().state_sha256);
                for (const auto& squadron : stepped.value().snapshot->squadrons()) {
                    const auto* view = instance(*stepped.value().snapshot, squadron.container);
                    expect(view && !view->garrison_unit,
                        "WU-37: purchased hyperspace teams are unmarked from their birth");
                }
                // WU-37/39a (#6931): neither the starting force nor a purchased single ship carries the mark,
                // so no bracket flag is drawn for them (a hangar birth is the only marked path).
                for (const auto& unit : stepped.value().snapshot->instances()) {
                    if (deployed != ship_type || unit.type_id != ship_type) continue;
                    expect(!unit.garrison_unit, "WU-37: starting and purchased units are unmarked from their birth");
                }
            }
            const auto live = world.units();
            const auto found = std::find_if(live.begin(), live.end(), [](const auto& unit) { return unit.purchase_type == ship_type; });
            expect(found != live.end() && found->type_id == deployed && found->contained.size() == 2,
                "WHE-02/49: ship or team preserves purchase identity and both authored riders");
            expect(ledger(world, human)->queues[0].empty(), "WPR-33: deployed company still consumes its logical current limit");
            if (deployed == squadron_type && found != live.end()) {
                expect(world.squadrons().size() == 1 && world.squadrons().front().container == found->entity_id
                    && world.squadrons().front().members.size() == 7,
                    "WHE-SQ-01: converted hero creates one registered container with seven ordered craft");
            }
            if (deployed == craft_type && found != live.end()) {
                expect(world.squadrons().size() == 1 && world.squadrons().front().container == found->entity_id
                    && world.squadrons().front().members == std::vector<sim::EntityId>{found->entity_id}
                    && world.craft_state(found->entity_id),
                    "WHE-SQ-02: a reinforced solo hero initializes flight without another entity");
            }
            if (found != live.end()) {
                expect(found->contained[0].parent == found->entity_id && !found->contained[0].combat_preserved
                    && found->contained[0].limbo && found->contained[1].generic_hero,
                    "WHE-01/06/07: non-preserved riders keep distinct flags and carrier parent");
            }
            const auto baseline_slot = deployed == ship_type ? 0U : deployed == squadron_type ? 4U : 8U;
            if (workers == 1) reference.insert(reference.end(), hashes.begin(), hashes.end());
            else expect(hashes.size() == 4 && std::equal(hashes.begin(), hashes.end(), reference.begin() + baseline_slot),
                "hero conversion canonical hashes match at 1/2/4/8 workers");
            if (deployed != ship_type) {
                step_to(world, 620);
                expect(!world.snapshot()->squadrons().empty(), "WU-37: purchased team survives its arrival");
                for (const auto& squadron : world.snapshot()->squadrons()) {
                    const auto* view = instance(*world.snapshot(), squadron.container);
                    expect(view && !view->arrival && !view->garrison_unit,
                        "WU-37: a purchased team stays unmarked after hyperspace completes");
                }
            }
            if (deployed == ship_type && found != live.end()) {
                const auto id = found->entity_id;
                const auto rider0 = found->contained[0].entity_id;
                const auto rider1 = found->contained[1].entity_id;
                expect(static_cast<bool>(world.submit({{454, human, 3}, {id}, tactical::DamagePayload{units(100)}})),
                    "destroy hero carrier");
                const auto deaths = step_to(world, 455);
                std::vector<sim::EntityId> destroyed;
                for (const auto& event : deaths)
                    if (event.kind == tactical::EventKind::unit_destroyed) destroyed.push_back(event.unit);
                expect(destroyed == std::vector<sim::EntityId>{rider0, rider1, id},
                    "WHE-41/50: carrier death destroys contained identities before carrier");
                expect(static_cast<bool>(world.submit(buy(455, human, 4, human_station, ship_type))), "pay for replacement hero");
                step_to(world, 456);
                expect(ledger(world, human)->queues[0].size() == 1 && ledger(world, human)->pool.empty(),
                    "WHE-38/40: death releases logical current limit; replacement is queued and paid");
                step_to(world, 906);
                const auto after = world.units();
                expect(after.size() == 2 && ledger(world, human)->pool == std::vector<tactical::TypeId>{ship_type},
                    "WHE-38: hero has no automatic revival; paid replacement waits in pool");
            }
        }
    }
}

void test_script_change_owner_population() {
    // Lua Change_Owner: a brought-in ship's population share counts for the new owner and no longer for the old one.
    hero_deployment();
    auto world = session();
    if (!world) return;
    expect(static_cast<bool>(world->submit(buy(0, human, 0, human_station, ship_type))), "Change_Owner population: buy a ship");
    step_to(*world, 451);
    const auto id = world->next_entity_id();
    expect(static_cast<bool>(world->submit(reinforce(451, human, 1, ship_type, at(-2000, 1000)))), "Change_Owner population: bring it in");
    step_to(*world, 452);
    const auto population_of = [&](const tactical::PlayerId player) -> std::optional<std::uint32_t> {
        for (const auto& view : world->snapshot()->economy()) if (view.player == player) return view.population;
        return std::nullopt;
    };
    expect(population_of(human) == 2U && population_of(ai) == 0U, "Change_Owner population: the ship counts for its first owner");
    expect(static_cast<bool>(world->submit(tactical::PlayerCommand{{452, human, 2}, {id}, tactical::ScriptChangeOwnerPayload{ai}})),
        "Change_Owner population: the change submits");
    step_to(*world, 454);
    const auto moved = world->unit_state(id);
    expect(moved && moved->owner == ai, "Change_Owner population: the ship changed owner");
    expect(population_of(human) == 0U && population_of(ai) == 2U,
        "Change_Owner population: the share counts for the new owner and no longer for the old one");
}

void test_reinforce_ship() {
    hero_deployment();
    auto world = session();
    if (!world) return;
    expect(static_cast<bool>(world->submit(buy(0, human, 0, human_station, ship_type))), "buy a ship");
    step_to(*world, 451);
    expect(ledger(*world, human)->pool.size() == 1, "the ship is pooled");
    const auto point = at(-2000, 1000);
    const auto id = world->next_entity_id();
    expect(static_cast<bool>(world->submit(reinforce(451, human, 1, ship_type, point))), "bring it in");
    auto events = step_to(*world, 452);
    expect(!events.empty() && events.back().kind == tactical::EventKind::order_accepted && events.back().unit == id
            && events.back().order == tactical::OrderKind::reinforce,
        "PC-05: the reinforcement is accepted and names its unit");
    expect(ledger(*world, human)->pool.empty(), "PU-34: it leaves the pool");
    const auto views = world->snapshot()->economy();
    expect(!views.empty() && views[0].population == 2, "PU-34: it counts toward the population at once");
    const auto* created = instance(*world->snapshot(), id);
    expect(created != nullptr && created->arrival == 0U, "PU-35: arrival frame 0 in its first frame");
    expect(created != nullptr && created->visible_to == 1U, "PU-37: while hidden only its own team sees it");
    const auto lane = tactical::arrival_tail(0);
    const auto units_now = world->units();
    const auto self = std::find_if(units_now.begin(), units_now.end(), [id](const tactical::UnitState& unit) { return unit.entity_id == id; });
    expect(self != units_now.end() && self->position.x.raw() == point.x.raw() - lane.raw() && self->position.y == point.y,
        "PU-35: it starts D behind the point along its facing (yaw 0: +X)");
    expect(self != units_now.end() && self->position.z == units(-90),
        "LZ-01, PL-08: a bought single ship is created at its own height (Nebulon-B-like: -90) on the point, no search");
    expect(static_cast<bool>(world->submit({{460, human, 2}, {id}, tactical::StopPayload{}})), "an order during the arrival");
    events = step_to(*world, 461);
    expect(!events.empty() && events.back().reason == tactical::RejectReason::arriving, "PU-39: refused while arriving");
    step_to(*world, 486);
    created = instance(*world->snapshot(), id);
    expect(created != nullptr && created->arrival == 34U && created->visible_to == 1U, "PU-36: still hidden at frame 34");
    step_to(*world, 487);
    created = instance(*world->snapshot(), id);
    expect(created != nullptr && created->arrival == 35U && created->visible_to == 3U, "PU-36: shown from frame 35");
    const auto cues = world->snapshot()->economy_cues();
    expect(cues.size() == 2 && cues.back().kind == tactical::BattleEconomyCue::Kind::arrival
        && cues.back().owner == human && cues.back().type == ship_type
        && cues.back().tick == 486 && cues.back().visible_to == 3U,
        "WR-37: one spatial arrival notification at frame 35, with its owner and visibility");
    step_to(*world, 601);
    expect(world->arrivals().size() == 1, "PU-35: still arriving at frame 149");
    const auto unloaded = step_to(*world, 602);
    expect(std::count_if(unloaded.begin(), unloaded.end(), [id](const tactical::Event& event) {
        return event.kind == tactical::EventKind::reinforcement_unloaded && event.unit == id;
    }) == 1, "WR-40: exactly one unloaded notification at frame 150");
    created = instance(*world->snapshot(), id);
    const auto landed = world->units();
    const auto rest = std::find_if(landed.begin(), landed.end(), [id](const tactical::UnitState& unit) { return unit.entity_id == id; });
    expect(created != nullptr && !created->arrival && world->arrivals().empty(), "PU-35: the arrival ends at frame 150");
    expect(world->snapshot()->economy_cues().size() == 2,
        "WR-37: frame-35 notification remains exactly once after arrival finishes");
    expect(rest != landed.end() && rest->position == math::Vec3{point.x, point.y, units(-90)},
        "PU-35, LZ-01: it rests on the point, raised by its type's Layer_Z_Adjust");
    expect(static_cast<bool>(world->submit({{602, human, 3}, {id}, tactical::StopPayload{}})), "an order after the arrival");
    events = step_to(*world, 603);
    expect(!events.empty() && events.back().kind == tactical::EventKind::order_accepted, "PU-39: accepted once arrived");
    step_to(*world, 1000);
    expect(world->squadrons().empty(), "FL-12: a bought non-carrier never acquires a hangar or squadrons");
}

// PU-37, PU-38: how a projectile hit is taken while a unit arrives.
// OA-01..OA-07 (#10057): the campaign attacker's opening arrival, injected at session creation from the setup.
void test_opening_arrival() {
    constexpr sim::EntityId front = 3, rear = 4, flight = 5;
    auto initial = setup();
    initial.units.push_back({front, ship_type, human, at(-2000, 0), math::identity_quat(), {}});
    initial.units.push_back({rear, ship_type, human, at(-2300, 0), math::identity_quat(), {}});
    initial.units.push_back({flight, squadron_type, human, at(-2100, 300), math::identity_quat(), {}});
    for (const sim::EntityId craft : {6U, 7U, 8U})
        initial.units.push_back({craft, craft_type, human, at(-2100, 300 + static_cast<std::int64_t>(craft) * 10), math::identity_quat(), {}});
    initial.squadrons = {{flight, {6, 7, 8}}};
    initial.opening_arrival = tactical::OpeningArrivalSetup{{front, rear, flight}, false};

    const tactical::TacticalReplay replay{initial, 160,
        {{{0, human, 0}, {front}, tactical::MovePayload{at(0, 0)}}}};
    const auto written = tactical::write_replay(replay);
    expect(static_cast<bool>(written), "OA: the setup with an opening arrival is written");
    if (!written) return;
    const auto parsed = tactical::parse_replay(written.value(), "opening-arrival");
    expect(parsed && parsed.value().setup.opening_arrival == initial.opening_arrival, "OA: tag 24 round-trips");
    const auto rewritten = parsed ? tactical::write_replay(parsed.value()) : written;
    expect(rewritten && rewritten.value() == written.value(), "OA: the parsed replay writes the same bytes");
    for (const auto& bad : {std::vector<sim::EntityId>{}, std::vector<sim::EntityId>{rear, front},
             std::vector<sim::EntityId>{99}, std::vector<sim::EntityId>{6}}) {
        auto invalid = replay;
        invalid.setup.opening_arrival->units = bad;
        expect(!tactical::write_replay(invalid), "OA-01: empty, unordered, unknown and craft lists are refused");
    }

    std::vector<std::string> expected;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto created = tactical::TacticalSession::from_replay(replay, sensors, {}, motion(), std::nullopt, {}, {}, {}, rules());
        expect(static_cast<bool>(created), "OA: the opening-arrival session starts");
        if (!created) return;
        auto world = std::move(created).value();
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto start = world.arrivals();
        expect(start.size() == 6, "OA-01: each ship, the container and its three craft arrive");
        if (start.size() != 6) return;
        const auto lead = start.at(front).frame, last = start.at(rear).frame, wing = start.at(flight).frame;
        expect(lead >= 20 && lead <= 23 && last <= 3 && wing >= 10 && wing <= 13,
            "OA-04: the front of the formation gets the largest head start");
        for (const sim::EntityId craft : {6U, 7U, 8U})
            expect(start.at(craft).frame == wing && start.at(craft).opening, "UAR-04: a squadron shares one head start");
        const auto* hidden = instance(*world.snapshot(), front);
        expect(hidden != nullptr && hidden->arrival == lead && hidden->arrival_hidden() && hidden->visible_to == 1U,
            "OA-03: hidden from the first snapshot, seen only by its own team");
        const auto position = [&](const sim::EntityId id) {
            for (const auto& unit : world.units()) if (unit.entity_id == id) return unit.position;
            return math::Vec3{};
        };
        expect(position(front).x.raw() == at(-2000, 0).x.raw() - tactical::arrival_tail(0).raw(), "OA-03: placed a lane back");

        std::vector<std::string> hashes;
        std::uint64_t shown{}, landed{};
        while (world.completed_tick() < replay.final_tick_count) {
            if (workers != 1) world.scramble_storage_for_testing();
            const auto stepped = world.step(executor);
            expect(static_cast<bool>(stepped), "OA: an opening-arrival step succeeds");
            if (!stepped) return;
            if (world.completed_tick() == 1) {
                const auto& events = stepped.value().snapshot->events();
                expect(!events.empty() && events.back().reason == tactical::RejectReason::arriving,
                    "OA-07: a move order is refused while arriving, not queued");
            }
            const auto* ship = instance(*stepped.value().snapshot, rear);
            if (shown == 0 && ship != nullptr && !ship->arrival_hidden()) shown = world.completed_tick();
            if (landed == 0 && !world.arrivals().contains(rear)) landed = world.completed_tick();
            hashes.push_back(stepped.value().state_sha256 + ',' + stepped.value().snapshot->sha256());
        }
        expect(shown == tactical::opening_arrival_visible_frame - last, "OA-06: the model shows at counter 30");
        expect(landed == tactical::arrival_frames - last, "OA-06: the move ends at counter 150");
        expect(world.arrivals().empty() && position(front) == at(-2000, 0) && position(rear) == at(-2300, 0),
            "OA-07: every ship lands on its own place and the early order never runs");
        if (workers == 1) expected = hashes;
        else expect(hashes == expected, "OA: hashes are equal at " + std::to_string(workers) + " workers");
    }

    // A save taken mid-arrival restores the derived opening flag and continues identically.
    auto saved_world = tactical::TacticalSession::create(initial, sensors, {}, motion(), std::nullopt, {}, {}, {}, rules());
    auto restored = tactical::TacticalSession::create(initial, sensors, {}, motion(), std::nullopt, {}, {}, {}, rules());
    expect(saved_world && restored, "OA: checkpoint sessions start");
    if (!saved_world || !restored) return;
    step_to(saved_world.value(), 40);
    const auto bytes = saved_world.value().save_checkpoint_state();
    expect(bytes && restored.value().load_checkpoint_state(bytes.value()), "OA: a save mid-arrival restores");
    expect(restored.value().arrivals() == saved_world.value().arrivals() && !restored.value().arrivals().empty()
            && restored.value().arrivals().begin()->second.opening,
        "OA: the restored arrivals are the opening ones");
    step_to(saved_world.value(), 155);
    step_to(restored.value(), 155);
    expect(restored.value().canonical_state_bytes() == saved_world.value().canonical_state_bytes(),
        "OA: the restored battle continues identically");

    // OA-05: a held arrival waits at its counter until the story releases it.
    auto held = initial;
    held.story = tactical::StoryBattleSetup{};
    held.opening_arrival->held = true;
    const tactical::TacticalReplay story{held, 250,
        {{{60, human, 0}, {}, tactical::ScriptStoryPayload{tactical::StoryCommand::resume_arrival, 0, false}}}};
    auto held_world = tactical::TacticalSession::from_replay(story, sensors, {}, motion(), std::nullopt, {}, {}, {}, rules());
    expect(static_cast<bool>(held_world), "OA-05: a held story battle starts");
    if (!held_world) return;
    const auto waiting = held_world.value().arrivals().at(rear).frame;
    step_to(held_world.value(), 60);
    expect(held_world.value().arrivals().size() == 6 && held_world.value().arrivals().at(rear).frame == waiting,
        "OA-05: no counter advances while held");
    step_to(held_world.value(), 62);
    expect(held_world.value().arrivals().at(rear).frame == waiting + 1, "OA-05: the release resumes the count");
    step_to(held_world.value(), 220);
    expect(held_world.value().arrivals().empty(), "OA-05: the released fleet lands");
}

void test_arrival_hits() {
    auto value = rules();
    expect(tactical::arrival_hit_defense(nullptr, value) == Fixed{}, "a unit not arriving takes a hit as usual");
    tactical::ArrivalState state;
    for (const std::uint32_t frame : {0U, 34U}) {
        state.frame = frame;
        expect(!tactical::arrival_hit_defense(&state, value), "PU-37: a hit while hidden is dropped (frame " + std::to_string(frame) + ")");
    }
    for (const std::uint32_t frame : {35U, 149U}) {
        state.frame = frame;
        expect(tactical::arrival_hit_defense(&state, value) == units(-3),
            "PU-38: from frame 35 the hit takes the -3 vulnerability (frame " + std::to_string(frame) + ")");
    }
    // OA-06: the opening arrival is hit from the frame it can be targeted (30), not from 35, and adds no vulnerability.
    tactical::ArrivalState opening;
    opening.opening = true;
    for (const std::uint32_t frame : {0U, 29U}) {
        opening.frame = frame;
        expect(!tactical::arrival_hit_defense(&opening, value), "OA-06: an opening hit before the shown frame is dropped (frame " + std::to_string(frame) + ")");
    }
    for (const std::uint32_t frame : {30U, 34U, 35U}) {
        opening.frame = frame;
        expect(tactical::arrival_hit_defense(&opening, value) == Fixed{}, "OA-06: an opening arrival is hit as usual from counter 30 (frame " + std::to_string(frame) + ")");
    }
    // The window follows the rules' duration, not the arrival's end.
    value.vulnerability_frames = 60;
    state.frame = 59;
    expect(tactical::arrival_hit_defense(&state, value) == units(-3), "PU-38: vulnerable through vulnerability_frames - 1");
    state.frame = 60;
    expect(tactical::arrival_hit_defense(&state, value) == Fixed{}, "PU-38: not vulnerable from vulnerability_frames");
}

// WR-49, PU-31: a drop marks its reveal circle at the drop point at creation and the grid holds it
// through arrival, so the next drop can follow from the new edge while the ship is in hyperspace.
// #10201 (docs/behaviour/tactical-time-controls.md TM-10a): retail executes a reinforcement call-in at once, while the world is
// paused. The call-in creates the object and charges the population in the paused frame (no world service runs, the completed
// tick stays); the recording lists it for that frame; a replay of it, and the live session itself once it resumes, reach the
// same state at every tick, on 1, 2, 4 and 8 workers.
void test_paused_frame_reinforcement() {
    const auto point = at(-2000, 1000);
    // A live session paused at tick 451 with one ship in the pool; `workers` steps it, `serviced` runs the call-in at the pause.
    struct Run {
        std::vector<std::string> hashes; // the hash of every completed tick, the paused frame's state in between
        std::string paused_state;
        std::optional<tactical::TacticalReplay> record;
        sim::EntityId id{};
    };
    const auto run = [&](const std::size_t workers, const bool serviced) -> std::optional<Run> {
        auto world = session();
        if (!world) return std::nullopt;
        Run result;
        eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto step = [&](const std::uint64_t until) {
            while (world->completed_tick() < until) {
                auto stepped = world->step(executor);
                expect(static_cast<bool>(stepped), "a paused-frame fixture step succeeds");
                if (!stepped) return false;
                result.hashes.push_back(stepped.value().state_sha256);
            }
            return true;
        };
        expect(static_cast<bool>(world->submit(buy(0, human, 0, human_station, ship_type))), "TM-10a: buy a ship");
        if (!step(451)) return std::nullopt;
        result.id = world->next_entity_id();
        const auto command = reinforce(451, human, 1, ship_type, point);
        if (serviced) {
            const auto ran = world->execute_in_paused_frame(command);
            expect(ran && ran.value(), "TM-10a: the paused call-in runs in the paused frame");
            result.paused_state = world->state_sha256();
        } else {
            expect(static_cast<bool>(world->submit(command)), "TM-10a: the control submits the same call-in");
        }
        if (!step(470)) return std::nullopt;
        result.record = world->record();
        return result;
    };

    // The paused frame itself.
    {
        auto world = session();
        if (!world) return;
        const eawr::sim::InlineExecutor executor;
        expect(static_cast<bool>(world->submit(buy(0, human, 0, human_station, ship_type))), "TM-10a: buy");
        step_to(*world, 451);
        expect(ledger(*world, human)->pool.size() == 1, "TM-10a: the ship is pooled");
        const auto before = world->state_sha256();
        const auto id = world->next_entity_id();
        const auto stale = world->execute_in_paused_frame(reinforce(452, human, 1, ship_type, point));
        expect(stale && !stale.value() && world->state_sha256() == before,
            "TM-10a: a call-in keyed to another tick than the completed one is left to submit()");
        const auto ran = world->execute_in_paused_frame(reinforce(451, human, 1, ship_type, point));
        expect(ran && ran.value(), "TM-10a: the call-in runs in the paused frame");
        expect(world->completed_tick() == 451 && world->snapshot()->completed_tick() == 451,
            "TM-10a: the paused frame completes no tick");
        expect(ledger(*world, human)->pool.empty(), "TM-10a: it leaves the pool at once");
        const auto views = world->snapshot()->economy();
        expect(!views.empty() && views[0].population == 2, "TM-10a: it counts toward the population at once");
        const auto* created = instance(*world->snapshot(), id);
        expect(created != nullptr && created->arrival == 0U && created->visible_to == 1U,
            "TM-10a: the published frame shows the arriving object, hidden from the enemy");
        expect(world->arrivals().size() == 1 && world->arrivals().begin()->second.frame == 0U,
            "TM-10a: its arrival counter has not started");
        const auto events = world->snapshot()->events();
        expect(!events.empty() && events.back().kind == tactical::EventKind::order_accepted && events.back().unit == id
                && events.back().order == tactical::OrderKind::reinforce,
            "TM-10a: the published frame carries the accepted call-in");
        const auto at_pause = world->state_sha256();
        expect(at_pause != before, "TM-10a: the world changed");
        // Nothing moves, shoots or earns in the paused frame; asking again changes nothing but a refusal.
        const auto again = world->execute_in_paused_frame(reinforce(451, human, 2, ship_type, point));
        expect(again && again.value() && world->state_sha256() == at_pause && world->snapshot()->events().back().reason
                == tactical::RejectReason::not_in_pool,
            "TM-10a: a call-in with an empty pool is refused in the paused frame and changes nothing");
        const auto record = world->record();
        expect(record.final_tick_count == 452 && record.paused_frame.size() == 2 && record.paused_frame.front().sequence == 1
                && record.commands.size() == 3,
            "TM-10a: the recording lists the call-ins of the paused frame, one tick past the completed one");
        const auto stepped = world->step(executor);
        expect(static_cast<bool>(stepped), "TM-10a: the world resumes");
        if (stepped) {
            const auto* resumed = instance(*stepped.value().snapshot, id);
            expect(resumed != nullptr && resumed->arrival == 1U, "TM-10a: the arrival counter runs from the first tick after the pause");
        }
    }

    // The recording reproduces the live session, the control (same call-in submitted) differs only in the arrival's start.
    std::vector<std::string> expected;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const auto live = run(workers, true);
        if (!live || !live->record) return;
        if (expected.empty()) expected = live->hashes;
        expect(live->hashes == expected, "TM-10a: the paused-frame session hashes agree for 1/2/4/8 workers");
        const auto written = tactical::write_replay(*live->record);
        expect(static_cast<bool>(written), "TM-10a: the recording with a paused-frame call-in writes");
        if (!written) return;
        const auto parsed = tactical::parse_replay(written.value());
        expect(parsed && parsed.value() == *live->record, "TM-10a: the PAUS extension round-trips");
        if (!parsed) return;
        const auto content = rules();
        auto replayed = tactical::TacticalSession::from_replay(parsed.value(), sensors, {}, motion(), std::nullopt, {}, {}, {}, content);
        expect(static_cast<bool>(replayed), "TM-10a: the recording starts a session");
        if (!replayed) return;
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> replay_hashes;
        while (replayed.value().completed_tick() < 470) {
            auto stepped = replayed.value().step(executor);
            expect(static_cast<bool>(stepped), "TM-10a: a replay step succeeds");
            if (!stepped) return;
            replay_hashes.push_back(stepped.value().state_sha256);
        }
        // The live hashes include the 451 ticks before the pause and the 19 after it; the replay runs the same 470.
        expect(replay_hashes == live->hashes, "TM-10a: the replay reproduces every tick hash of the paused-frame session");
        // A replay that stops at the paused tick reaches the paused frame's state by run_paused_frame().
        auto restored = tactical::TacticalSession::from_replay(parsed.value(), sensors, {}, motion(), std::nullopt, {}, {}, {}, content);
        if (!restored) return;
        step_to(restored.value(), 451);
        expect(static_cast<bool>(restored.value().run_paused_frame()) && restored.value().completed_tick() == 451
                && restored.value().state_sha256() == live->paused_state,
            "TM-10a: run_paused_frame() reaches the paused frame's state");
    }
    const auto control = run(1, false);
    if (!control || !control->record) return;
    expect(control->record->paused_frame.empty(), "TM-10a: a call-in submitted as usual is not recorded for a paused frame");
    expect(control->hashes.size() == expected.size() && control->hashes != expected,
        "TM-10a: the control (the call-in a tick later) is a different world line");
}

// TMC-08: exercise the same queue identities the strip sends back, including a save between clicks.
static void test_paused_production() {
    namespace cp = eawr::checkpoint;
    constexpr tactical::TypeId level = 91;
    auto initial = setup();
    initial.queue_identities = true;
    auto content = rules(1050);
    content.income.clear();
    for (auto& menu : content.menus) {
        menu.options.front().build_frames = 1;
        menu.options.back() = {upgrade_type, tactical::BuildKind::upgrade, tactical::BuildQueue::upgrades,
            units(100), 20, 20, 0, true};
        menu.options.push_back({level, tactical::BuildKind::upgrade, tactical::BuildQueue::units,
            units(100), 20, 20, 0, true});
        menu.options.back().requirements.prerequisites = {station_type};
        menu.next_level = 41;
    }
    content.upgrades = {{upgrade_type, false, false, 0, {}}, {level, true, false, 0, {}}};
    const cp::TacticalSessionFactory factory = [&](const tactical::TacticalReplay& log) {
        return tactical::TacticalSession::from_replay(log, sensors, {}, motion(), std::nullopt, {}, {}, {}, content);
    };
    const auto build = cp::tactical_identities(initial.content_identity);
    const auto seats = cp::default_seats(initial);
    std::vector<std::string> baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto made = tactical::TacticalSession::create(initial, sensors, {}, motion(), {}, {}, {}, {}, content);
        expect(static_cast<bool>(made), "TMC-08: fixture starts");
        if (!made) return;
        auto& world = made.value();
        expect(world.submit(buy(0, human, 0, human_station, ship_type))
                && world.submit(buy(0, human, 1, human_station, squadron_type))
                && ledger(world, human)->credits == units(1050), "ordinary purchases wait for the tick");
        if (!world.step(executor) || !world.step(executor)) { expect(false, "ordinary purchases run"); return; }
        std::vector<std::string> hashes;
        std::uint64_t sequence = 2;
        const auto run = [&](const tactical::PlayerCommand& command) {
            const auto ran = world.execute_in_paused_frame(command);
            expect(ran && ran.value() && world.completed_tick() == 2, "TMC-08: command executes without a tick");
            if (!ran || !ran.value()) return false;
            hashes.push_back(world.state_sha256());
            const auto log = world.record();
            const auto saved = cp::save_tactical_checkpoint(world, world.pending_commands(), seats, build);
            expect(saved && log.paused_frame.size() == hashes.size(), "TMC-08: each click recorded once");
            if (!saved) return false;
            auto loaded = cp::load_tactical_checkpoint(saved.value(), build, factory, executor);
            auto replay = factory(log);
            expect(loaded && loaded.value().session.state_sha256() == hashes.back() && replay
                    && replay.value().step(executor) && replay.value().step(executor)
                    && replay.value().run_paused_frame() && replay.value().state_sha256() == hashes.back(),
                "TMC-08: replay and restore reach each paused state");
            return true;
        };
        const auto purchase = [&](const tactical::TypeId type) {
            return run(buy(2, human, sequence++, human_station, type));
        };
        const auto remove = [&](const std::uint32_t queue, const std::uint64_t id) {
            return run({{2, human, sequence++}, {}, tactical::CancelPayload{queue, 0, id}});
        };
        const auto ai_buy = world.execute_in_paused_frame(buy(2, ai, 0, ai_station, ship_type));
        expect(ai_buy && !ai_buy.value(), "TMC-08: AI orders stay with their tick");
        if (!purchase(upgrade_type)) return;
        expect(ledger(world, human)->credits == Fixed{} && ledger(world, human)->queues[1].empty()
                && world.snapshot()->events().back().kind == tactical::EventKind::order_rejected,
            "TMC-08: insufficient credits");
        if (!remove(0, 2)) return;
        expect(ledger(world, human)->credits == units(550), "TMC-08: pre-pause entry refunded");
        for (const auto type : {ship_type, upgrade_type, level}) {
            if (!purchase(type)) return;
            const auto queue = type == upgrade_type ? 1U : 0U;
            const auto& view = world.snapshot()->economy().front();
            expect(view.queues[queue].size() == 1 && view.queues[queue].front().entry_id != 0
                    && view.credits == units(type == ship_type ? 50 : 450), "TMC-08: real identity and immediate debit");
            if (view.queues[queue].empty() || !remove(queue, view.queues[queue].front().entry_id)) return;
            expect(ledger(world, human)->queues[queue].empty() && ledger(world, human)->credits == units(550),
                "TMC-08: exact refund within one pause");
        }
        if (!purchase(level) || !run(reinforce(2, human, sequence++, ship_type, at(-2000, 1000)))
            || !purchase(upgrade_type) || !purchase(ship_type)) return;
        expect(ledger(world, human)->pool.empty() && ledger(world, human)->queues[0].size() == 1,
            "TMC-08: call-in and purchases share the ledger, over-budget ship refused");
        if (ledger(world, human)->queues[0].empty() || ledger(world, human)->queues[1].empty()) {
            expect(false, "TMC-08: both queues have a front");
            return;
        }
        if (!remove(1, ledger(world, human)->queues[1].front().entry_id)) return;
        if (!remove(0, ledger(world, human)->queues[0].front().entry_id)) return;
        if (!purchase(level) || !purchase(level)) return;
        const auto& queue = ledger(world, human)->queues[0];
        if (queue.size() != 2) { expect(false, "TMC-08: two entries"); return; }
        if (!remove(0, queue.front().entry_id)) return;
        if (ledger(world, human)->queues[0].size() != 1) { expect(false, "TMC-08: one remaining entry"); return; }
        const auto& next = ledger(world, human)->queues[0].front();
        expect(next.complete_frame == 2 + next.frames, "TMC-08: new front starts with its full duration");
        if (workers == 1) baseline = hashes;
        expect(hashes == baseline, "TMC-08: paused states agree on 1/2/4/8 workers");
    }
}

static void test_paused_key_order() {
    namespace cp = eawr::checkpoint;
    auto initial = setup();
    initial.queue_identities = true;
    auto economy = rules();
    economy.players.back().ai = false;
    const cp::TacticalSessionFactory factory = [&](const tactical::TacticalReplay& log) {
        return tactical::TacticalSession::from_replay(log, sensors, {}, motion(), std::nullopt, {}, {}, {}, economy);
    };
    const auto build = cp::tactical_identities(initial.content_identity);
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto made = tactical::TacticalSession::create(initial, sensors, {}, motion(), {}, {}, {}, {}, economy);
        if (!made) { expect(false, "two human players start"); return; }
        auto& world = made.value();
        const auto bought = world.execute_in_paused_frame(buy(0, ai, 9, ai_station, ship_type));
        tactical::PlayerCommand cancel{{0, ai, 8}, {}, tactical::CancelPayload{0, 0, 1}};
        const auto lower = world.execute_in_paused_frame(cancel);
        const auto other = buy(0, human, 10, human_station, ship_type);
        const auto earlier = world.execute_in_paused_frame(other);
        expect(bought && bought.value() && lower && !lower.value() && earlier && !earlier.value(),
            "PAUS only appends in key order within and across players");
        cancel.key.sequence = 10;
        if (!world.submit(cancel) || !world.submit(other)) { expect(false, "deferred orders submit with free keys"); return; }
        const auto saved = cp::save_tactical_checkpoint(world, world.pending_commands(), cp::default_seats(initial), build);
        if (!saved) { expect(false, "save after descending keys"); return; }
        auto restored = cp::load_tactical_checkpoint(saved.value(), build, factory, executor);
        expect(restored && restored.value().session.state_sha256() == world.state_sha256()
                && restored.value().session.step(executor) && world.step(executor)
                && restored.value().session.state_sha256() == world.state_sha256()
                && ledger(world, ai)->queues[0].empty() && ledger(world, human)->queues[0].size() == 1,
            "descending inputs survive restore and run once on resume");
    }
}

// A battle saved in its paused frame (the call-in already ran, a later order still queued) loads to the same state and goes on
// to the same hashes; a save/load/save returns the same bytes.
void test_paused_frame_checkpoint() {
    test_paused_production();
    test_paused_key_order();
    namespace cp = eawr::checkpoint;
    const eawr::sim::InlineExecutor executor;
    const cp::TacticalSessionFactory factory = [](const tactical::TacticalReplay& log) {
        return tactical::TacticalSession::from_replay(log, sensors, {}, motion(), std::nullopt, {}, {}, {}, rules());
    };
    auto world = session();
    if (!world) return;
    expect(static_cast<bool>(world->submit(buy(0, human, 0, human_station, ship_type))), "TM-10a: buy");
    expect(static_cast<bool>(world->submit(buy(0, human, 1, human_station, squadron_type))), "TM-10a: buy a second");
    step_to(*world, 451);
    expect(static_cast<bool>(world->submit(buy(451, human, 2, human_station, ship_type))), "TM-10a: an ordinary order is queued");
    const auto ran = world->execute_in_paused_frame(reinforce(451, human, 3, ship_type, at(-2000, 1000)));
    expect(ran && ran.value(), "TM-10a: the call-in runs in the paused frame, ahead of the queued order's earlier sequence");
    const auto setup_value = setup();
    const auto build = cp::tactical_identities(setup_value.content_identity);
    const auto seats = cp::default_seats(setup_value);
    const auto saved = cp::save_tactical_checkpoint(*world, world->pending_commands(), seats, build);
    expect(static_cast<bool>(saved), "TM-10a: the battle saves in its paused frame");
    if (!saved) return;
    auto loaded = cp::load_tactical_checkpoint(saved.value(), build, factory, executor);
    if (!loaded) std::cerr << "TM-10a load refused: " << loaded.error().message << '\n';
    expect(static_cast<bool>(loaded), "TM-10a: the save loads");
    if (!loaded) return;
    auto& restored = loaded.value().session;
    expect(restored.completed_tick() == 451 && restored.state_sha256() == world->state_sha256()
            && restored.pending_command_count() == world->pending_command_count(),
        "TM-10a: the loaded battle is in the saved paused frame");
    const auto again = cp::save_tactical_checkpoint(restored, restored.pending_commands(), loaded.value().seats, build);
    expect(again && again.value() == saved.value(), "TM-10a: a loaded battle saves the same bytes");
    for (std::uint64_t tick = 452; tick <= 470; ++tick) {
        const auto a = world->step(executor);
        const auto b = restored.step(executor);
        expect(a && b && a.value().state_sha256 == b.value().state_sha256, "TM-10a: the loaded battle goes on to the same hashes");
        if (!a || !b) return;
    }
}

// Stage (b) of the same rule (WR-49 in the paused frame): the call-in's reveal circle is marked at once, so the drop area has
// grown before any tick runs; a second drop beyond the old edge is valid in the same paused frame; the recording reproduces it.
void test_paused_frame_widens_drop_area() {
    auto initial = setup();
    const std::vector<tactical::SensorProfile> reveal{{ship_type, units(1100)}, {station_type, units(500)}};
    const tactical::FogRules fog{units(-6500), units(6500), units(100), 130, 130, 16, 21};
    const auto first_point = at(-2600, 0);
    const auto chained_point = at(-1700, 0); // beyond the station's 500 and inside the dropped ship's 1100
    const auto make = [&]() -> std::optional<tactical::TacticalSession> {
        auto created = tactical::TacticalSession::create(initial, reveal, {}, motion(), fog, {}, {}, {}, rules());
        expect(static_cast<bool>(created), "TM-10a: create the chained-drop fixture");
        if (!created) return std::nullopt;
        auto world = std::move(created).value();
        expect(static_cast<bool>(world.submit(buy(0, human, 0, human_station, ship_type))), "TM-10a: buy the first ship");
        expect(static_cast<bool>(world.submit(buy(0, human, 1, human_station, ship_type))), "TM-10a: buy the second ship");
        step_to(world, 910);
        expect(ledger(world, human)->pool.size() == 2, "TM-10a: both ships are pooled");
        return world;
    };
    const auto verdict = [](const tactical::TacticalSnapshot& snapshot) {
        const auto events = snapshot.events();
        const auto event = std::find_if(events.rbegin(), events.rend(), [](const tactical::Event& value) {
            return value.order == tactical::OrderKind::reinforce;
        });
        return event == events.rend() ? tactical::RejectReason::none : event->reason;
    };
    auto control = make();
    if (!control) return;
    expect(!control->fog_cells()->revealed(0, chained_point), "TM-10a: the point is outside the starting area");
    const auto refused = control->execute_in_paused_frame(reinforce(910, human, 2, ship_type, chained_point));
    expect(refused && refused.value() && verdict(*control->snapshot()) == tactical::RejectReason::invalid_position
            && control->arrivals().empty() && control->completed_tick() == 910,
        "TM-10a: a lone far drop is refused in the paused frame");

    auto world = make();
    if (!world) return;
    const auto first = world->execute_in_paused_frame(reinforce(910, human, 2, ship_type, first_point));
    expect(first && first.value() && world->arrivals().size() == 1 && world->completed_tick() == 910,
        "TM-10a: the first drop is arriving in the paused frame");
    const auto arriving = world->arrivals().begin()->first;
    expect(world->fog_cells()->revealed(0, chained_point), "TM-10a: the area has grown at once, before any tick");
    expect(!world->fog_cells()->revealed(1, first_point) && !world->fog_cells()->revealed(1, chained_point),
        "TM-10a/PU-37: the enemy gets no reveal from the arrival");
    expect(instance(*world->snapshot(), arriving) != nullptr && instance(*world->snapshot(), arriving)->visible_to == 1U,
        "TM-10a/PU-37: the arriving unit stays hidden from the enemy");
    const auto chained = world->execute_in_paused_frame(reinforce(910, human, 3, ship_type, chained_point));
    expect(chained && chained.value() && verdict(*world->snapshot()) == tactical::RejectReason::none && world->arrivals().size() == 2,
        "TM-10a: a second drop beyond the old edge is valid in the same paused frame");
    const auto paused_state = world->state_sha256();

    // The recording reproduces the paused frames and the ticks after them.
    eawr::platform::ThreadWorkerAdapter executor(4);
    std::vector<std::string> live_hashes;
    while (world->completed_tick() < 960) {
        auto stepped = world->step(executor);
        expect(static_cast<bool>(stepped), "TM-10a: the fogged session resumes");
        if (!stepped) return;
        live_hashes.push_back(stepped.value().state_sha256);
    }
    const auto record = world->record();
    expect(record.paused_frame.size() == 2 && record.final_tick_count == 960, "TM-10a: both call-ins are listed for the paused frame");
    const auto written = tactical::write_replay(record);
    expect(static_cast<bool>(written), "TM-10a: the recording writes");
    if (!written) return;
    const auto parsed = tactical::parse_replay(written.value());
    expect(parsed && parsed.value() == record, "TM-10a: the recording round-trips");
    if (!parsed) return;
    auto replayed = tactical::TacticalSession::from_replay(parsed.value(), reveal, {}, motion(), fog, {}, {}, {}, rules());
    expect(static_cast<bool>(replayed), "TM-10a: the recording starts a fogged session");
    if (!replayed) return;
    step_to(replayed.value(), 910);
    expect(static_cast<bool>(replayed.value().run_paused_frame()) && replayed.value().state_sha256() == paused_state
            && replayed.value().fog_cells()->revealed(0, chained_point),
        "TM-10a: run_paused_frame() reaches the paused frame's fog and state");
    std::vector<std::string> replay_hashes;
    eawr::platform::ThreadWorkerAdapter other(1);
    while (replayed.value().completed_tick() < 960) {
        auto stepped = replayed.value().step(other);
        if (!stepped) { expect(false, "TM-10a: a fogged replay step succeeds"); return; }
        replay_hashes.push_back(stepped.value().state_sha256);
    }
    expect(std::equal(replay_hashes.begin(), replay_hashes.end(), live_hashes.end() - static_cast<std::ptrdiff_t>(replay_hashes.size())),
        "TM-10a: the replay reproduces every tick hash after the paused frame");
}

// V-04 with stage (b): in a story battle a third player allied to the caller by Make_Ally is revealed the call-in's circle in the
// paused frame, as the next tick's fog service (which marks for the owner's allies as the story stance stands) would give it; the
// enemy gets nothing, and the following tick keeps the grids as they are.
void test_paused_frame_reveal_follows_story_ally() {
    auto initial = setup();
    constexpr tactical::PlayerId bystander = 3;
    initial.players.push_back({bystander, 2, rebel, 0});
    initial.units.push_back({90, ship_type, bystander, at(0, 4000), math::identity_quat(), {}});
    initial.story = tactical::StoryBattleSetup{};
    const std::vector<tactical::SensorProfile> reveal{{ship_type, units(1100)}, {station_type, units(500)}};
    const tactical::FogRules fog{units(-6500), units(6500), units(100), 130, 130, 16, 21};
    const auto point = at(-2600, 0);
    const auto probe = at(-1700, 0); // beyond the station's 500 and inside the dropped ship's 1100
    const auto stance = [](const bool ally, const std::uint64_t tick, const std::uint64_t sequence) {
        return tactical::PlayerCommand{{tick, human, sequence}, {}, tactical::ScriptStancePayload{human, bystander, ally}};
    };
    const auto mutual = [](const bool ally, const std::uint64_t tick, const std::uint64_t sequence) {
        return tactical::PlayerCommand{{tick, human, sequence}, {}, tactical::ScriptStancePayload{bystander, human, ally}};
    };
    auto created = tactical::TacticalSession::create(initial, reveal, {}, motion(), fog, {}, {}, {}, rules());
    expect(static_cast<bool>(created), "V-04/TM-10a: create the story fixture");
    if (!created) return;
    auto world = std::move(created).value();
    expect(static_cast<bool>(world.submit(buy(0, human, 0, human_station, ship_type))), "V-04/TM-10a: buy the ship");
    expect(static_cast<bool>(world.submit(stance(true, 900, 1))) && static_cast<bool>(world.submit(mutual(true, 900, 2))),
        "V-04/TM-10a: Make_Ally submits");
    step_to(world, 910);
    expect(ledger(world, human)->pool.size() == 1, "V-04/TM-10a: the ship is pooled");
    expect(!world.fog_cells()->revealed(2, probe) && !world.fog_cells()->revealed(1, probe),
        "V-04/TM-10a: before the call-in neither the ally nor the enemy sees the drop point");
    const auto dropped = world.execute_in_paused_frame(reinforce(910, human, 3, ship_type, point));
    expect(dropped && dropped.value() && world.arrivals().size() == 1 && world.completed_tick() == 910,
        "V-04/TM-10a: the call-in runs in the paused frame");
    expect(world.fog_cells()->revealed(0, probe) && world.fog_cells()->revealed(2, probe) && !world.fog_cells()->revealed(1, probe),
        "V-04/TM-10a: the story ally shares the call-in's circle at once, the enemy does not");
    step_to(world, 930);
    expect(world.fog_cells()->revealed(0, probe) && world.fog_cells()->revealed(2, probe) && !world.fog_cells()->revealed(1, probe),
        "V-04/TM-10a: the next ticks keep the shared circle");
}

// WST-43: a story battle's DISABLE_REINFORCEMENTS refuses the blocked player's call-in, keeps the pooled unit, and lets it in
// once the plot allows it again. The block is published, saved and restored with the battle.
void test_story_reinforcement_block() {
    auto initial = setup();
    initial.story = tactical::StoryBattleSetup{};
    const eawr::sim::InlineExecutor executor;
    const auto block = [](const bool blocked, const std::uint64_t tick, const std::uint64_t sequence) {
        return tactical::PlayerCommand{{tick, human, sequence}, {},
            tactical::ScriptStoryPayload{tactical::StoryCommand::reinforcements, human, blocked}};
    };
    auto created = tactical::TacticalSession::create(initial, sensors, {}, motion(), {}, {}, {}, {}, rules());
    expect(static_cast<bool>(created), "WST-43: create the story fixture");
    if (!created) return;
    auto world = std::move(created).value();
    expect(static_cast<bool>(world.submit(buy(0, human, 0, human_station, ship_type)))
            && static_cast<bool>(world.submit(block(true, 900, 1))),
        "WST-43: the buy and the story block submit");
    step_to(world, 910);
    expect(ledger(world, human)->pool.size() == 1
            && world.story_world().reinforcement_blocked == std::vector<tactical::PlayerId>{human}
            && world.snapshot()->economy()[0].reinforcement_blocked,
        "WST-43: the story blocks the player's reinforcement and the frame says so");
    const auto saved = world.save_checkpoint_state();
    expect(static_cast<bool>(world.submit(reinforce(910, human, 2, ship_type, at(-2000, 1000)))), "WST-43: the call-in submits");
    step_to(world, 912);
    expect(world.arrivals().empty() && ledger(world, human)->pool.size() == 1,
        "WST-43: a blocked player's call-in brings nothing in and keeps the unit pooled");
    auto restored = std::move(tactical::TacticalSession::create(initial, sensors, {}, motion(), {}, {}, {}, {}, rules())).value();
    expect(saved && restored.load_checkpoint_state(saved.value())
            && restored.story_world().reinforcement_blocked == std::vector<tactical::PlayerId>{human},
        "WST-43: the block is saved with the battle");
    expect(static_cast<bool>(world.submit(block(false, 912, 3))), "WST-43: the story allows reinforcement again");
    step_to(world, 913);
    expect(static_cast<bool>(world.submit(reinforce(913, human, 4, ship_type, at(-2000, 1000)))), "WST-43: the second call-in submits");
    step_to(world, 915);
    expect(world.arrivals().size() == 1 && ledger(world, human)->pool.empty(), "WST-43: once allowed, the call-in brings the unit in");
}

// The live session side of the same rule: a call-in that reaches a paused session through the command source runs at once and
// the frame carries the object while the completed tick holds; what the source cannot have run is handed back.
void test_live_paused_frame_reinforcement() {
    using eawr::platform::LiveOrder;
    using eawr::platform::LiveSession;
    using namespace std::chrono_literals;
    const auto point = at(-2000, 1000);
    {
        tactical::TacticalContent content;
        content.sensors = sensors;
        content.motion = motion();
        content.economy = rules();
        tactical::TacticalReplay log;
        log.setup = setup();
        log.setup.queue_identities = true;
        log.final_tick_count = 3;
        log.commands = {{{1, human, 0}, {}, tactical::CancelPayload{0, 0, 1}}, buy(1, human, 1, human_station, ship_type)};
        log.paused_frame = {log.commands.back().key};
        log.searched_ticks = {{1, 0}};
        LiveSession::Options options;
        options.pacing = LiveSession::Pacing::driven;
        auto viewer = LiveSession::start(log, content, options);
        expect(bool(viewer), "viewer accepts a single paused buy");
        if (!viewer) return;
        viewer.value()->advance_to(3);
        expect(viewer.value()->wait_for(3, 10s), "viewer reaches the end of the paused buy log");
        viewer.value()->stop();
        const auto played = viewer.value()->record();
        const auto frame = viewer.value()->frame();
        expect(played.paused_frame == log.paused_frame && played.searched_ticks == log.searched_ticks
                && !frame.latest->economy().empty() && frame.latest->economy().front().queues[0].empty(),
            "the paused buy runs before the lower-key ordinary cancel and preserves searched ticks");
    }
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        tactical::TacticalContent content;
        content.sensors = sensors;
        content.motion = motion();
        content.economy = rules();
        content.economy.players.back().ai = false;
        auto initial = setup();
        initial.queue_identities = true;
        std::atomic<std::uint64_t> next{};
        std::atomic<bool> handed_back{};
        std::mutex guard;
        std::vector<tactical::PlayerCommand> pending;
        LiveSession::Options options;
        options.workers = workers;
        options.pacing = LiveSession::Pacing::driven;
        options.initially_paused = true;
        options.reserve_issue_sequence = [&] { return next++; };
        options.command_source = options.paused_command_source = [&](const std::uint64_t) {
            const std::lock_guard lock(guard);
            return std::exchange(pending, {});
        };
        options.paused_command_done = [&](eawr::platform::PausedCommandResult result) {
            const std::lock_guard lock(guard);
            pending.insert(pending.begin(), result.declined.begin(), result.declined.end());
            if (pending.size() == 2 && result.declined.size() == 2) handed_back = true;
        };
        auto started = LiveSession::start(initial, content, options);
        expect(bool(started), "mixed hand-back starts");
        if (!started) return;
        auto& live = *started.value();
        live.submit({human, {human_station}, tactical::BuyPayload{ship_type}, {}});
        live.submit({ai, {ai_station}, tactical::BuyPayload{ship_type}, {}});
        const auto until = std::chrono::steady_clock::now() + 10s;
        while (live.record().paused_frame.size() < 2 && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(5ms);
        expect(live.record().paused_frame.size() == 2, "player two closes the paused prefix");
        // Player one's first and third waiting commands come from the inbox, the others
        // from the producer. All four must wait, including across repeated producer polls.
        live.submit({human, {human_station}, tactical::BuyPayload{ship_type}, {}});
        {
            const std::lock_guard lock(guard);
            pending.push_back(buy(0, human, next++, human_station, squadron_type));
        }
        live.submit({human, {}, tactical::CancelPayload{0, 0, 1}, {}});
        {
            const std::lock_guard lock(guard);
            pending.push_back(buy(0, human, next++, human_station, ship_type));
        }
        const auto deadline = std::chrono::steady_clock::now() + 10s;
        while (!handed_back && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(5ms);
        expect(handed_back && live.record().paused_frame.size() == 2, "both scheduler entries return to their places");
        live.advance_to(1);
        live.set_paused(false);
        expect(live.wait_for(1, 10s), "mixed hand-back resumes");
        live.stop();
        const auto log = live.record();
        const auto& rows = log.commands;
        expect(live.rejected_orders().empty() && rows.size() == 6
                && rows[1].payload == tactical::CommandPayload{tactical::BuyPayload{ship_type}}
                && rows[2].payload == tactical::CommandPayload{tactical::BuyPayload{squadron_type}}
                && std::holds_alternative<tactical::CancelPayload>(rows[3].payload)
                && rows[4].payload == tactical::CommandPayload{tactical::BuyPayload{ship_type}},
            "player one's four deferred commands retain issue order on resume");
        const auto replayed = eawr::platform::headless_tick_hashes(log, content);
        expect(replayed && replayed.value() == live.tick_hashes(), "mixed hand-back replays at each worker count");
    }
    for (const bool through_source : {false, true}) {
        tactical::TacticalContent content;
        content.sensors = sensors;
        content.motion = motion();
        content.economy = rules();
        std::mutex lock;
        std::vector<tactical::PlayerCommand> queued;
        std::vector<tactical::PlayerCommand> ran, declined;
        LiveSession::Options options;
        options.workers = 2;
        options.pacing = LiveSession::Pacing::driven;
        if (through_source) {
            options.paused_command_source = [&](const std::uint64_t) {
                const std::lock_guard guard(lock);
                return std::exchange(queued, {});
            };
            options.paused_command_done = [&](eawr::platform::PausedCommandResult result) {
                const std::lock_guard guard(lock);
                ran.insert(ran.end(), result.ran.begin(), result.ran.end());
                declined.insert(declined.end(), result.declined.begin(), result.declined.end());
            };
        }
        auto initial = setup();
        initial.queue_identities = true;
        auto started = LiveSession::start(initial, content, options);
        expect(static_cast<bool>(started), "TP-03a: the live session starts");
        if (!started) return;
        auto& live = *started.value();
        live.submit(LiveOrder{human, {human_station}, tactical::BuyPayload{ship_type}, std::nullopt});
        live.advance_to(451);
        expect(live.wait_for(451, 30s), "TP-03a: the session reaches the pause tick");
        live.set_paused(true);
        // The ship is pooled; the call-in is given while paused.
        if (through_source) {
            live.submit(LiveOrder{human, {human_station}, tactical::BuyPayload{ship_type}, std::nullopt});
            const auto timeout = std::chrono::steady_clock::now() + 10s;
            while (live.record().paused_frame.empty() && std::chrono::steady_clock::now() < timeout)
                std::this_thread::sleep_for(10ms);
            expect(live.record().paused_frame.size() == 1, "held purchase runs before the next producer batch");
            const std::lock_guard guard(lock);
            // A separately seeded producer reuses the held buy's key, then supplies a lower key.
            queued.push_back({{451, human, 1}, {}, tactical::CancelPayload{0, 0, 2}});
            queued.push_back(reinforce(451, human, 0, ship_type, point));
        } else {
            live.submit(LiveOrder{human, {}, tactical::ReinforcePayload{ship_type, point}, std::nullopt});
        }
        const auto deadline = std::chrono::steady_clock::now() + 10s;
        bool shown = false;
        while (!shown && std::chrono::steady_clock::now() < deadline) {
            const auto frame = live.frame();
            const auto views = frame.latest->economy();
            shown = !views.empty() && views[0].population == 2;
            if (!shown) std::this_thread::sleep_for(10ms);
        }
        expect(shown, "TP-03a: a paused call-in reaches the published frame without a tick");
        const auto frame = live.frame();
        expect(live.completed_tick() == 451 && frame.latest->completed_tick() == 451
                && frame.previous->completed_tick() <= 451,
            "TP-03a: the paused frame completes no tick");
        expect(std::count_if(frame.latest->instances().begin(), frame.latest->instances().end(),
                [](const tactical::TacticalInstance& row) { return row.arrival && row.owner == human; }) == 1,
            "TP-03a: the frame shows the arriving ship");
        expect(live.rejected_orders().empty(), "TP-03a: nothing is refused");
        if (through_source) {
            const std::lock_guard guard(lock);
            expect(ran.size() == 2 && declined.empty() && ran.front().key.tick == 451
                    && frame.latest->economy().front().queues[0].empty()
                    && frame.latest->economy_cues().size() >= 2,
                "TP-03a: the source is told the call-in ran, keyed to the completed tick");
        }
        live.advance_to(470);
        live.set_paused(false);
        expect(live.wait_for(470, 30s), "TP-03a: the session resumes");
        live.stop();
        expect(!live.failure(), "TP-03a: no step failed");
        const auto replay = live.record();
        expect(replay.paused_frame.size() == (through_source ? 3U : 1U) && replay.paused_frame.front().tick == 451,
            "TP-03a: the recording marks the call-in for its paused frame");
        const auto replayed = eawr::platform::headless_tick_hashes(replay, content);
        expect(replayed && replayed.value() == live.tick_hashes(),
            "TP-03a: the recording reproduces the live session's tick hashes headless");
        LiveSession::Options playback;
        playback.pacing = LiveSession::Pacing::driven;
        auto viewer = LiveSession::start(replay, content, playback);
        expect(static_cast<bool>(viewer), "TP-03a: viewer accepts paused call-ins and purchases");
        if (!viewer) return;
        viewer.value()->advance_to(451);
        expect(viewer.value()->wait_for(451, 30s) && viewer.value()->record().paused_frame.empty(),
            "TP-03a: no dangling PAUS keys before playback reaches their tick");
        viewer.value()->advance_to(470);
        expect(viewer.value()->wait_for(470, 30s), "TP-03a: viewer plays through pause");
        viewer.value()->stop();
        expect(viewer.value()->record().paused_frame == replay.paused_frame
                && viewer.value()->tick_hashes() == live.tick_hashes(),
            "TP-03a: viewer runs the recorded paused commands before ordinary commands");
    }
}

void test_arrival_widens_drop_area() {
    auto initial = setup();
    const std::vector<tactical::SensorProfile> reveal{{ship_type, units(1100)}, {station_type, units(500)}};
    const tactical::FogRules fog{units(-6500), units(6500), units(100), 130, 130, 16, 21};
    const auto first_point = at(-2600, 0);
    const auto chained_point = at(-1700, 0); // beyond the station's 500 and inside the dropped ship's 1100
    const auto make = [&]() -> std::optional<tactical::TacticalSession> {
        auto created = tactical::TacticalSession::create(initial, reveal, {}, motion(), fog, {}, {}, {}, rules());
        expect(static_cast<bool>(created), "WR-49: create chained-drop fixture");
        if (!created) return std::nullopt;
        auto world = std::move(created).value();
        expect(static_cast<bool>(world.submit(buy(0, human, 0, human_station, ship_type))), "WR-49: buy first ship");
        expect(static_cast<bool>(world.submit(buy(0, human, 1, human_station, ship_type))), "WR-49: buy second ship");
        step_to(world, 910);
        expect(ledger(world, human)->pool.size() == 2, "WR-49: both ships are pooled");
        return world;
    };
    const auto verdict = [](const std::vector<tactical::Event>& events) {
        const auto event = std::find_if(events.begin(), events.end(), [](const tactical::Event& value) {
            return value.order == tactical::OrderKind::reinforce;
        });
        return event == events.end() ? tactical::RejectReason::none : event->reason;
    };

    // Control: without a first drop the point lies outside the player's area.
    auto control = make();
    if (!control) return;
    expect(!control->fog_cells()->revealed(0, chained_point), "WR-49: the point is outside the starting area");
    expect(static_cast<bool>(control->submit(reinforce(910, human, 2, ship_type, chained_point))), "WR-49: submit lone far drop");
    expect(verdict(step_to(*control, 911)) == tactical::RejectReason::invalid_position && control->arrivals().empty(),
        "WR-49: a drop beyond the starting area is refused");

    auto world = make();
    if (!world) return;
    expect(static_cast<bool>(world->submit(reinforce(910, human, 2, ship_type, first_point))), "WR-49: first drop");
    step_to(*world, 911);
    expect(world->arrivals().size() == 1, "WR-49: the first drop is arriving");
    const auto arriving = world->arrivals().begin()->first;
    // One tick after the drop, with the ship still hidden in hyperspace: the area has grown.
    expect(world->fog_cells()->revealed(0, chained_point), "WR-49: the area grows at once after a drop");
    expect(!world->fog_cells()->revealed(1, first_point) && !world->fog_cells()->revealed(1, chained_point),
        "WR-49/PU-37: the enemy gets no reveal from the arrival");
    expect(instance(*world->snapshot(), arriving)->visible_to == 1U, "WR-49/PU-37: the arriving unit stays hidden from the enemy");
    expect(static_cast<bool>(world->submit(reinforce(911, human, 3, ship_type, chained_point))), "WR-49: chained drop");
    expect(verdict(step_to(*world, 912)) == tactical::RejectReason::none && world->arrivals().size() == 2,
        "WR-49: a second drop beyond the old edge is valid the tick after the first");
    // Hidden through frame 34: the enemy still cannot see the first unit.
    step_to(*world, 911 + 34);
    expect(instance(*world->snapshot(), arriving)->arrival == 34U && instance(*world->snapshot(), arriving)->visible_to == 1U,
        "PU-37: still hidden from the enemy at frame 34");

    // Held through the disabled frames, not carried by the unit: a lone first drop's circle stays put.
    auto lone = make();
    if (!lone) return;
    expect(static_cast<bool>(lone->submit(reinforce(910, human, 2, ship_type, first_point))), "WR-49: lone first drop");
    for (const std::uint64_t tick : {912ULL, 960ULL, 1030ULL}) { // arrival frames 1, 49, 119
        step_to(*lone, tick);
        expect(lone->fog_cells()->revealed(0, chained_point) && !lone->fog_cells()->revealed(0, at(-1200, 0)),
            "WR-49: the drop-point circle is held while the service is disabled (tick " + std::to_string(tick) + ")");
    }
    step_to(*lone, 1062); // past the landing at frame 150: the ship's own position is the drop point again
    expect(lone->arrivals().empty() && lone->fog_cells()->revealed(0, chained_point), "WR-49/40: the circle follows the landed ship");
}

// TL-29: Lua Enable_Behavior(24, state) switches one object's reveal service through a counter (V-24: a service that is off
// keeps the circle it holds and marks no other).
void test_script_reveal_switch() {
    constexpr sim::EntityId scout = 3;
    auto initial = setup();
    initial.units.push_back({scout, ship_type, human, at(0, 0), math::identity_quat(), {}});
    const std::vector<tactical::SensorProfile> reveal{{ship_type, units(1100)}, {station_type, units(500)}};
    const tactical::FogRules fog{units(-6500), units(6500), units(100), 130, 130, 16, 21};
    const auto old_place = at(0, 0), new_place = at(0, 4000);
    constexpr std::uint64_t faded = 420; // a released cell regrows within 13 services of 16 ticks
    const auto make = [&](const std::vector<tactical::SensorProfile>& table) -> std::optional<tactical::TacticalSession> {
        auto created = tactical::TacticalSession::create(initial, table, {}, motion(), fog, {}, {}, {}, rules());
        expect(static_cast<bool>(created), "TL-29: create the reveal-switch fixture");
        if (!created) return std::nullopt;
        return std::move(created).value();
    };
    const auto turn = [&](const std::uint64_t tick, const std::uint64_t sequence, const bool on,
                          const std::optional<sim::EntityId> unit = std::nullopt) {
        return tactical::PlayerCommand{{tick, human, sequence}, {unit.value_or(scout)},
            tactical::ScriptEnableBehaviorPayload{tactical::script_behavior_reveal, on}};
    };
    const auto jump = [&](const std::uint64_t tick, const std::uint64_t sequence) {
        return tactical::PlayerCommand{{tick, human, sequence}, {scout}, tactical::ScriptTeleportPositionPayload{new_place}};
    };
    const auto run = [&](const std::vector<tactical::PlayerCommand>& commands, const std::uint64_t until,
                         const std::vector<tactical::SensorProfile>& table) {
        auto world = make(table);
        if (!world) return world;
        for (const auto& command : commands) expect(static_cast<bool>(world->submit(command)), "TL-29: the command submits");
        step_to(*world, until);
        return world;
    };
    const auto sees = [](const tactical::TacticalSession& world, const std::size_t player, const math::Vec3& point) {
        return world.fog_cells()->revealed(player, point);
    };

    const auto control = run({jump(3, 0)}, faded, reveal);
    const auto off = run({turn(2, 0, false), jump(3, 1)}, faded, reveal);
    if (!control || !off) return;
    expect(!sees(*control, 0, old_place) && sees(*control, 0, new_place), "TL-29 fixture: an unswitched ship takes its circle along");
    expect(sees(*off, 0, old_place) && !sees(*off, 0, new_place), "TL-29: a switched-off reveal keeps its circle and marks no other");
    expect(!instance(*off->snapshot(), scout)->reveal_range && instance(*control->snapshot(), scout)->reveal_range == units(1100),
        "TL-29: the snapshot shows no sensor while the service is off");
    expect(off->canonical_state_bytes() != control->canonical_state_bytes(), "TL-29: the counter is part of the canonical state");

    const auto nested = run({turn(2, 0, false), turn(2, 1, false), jump(3, 2), turn(10, 3, true)}, faded, reveal);
    expect(nested && sees(*nested, 0, old_place) && !sees(*nested, 0, new_place), "TL-29: two switches off need two on");
    const auto back = run({turn(2, 0, false), turn(2, 1, false), jump(3, 2), turn(10, 3, true), turn(11, 4, true)}, faded, reveal);
    expect(back && !sees(*back, 0, old_place) && sees(*back, 0, new_place), "TL-29: the second on marks from where the ship is");
    const auto floored = run({turn(1, 0, true), turn(1, 1, true), turn(2, 2, false), jump(3, 3)}, faded, reveal);
    expect(floored && sees(*floored, 0, old_place) && !sees(*floored, 0, new_place), "TL-29: an on at zero banks nothing");
    const auto idle = run({turn(1, 0, true)}, 20, reveal), untouched = run({}, 20, reveal);
    expect(idle && untouched && idle->canonical_state_bytes() == untouched->canonical_state_bytes(),
        "TL-29: an on at zero changes nothing, state bytes included");
    const std::vector<tactical::SensorProfile> without{{station_type, units(500)}};
    const auto lacking = run({turn(1, 0, false)}, 20, without), plain = run({}, 20, without);
    expect(lacking && plain && lacking->canonical_state_bytes() == plain->canonical_state_bytes(),
        "TL-29: an object without the behaviour is left alone");

    // V-23: a new owner's allies get the circle at once and the former ones lose it, switched off or not.
    const auto traded = run({turn(2, 0, false), {{3, human, 1}, {scout}, tactical::ScriptChangeOwnerPayload{ai}}}, faded, reveal);
    expect(traded && !sees(*traded, 0, old_place) && sees(*traded, 1, old_place), "TL-29: a new owner takes over the circle of a switched-off reveal");

    // WR-39: an arrival holds one disable of its own until frame 120; the script's switches count with it.
    const auto arrive = [&](const std::vector<std::pair<std::uint64_t, bool>>& switches) {
        auto world = make(reveal);
        if (!world) return std::pair{std::move(world), sim::EntityId{}};
        expect(static_cast<bool>(world->submit(buy(0, human, 0, human_station, ship_type))), "TL-29: buy the arriving ship");
        step_to(*world, 451);
        const auto id = world->next_entity_id();
        expect(static_cast<bool>(world->submit(reinforce(451, human, 1, ship_type, at(-2600, 0)))), "TL-29: call it in");
        std::uint64_t sequence = 2;
        for (const auto& [tick, on] : switches) {
            step_to(*world, tick);
            expect(static_cast<bool>(world->submit(turn(tick, sequence++, on, id))), "TL-29: switch the arriving ship");
        }
        return std::pair{std::move(world), id};
    };
    const auto sensor_at = [&](std::pair<std::optional<tactical::TacticalSession>, sim::EntityId>& arrival, const std::uint64_t tick) {
        if (!arrival.first) return false;
        step_to(*arrival.first, tick);
        const auto* view = instance(*arrival.first->snapshot(), arrival.second);
        return view != nullptr && view->reveal_range.has_value();
    };
    auto held = arrive({{460, false}});
    expect(!sensor_at(held, 500) && !sensor_at(held, 620), "TL-29: a switch off during the arrival outlasts it");
    auto freed = arrive({{460, false}, {461, true}});
    expect(!sensor_at(freed, 571) && sensor_at(freed, 572), "TL-29: a pair of switches leaves the arrival's own one until frame 120");
    auto early = arrive({{460, true}, {461, true}});
    expect(sensor_at(early, 463), "TL-29: a switch on during the arrival takes the arrival's own one");
    if (early.first) {
        step_to(*early.first, 620);
        expect(static_cast<bool>(early.first->submit(turn(620, 4, false, early.second))), "TL-29: switch off after landing");
        expect(!sensor_at(early, 622), "TL-29: the early switch on banks nothing after the landing");
    }

    // The counter survives a save, equal on every worker count, and the recording replays it.
    const std::vector<tactical::PlayerCommand> script{turn(2, 0, false), turn(2, 1, false), jump(3, 2), turn(60, 3, true), turn(200, 4, true)};
    std::vector<std::string> reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto world = make(reveal);
        if (!world) return;
        for (const auto& command : script) expect(static_cast<bool>(world->submit(command)), "TL-29: the worker run submits");
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        while (world->completed_tick() < 230) {
            auto stepped = world->step(executor);
            expect(static_cast<bool>(stepped), "TL-29: the worker run steps");
            if (!stepped) return;
            hashes.push_back(stepped.value().state_sha256);
        }
        if (reference.empty()) reference = hashes;
        expect(hashes == reference, "TL-29: equal state hashes on 1/2/4/8 workers");
        if (workers != 1) continue;
        const auto written = tactical::write_replay(world->record());
        expect(static_cast<bool>(written), "TL-29: the recording writes");
        if (!written) return;
        const auto parsed = tactical::parse_replay(written.value());
        expect(parsed && parsed.value() == world->record(), "TL-29: opcode 72 round-trips");
        auto forged = world->record();
        for (auto& command : forged.commands)
            if (auto* behavior = std::get_if<tactical::ScriptEnableBehaviorPayload>(&command.payload)) behavior->behavior = 78;
        expect(!tactical::write_replay(forged), "TL-29: a behaviour without a switch has no recorded form");
    }
    auto saving = make(reveal), loading = make(reveal);
    if (!saving || !loading) return;
    for (const auto& command : {turn(2, 0, false), turn(2, 1, false), jump(3, 2)})
        expect(static_cast<bool>(saving->submit(command)), "TL-29: the save fixture submits");
    step_to(*saving, 50);
    const auto saved = saving->save_checkpoint_state();
    expect(static_cast<bool>(saved), "TL-29: a switched-off ship saves");
    if (!saved) return;
    expect(static_cast<bool>(loading->load_checkpoint_state(saved.value())), "TL-29: the save loads");
    expect(loading->canonical_state_bytes() == saving->canonical_state_bytes(), "TL-29: the save keeps the counter and the held circle");
    for (auto* world : {&*saving, &*loading}) {
        expect(static_cast<bool>(world->submit(turn(50, 3, true))), "TL-29: one on after the save");
        step_to(*world, faded);
        expect(sees(*world, 0, old_place) && !sees(*world, 0, new_place), "TL-29: one of two switches is still held after the save");
        expect(static_cast<bool>(world->submit(turn(faded, 4, true))), "TL-29: the second on after the save");
        step_to(*world, faded + 2);
        expect(sees(*world, 0, new_place), "TL-29: the second on after the save marks again");
    }
    expect(loading->state_sha256() == saving->state_sha256(), "TL-29: the loaded battle goes on like the saved one");
}

// WR-33/36/39/40: privileged script damage bypasses immunity; reveal and visibility differ.
void test_arrival_services() {
    auto initial = setup();
    initial.units.push_back({3, 99, ai, at(-1800, 0), math::identity_quat(), {}});
    const std::vector<tactical::SensorProfile> reveal{{ship_type, units(1100)}, {station_type, units(500)}};
    tactical::DurabilityTable health;
    health.profiles = {{ship_type, units(1000), std::nullopt, false, {}}};
    const tactical::FogRules fog{units(-6500), units(6500), units(100), 130, 130, 16, 21};
    auto content = rules();
    content.vulnerability_frames = 180; // WR-41: authored durations may outlive landing
    auto created = tactical::TacticalSession::create(initial, reveal, health, motion(), fog, {}, {}, {}, content);
    expect(static_cast<bool>(created), "WR-35: create arrival sensor/damage fixture");
    if (!created) return;
    auto world = std::move(created).value();
    expect(static_cast<bool>(world.submit(buy(0, human, 0, human_station, ship_type))), "buy arrival fixture ship");
    step_to(world, 451);
    const auto id = world.next_entity_id();
    expect(static_cast<bool>(world.submit(reinforce(451, human, 1, ship_type, at(-2600, 0)))), "reinforce in existing station reveal");
    step_to(world, 452);
    if (!instance(*world.snapshot(), id)) { expect(false, "arrival fixture ship exists"); return; }
    auto hull = world.durability_state(id)->hull;
    for (const auto& [frame, sequence] : {std::pair{0U, 2U}, std::pair{34U, 3U}, std::pair{35U, 4U}}) {
        const auto tick = std::uint64_t{451} + frame + (frame == 0 ? 1U : 0U);
        expect(static_cast<bool>(world.submit({{tick, human, sequence}, {id}, tactical::DamagePayload{units(10), tactical::hull_target}})),
            "submit boundary scripted damage");
        step_to(world, tick + 1);
        const auto health_now = world.durability_state(id);
        hull = math::Fixed::from_raw(hull.raw() - units(10).raw());
        expect(health_now && health_now->hull == hull,
            "WR-33: script damage bypasses arrival immunity at frames 0, 34 and 35");
    }
    step_to(world, 571); // snapshot arrival counter 119
    expect(!instance(*world.snapshot(), id)->reveal_range, "WR-35: arrival sensor disabled through 119");
    // WR-49: the disabled service keeps the circle the creation frame marked at the drop point; nothing
    // is marked at the unit's flying position, so the held circle ends 1100 around the drop point.
    expect(world.fog_cells()->revealed(0, at(-1800, 0)) && !world.fog_cells()->revealed(0, at(-1200, 0)),
        "WR-35/49: the disabled sensor holds the drop-point circle and marks nothing else");
    step_to(world, 572);
    expect(instance(*world.snapshot(), id)->reveal_range == units(1100), "WR-39: sensor enables at exactly 120");
    expect(world.fog_cells()->revealed(0, at(-1800, 0)), "WR-39: frame-120 revealer enters ordinary fog service");
    const auto landed = step_to(world, 602);
    expect(std::count_if(landed.begin(), landed.end(), [](const tactical::Event& event) {
        return event.kind == tactical::EventKind::reinforcement_unloaded;
    }) == 1, "WR-40: one completion event, no repeat");
    const std::array<std::uint8_t, 4> timer{'A', 'V', 'U', 'L'};
    const auto has_timer = [&](const tactical::TacticalSession& session) {
        const auto bytes = session.canonical_state_bytes();
        return std::search(bytes.begin(), bytes.end(), timer.begin(), timer.end()) != bytes.end();
    };
    expect(has_timer(world), "WR-41: AVUL survives frame 150 for longer authored duration");
    step_to(world, 632);
    expect(!has_timer(world), "WR-41: independent timer expires at its authored frame 180");

    auto doomed = tactical::TacticalSession::create(initial, reveal, health, motion(), fog, {}, {}, {}, content);
    expect(static_cast<bool>(doomed), "WR-40: create destroyed-arrival fixture");
    if (!doomed) return;
    auto destroyed = std::move(doomed).value();
    expect(static_cast<bool>(destroyed.submit(buy(0, human, 0, human_station, ship_type))), "buy doomed ship");
    step_to(destroyed, 451);
    const auto doomed_id = destroyed.next_entity_id();
    expect(static_cast<bool>(destroyed.submit(reinforce(451, human, 1, ship_type, at(-2600, 0)))), "reinforce doomed ship");
    step_to(destroyed, 452);
    expect(static_cast<bool>(destroyed.submit({{452, human, 2}, {doomed_id},
        tactical::DamagePayload{units(1000), tactical::hull_target}})), "privileged damage destroys hidden arrival");
    const auto after_death = step_to(destroyed, 602);
    expect(!instance(*destroyed.snapshot(), doomed_id) && destroyed.arrivals().empty(), "destroyed arrival retires its state");
    expect(std::none_of(after_death.begin(), after_death.end(), [](const tactical::Event& event) {
        return event.kind == tactical::EventKind::reinforcement_unloaded;
    }), "WR-40: a destroyed arrival emits no unloaded notification");
}

void test_pending_victory_reinforcement() {
    tactical::DurabilityTable health;
    health.profiles = {{station_type, units(100), std::nullopt, false, {}}};
    const tactical::VictoryRules victory{tactical::VictoryCondition::enemy_starbase_destroyed, {station_type}, {human, ai}, {human}};
    auto created = tactical::TacticalSession::create(setup(), sensors, health, motion(), std::nullopt, {}, victory, {}, rules());
    expect(static_cast<bool>(created), "WR-19: create victory fixture");
    if (!created) return;
    auto world = std::move(created).value();
    expect(static_cast<bool>(world.submit(buy(0, human, 0, human_station, ship_type))), "buy before decision");
    step_to(world, 451);
    expect(static_cast<bool>(world.submit({{451, ai, 0}, {ai_station}, tactical::DamagePayload{units(100), tactical::hull_target}})), "decide battle");
    step_to(world, 452);
    expect(world.outcome().has_value(), "victory is pending");
    const auto next = world.next_entity_id();
    const auto pool = ledger(world, human)->pool;
    expect(static_cast<bool>(world.submit(reinforce(452, human, 1, ship_type, at(-2000, 1000)))), "enqueue preselected arrival after decision");
    const auto events = step_to(world, 453);
    expect(events.size() == 1 && events[0].reason == tactical::RejectReason::battle_decided, "WR-19: pending victory drops arrival");
    expect(world.next_entity_id() == next && ledger(world, human)->pool == pool && world.arrivals().empty(), "WR-19: pool and population unchanged");
}

[[nodiscard]] tactical::MotionTable arrival_lane_motion() {
    auto table = motion();
    table.avoidance = tactical::AvoidanceRules{units(24), Fixed::from_raw(one / 5), units(100), Fixed::from_raw(one * 4 / 5), units(15),
        Fixed::from_raw(one * 66 / 100), Fixed::from_raw(one * 12 / 10), Fixed::from_raw(one / 4), Fixed::from_raw(one * 17 / 10),
        Fixed::from_raw(one / 2), Fixed::from_raw(one / 2), 3500, 6, 90, 45, units(50)};
    table.footprints = {{ship_type, tactical::SpaceLayer::corvette, units(10), units(20), units(20), false},
        {station_type, tactical::SpaceLayer::corvette, units(10), units(20), units(20), true}};
    table.squadrons.craft.front().arrival_extents = {units(3), units(4)};
    return table;
}

void test_arrival_lane_sweep() {
    auto table = arrival_lane_motion();
    // An obstacle behind the requested point is on the approach sweep, clear of the endpoint.
    auto world = session(rules(), table);
    if (!world) return;
    auto verdict = world->reinforcement_point(human, ship_type, at(-2850, 0));
    expect(verdict && !verdict.value(), "WR-25: blocker behind endpoint rejects 200-unit sweep");
    verdict = world->reinforcement_point(human, ship_type, at(-2850, 0), nullptr, units(180));
    expect(verdict && verdict.value(), "WR-X01: reversing explicit facing puts the sweep ahead of the blocker");
    verdict = world->reinforcement_point(human, ship_type, at(-3000, 150), nullptr, units(90));
    expect(verdict && !verdict.value(), "WR-X01: quarter-turn sweep uses the chosen facing");
    verdict = world->reinforcement_point(human, ship_type, at(-3000, 150));
    expect(verdict && verdict.value(), "WR-X01: same point remains clear with the unscrolled default facing");
    verdict = world->reinforcement_point(human, ship_type, at(-2850, 60));
    expect(verdict && verdict.value(), "WR-25: hard rectangular Y extents leave adjacent lane clear");
    verdict = world->reinforcement_point(human, squadron_type, at(-2850, 0));
    expect(verdict && verdict.value(), "WR-27: layer-less squadron ignores corvette collisions");
    table.footprints[1].layer = tactical::SpaceLayer::static_object;
    auto statics = session(rules(), table);
    if (!statics) return;
    verdict = statics->reinforcement_point(human, squadron_type, at(-2850, 0));
    expect(verdict && !verdict.value(), "WR-28: same formation sweep still rejects a static obstruction");
    // AV-04 blends a footprint's X and Y extents by direction, so the lane tells the two teams apart only where the obstacle's 20
    // plus the blended reach lies on either side of it: at Y 50 the narrow team clears by about 7 and the wide one overlaps by
    // about 8. Neither the formation offset (20) nor the half width (40) blocks this lane without the other.
    const auto lane = at(-2850, 50);
    verdict = statics->reinforcement_point(human, squadron_type, lane);
    expect(verdict && verdict.value(), "WR-26: narrow members clear the adjacent static obstacle");
    auto wide = table;
    wide.squadrons.craft.front().arrival_extents.y = units(40);
    auto wide_world = session(rules(), wide);
    if (!wide_world) return;
    verdict = wide_world->reinforcement_point(human, squadron_type, lane);
    expect(verdict && !verdict.value() && !wide.footprint(craft_type),
        "WR-26: member half width plus formation offset blocks the lane without tracking the craft");
    table.footprints[0].layer = tactical::SpaceLayer::none;
    auto unlayered = session(rules(), table);
    if (!unlayered) return;
    verdict = unlayered->reinforcement_point(human, ship_type, at(-3000, 0));
    expect(verdict && verdict.value(), "WR-24: no-layer single ship bypasses even the static layer");

    // WR-25: use the moving object's prediction across the full future arrival window.
    table.footprints[0].layer = tactical::SpaceLayer::corvette;
    tactical::MotionProfile mobile;
    mobile.type_id = ship_type;
    mobile.max_speed = units(5);
    mobile.acceleration = units(1);
    mobile.deceleration = units(1);
    mobile.rate_of_turn = units(5);
    mobile.turn_in_place_slowdown = units(1);
    table.profiles = {mobile};
    table.rules.arc_degrees = units(15);
    table.rules.expansion_distance = units(50);
    auto initial = setup();
    initial.units[0].position = at(-6000, 0);
    const auto facing = tactical::yaw_rotation(units(270));
    expect(static_cast<bool>(facing), "moving blocker facing");
    if (!facing) return;
    initial.units.push_back({3, ship_type, human, at(-3000, 400), facing.value(), {}});
    auto moving = tactical::TacticalSession::create(initial, sensors, {}, table, std::nullopt, {}, {}, {}, rules());
    expect(static_cast<bool>(moving), "moving lane fixture");
    if (!moving) return;
    auto moving_world = std::move(moving).value();
    expect(static_cast<bool>(moving_world.submit({{0, human, 0}, {3}, tactical::MovePayload{at(-3000, -400)}})), "move blocker across lane");
    step_to(moving_world, 5);
    tactical::TacticalSession::PlacementWork work;
    verdict = moving_world.reinforcement_point(human, ship_type, at(-2930, 0), &work);
    expect(verdict && !verdict.value(), "WR-25: future crossing rejects a presently clear lane");
    expect(work.predictions == 3, "WR-25: one mover samples only three horizon boundaries, never all 46");
}

// WR-25: preview and admission use current tracking windows, including after a command rebuild.
void test_arrival_tracking_frames() {
    for (const std::uint32_t interval : {45U, 90U}) {
        auto table = arrival_lane_motion();
        table.avoidance->tracking_interval = interval;
        tactical::MotionProfile mobile;
        mobile.type_id = ship_type;
        mobile.max_speed = units(5);
        mobile.acceleration = units(1);
        mobile.deceleration = units(1);
        mobile.rate_of_turn = units(5);
        mobile.turn_in_place_slowdown = units(1);
        table.profiles = {mobile};
        table.rules.arc_degrees = units(15);
        table.rules.expansion_distance = units(50);
        auto economy = rules();
        for (auto& menu : economy.menus) menu.options[0].build_frames = 1;
        // Command ticks straddle both intervals; tick 539 admits into staged frame 540.
        for (const std::uint64_t tick : {44ULL, 45ULL, 46ULL, 89ULL, 90ULL, 91ULL, 539ULL, 4101ULL}) {
            for (const bool rebuild : {false, true}) {
                for (const bool blocked : {false, true}) {
                    auto initial = setup();
                    initial.units.push_back({3, ship_type, human, at(-5000, 1500), math::identity_quat(), {}});
                    auto created = tactical::TacticalSession::create(initial, sensors, {}, table, std::nullopt, {}, {}, {}, economy);
                    expect(static_cast<bool>(created), "WR-25: tracking boundary fixture");
                    if (!created) continue;
                    auto world = std::move(created).value();
                    expect(static_cast<bool>(world.submit(buy(0, human, 0, human_station, ship_type))), "WR-25: buy boundary reserve");
                    step_to(world, tick);
                    const auto point = at(-2850, blocked ? 0 : 60);
                    const auto state = world.canonical_state_bytes();
                    tactical::TacticalSession::PlacementWork work;
                    const auto preview = world.reinforcement_point(human, ship_type, point, &work);
                    expect(preview && preview.value() == !blocked, "WR-25: preview retains blocked and clear lane verdicts across rolling windows");
                    expect(world.canonical_state_bytes() == state, "WR-25: preview leaves authoritative state unchanged");
                    expect(work.predictions > 0 && work.predictions <= (interval == 90 ? 4U : 5U),
                        "WR-25: prediction work stays bounded by sweep length after the authored horizon");
                    if (rebuild) {
                        expect(static_cast<bool>(world.submit({{tick, human, 0}, {3}, tactical::MovePayload{at(-4900, 1500)}})),
                            "WR-25: earlier move rebuilds the queried layer");
                    }
                    expect(static_cast<bool>(world.submit(reinforce(tick, human, 1, ship_type, point))), "WR-25: submit matching admission query");
                    const auto events = step_to(world, tick + 1);
                    const auto event = std::find_if(events.begin(), events.end(), [](const auto& value) {
                        return value.order == tactical::OrderKind::reinforce;
                    });
                    expect(event != events.end() && event->tick == tick && event->kind == (blocked
                        ? tactical::EventKind::order_rejected : tactical::EventKind::order_accepted),
                        "WR-25: admission agrees with preview and retains command event tick");
                    expect(event != events.end() && event->reason == (blocked
                        ? tactical::RejectReason::invalid_position : tactical::RejectReason::none),
                        "WR-25: blocked lane rejection reason");
                    expect(world.arrivals().size() == (blocked ? 0U : 1U)
                        && ledger(world, human)->pool.size() == (blocked ? 1U : 0U),
                        "WR-25: blocked lane preserves reserve; clear lane creates one arrival");
                }
            }
        }
    }
}

// #10000: the drag preview asks WR-21..28 for the same point every frame while the pointer rests (or the camera moves
// and the ground point does not). With nothing moving, the verdict at a fixed point must not change between ticks, across
// the tracking-window rolls (45 and 90 frames) and the sweep horizon; a query must not change the world; and asking twice in
// one tick must agree. The owner's DENIED-then-ALLOWED flicker (Remake, Thrawn's Revenge) is therefore not this predicate
// flipping on a still battle: a flip needs a moving blocker, a moving prevention circle or a fog change (WR-22, WR-25, WR-49).
void test_fixed_spot_verdict_is_stable() {
    for (const std::uint32_t interval : {45U, 90U}) {
        auto table = arrival_lane_motion();
        table.avoidance->tracking_interval = interval;
        auto world = session(rules(), table);
        if (!world) return;
        struct Spot { const char* name; math::Vec3 point; std::optional<bool> expected; };
        const std::array<Spot, 5> spots{{
            {"lane blocked behind the point", at(-2850, 0), false},
            {"adjacent lane clear", at(-2850, 60), true},
            {"inside the enemy station's prevention circle", at(1500, 0), false},
            {"off the playable map", at(-7000, 0), false},
            {"open space", at(-2000, 0), std::nullopt}}};
        std::array<std::optional<bool>, 5> first;
        for (std::uint64_t tick = 1; tick <= 400; ++tick) {
            step_to(*world, tick);
            const auto state = world->canonical_state_bytes();
            for (std::size_t index = 0; index < spots.size(); ++index) {
                const auto verdict = world->reinforcement_point(human, ship_type, spots[index].point);
                const auto again = world->reinforcement_point(human, ship_type, spots[index].point);
                expect(verdict && again && verdict.value() == again.value(),
                    "WR-13: two queries of one point in one tick agree");
                if (!verdict) return;
                if (!first[index]) {
                    first[index] = verdict.value();
                    if (spots[index].expected) expect(verdict.value() == *spots[index].expected, spots[index].name);
                }
                if (verdict.value() != *first[index]) {
                    expect(false, "WR-25: a still battle never flips the verdict at a fixed point between ticks");
                    return;
                }
            }
            expect(world->canonical_state_bytes() == state, "WR-13: preview queries leave authoritative state unchanged");
        }
    }
}

// TL-20: `rounds` tries of each listed waiting Reinforce_Unit, as its script's IsFinished makes them.
tactical::PlayerCommand poll(const std::uint64_t tick, const tactical::PlayerId issuer, const std::uint64_t sequence,
    std::vector<eawr::sim::EntityId> references, const std::uint32_t rounds = 1) {
    return {{tick, issuer, sequence}, std::move(references), tactical::ScriptPollCreationsPayload{rounds}};
}

// TL-20: a script's Reinforce_Unit that obeys the reinforcement rules (script_creation_obey_rules) arrives only where its
// owner may bring a unit in. Inside the enemy station's prevention circle (radius 2000 around (3000, 0)) the search starts on
// the 1000-unit ring, first candidate opposite the owner's arrival facing (0 degrees): (2000, 0) - 1000 = (1000, 0), on the
// circle's edge, which the verdict allows (WR-22). An open requested point is kept. Without the flag the unit arrives at the
// requested point as before, prevention circle or not.
void test_obey_rules_creation() {
    struct Case { const char* name; math::Vec3 requested; std::uint32_t flags; std::int64_t x; std::int64_t y; };
    const std::array<Case, 4> cases{{
        {"TL-20: an obeying creation inside a prevention circle moves to the first accepted point on the 1000-unit ring",
            at(2000, 0), tactical::script_creation_obey_rules, 1000, 0},
        {"TL-20: an obeying story reinforcement moves the same way",
            at(2000, 0), tactical::script_creation_obey_rules | tactical::script_creation_reinforcement, 1000, 0},
        {"TL-20: an obeying creation at an open point stays there", at(-1000, 2500), tactical::script_creation_obey_rules, -1000, 2500},
        {"TL-20: a creation that does not obey keeps the requested point inside the circle", at(2000, 0),
            tactical::script_creation_reinforcement, 2000, 0}}};
    for (const auto& item : cases) {
        auto world = session();
        if (!world) return;
        const auto reference = tactical::script_creation_namespace | (std::uint64_t{7} << tactical::script_reference_member_bits);
        tactical::PlayerCommand make;
        make.key = {0, human, 0};
        make.payload = tactical::ScriptCreateObjectPayload{ship_type, human, item.requested, reference, item.flags};
        expect(world->submit(make).has_value() && world->submit(poll(0, human, 1, {reference})).has_value(), item.name);
        // TL-20: the unit comes in through a reinforcement's hyperspace arrival and stands on its point at its end (PU-35).
        step_to(*world, tactical::arrival_frames + 2);
        std::optional<tactical::UnitState> made;
        for (const auto& [held, unit] : world->script_references()) if (held == reference) made = world->unit_state(unit);
        expect(made && made->position.x == units(item.x) && made->position.y == units(item.y), item.name);
        if (made && !(made->position.x == units(item.x) && made->position.y == units(item.y)))
            std::cerr << "  at " << real(made->position.x) << ", " << real(made->position.y) << "\n";
        const auto bytes = tactical::write_replay(world->record());
        const auto parsed = bytes ? tactical::parse_replay(bytes.value()) : eawr::core::Result<tactical::TacticalReplay>::failure(eawr::core::Diagnostic{});
        bool kept = false;
        if (parsed) for (const auto& recorded : parsed.value().commands)
            if (const auto* payload = std::get_if<tactical::ScriptCreateObjectPayload>(&recorded.payload))
                kept = kept || payload->reinforcement == item.flags;
        expect(kept, "TL-20: the creation flags round-trip through the replay writer and parser");
    }
}

// TL-20: each poll of an obeying creation steps while its owner has room under the unit cap, and waits without growing while
// it has none. Here the owner's cap is 2 and its reinforced ship holds both points, so the creation (a ship of population 2) waits
// until a Change_Owner frees the room, then lands at the requested point. The wait is battle state: it rides the checkpoint
// (domain +2048) and the hash (a PCRE section), so a save taken while it waits resumes to the same world; a battle with no
// waiting creation saves and hashes as before. A Prevent_AI_Usage aimed at the waiting creation applies at its birth.
void test_obey_rules_cap_wait() {
    const auto economy = rules(6000, 2);
    auto world = session(economy);
    if (!world) return;
    const auto domain = [](const std::vector<std::uint8_t>& bytes) {
        std::uint32_t value = 0;
        for (std::size_t i = 0; i < 4 && i < bytes.size(); ++i) value |= static_cast<std::uint32_t>(bytes[i]) << (8U * i);
        return value;
    };
    const auto tagged = [](const std::vector<std::uint8_t>& bytes) {
        constexpr std::array<std::uint8_t, 4> tag{'P', 'C', 'R', 'E'};
        return std::search(bytes.begin(), bytes.end(), tag.begin(), tag.end()) != bytes.end();
    };
    const auto made = [](const tactical::TacticalSession& at, const std::uint64_t reference) -> std::optional<tactical::UnitState> {
        for (const auto& [held, unit] : at.script_references()) if (held == reference) return at.unit_state(unit);
        return std::nullopt;
    };
    expect(world->submit(buy(0, human, 0, human_station, ship_type)).has_value(), "TL-20 cap: buy a ship");
    step_to(*world, 451);
    const auto ship = world->next_entity_id();
    expect(world->submit(reinforce(451, human, 1, ship_type, at(-2000, 1000))).has_value(), "TL-20 cap: bring it in");
    step_to(*world, 452);
    const auto plain = world->save_checkpoint_state();
    expect(plain && (domain(plain.value()) - 38U) % 4096U < 2048U && !tagged(world->canonical_state_bytes()),
        "TL-20: with no waiting creation the checkpoint domain and the hash carry no pending-creation section");
    const auto reference = tactical::script_creation_namespace | (std::uint64_t{9} << tactical::script_reference_member_bits);
    expect(world->submit(tactical::PlayerCommand{{452, human, 2}, {},
               tactical::ScriptCreateObjectPayload{ship_type, human, at(-1000, 2500), reference, tactical::script_creation_obey_rules}})
            .has_value(), "TL-20 cap: the obeying creation submits");
    expect(world->submit(tactical::PlayerCommand{{452, human, 3}, {reference}, tactical::ScriptPreventAiPayload{true}}).has_value(),
        "TL-20 cap: Prevent_AI_Usage on the waiting creation submits");
    for (std::uint64_t tick = 452; tick < 455; ++tick)
        expect(world->submit(poll(tick, human, 10 + tick, {reference})).has_value(), "TL-20 cap: the poll submits");
    step_to(*world, 455);
    expect(!made(*world, reference), "TL-20: an obeying creation waits while its owner has no room under the unit cap");
    const auto waiting = world->save_checkpoint_state();
    expect(waiting && (domain(waiting.value()) - 38U) % 4096U >= 2048U && tagged(world->canonical_state_bytes()),
        "TL-20: the waiting creation rides the checkpoint (+2048) and the hash (PCRE)");
    auto resumed = tactical::TacticalSession::from_replay(world->record(), sensors, {}, motion(), std::nullopt, {}, {}, {}, economy);
    expect(resumed && waiting && resumed.value().load_checkpoint_state(waiting.value()).has_value()
            && resumed.value().state_sha256() == world->state_sha256(),
        "TL-20: a save taken while the creation waits loads to the same world");
    if (!resumed || !waiting) return;
    for (auto* battle : {&*world, &resumed.value()}) {
        expect(battle->submit(tactical::PlayerCommand{{455, human, 4}, {ship}, tactical::ScriptChangeOwnerPayload{ai}}).has_value(),
            "TL-20 cap: Change_Owner frees the room");
        for (std::uint64_t tick = 455; tick < 458; ++tick)
            expect(battle->submit(poll(tick, human, 10 + tick, {reference})).has_value(), "TL-20 cap: the poll submits");
        // TL-20: it stands on its point once its hyperspace arrival is over (PU-35).
        step_to(*battle, 458 + tactical::arrival_frames + 2);
    }
    const auto landed = made(*world, reference);
    expect(landed && landed->position.x == units(-1000) && landed->position.y == units(2500),
        "TL-20: with room again the waiting creation lands at its accepted point");
    const auto resumed_landed = made(resumed.value(), reference);
    expect(resumed_landed && landed && resumed_landed->entity_id == landed->entity_id
            && resumed.value().state_sha256() == world->state_sha256(),
        "TL-20: the resumed battle lands the same creation and reaches the same hash");
    const auto snapshot = world->snapshot();
    const auto instances = snapshot->instances();
    const auto row = !landed ? instances.end() : std::find_if(instances.begin(), instances.end(),
        [&](const auto& instance) { return instance.entity_id == landed->entity_id; });
    expect(row != instances.end() && row->script_ai_excluded, "TL-20: a Prevent_AI_Usage aimed at the waiting creation applies at its birth");
    const auto after = world->save_checkpoint_state();
    expect(after && (domain(after.value()) - 38U) % 4096U < 2048U && !tagged(world->canonical_state_bytes()),
        "TL-20: once it lands the checkpoint domain and the hash are as before");
}

// TL-20: an obeying creation for a side without an economy account (a story battle's background side, such as Kuat's Rebels)
// is placed by the same verdict, its rings and collision sweep turned from facing 0: inside the enemy station's prevention
// circle it lands on the 1000-unit ring at (1000, 0), not back at the requested point.
void test_obey_rules_without_account() {
    auto three = setup();
    three.players.push_back({3, 0, rebel, 0});
    auto created = tactical::TacticalSession::create(three, sensors, {}, arrival_lane_motion(), std::nullopt, {}, {}, {}, rules());
    expect(static_cast<bool>(created), "TL-20: the battle with an account-less side creates");
    if (!created) return;
    auto& world = created.value();
    const auto reference = tactical::script_creation_namespace | (std::uint64_t{5} << tactical::script_reference_member_bits);
    expect(world.submit(tactical::PlayerCommand{{0, human, 0}, {},
               tactical::ScriptCreateObjectPayload{ship_type, 3, at(2000, 0), reference, tactical::script_creation_obey_rules}})
            .has_value() && world.submit(poll(0, human, 1, {reference})).has_value(), "TL-20: the account-less side's obeying creation submits");
    step_to(world, tactical::arrival_frames + 2); // TL-20: on its point once its hyperspace arrival is over (PU-35)
    std::optional<tactical::UnitState> made;
    for (const auto& [held, unit] : world.script_references()) if (held == reference) made = world.unit_state(unit);
    expect(made && made->owner == 3 && made->position.x == units(1000) && made->position.y == units(0),
        "TL-20: a side without an economy account places on the rings with its collision sweep along facing 0");
    if (made && !(made->position.x == units(1000) && made->position.y == units(0)))
        std::cerr << "  at " << real(made->position.x) << ", " << real(made->position.y) << "\n";
}

// TL-22: a unit sent away flies straight on along its facing at its faction's step and leaves the battle 90 frames later.
// Until then it stands in the battle: it counts for the unit cap, takes no order, and its flight rides the checkpoint (+4096)
// and the hash (DPRT). A second call starts the flight again.
void test_departure_flight() {
    auto economy = rules();
    economy.faction_flight_steps = {{rebel, units(20)}, {empire, units(40)}};
    auto world = session(economy);
    if (!world) return;
    const auto domain = [](const std::vector<std::uint8_t>& bytes) {
        std::uint32_t value = 0;
        for (std::size_t i = 0; i < 4 && i < bytes.size(); ++i) value |= static_cast<std::uint32_t>(bytes[i]) << (8U * i);
        return value;
    };
    const auto tagged = [](const std::vector<std::uint8_t>& bytes) {
        constexpr std::array<std::uint8_t, 4> tag{'D', 'P', 'R', 'T'};
        return std::search(bytes.begin(), bytes.end(), tag.begin(), tag.end()) != bytes.end();
    };
    const auto population = [](const tactical::TacticalSession& at) -> std::uint32_t {
        for (const auto& view : at.snapshot()->economy()) if (view.player == human) return view.population;
        return 99;
    };
    expect(world->submit(buy(0, human, 0, human_station, ship_type)).has_value(), "TL-22: buy a ship");
    step_to(*world, 451);
    const auto ship = world->next_entity_id();
    expect(world->submit(reinforce(451, human, 1, ship_type, at(-2000, 1000))).has_value(), "TL-22: bring it in");
    step_to(*world, 700);
    const auto before = world->unit_state(ship);
    const auto plain = world->save_checkpoint_state();
    expect(before && population(*world) == 2U && plain && domain(plain.value()) - 38U < 4096U && !tagged(world->canonical_state_bytes()),
        "TL-22: with no departing unit the checkpoint domain and the hash carry no departure section");
    if (!before) return;
    const auto send = [&](tactical::TacticalSession& battle, const std::uint64_t tick, const std::uint64_t sequence) {
        return battle.submit(tactical::PlayerCommand{{tick, human, sequence}, {ship}, tactical::ScriptDespawnPayload{true, true}}).has_value();
    };
    expect(send(*world, 700, 2), "TL-22: the departure submits");
    step_to(*world, 711);
    const auto facing = tactical::facing_direction(before->rotation);
    const auto flying = world->unit_state(ship);
    expect(facing && flying && flying->position.x.raw() - before->position.x.raw() == facing.value().x.raw() * 200
            && flying->position.y.raw() - before->position.y.raw() == facing.value().y.raw() * 200
            && flying->position.z == before->position.z,
        "TL-22: after ten frames the unit has flown ten of its faction's steps along its facing");
    expect(population(*world) == 2U, "TL-22: a departing unit still counts for the unit cap");
    const auto saved = world->save_checkpoint_state();
    expect(saved && domain(saved.value()) - 38U >= 4096U && tagged(world->canonical_state_bytes()),
        "TL-22: the flight rides the checkpoint (+4096) and the hash (DPRT)");
    auto resumed = tactical::TacticalSession::from_replay(world->record(), sensors, {}, motion(), std::nullopt, {}, {}, {}, economy);
    expect(resumed && saved && resumed.value().load_checkpoint_state(saved.value()).has_value()
            && resumed.value().state_sha256() == world->state_sha256(), "TL-22: a save taken during the flight loads to the same world");
    if (!resumed || !saved) return;
    for (auto* battle : {&*world, &resumed.value()}) {
        expect(battle->submit(tactical::PlayerCommand{{711, human, 3}, {ship}, tactical::MovePayload{at(0, 0)}}).has_value(),
            "TL-22: a move order submits");
        const auto events = step_to(*battle, 712);
        expect(std::any_of(events.begin(), events.end(), [](const auto& event) { return event.kind == tactical::EventKind::order_rejected; }),
            "TL-22: a departing unit takes no order");
        step_to(*battle, 790);
        expect(battle->unit_state(ship).has_value() && population(*battle) == 2U, "TL-22: the unit is in the battle through its 89th frame");
        step_to(*battle, 791);
        expect(!battle->unit_state(ship).has_value() && population(*battle) == 0U, "TL-22: the unit leaves on its 90th frame and its room is free");
        expect(!tagged(battle->canonical_state_bytes()), "TL-22: once it has left the hash carries no departure section");
    }
    expect(resumed.value().state_sha256() == world->state_sha256(), "TL-22: the resumed battle reaches the same hash");

    auto again = session(economy);
    if (!again) return;
    expect(again->submit(buy(0, human, 0, human_station, ship_type)).has_value(), "TL-22: buy a ship");
    step_to(*again, 451);
    expect(again->submit(reinforce(451, human, 1, ship_type, at(-2000, 1000))).has_value(), "TL-22: bring it in");
    step_to(*again, 700);
    expect(send(*again, 700, 2), "TL-22: the departure submits");
    step_to(*again, 730);
    expect(send(*again, 730, 3), "TL-22: the second departure submits");
    step_to(*again, 820);
    expect(again->unit_state(ship).has_value(), "TL-22: a second call starts the 90 frames again");
    step_to(*again, 821);
    expect(!again->unit_state(ship).has_value(), "TL-22: the unit leaves 90 frames after the second call");
}

void test_script_creation_population() {
    // TL-20 / SSU-06: a Reinforce_Unit creation (the population flag) takes its owner's population as a reinforcement does,
    // and so do a Spawn_Unit squadron's craft; a Spawn_Unit ship and a Create_Generic_Object creation (no flag) take none.
    auto world = session(rules(6000, 4));
    if (!world) return;
    const auto reference = [](const std::uint64_t k) {
        return tactical::script_creation_namespace | (k << tactical::script_reference_member_bits);
    };
    const auto create = [&](const std::uint64_t tick, const std::uint64_t sequence, const tactical::TypeId type,
                            const math::Vec3& point, const std::uint64_t k, const std::uint32_t flags) {
        return world->submit(tactical::PlayerCommand{{tick, human, sequence}, {},
            tactical::ScriptCreateObjectPayload{type, human, point, reference(k), flags}}).has_value();
    };
    const auto population = [&]() -> std::optional<std::uint32_t> {
        for (const auto& view : world->snapshot()->economy()) if (view.player == human) return view.population;
        return std::nullopt;
    };
    expect(create(0, 0, ship_type, at(-2000, 0), 5, tactical::script_creation_population)
            && create(0, 1, ship_type, at(-2000, 1500), 6, 0)
            && create(0, 2, squadron_type, at(-2000, -1500), 7, tactical::script_creation_faces_origin | tactical::script_creation_population)
            && world->submit(poll(0, human, 3, {reference(5)})).has_value()
            && create(0, 4, ship_type, at(-2000, -3000), 9, tactical::script_creation_faces_origin | tactical::script_creation_population),
        "TL-20: the four creations submit");
    step_to(*world, 2);
    expect(world->script_references().size() >= 4, "TL-20: every creation makes its units");
    expect(population() == 3U,
        "TL-20 / SSU-06: the Reinforce_Unit ship (2) and the Spawn_Unit squadron (1) count; the Spawn_Unit ship and the generic object do not");
    // With 3 of 4 taken, an obeying ship (2) waits for room.
    expect(create(2, 4, ship_type, at(-2000, 3000), 8, tactical::script_creation_obey_rules | tactical::script_creation_population),
        "TL-20: the obeying creation submits");
    for (std::uint64_t tick = 2; tick < 6; ++tick)
        expect(world->submit(poll(tick, human, 10 + tick, {reference(8)})).has_value(), "TL-20: the poll submits");
    step_to(*world, 6);
    const auto held = world->script_references();
    const auto made = std::any_of(held.begin(), held.end(), [&](const auto& entry) { return entry.first == reference(8); });
    expect(!made && population() == 3U, "TL-20: an obeying creation waits while its owner has no room for it");
}

void test_obey_rules_faction_cap() {
    // TL-20: a side without an account waits on its faction's Space_Tactical_Unit_Cap against its population.
    auto three = setup();
    three.players.push_back({3, 0, rebel, 0});
    auto economy = rules();
    economy.faction_space_caps = {{rebel, 2}};
    auto created = tactical::TacticalSession::create(three, sensors, {}, arrival_lane_motion(), std::nullopt, {}, {}, {}, economy);
    expect(static_cast<bool>(created), "TL-20: the battle with a capped account-less side creates");
    if (!created) return;
    auto& world = created.value();
    const auto reference = [](const std::uint64_t k) {
        return tactical::script_creation_namespace | (k << tactical::script_reference_member_bits);
    };
    expect(world.submit(tactical::PlayerCommand{{0, human, 0}, {}, tactical::ScriptCreateObjectPayload{ship_type, 3, at(-2000, 0),
               reference(5), tactical::script_creation_population}}).has_value()
            && world.submit(tactical::PlayerCommand{{0, human, 1}, {}, tactical::ScriptCreateObjectPayload{ship_type, 3, at(-2000, 3000),
               reference(6), tactical::script_creation_obey_rules | tactical::script_creation_population}}).has_value(),
        "TL-20: the account-less side's two creations submit");
    for (std::uint64_t tick = 0; tick < 6; ++tick)
        expect(world.submit(poll(tick, human, 10 + tick, {reference(5), reference(6)})).has_value(), "TL-20: the poll submits");
    step_to(world, 6);
    const auto held = world.script_references();
    const auto made = [&](const std::uint64_t k) {
        return std::any_of(held.begin(), held.end(), [&](const auto& entry) { return entry.first == reference(k); });
    };
    expect(made(5) && !made(6), "TL-20: with its faction cap (2) full the account-less side's obeying creation waits");
}

// TL-20: a Reinforce_Unit comes in only through the polls of its block. One kept and polled arrives when room appears; one
// whose script stopped polling stays out although there is room, until it is polled again; one never polled never arrives,
// whether it obeys the rules or not. A save in the middle of the wait and a replay of the whole battle reach the same hash.
void test_reinforce_unit_polls() {
    const auto economy = rules(6000, 2);
    auto world = session(economy);
    if (!world) return;
    const auto reference = [](const std::uint64_t k) {
        return tactical::script_creation_namespace | (k << tactical::script_reference_member_bits);
    };
    const auto made = [&](const tactical::TacticalSession& battle, const std::uint64_t k) {
        const auto held = battle.script_references();
        return std::any_of(held.begin(), held.end(), [&](const auto& entry) { return entry.first == reference(k); });
    };
    const auto create = [&](const std::uint64_t sequence, const std::uint64_t k, const math::Vec3& point, const std::uint32_t flags) {
        expect(world->submit(tactical::PlayerCommand{{452, human, sequence}, {},
            tactical::ScriptCreateObjectPayload{ship_type, human, point, reference(k), flags}}).has_value(), "TL-20 poll: a creation submits");
    };
    expect(world->submit(buy(0, human, 0, human_station, ship_type)).has_value(), "TL-20 poll: buy a ship");
    step_to(*world, 451);
    const auto ship = world->next_entity_id();
    expect(world->submit(reinforce(451, human, 1, ship_type, at(-2000, 1000))).has_value(), "TL-20 poll: bring it in");
    step_to(*world, 452);
    create(2, 1, at(-1000, 2500), tactical::script_creation_obey_rules | tactical::script_creation_population); // polled throughout
    create(3, 2, at(-1000, -2500), tactical::script_creation_obey_rules);                                       // dropped at tick 455
    create(4, 3, at(-3000, 2500), tactical::script_creation_obey_rules);                                        // never polled
    create(5, 4, at(-3000, -2500), tactical::script_creation_reinforcement);                                    // never polled, ignores the rules
    for (std::uint64_t tick = 452; tick < 455; ++tick)
        expect(world->submit(poll(tick, human, 10, {reference(1), reference(2)})).has_value(), "TL-20 poll: the poll submits");
    step_to(*world, 455);
    expect(!made(*world, 1) && !made(*world, 2) && !made(*world, 3) && !made(*world, 4), "TL-20 poll: nothing arrives without room or a poll");
    expect(world->waiting_creation_owner(reference(1)) == human && world->waiting_creation_owner(reference(4)) == human
            && !world->waiting_creation_owner(reference(5)), "TL-20 poll: the battle answers who a waiting creation belongs to");
    const auto saved = world->save_checkpoint_state();
    auto resumed = tactical::TacticalSession::from_replay(world->record(), sensors, {}, motion(), std::nullopt, {}, {}, {}, economy);
    expect(saved && resumed && resumed.value().load_checkpoint_state(saved.value()).has_value()
            && resumed.value().state_sha256() == world->state_sha256(), "TL-20 poll: a save in the middle of the wait loads to the same world");
    if (!saved || !resumed) return;
    for (auto* battle : {&*world, &resumed.value()}) {
        expect(battle->submit(tactical::PlayerCommand{{455, human, 4}, {ship}, tactical::ScriptChangeOwnerPayload{ai}}).has_value(),
            "TL-20 poll: Change_Owner frees the room");
        step_to(*battle, 460);
        expect(!made(*battle, 1) && !made(*battle, 2), "TL-20 poll: room alone brings nothing in");
        expect(battle->submit(poll(460, human, 10, {reference(1)})).has_value(), "TL-20 poll: the kept block is polled again");
        step_to(*battle, 600);
        expect(made(*battle, 1), "TL-20 poll: a kept and polled reinforcement arrives when room appears");
        expect(!made(*battle, 2), "TL-20 poll: a reinforcement whose script dropped its block never arrives");
        expect(!made(*battle, 3) && !made(*battle, 4), "TL-20 poll: a block no script ever polled never arrives");
        expect(battle->submit(poll(600, human, 10, {reference(1), reference(4)})).has_value(), "TL-20 poll: the last poll submits");
        step_to(*battle, 601);
        expect(made(*battle, 4) && !battle->waiting_creation_owner(reference(4)),
            "TL-20 poll: a reinforcement that ignores the rules arrives at its first poll");
    }
    expect(resumed.value().state_sha256() == world->state_sha256(), "TL-20 poll: the resumed battle reaches the same hash");
    const auto bytes = tactical::write_replay(world->record());
    const auto parsed = bytes ? tactical::parse_replay(bytes.value()) : eawr::core::Result<tactical::TacticalReplay>::failure(eawr::core::Diagnostic{});
    expect(parsed && parsed.value().commands == world->record().commands, "TL-20 poll: opcode 69 round-trips through the replay writer and parser");
    if (!parsed) return;
    auto replayed = tactical::TacticalSession::from_replay(parsed.value(), sensors, {}, motion(), std::nullopt, {}, {}, {}, economy);
    expect(static_cast<bool>(replayed), "TL-20 poll: the replay opens");
    if (!replayed) return;
    step_to(replayed.value(), 601);
    expect(replayed.value().state_sha256() == world->state_sha256(), "TL-20 poll: a replay with waiting creations reproduces the hash");
}

// TL-20: several polls of a block in one tick are several tries, and one order carries them as its rounds. At the centre of
// the enemy station's prevention circle (radius 2000 around (3000, 0)) the rings at 1000 and 1500 are refused and the one at
// 2000 is accepted, so a creation there needs three tries. An order with three rounds, three orders and an order with an
// empty list (every creation the issuer has waiting) end the same; an empty list leaves another player's creation alone.
void test_reinforce_unit_poll_rounds() {
    const auto reference = [](const std::uint64_t k) {
        return tactical::script_creation_namespace | (k << tactical::script_reference_member_bits);
    };
    const auto battle = [&](const std::optional<std::uint32_t> cap, const std::vector<tactical::PlayerCommand>& polls) {
        auto world = cap ? session(rules(6000, *cap)) : session();
        if (!world) return world;
        expect(world->submit(tactical::PlayerCommand{{0, human, 0}, {}, tactical::ScriptCreateObjectPayload{ship_type, human, at(3000, 0),
                   reference(1), tactical::script_creation_obey_rules | tactical::script_creation_population}}).has_value()
                && world->submit(tactical::PlayerCommand{{0, human, 1}, {}, tactical::ScriptCreateObjectPayload{ship_type, human, at(-1000, 2500),
                   reference(2), tactical::script_creation_obey_rules | tactical::script_creation_population}}).has_value()
                && world->submit(tactical::PlayerCommand{{0, ai, 0}, {}, tactical::ScriptCreateObjectPayload{ship_type, ai, at(-1000, -2500),
                   reference(3), tactical::script_creation_reinforcement}}).has_value(), "TL-20 rounds: the creations submit");
        step_to(*world, 1);
        for (const auto& command : polls) expect(world->submit(command).has_value(), "TL-20 rounds: a poll submits");
        step_to(*world, 2);
        return world;
    };
    const auto made = [&](const tactical::TacticalSession& world, const std::uint64_t k) -> std::optional<tactical::UnitState> {
        for (const auto& [held, unit] : world.script_references()) if (held == reference(k)) return world.unit_state(unit);
        return std::nullopt;
    };
    const std::vector<eawr::sim::EntityId> both{reference(1), reference(2)};
    auto two = battle(std::nullopt, {poll(1, human, 2, both, 2)});
    auto three = battle(std::nullopt, {poll(1, human, 2, both, 3)});
    auto apart = battle(std::nullopt, {poll(1, human, 2, both), poll(1, human, 3, both), poll(1, human, 4, both)});
    auto every = battle(std::nullopt, {poll(1, human, 2, {}, 3)});
    if (!two || !three || !apart || !every) return;
    expect(!made(*two, 1) && made(*two, 2), "TL-20: two rounds are two tries, short of the third ring");
    const auto landed = made(*three, 1);
    for (auto* other : {&*apart, &*every}) {
        const auto same = made(*other, 1), open = made(*other, 2), first = made(*three, 2);
        expect(same && landed && same->entity_id == landed->entity_id && same->position == landed->position && open && first
                && open->entity_id == first->entity_id && open->position == first->position,
            "TL-20: three orders and an order for every waiting creation end like one order of three rounds");
        expect(!made(*other, 3) && other->waiting_creation_owner(reference(3)) == ai, "TL-20: another player's creation still waits");
    }
    // TL-20: the unit stands on the ring's point once its hyperspace arrival is over (PU-35).
    step_to(*three, tactical::arrival_frames + 3);
    const auto arrived = made(*three, 1);
    expect(arrived && arrived->position.x == units(1000) && arrived->position.y == units(0), "TL-20: three rounds in one tick reach the third ring");
    // A full cap ends a try before it searches, so any number of rounds leaves the wait as one does.
    auto once = battle(1, {poll(1, human, 2, {}, 1)});
    auto often = battle(1, {poll(1, human, 2, {}, tactical::max_script_poll_rounds)});
    if (!once || !often) return;
    expect(once->waiting_creation_owner(reference(1)) == human && once->waiting_creation_owner(reference(2)) == human
            && once->canonical_state_bytes() == often->canonical_state_bytes(), "TL-20: rounds under a full cap change nothing");
    const std::array<std::uint64_t, 2> own{reference(1), reference(2)}, turned{reference(2), reference(1)};
    expect(once->polls_every_waiting_creation(human, own) && !once->polls_every_waiting_creation(human, turned)
            && !once->polls_every_waiting_creation(human, std::span(own).first(1)) && !once->polls_every_waiting_creation(human, {})
            && !once->polls_every_waiting_creation(ai, own), "TL-20: the battle knows when a list is every creation its issuer has waiting");
    expect(once->submit(poll(2, human, 5, {}, 1)).has_value() && !once->polls_every_waiting_creation(human, own),
        "TL-20: not once a command before it polls them");

    const auto saved = often->save_checkpoint_state();
    const auto economy = rules(6000, 1);
    const auto bytes = tactical::write_replay(often->record());
    const auto parsed = bytes ? tactical::parse_replay(bytes.value()) : eawr::core::Result<tactical::TacticalReplay>::failure(eawr::core::Diagnostic{});
    expect(saved && parsed && parsed.value().commands == often->record().commands, "TL-20: rounds and an empty list round-trip through the replay");
    if (!saved || !parsed) return;
    auto resumed = tactical::TacticalSession::from_replay(often->record(), sensors, {}, motion(), std::nullopt, {}, {}, {}, economy);
    auto replayed = tactical::TacticalSession::from_replay(parsed.value(), sensors, {}, motion(), std::nullopt, {}, {}, {}, economy);
    expect(resumed && resumed.value().load_checkpoint_state(saved.value()).has_value() && replayed, "TL-20 rounds: the save and the replay open");
    if (!resumed || !replayed) return;
    step_to(replayed.value(), 2);
    expect(replayed.value().state_sha256() == often->state_sha256() && resumed.value().state_sha256() == often->state_sha256(),
        "TL-20: the replay and the save of a wait with rounds reproduce the hash");
}

// TL-20: a Reinforce_Unit creation comes in as the original's space reinforcement brings it, through a reinforcement's
// hyperspace arrival (PU-35..39): made at its poll D behind its point along its owner's facing (yaw 0: +X), hidden in its
// first frame, standing on the point once the arrival is over. A Spawn_Unit creation is made on its point with no arrival.
void test_reinforce_unit_arrival() {
    auto world = session();
    if (!world) return;
    const auto reference = [](const std::uint64_t k) {
        return tactical::script_creation_namespace | (k << tactical::script_reference_member_bits);
    };
    const auto point = at(-2000, 1000);
    expect(world->submit(tactical::PlayerCommand{{0, human, 0}, {}, tactical::ScriptCreateObjectPayload{ship_type, human, point,
               reference(1), tactical::script_creation_population}}).has_value()
            && world->submit(tactical::PlayerCommand{{0, human, 1}, {}, tactical::ScriptCreateObjectPayload{ship_type, human,
               at(-2000, -2500), reference(2), tactical::script_creation_faces_origin}}).has_value()
            && world->submit(poll(0, human, 2, {reference(1)})).has_value(), "TL-20 arrival: the creations and the poll submit");
    step_to(*world, 1);
    const auto made = [&](const std::uint64_t k) -> std::optional<tactical::UnitState> {
        for (const auto& [held, unit] : world->script_references()) if (held == reference(k)) return world->unit_state(unit);
        return std::nullopt;
    };
    const auto reinforced = made(1), spawned = made(2);
    const auto lane = tactical::arrival_tail(0);
    expect(reinforced && reinforced->position.x.raw() == point.x.raw() - lane.raw() && reinforced->position.y == point.y,
        "TL-20, PU-35: a Reinforce_Unit creation starts its hyperspace arrival D behind its point along its owner's facing");
    const auto* arriving = reinforced ? instance(*world->snapshot(), reinforced->entity_id) : nullptr;
    expect(arriving != nullptr && arriving->arrival == 0U && arriving->visible_to == 1U,
        "TL-20, PU-36/37: it is in arrival frame 0 and hidden from the enemy");
    const auto* placed = spawned ? instance(*world->snapshot(), spawned->entity_id) : nullptr;
    expect(placed != nullptr && !placed->arrival, "SSU-06: a Spawn_Unit creation has no arrival");
    step_to(*world, tactical::arrival_frames + 2);
    const auto landed = made(1);
    const auto* standing = landed ? instance(*world->snapshot(), landed->entity_id) : nullptr;
    expect(landed && landed->position.x == point.x && landed->position.y == point.y && standing != nullptr && !standing->arrival,
        "TL-20, PU-35: it stands on its point once the arrival is over");
}

// TL-20: what a poll order may name. Its shape: 1 to max_script_poll_rounds rounds and up to max_units_per_command base
// references, ascending and each once. At its tick: a creation the battle knows, made in the name that polls it (a repeat for
// one that has arrived is no error), or with an empty list at least one that waits.
void test_reinforce_unit_poll_refusals() {
    auto world = session();
    if (!world) return;
    const auto reference = [](const std::uint64_t k) {
        return tactical::script_creation_namespace | (k << tactical::script_reference_member_bits);
    };
    const auto refused = [&](tactical::PlayerCommand command, const char* name) { expect(!world->submit(command).has_value(), name); };
    refused(poll(0, human, 1, {reference(1)}, 0), "TL-20: a poll without a round is refused");
    refused(poll(0, human, 1, {reference(1)}, tactical::max_script_poll_rounds + 1), "TL-20: a poll over the round bound is refused");
    refused(poll(0, human, 1, {reference(2), reference(2)}), "TL-20: a poll naming a creation twice is refused");
    refused(poll(0, human, 1, {reference(2), reference(1)}), "TL-20: a poll out of order is refused");
    refused(poll(0, human, 1, {human_station}), "TL-20: a poll of a unit is refused");
    refused(poll(0, human, 1, {reference(1) + 1}), "TL-20: a poll of a creation's member is refused");
    refused(poll(0, human, 1, {tactical::script_creation_namespace}), "TL-20: a poll of the bare namespace is refused");
    auto debug = poll(0, human, 1, {reference(1)}); debug.debug = true;
    refused(debug, "TL-20: a debug poll is refused");
    auto seat = poll(0, human, 1, {reference(1)}); seat.origin = tactical::CommandOrigin::seat;
    refused(seat, "TL-20: a seat's poll is refused");
    std::vector<eawr::sim::EntityId> many;
    for (std::uint64_t k = 1; k <= tactical::max_units_per_command + 1; ++k) many.push_back(reference(k));
    refused(poll(0, human, 1, many), "TL-20: a poll over the list bound is refused");

    expect(world->submit(tactical::PlayerCommand{{0, human, 1}, {}, tactical::ScriptCreateObjectPayload{ship_type, human, at(-1000, 2500),
        reference(1), tactical::script_creation_reinforcement}}).has_value(), "TL-20: the creation submits");
    expect(world->submit(poll(0, human, 2, {reference(9)})).has_value() && world->submit(poll(0, ai, 1, {reference(1)})).has_value()
            && world->submit(poll(0, ai, 2, {})).has_value(),
        "TL-20: polls of an unknown creation, of another player's and of none waiting submit");
    const auto rejected = [](const std::vector<tactical::Event>& events, const tactical::RejectReason reason, const tactical::PlayerId player) {
        return std::count_if(events.begin(), events.end(), [&](const tactical::Event& event) {
            return event.kind == tactical::EventKind::order_rejected && event.order == tactical::OrderKind::script_poll_creations
                && event.reason == reason && event.player == player;
        });
    };
    const auto first = step_to(*world, 1);
    expect(rejected(first, tactical::RejectReason::unit_not_live, human) == 1, "TL-20: a poll of an unknown creation is refused");
    expect(rejected(first, tactical::RejectReason::unit_not_live, ai) == 1, "TL-20: an empty poll with nothing waiting is refused");
    expect(rejected(first, tactical::RejectReason::unit_not_owned, ai) == 1 && world->waiting_creation_owner(reference(1)) == human,
        "TL-20: a poll of another player's creation is refused and tries nothing");
    expect(world->submit(poll(1, human, 3, {reference(1)})).has_value() && world->submit(poll(2, human, 4, {reference(1)})).has_value(),
        "TL-20: the owner's polls submit");
    const auto later = step_to(*world, 3);
    expect(!world->waiting_creation_owner(reference(1)) && world->script_references().size() == 1
            && std::none_of(later.begin(), later.end(), [](const tactical::Event& event) {
                   return event.order == tactical::OrderKind::script_poll_creations || event.kind == tactical::EventKind::order_rejected; }),
        "TL-20: a poll of a creation that has arrived does nothing");
}

// WR-04, PU-33: a squadron that lost one of its three craft counts 2/3. Under a cap of 1 the stock allowance of 0 refuses the
// next call-in; an authored allowance of 0.7 leaves the room, on every worker count, and the view shows the same count.
void test_reinforce_population_allowance() {
    for (const bool allowed : {false, true}) {
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto content = rules(6000, 1);
            if (allowed) content.population_allow_fraction = Fixed::from_raw(Fixed::scale * 7 / 10);
            tactical::DurabilityTable health;
            health.profiles = {{craft_type, units(100), std::nullopt, false, {}}};
            auto made = tactical::TacticalSession::create(setup(), {}, health, motion(), std::nullopt, {}, {}, {}, content);
            expect(static_cast<bool>(made), "WR-04: the battle is created");
            if (!made) return;
            auto world = std::optional<tactical::TacticalSession>{std::move(made).value()};
            expect(static_cast<bool>(world->submit(buy(0, human, 0, human_station, squadron_type))), "WR-04: buy a squadron");
            expect(static_cast<bool>(world->submit(buy(0, human, 1, human_station, squadron_type))), "WR-04: buy a second");
            step_to(*world, 1021);
            expect(ledger(*world, human)->pool.size() == 2, "WR-04: both squadrons are pooled");
            expect(static_cast<bool>(world->submit(reinforce(1021, human, 2, squadron_type, at(-2000, 0)))), "WR-04: first call-in");
            step_to(*world, 1200);
            const auto squadrons = world->snapshot()->squadrons();
            expect(!squadrons.empty() && squadrons.back().members.size() == 3, "WR-04: the squadron arrived");
            if (squadrons.empty()) return;
            const auto lost = squadrons.back().members.back();
            expect(static_cast<bool>(world->submit({{1200, human, 3}, {lost}, tactical::DamagePayload{units(100000)}})), "WR-04: one craft dies");
            step_to(*world, 1202);
            const auto economy = world->snapshot()->economy();
            const auto view = std::find_if(economy.begin(), economy.end(), [](const auto& row) { return row.player == human; });
            expect(view != economy.end() && view->population == (allowed ? 0U : 1U), "WR-04: the published count uses the allowance");
            expect(static_cast<bool>(world->submit(reinforce(1202, human, 4, squadron_type, at(-2000, 0)))), "WR-04: second call-in");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            const auto step = world->step(executor);
            expect(static_cast<bool>(step), "WR-04: the call-in tick steps");
            if (!step) return;
            const auto events = step.value().snapshot->events();
            const auto answer = std::find_if(events.begin(), events.end(),
                [](const tactical::Event& event) { return event.order == tactical::OrderKind::reinforce; });
            expect(answer != events.end() && answer->reason == (allowed ? tactical::RejectReason::none
                : tactical::RejectReason::no_population_room), "WR-04: the allowance decides the room for a call-in");
            const std::vector<std::string> hashes{step.value().state_sha256};
            if (workers == 1) reference = hashes;
            else expect(hashes == reference, "WR-04: the call-in agrees on 1/2/4/8 workers");
        }
    }
}

// PU-31 to PU-33.
void test_reinforce_refusals() {
    auto world = session(rules(6000, 1));
    if (!world) return;
    expect(static_cast<bool>(world->submit(reinforce(0, human, 0, ship_type, at(0, 0)))), "an empty pool");
    expect(static_cast<bool>(world->submit(buy(0, human, 1, human_station, ship_type))), "buy a ship");
    expect(static_cast<bool>(world->submit(buy(0, human, 2, human_station, squadron_type))), "buy a squadron");
    const auto first = step_to(*world, 1);
    const auto empty = std::find_if(first.begin(), first.end(),
        [](const tactical::Event& event) { return event.order == tactical::OrderKind::reinforce; });
    expect(empty != first.end() && empty->reason == tactical::RejectReason::not_in_pool, "PU-33: nothing pooled, dropped");
    step_to(*world, 961);
    expect(ledger(*world, human)->pool.size() == 2, "both are pooled");
    expect(static_cast<bool>(world->submit(reinforce(961, human, 3, ship_type, at(-2000, 0)))), "a ship over the cap");
    expect(static_cast<bool>(world->submit(reinforce(961, human, 4, squadron_type, at(1500, 0)))), "near the enemy station");
    expect(static_cast<bool>(world->submit(reinforce(961, human, 5, squadron_type, at(-7000, 0)))), "off the map");
    expect(static_cast<bool>(world->submit(reinforce(961, human, 6, squadron_type, at(-2000, 0)))), "a valid squadron");
    const auto events = step_to(*world, 962);
    std::vector<tactical::RejectReason> reasons;
    for (const auto& event : events) {
        if (event.order == tactical::OrderKind::reinforce) reasons.push_back(event.reason);
    }
    expect(reasons == std::vector<tactical::RejectReason>{tactical::RejectReason::no_population_room,
                          tactical::RejectReason::invalid_position, tactical::RejectReason::invalid_position,
                          tactical::RejectReason::none},
        "PU-33: no room, inside a prevention circle and out of bounds are dropped");
    expect(ledger(*world, human)->pool == std::vector<tactical::TypeId>{ship_type}, "PU-33: a dropped unit stays pooled");
    // PU-34: a squadron arrives as one: three craft, then its team container, all arriving.
    // The snapshot's spans end with the next step: keep the leader's ID.
    const auto squadrons = world->snapshot()->squadrons();
    expect(!squadrons.empty() && squadrons.back().members.size() == 3, "PU-34: the squadron is registered with its craft");
    if (!squadrons.empty()) {
        const auto state = world->squadron_state(squadrons.back().container);
        expect(state && state->formation && state->formation->complete && state->formation->has_reached_done
            && state->formation->base_target == sim::invalid_entity_id
            && state->formation->base_position == state->anchor,
            "WMV-18: a reinforced team registers a completed position formation at its arrival point");
    }
    const auto leader_id = !squadrons.empty() && !squadrons.back().members.empty() ? squadrons.back().members.front()
                                                                                    : eawr::sim::invalid_entity_id;
    const auto group_id = !squadrons.empty() ? squadrons.back().container : eawr::sim::invalid_entity_id;
    expect(world->arrivals().size() == 4, "PU-34: its craft and container arrive");
    for (const auto& [id, arrival] : world->arrivals()) {
        const auto* arrived = instance(*world->snapshot(), id);
        expect(arrived && arrived->arrival_exit == arrival.exit,
               "WU-49: the snapshot publishes each craft and container's landing point");
        if (!arrived) continue;
        const tactical::TacticalSnapshot shown(962, {}, {*arrived}, {});
        auto without_exit = *arrived;
        without_exit.arrival_exit.reset();
        const tactical::TacticalSnapshot plain(962, {}, {without_exit}, {});
        expect(shown.canonical_bytes() == plain.canonical_bytes() && shown.sha256() == plain.sha256(),
               "WU-49: landing metadata does not change canonical snapshots or hashes");
    }
    step_to(*world, 1080);
    const auto* arriving_group = instance(*world->snapshot(), group_id);
    expect(arriving_group && arriving_group->arrival_exit == at(-2000, 0, 40),
           "WU-49: the container destination stays fixed throughout flight");
    step_to(*world, 1112);
    for (const auto& arrived : world->snapshot()->instances()) {
        expect(!arrived.arrival_exit, "WU-49: landing metadata ends with arrival");
    }
    const auto rest = world->units();
    const auto leader = std::find_if(rest.begin(), rest.end(),
        [&](const tactical::UnitState& unit) { return unit.entity_id == leader_id; });
    expect(world->arrivals().empty() && leader != rest.end() && leader->position.x == units(-2000),
        "PU-35: the craft end their lane on the point");
    const auto views = world->snapshot()->economy();
    expect(!views.empty() && views[0].population == 1, "PU-21: the squadron counts its value once");
}

// PL-08, LZ-01: a bought squadron's craft are searched one after another from the point, so the
// first takes the point and the others the next free candidates; none overlaps another's box, and
// each is raised by its own height. A single ship skips the search and so overlaps what is there.
void test_arrival_placement() {
    auto world = session(rules(6000, 25));
    if (!world) return;
    expect(static_cast<bool>(world->submit(buy(0, human, 0, human_station, squadron_type))), "buy a squadron");
    expect(static_cast<bool>(world->submit(buy(0, human, 1, human_station, ship_type))), "buy a ship");
    step_to(*world, 961);
    const auto point = at(-2000, 500);
    const auto next_id = world->next_entity_id();
    expect(static_cast<bool>(world->submit(reinforce(961, human, 2, squadron_type, point))), "bring the squadron in");
    step_to(*world, 962);
    const auto squadrons = world->snapshot()->squadrons();
    expect(!squadrons.empty() && squadrons.back().members.size() == 3, "the squadron has its craft");
    if (squadrons.empty() || squadrons.back().members.size() != 3) return;
    const auto members = squadrons.back().members;
    expect(members.front() == next_id, "the craft are created in member order");
    step_to(*world, 1112); // the lane ends at frame 150: each craft rests where its search put it
    const auto rest = world->units();
    std::vector<math::Vec3> spots;
    for (const auto member : members) {
        const auto found = std::find_if(rest.begin(), rest.end(),
            [member](const tactical::UnitState& unit) { return unit.entity_id == member; });
        expect(found != rest.end(), "a craft landed");
        if (found != rest.end()) spots.push_back(found->position);
    }
    expect(spots.size() == 3 && spots[0].x == point.x && spots[0].y == point.y,
        "PL-08: the first craft takes the arrival point, the search starts there");
    bool apart = spots.size() == 3;
    bool raised = apart;
    for (std::size_t first = 0; first < spots.size(); ++first) {
        raised = raised && spots[first].z == units(40);
        for (std::size_t second = first + 1; second < spots.size(); ++second) {
            const auto dx = spots[first].x.raw() - spots[second].x.raw();
            const auto dy = spots[first].y.raw() - spots[second].y.raw();
            // Two boxes of half extent 20 overlap when both axes are closer than 40.
            apart = apart && (std::llabs(dx) >= units(40).raw() || std::llabs(dy) >= units(40).raw());
        }
    }
    expect(apart, "PL-04: no craft's placement box overlaps another's");
    expect(raised, "LZ-01: each craft is raised by its own Layer_Z_Adjust");
}

// The rotated +X axis is exactly vertical, with no rounding residue in its planar components.
// Squadron reinforcement must still use the blocker, rather than fail or silently omit it.
void test_vertical_arrival_blocker() {
    const auto half = Fixed::from_raw(one / 2);
    const auto negative_half = Fixed::from_raw(-one / 2);
    for (const auto z : {half, negative_half}) {
        auto initial = setup();
        initial.units.front().rotation = {half, half, z, z == half ? negative_half : half};
        const auto rotated = math::to_matrix(initial.units.front().rotation, math::Vec3{});
        expect(rotated && rotated.value().rows[0][0].raw() == 0 && rotated.value().rows[1][0].raw() == 0,
            "arrival blocker fixture has an exactly vertical heading");
        auto created = tactical::TacticalSession::create(initial, sensors, {}, motion(), std::nullopt,
            {}, {}, {}, rules());
        expect(static_cast<bool>(created), "vertical arrival blocker fixture starts without game data");
        if (!created) return;
        auto world = std::move(created).value();
        expect(static_cast<bool>(world.submit(buy(0, human, 0, human_station, squadron_type))),
            "buy the squadron for the vertical blocker contract");
        step_to(world, 511);
        expect(ledger(world, human) && ledger(world, human)->pool == std::vector<tactical::TypeId>{squadron_type},
            "the vertical blocker fixture has its completed squadron");
        const auto point = initial.units.front().position;
        expect(static_cast<bool>(world.submit(reinforce(511, human, 1, squadron_type, point))),
            "submit squadron reinforcement on the vertical blocker");
        const auto events = step_to(world, 512);
        expect(std::any_of(events.begin(), events.end(), [](const auto& event) {
            return event.order == tactical::OrderKind::reinforce && event.kind == tactical::EventKind::order_accepted;
        }), "an exactly vertical blocker does not fail the reinforcement step");
        const auto teams = world.snapshot()->squadrons();
        expect(!teams.empty() && teams.back().members.size() == 3, "the reinforced squadron has all its craft");
        if (teams.empty()) return;
        for (const auto member : teams.back().members) {
            const auto* craft = instance(*world.snapshot(), member);
            expect(craft && craft->arrival_exit, "each reinforced craft has an arrival destination");
            if (!craft || !craft->arrival_exit) continue;
            const auto dx = std::llabs(craft->arrival_exit->x.raw() - point.x.raw());
            const auto dy = std::llabs(craft->arrival_exit->y.raw() - point.y.raw());
            expect(dx >= units(120).raw() || dy >= units(120).raw(),
                "the vertical station still displaces each craft outside its placement box");
        }
    }
}

// Determinism: one script, every executor, scrambled storage and a replay round trip.

} // namespace economy_test_support
