#include "../support/env.hpp"
#include "../support/result.hpp"
#include "galactic_support.hpp"
#include "../../src/script/foc/galactic_ai_actions.hpp"
#include "eawr/core/gc_profile.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/campaign/fleets.hpp"
#include "eawr/campaign/conflict_policy.hpp"
#include "eawr/campaign/galactic_story_scripts.hpp"
#include "eawr/campaign/galactic_world_immediate_host.hpp"
#include "eawr/campaign/live_setup.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/sim/galactic/movement.hpp"
#include "eawr/vfs/vfs.hpp"
#include "../../src/sim/galactic/fleet_contents.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <ios>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
namespace gc = eawr::sim::galactic;
using galactic_test::expect;
using eawr::sim::math::Fixed;
Fixed f(std::int64_t value) { return Fixed::from_integer(value).value(); }
using eawr::testing::result_diagnostic::take;
gc::GalacticSetup setup() {
    gc::GalacticSetup s;
    s.players = {{1, 1, 0}, {2, 2, 0}};
    s.seats = {{gc::SeatId{1}, 1, gc::SeatKind::human, 0, true, 1}, {gc::SeatId{2}, 2, gc::SeatKind::ai, 1, true, 0}};
    s.planets = {{1, {}, 1}, {2, {f(12), {}, {}}, 1}, {3, {f(24), {}, {}}, 2}};
    s.routes = {{4, 1, 2, f(2)}};
    s.fleets = {{10, 1, 1, {{20, 1}}}, {11, 1, 1, {{21, 1}}}, {12, 2, 2, {{22, 1}}}};
    s.rules.maximum_fleet_movement_distance = f(12);
    s.rules.fiscal_cycle_frames = 5;
    s.fleet_control.emplace(); s.fleet_control->types = {{1, false, true, false}, {2, false, true, true}, {3, false, false, false}};
    s.movement.emplace();
    auto& m = *s.movement;
    m.mode_modifier = f(1); // synthetic fixture input, not an initialized retail default
    m.types = {{1, f(2), f(100), 0, true, false, false, false},
        {2, {}, f(50), 0, false, true, false, false}, {3, {}, f(10), 0, false, false, false, false}};
    m.players = {{1, f(1), f(3), false}, {2, f(1), f(3), false}};
    m.planets = {{1, f(1), false}, {2, f(1), false}, {3, f(1), false}};
    for (const auto& p : s.players) for (const auto& q : s.planets) m.access.push_back({p.player_id, q.id, true, false});
    return s;
}
gc::GalacticReplay replay() {
    gc::GalacticReplay r; r.setup = setup(); r.final_tick_count = 22;
    r.commands = {{{0, gc::SeatId{1}, 1}, gc::MoveFleet{10, {1, 2, 3}, {}}},
        {{1, gc::SeatId{1}, 2}, gc::MoveFleet{10, {1, 2}, {}}},
        {{2, gc::SeatId{1}, 3}, gc::PauseGalaxy{}}, {{4, gc::SeatId{1}, 4}, gc::ResumeGalaxy{}},
        {{5, gc::SeatId{1}, 5}, gc::SetSpeed{false, f(8)}},
        {{10, gc::SeatId{1}, 6}, gc::MoveFleet{11, {1, 2}, std::uint8_t{2}}}};
    return r;
}
const gc::Fleet& fleet(const gc::GalacticSnapshot& s, gc::FleetId id = 10) {
    const auto rows = s.fleets(); const auto found = std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.id == id; });
    if (found == rows.end()) throw std::runtime_error("test fleet absent");
    return *found;
}
bool event(const gc::GalacticSnapshot& s, gc::GalacticEventKind kind, gc::FleetId id = 10) {
    return std::any_of(s.events().begin(), s.events().end(), [&](const auto& e) { return e.kind == kind && e.subject == id; });
}
gc::GalacticSetup arrival_setup() {
    gc::GalacticSetup setup;
    setup.players = {{1, 1, 0}, {2, 2, 0}};
    setup.seats = {{{1}, 1, gc::SeatKind::ai, 0, true, 0}, {{2}, 2, gc::SeatKind::ai, 1, true, 0}};
    setup.planets = {{1, {}, 1}, {2, {f(12), {}, {}}, 1}};
    setup.routes = {{3, 1, 2, f(2)}};
    setup.fleets = {{10, 1, 1, {{20, 1}}}};
    setup.rules.maximum_fleet_movement_distance = f(12); setup.rules.fiscal_cycle_frames = 10000;
    setup.fleet_control.emplace(); setup.fleet_control->types = {{1, false, true, false}};
    setup.player_economy.emplace(); setup.fiscal.emplace(); setup.production.emplace(); setup.census.emplace();
    setup.production->maximum_human_queue = 1; setup.census->types = {{1, {}}};
    for (const auto& player : setup.players) {
        gc::GalacticPlayerEconomy account; account.player = player.player_id;
        setup.player_economy->players.push_back(account);
        setup.fiscal->players.push_back({player.player_id, false, f(1)});
        setup.production->players.push_back({player.player_id, false, true, false, {}, {}, {}, {}, {}, {}});
        setup.census->players.push_back({player.player_id, 0, false, {}});
    }
    for (const auto& planet : setup.planets) {
        setup.fiscal->planets.push_back({planet.id, {}});
        gc::PlanetProduction row; row.planet = planet.id; setup.production->planets.push_back(row);
    }
    setup.census->objects = {
        {10, 1, 1, 1, 1, false, false, 1, 0, gc::ActorCombatRole::fleet, {}, {}},
        {20, 1, 1, 1, 10, false, false, 1, 0, gc::ActorCombatRole::ordinary, {}, {}}};
    setup.movement.emplace(); auto& movement = *setup.movement;
    movement.mode_modifier = f(1); movement.types = {{1, f(2), f(100), 0, true, false, false, false}};
    movement.players = {{1, f(1), f(1), false}, {2, f(1), f(1), false}};
    movement.planets = {{1, f(1), false}, {2, f(1), false}};
    for (const auto& player : setup.players) for (const auto& planet : setup.planets)
        movement.access.push_back({player.player_id, planet.id, true, false});
    return setup;
}
template<class Actions> void bind_arrival_movement(Actions& actions, gc::GalacticSession& world) {
    namespace ga = eawr::script::foc::galactic_ai;
    actions.bind_admission_gate([] { return false; });
    actions.bind_movement([](auto, const auto& snapshot) {
        ga::NativeActions::MovementInput input; input.ai_player = true;
        for (const auto& planet : snapshot.planets()) {
            gc::PathPlanet row; row.id = planet.id; row.relation = gc::PathRelation::allied;
            row.ai_classification_succeeded = false; row.ai_enemy_space_force = false;
            input.access.push_back(row); input.orbital_occupants[planet.id] = 0;
        }
        return eawr::core::Result<ga::NativeActions::MovementInput>::success(std::move(input));
    }, [] { return false; }, [&world](auto player, auto actor) { return world.recheck_native_orbit(player, actor); });
}
void staged_arrival_recheck_contracts() {
    namespace ga = eawr::script::foc::galactic_ai;
    const auto setup = arrival_setup();
    const auto bind = [](auto& actions, auto& world) { bind_arrival_movement(actions, world); };
    const auto mutable_world = [](eawr::campaign::GameSession& current) -> gc::GalacticSession& {
        gc::GalacticSession* world{};
        take(current.configure_native_replay_owners([&](auto& owner) {
            world = &owner; return eawr::core::Result<void>::success();
        }));
        return *world;
    };
    const std::array<gc::PlayerId, 1> players{1};
    std::string baseline;
    for (const unsigned workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers), resumed_executor(workers == 8 ? 1 : workers * 2);
        auto game = take(eawr::campaign::GameSession::create(setup));
        auto oracle = take(eawr::campaign::GameSession::create(setup));
        ga::NativeActions actions(mutable_world(game), std::make_shared<eawr::script::foc::ai::GalacticFunding>(), {}, {});
        ga::NativeActions direct(mutable_world(oracle), std::make_shared<eawr::script::foc::ai::GalacticFunding>(), {}, {});
        bind(actions, mutable_world(game)); bind(direct, mutable_world(oracle));
        ga::ActionRequest request; request.kind = ga::ActionKind::move; request.player = 1; request.object = 10; request.target = 2;
        const auto admitted = take(direct.admit(request));
        auto barrier = take(mutable_world(game).begin_native_barrier(players, 16)); take(barrier->select_player(1));
        const auto staged = take(actions.admit(request));
        expect(admitted.admitted && staged.request == admitted.request && staged.admitted, "ordinary native movement departs through a real staged admission");
        take(barrier->commit()); barrier.reset();
        take(game.step(executor)); take(oracle.step(executor));
        expect(game.galaxy().snapshot()->fleets().front().motion.transit.has_value(), "checkpoint is saved in actual fleet transit");
        const auto native = take(actions.capture());
        const auto identities = eawr::checkpoint::game_identities(setup);
        const auto bytes = take(eawr::checkpoint::save_game_checkpoint(game, identities));
        auto restored = take(eawr::checkpoint::load_game_checkpoint(bytes, identities, {}, resumed_executor)).session;
        ga::NativeActions resumed(mutable_world(restored), std::make_shared<eawr::script::foc::ai::GalacticFunding>(), {}, {});
        bind(resumed, mutable_world(restored)); take(resumed.restore(native));
        bool finished{}; std::string trace;
        for (unsigned tick = 0; tick < 64 && !finished; ++tick) {
            const auto expected = take(direct.poll_movement(admitted.request));
            const auto poll = [&](auto& current, auto& native_actions) {
                const auto profiling = eawr::gc_profile::enabled.exchange(true);
                const auto index = static_cast<std::size_t>(eawr::gc_profile::Phase::make_snapshot);
                const auto before = eawr::gc_profile::snapshot()[index].calls;
                const auto committed = current.galaxy().canonical_state_bytes();
                auto pending = take(mutable_world(current).begin_native_barrier(players, 16)); take(pending->select_player(1));
                const auto result = take(native_actions.poll_movement(admitted.request));
                expect(result.finished == expected.finished && result.actor == expected.actor,
                    "staged arrival poll retains the ordinary terminal/no-hop result");
                expect(current.galaxy().canonical_state_bytes() == committed,
                    "arrival recheck leaves the committed movement owner unchanged until the barrier commit");
                expect(current.galaxy().snapshot()->canonical_bytes() == oracle.galaxy().snapshot()->canonical_bytes(),
                    "arrival recheck is visible to later reads in its own chain");
                take(pending->commit());
                const auto calls = eawr::gc_profile::snapshot()[index].calls - before;
                eawr::gc_profile::enabled.store(profiling);
                expect(calls == (result.finished ? 1U : 0U), "arrival recheck has one full snapshot per publishing barrier");
                expect(current.galaxy().canonical_state_bytes() == oracle.galaxy().canonical_state_bytes()
                    && galactic_test::record_follows(current.galaxy(), oracle.galaxy()), "staged and restored arrival state and record bytes match the unbatched oracle");
            };
            poll(game, actions); poll(restored, resumed);
            expect(take(actions.capture()).components == take(direct.capture()).components
                && take(resumed.capture()).components == take(direct.capture()).components,
                "native movement retention matches the oracle after restore on a different worker count");
            trace += game.state_sha256(); finished = expected.finished;
            if (!finished) { take(game.step(executor)); take(oracle.step(executor)); take(restored.step(resumed_executor)); }
        }
        expect(finished && game.galaxy().snapshot()->fleets().front().orbit == 2,
            "real movement arrives and executes its terminal no-hop recheck inside the barrier");
        if (baseline.empty()) baseline = trace; else expect(trace == baseline, "arrival recheck and restored continuation match on 1/2/4/8 workers");
    }
}

void new_orbit_fleets() {
    using eawr::sim::math::Vec3;
    for (std::uint8_t slot = 0; slot < 3; ++slot) {
        auto s = setup();
        for (auto& planet : s.planets) planet.position = {planet.position.x, f(-4), f(7)};
        s.fleets[0].members.push_back({23, 1});
        s.fleets[0].motion.position = {f(8), f(9), f(7)}; // A stored position must survive a merge and a slot edit.
        s.fleet_control->detached_units.push_back({{24, 1}, 1, 2});
        std::string reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto world = take(gc::GalacticSession::create(s));
            const auto split = world.next_entity_id();
            const auto created = split + 1;
            take(world.submit({{0, {1}, 1}, gc::TransferFleetMembers{{{10, 20}}, 0, slot}}));
            take(world.submit({{0, {1}, 2}, gc::CreateFleet{2, {24}, slot}}));
            take(world.step(executor));
            const auto check = [&](gc::FleetId id, Vec3 point) {
                const auto& row = fleet(*world.snapshot(), id);
                expect(row.orbit_slot == slot && !row.motion.transit && row.motion.position == point
                    && row.motion.facing == Vec3{{}, f(1), {}}, "creation places the fleet beside its planet in every slot");
            };
            check(split, {f(18), f(6), f(7)});
            check(created, {f(30), f(6), f(7)});
            const auto saved = take(world.save_checkpoint_state());
            auto restored = take(gc::GalacticSession::from_replay(world.record()));
            take(restored.load_checkpoint_state(saved));
            expect(restored.state_sha256() == world.state_sha256()
                && fleet(*restored.snapshot(), split).motion == fleet(*world.snapshot(), split).motion,
                "checkpoint keeps new orbit motion");
            take(restored.submit({{1, {1}, 3}, gc::MergeFleets{split, 10}}));
            take(restored.submit({{1, {1}, 4}, gc::SetFleetOrbitSlot{10, 2}}));
            take(restored.submit({{1, {1}, 5}, gc::MoveFleet{created, {2, 1}, {}, false, {}, true}}));
            const auto tick = take(restored.step(executor));
            const auto& target = fleet(*tick.snapshot);
            expect(target.orbit_slot == 2 && target.members.size() == 2 && target.motion.position == s.fleets[0].motion.position,
                "merging and changing slots leave the stored point alone");
            const auto& leaving = fleet(*tick.snapshot, created);
            expect(leaving.motion.transit && leaving.motion.position == s.planets[1].position,
                "a straight departure starts at the planet without the orbit offset");
            const auto trace = world.state_sha256() + restored.state_sha256();
            if (reference.empty()) reference = trace;
            else expect(trace == reference, "orbit placement and continuation agree across worker counts");
        }
    }
}

void native_movement_layers() {
    for (const int remnant_slot : {-1, 0, 1, 2}) {
        const bool packing = remnant_slot >= 0;
        std::vector<std::string> reference;
        for (const unsigned workers : {1U, 2U, 4U, 8U}) {
            auto source = setup();
            if (packing) {
                source.fleets[0].orbit_slot = static_cast<std::uint8_t>(remnant_slot);
                source.movement->types[0].squadron_capacity = 1;
                source.fleets[0].members = {{20, 1}, {30, 2}, {31, 2}};
                source.movement->contents = {{30, {{40, 3}}}, {31, {{41, 3}}}};
            }
            auto staged = take(gc::GalacticSession::create(source));
            auto direct = take(gc::GalacticSession::create(source));
            const auto initial = staged.snapshot(); const auto initial_hash = staged.state_sha256();
            auto lower = take(staged.begin_native_actions(1, 16));
            const auto apply = [&](gc::GalacticSession::NativeActionShadow& layer, gc::PlayerId player, const gc::CommandPayload& payload) {
                auto prepared = layer.admit_fleet(player, payload, false);
                auto applied = direct.admit_native_fleet(player, payload, false);
                expect(prepared && applied && prepared.value().admitted == applied.value().admitted
                    && prepared.value().object == applied.value().object && prepared.value().reason == applied.value().reason,
                    "native movement layer uses the live admission and refusal rules");
                expect(layer.snapshot()->canonical_bytes() == direct.snapshot()->canonical_bytes(),
                    "movement layer exposes exact staged motion, packing and event bytes before commit");
            };
            const auto remnant = lower.next_entity_id();
            apply(lower, 1, gc::MoveFleet{10, {1, 2}, {}});
            expect(lower.fleet(10) && lower.fleet(10)->motion.transit.has_value() && !fleet(*initial, 10).motion.transit,
                "staged departure is visible locally while the completed publication remains immutable");
            if (packing) expect(lower.fleet(remnant) && lower.fleet(remnant)->members == std::vector<gc::FleetMember>{{30, 2}},
                "packing stages the same remnant identity and membership as live admission");
            if (packing) expect(lower.fleet(remnant) && lower.fleet(remnant)->orbit_slot == remnant_slot
                && lower.fleet(remnant)->motion.position == eawr::sim::math::Vec3{f(18), f(10), {}}
                && lower.fleet(remnant)->motion.facing == eawr::sim::math::Vec3{{}, f(1), {}},
                "the private player view places left-behind ships in orbit");
            apply(lower, 1, gc::MoveFleet{10, {1, 2}, {}}); // a moving fleet cannot redirect
            apply(lower, 1, gc::SetFleetOrbitSlot{11, 1});
            auto higher = take(lower.for_player(2, 16));
            expect(higher.fleet(10) && higher.fleet(10)->motion.transit.has_value(),
                "higher player sees the lower player's staged departure");
            apply(higher, 2, gc::MoveFleet{12, {2, 3}, {}});
            apply(higher, 2, gc::MoveFleet{11, {1, 2}, {}}); // ownership refusal remains ordered
            expect(staged.snapshot() == initial && staged.state_sha256() == initial_hash,
                "movement decisions do not mutate the live galaxy before ordered commit");
            const std::array layers{lower, higher};
            expect(bool(staged.commit_native_actions(layers)) && staged.record() == direct.record()
                && staged.canonical_state_bytes() == direct.canonical_state_bytes(),
                "ordered movement layer commit preserves state and native replay bytes");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            for (unsigned tick = 0; tick < 24; ++tick) {
                auto a = staged.step(executor), b = direct.step(executor);
                expect(a && b && a.value().state_hash.get() == b.value().state_hash.get(),
                    "staged departures and remnants continue identically through arrival");
                if (!a || !b) return;
                hashes.push_back(a.value().state_hash.get());
            }
            if (reference.empty()) reference = hashes;
            else expect(reference == hashes, "native movement layers remain equal at 1/2/4/8 workers");
        }
    }
}
void departure() {
    auto s = setup(); auto& m = *s.movement;
    gc::Fleet candidate{100, 1, 1, {{101, 1}, {102, 3}}};
    auto d = gc::prepare_fleet_departure(candidate, m);
    expect(d && d.value().base_speed == f(2) && d.value().left_behind.empty(), "WGM-92 zero holds retains ineligible member");
    candidate.members = {{102, 3}}; expect(!gc::prepare_fleet_departure(candidate, m), "no eligible speed cannot depart");
    m.types[0].squadron_capacity = 1;
    candidate.members = {{101, 1}, {102, 2}, {103, 2}};
    m.contents = {{102, {{201, 3}}}, {103, {{202, 3}}}};
    d = gc::prepare_fleet_departure(candidate, m);
    expect(d && d.value().packed == std::vector<eawr::sim::EntityId>{103}
        && d.value().left_behind == std::vector<eawr::sim::EntityId>{102},
        "WGM-118 equal-cost packing consumes reverse encounter order without refusing");
    std::swap(candidate.members[1], candidate.members[2]);
    d = gc::prepare_fleet_departure(candidate, m);
    expect(d && d.value().packed == std::vector<eawr::sim::EntityId>{102},
        "equal-cost packing follows reversed membership, not identity order");
    std::swap(candidate.members[1], candidate.members[2]);
    m.types.push_back({4, {}, f(60), 0, false, true, false, false}); candidate.members[2].type = 4;
    d = gc::prepare_fleet_departure(candidate, m);
    expect(d && d.value().packed == std::vector<eawr::sim::EntityId>{103} && d.value().left_behind == std::vector<eawr::sim::EntityId>{102}, "descending-cost nonhyperspace packing and identity remnant");
    m.types[0].squadron_capacity = 0;
    d = gc::prepare_fleet_departure(candidate, m);
    expect(d && d.value().packed.empty() && d.value().left_behind.empty(), "zero holds bypasses entire remnant block");
    m.types[0].squadron_capacity = 1;
    m.types.push_back({5, f(1), f(10), 0, true, false, false, false});
    m.types[1].hyperspace_eligible = true; m.types[3].hyperspace_eligible = true;
    m.types[1].hyperspace_speed = f(1); m.types[3].hyperspace_speed = f(2);
    m.contents = {{102, {{201, 5}}}, {103, {{202, 1}}}};
    d = gc::prepare_fleet_departure(candidate, m);
    expect(d && d.value().packed == std::vector<eawr::sim::EntityId>{102} && d.value().base_speed == f(2), "eligible squadrons packed slowest first, packed container omitted from minimum");
    m.types[1].squadron_capacity = 9; m.types[0].squadron_capacity = 0;
    d = gc::prepare_fleet_departure(candidate, m);
    expect(d && d.value().packed.empty() && d.value().base_speed == f(1), "WGM-87 nested container's own holds never count");
    m.players[0].hyperspace_factor = Fixed::from_ratio(1, 2).value(); m.mode_modifier = f(3);
    expect(gc::prepare_fleet_departure(candidate, m).value().base_speed == Fixed::from_ratio(3, 2).value(), "minimum times authored faction and mode factors");
}
void mixed_squadron_packing() {
    auto s = setup(); auto& m = *s.movement;
    m.types[0].squadron_capacity = 1;
    // Squadron 30 has a fast first fighter and a slow second fighter, but a
    // faster template than squadron 31. Template eligibility deliberately differs.
    m.types[1].hyperspace_speed = f(9);
    m.types.push_back({4, f(3), f(60), 0, false, true, false, false});
    m.types.push_back({5, f(8), {}, 0, true, false, false, false});
    m.types.push_back({6, f(1), {}, 0, true, false, false, false});
    s.fleet_control->types.push_back({4, false, true, true});
    s.fleet_control->types.push_back({5, false, true, false});
    s.fleet_control->types.push_back({6, false, true, false});
    s.fleets[0].members = {{20, 1}, {30, 2}, {31, 4}};
    m.contents = {{30, {{40, 5}, {41, 6}}}, {31, {{42, 5}}}};
    const auto prepared = gc::prepare_fleet_departure(s.fleets[0], m);
    expect(prepared && prepared.value().packed == std::vector<eawr::sim::EntityId>{31}
        && prepared.value().left_behind.empty() && prepared.value().base_speed == f(1),
        "WGM-118/151 first fighter classifies, template speed ranks, unpacked craft set fleet speed");
    auto nonhyperspace = m;
    nonhyperspace.types[1].hyperspace_eligible = true;
    nonhyperspace.contents[0].children = {{40, 3}, {41, 6}};
    const auto classified = gc::prepare_fleet_departure(s.fleets[0], nonhyperspace);
    expect(classified && classified.value().packed == std::vector<eawr::sim::EntityId>{30},
        "first ineligible fighter enters cost packing despite eligible template and later fighter");
    nonhyperspace.contents[0].children.clear();
    expect(!gc::prepare_fleet_departure(s.fleets[0], nonhyperspace), "empty squadron refuses without a classification fallback");
    std::optional<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = eawr::campaign::GameSession::create(s).value();
        expect(bool(game.submit({{0, gc::SeatId{1}, 1}, gc::MoveFleet{10, {1, 2}, {}}})), "mixed squadron departure submits");
        const auto tick = game.step(executor).value();
        expect(fleet(*tick.galaxy).motion.transit && fleet(*tick.galaxy).motion.transit->packed == std::vector<eawr::sim::EntityId>{31},
            "live departure retains template-ranked packing");
        if (!reference) reference = tick.state_sha256;
        else expect(tick.state_sha256 == *reference, "mixed squadron packing equals on 1/2/4/8 workers");
    }
}
void move_after_merge() {
    auto s = setup();
    // Two live squadron fleets join a ship fleet. The template's ability flag
    // is false; WGM-83/101 reads the current surviving craft instead.
    s.fleet_control->types[1].can_hyperspace_without_ability = false;
    s.fleets[0].members = {{20, 1}, {30, 2}};
    s.fleets[1].members = {{31, 2}, {32, 2}};
    s.movement->types[1].hyperspace_speed = f(2);
    s.movement->contents = {{30, {{40, 1}}}, {31, {{41, 1}}}, {32, {{42, 1}}}};
    for (const bool destination_slot : {false, true}) for (const std::uint32_t holds : {0U, 1U}) {
        s.movement->types[0].squadron_capacity = holds;
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto game = eawr::campaign::GameSession::create(s).value();
            std::vector<std::string> hashes;
            const auto step = [&] {
                const auto tick = game.step(executor).value();
                hashes.push_back(tick.state_sha256 + ":" + tick.galaxy->sha256());
                expect(std::none_of(tick.galaxy->events().begin(), tick.galaxy->events().end(), [](const auto& row) {
                    return row.kind == gc::GalacticEventKind::command_rejected;
                }), "merged live-squadron fleet commands are not refused");
                return tick.galaxy;
            };
            expect(bool(game.submit({{0, {1}, 1}, gc::MergeFleets{11, 10}})), "merge before movement submits");
            auto snapshot = step();
            expect(std::none_of(snapshot->fleets().begin(), snapshot->fleets().end(), [](const auto& row) { return row.id == 11; })
                && fleet(*snapshot).members == std::vector<gc::FleetMember>{{20, 1}, {30, 2}, {32, 2}, {31, 2}},
                "merge destroys only the source shell and preserves live squadron identities");
            expect(bool(game.submit({{1, {1}, 2}, gc::SetFleetOrbitSlot{10, 2}})), "merged slot change submits");
            snapshot = step();
            expect(fleet(*snapshot).orbit_slot == 2 && event(*snapshot, gc::GalacticEventKind::fleet_slot_changed),
                "merged fighter fleet moves to an empty orbit slot");
            const auto ids = eawr::checkpoint::game_identities(s);
            const auto saved = eawr::checkpoint::save_game_checkpoint(game, ids).value();
            game = eawr::checkpoint::load_game_checkpoint(saved, ids, {}, executor).value().session;
            expect(bool(game.submit({{2, {1}, 3}, gc::MoveFleet{10, {1, 2},
                destination_slot ? std::optional{std::uint8_t{1}} : std::nullopt}})), "merged planet move submits");
            snapshot = step();
            expect(fleet(*snapshot).motion.transit && event(*snapshot, gc::GalacticEventKind::movement_begin),
                "merged fleet departs by its surviving identity after restore");
            if (holds && fleet(*snapshot).motion.transit)
                expect(fleet(*snapshot).motion.transit->packed == std::vector<eawr::sim::EntityId>{30},
                    "equal-speed scarce holds pack the first encountered squadron after a merge");
            for (unsigned tick = 0; tick < 4; ++tick) snapshot = step();
            expect(fleet(*snapshot).orbit == 2 && !fleet(*snapshot).motion.transit
                && fleet(*snapshot).members.size() == 4, "merged fleet and its squadrons arrive on the other planet");
            if (destination_slot) expect(fleet(*snapshot).orbit_slot == 1, "merged fleet consumes the requested arrival slot");
            if (workers == 1) reference = hashes;
            else expect(reference == hashes, "merge, slot change, restore and planet movement equal on 1/2/4/8 workers");
        }
    }
}
void roundtrip_and_parity() {
    const auto r = replay(); const auto bytes = gc::write_replay(r).value();
    expect(gc::parse_replay(bytes).value() == r, "movement inputs and command replay roundtrip");
    for (std::size_t size = 0; size < bytes.size(); size += 17) expect(!gc::parse_replay(std::span(bytes).first(size)), "truncated movement replay refuses");
    auto invalid = r.setup; invalid.movement->access.pop_back(); expect(!gc::validate_setup(invalid), "complete movement access required");
    invalid = r.setup; invalid.movement->players[0].hyperspace_factor = f(-1);
    expect(bool(gc::validate_setup(invalid)) && invalid.movement->players[0].hyperspace_factor == f(-1), "negative authored factor loads unchanged; departure decides whether it can move");
    invalid = r.setup; invalid.movement->types[0].hyperspace_speed = f(-1);
    expect(bool(gc::validate_setup(invalid)) && invalid.movement->types[0].hyperspace_speed == f(-1), "negative authored speed loads unchanged; departure decides whether it can move");
    invalid = r.setup; invalid.movement->contents = {{20, {{21, 1}}}}; expect(!gc::validate_setup(invalid), "child identity collision refused");
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = eawr::campaign::GameSession::create(r.setup).value();
        std::vector<std::string> hashes; std::size_t command = 0;
        for (std::uint64_t tick = 0; tick < r.final_tick_count; ++tick) {
            while (command < r.commands.size() && r.commands[command].key.tick == tick) expect(bool(game.submit(r.commands[command++])), "movement submit");
            const auto step = game.step(executor).value(); hashes.push_back(step.state_hash.get() + ":" + step.galaxy->sha256());
            expect(game.galaxy().state_sha256() == game.galaxy().cached_state_hash().get(), "cached movement section hash equals full encoding");
            expect(game.state_sha256() == step.state_hash.get(), "campaign movement digest includes the mode timeline");
            if (tick == 0) {
                expect(fleet(*step.galaxy).orbit == 0 && fleet(*step.galaxy).motion.position.x == f(1), "departure unlinks and installs source bounds offset");
                expect(event(*step.galaxy, gc::GalacticEventKind::movement_begin), "movement begins before first facing-only frame");
                expect(fleet(*step.galaxy).motion.transit->speed == f(4), "route speed multiplier applies to per-frame speed");
            }
            if (tick == 1) expect(event(*step.galaxy, gc::GalacticEventKind::movement_canceled) && fleet(*step.galaxy).motion.position.x == f(13), "enroute redirect blocked; intermediate arrival continues");
            if (tick == 2 || tick == 3) expect(fleet(*step.galaxy).motion.position.x == f(13), "nested clock pause holds in-transit position");
            if (tick == 4) expect(fleet(*step.galaxy).motion.transit->hop == 1 && fleet(*step.galaxy).motion.position.x == f(15), "intermediate arrival continues with next endpoint offset");
            if (tick == 5) expect(fleet(*step.galaxy).motion.transit->speed == f(2), "ordinary strategic speed changes pacing, not travel displacement");
            if (tick == 7) expect(fleet(*step.galaxy).orbit == 3 && !fleet(*step.galaxy).motion.transit && event(*step.galaxy, gc::GalacticEventKind::movement_finished), "final arrival clears transit and emits finished");
            if (tick == 7) expect(fleet(*step.galaxy).motion.position == eawr::sim::math::Vec3{f(42), f(10), {}}
                && fleet(*step.galaxy).motion.facing == eawr::sim::math::Vec3{{}, f(1), {}},
                "WGM-32/153 lone non-conflicting final arrival uses the same orbit offset and facing");
            if (tick == 1 || tick == 3 || tick == 4) {
                const auto ids = eawr::checkpoint::game_identities(r.setup);
                const auto saved = eawr::checkpoint::save_game_checkpoint(game, ids).value();
                auto restored = eawr::checkpoint::load_game_checkpoint(saved, ids, {}, executor).value().session;
                expect(restored.state_sha256() == game.state_sha256() && restored.galaxy().snapshot()->canonical_bytes() == game.galaxy().snapshot()->canonical_bytes(), "checkpoint retains transit path, hop, speed, facing, pause and events");
                game = std::move(restored);
            }
            if (tick == 5) game.scramble_storage_for_testing();
        }
        if (workers == 1) reference = hashes; else expect(reference == hashes, "movement/state/events/snapshots equal on 1/2/4/8 workers");
        expect(fleet(*game.galaxy().snapshot(), 11).orbit_slot == 2, "arrival consumes explicit destination slot");
    }
}
gc::GalacticSnapshot run(gc::GalacticSetup s, std::vector<gc::GameCommand> commands, std::uint64_t ticks) {
    auto game = gc::GalacticSession::create(s).value(); const eawr::sim::InlineExecutor executor;
    for (const auto& c : commands) expect(bool(game.submit(c)), "scenario command submits");
    for (std::uint64_t i = 0; i < ticks; ++i) expect(bool(game.step(executor)), "scenario movement step");
    return *game.snapshot();
}
// WST-31: the contents walk never loops on a containment cycle.
void contents_walk_cycle() {
    std::map<eawr::sim::EntityId, gc::CensusObject> records;
    for (const auto& [id, type] : {std::pair{30U, 3U}, std::pair{31U, 4U}, std::pair{32U, 5U}}) {
        gc::CensusObject o; o.id = id; o.original_type = type; records.emplace(id, o);
    }
    const std::vector<gc::FleetMember> members{{20, 1, false}};
    bool cyclic = false;
    auto types = gc::session_detail::contained_types(members, {{20, {30}}, {30, {31}}}, records, 10, cyclic);
    expect(types == std::vector<gc::TypeId>{1, 3, 4} && !cyclic, "nested contents are flattened, sorted and unique");
    types = gc::session_detail::contained_types(members, {{20, {30}}, {30, {20, 31, 32}}, {31, {30}}}, records, 10, cyclic);
    expect(types == std::vector<gc::TypeId>{1, 3, 4, 5} && cyclic, "a containment cycle is walked once, reported, and ends");
    cyclic = false;
    types = gc::session_detail::contained_types(members, {{20, {10, 30}}}, records, 10, cyclic);
    expect(types == std::vector<gc::TypeId>{1, 3} && !cyclic, "the fleet itself is never its own content");
}
// WST-31: two jump arrivals and a bounce in one tick reach the story handler in a fixed order on every worker count.
struct StoryRow {
    std::uint64_t tick{};
    gc::GalacticSession::FleetStoryNotice::Kind kind{};
    gc::FleetId fleet{};
    gc::PlanetId planet{};
    gc::PlayerId owner{};
    std::vector<gc::TypeId> types;
    bool stealth{};
    friend bool operator==(const StoryRow&, const StoryRow&) = default;
};
std::vector<StoryRow> story_rows(gc::GalacticSetup s, const std::vector<gc::GameCommand>& commands, std::size_t workers) {
    auto game = gc::GalacticSession::create(s).value();
    const eawr::platform::ThreadWorkerAdapter executor(workers);
    std::vector<StoryRow> rows;
    std::uint64_t now{};
    game.set_fleet_story_handler([&](const gc::GalacticSession::FleetStoryNotice& n) {
        rows.push_back({now, n.kind, n.fleet, n.planet, n.owner, n.types, n.stealth});
        return eawr::core::Result<void>::success();
    });
    for (const auto& c : commands) expect(bool(game.submit(c)), "story scenario command submits");
    for (std::uint64_t i = 0; i < 40; ++i) { now = i; expect(bool(game.step(executor)), "story scenario step"); }
    return rows;
}
void fleet_story_notices() {
    using Kind = gc::GalacticSession::FleetStoryNotice::Kind;
    // Fleets 10 and 11 jump from planet 1 to planet 2 together and arrive in the same tick; fleet 12 stays put.
    const gc::GameCommand first{{0, gc::SeatId{1}, 1}, gc::MoveFleet{10, {1, 2}, {}}};
    const gc::GameCommand second{{0, gc::SeatId{1}, 2}, gc::MoveFleet{11, {1, 2}, {}}};
    std::vector<StoryRow> reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const auto rows = story_rows(setup(), {first, second}, workers);
        expect(rows.size() == 2 && rows[0].kind == Kind::arrived && rows[1].kind == Kind::arrived
            && rows[0].fleet == 10 && rows[1].fleet == 11 && rows[0].tick == rows[1].tick
            && rows[0].planet == 2 && rows[0].owner == 1 && rows[0].types == std::vector<gc::TypeId>{1},
            "two arrivals in one tick reach the story in fleet order with their planet, owner and member types");
        if (workers == 1) reference = rows; else expect(rows == reference, "the story notices are equal on 1/2/4/8 workers");
    }
    // An inaccessible final destination bounces: the story hears the bounce, never an arrival there.
    auto refused = setup(); refused.movement->access[2].accessible = false;
    const gc::GameCommand toward{{0, gc::SeatId{1}, 1}, gc::MoveFleet{10, {1, 2, 3}, {}}};
    std::vector<StoryRow> bounced_reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const auto rows = story_rows(refused, {toward}, workers);
        const auto bounces = std::count_if(rows.begin(), rows.end(), [](const auto& r) { return r.kind == Kind::bounced && r.planet == 3; });
        expect(bounces == 1 && std::none_of(rows.begin(), rows.end(), [](const auto& r) { return r.kind == Kind::arrived && r.planet == 3; }),
            "a bounce is announced once and the fleet never arrives at the refused planet");
        if (workers == 1) bounced_reference = rows; else expect(rows == bounced_reference, "bounce notices are equal on 1/2/4/8 workers");
    }
    // A fleet whose members all skip combat bounces as a stealth fleet: the same predicate as an arrival.
    auto sneaking = refused; sneaking.movement->types[0].skips_combat = true;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const auto rows = story_rows(sneaking, {toward}, workers);
        expect(std::any_of(rows.begin(), rows.end(), [](const auto& r) { return r.kind == Kind::bounced && r.stealth; })
            && std::none_of(rows.begin(), rows.end(), [](const auto& r) { return r.kind == Kind::bounced && !r.stealth; }),
            "a stealth fleet bounces with the stealth flag set");
    }
}
// WST-31 (#11378): the original's linker tells the story of every link to an orbit, not only of a jump's end: each planet a fleet
// passes on its path, an orbit recheck, the new fleet of a fleet order and the remnant of a departure (both link while they are
// still empty). A fleet that another one's battle pulls in is told only when it skips combat.
void orbit_link_story_notices() {
    using Kind = gc::GalacticSession::FleetStoryNotice::Kind;
    const auto links = [](const std::vector<StoryRow>& rows, const gc::FleetId fleet, const gc::PlanetId planet) {
        return std::count_if(rows.begin(), rows.end(), [&](const auto& row) { return row.kind == Kind::arrived && row.fleet == fleet && row.planet == planet; });
    };
    const auto one_row = [](const std::vector<StoryRow>& rows, const gc::FleetId fleet, const gc::PlanetId planet) {
        const auto at = std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.fleet == fleet && row.planet == planet; });
        return at == rows.end() ? StoryRow{} : *at;
    };
    using Types = std::vector<gc::TypeId>;
    const auto same_for_workers = [](const gc::GalacticSetup& s, const std::vector<gc::GameCommand>& commands, const char* what) {
        const auto reference = story_rows(s, commands, 1);
        for (const std::size_t workers : {2U, 4U, 8U}) expect(story_rows(s, commands, workers) == reference, what);
        return reference;
    };
    const gc::GameCommand far{{0, gc::SeatId{1}, 1}, gc::MoveFleet{10, {1, 2, 3}, {}}};
    auto rows = same_for_workers(setup(), {far}, "a path's links are equal on 1/2/4/8 workers");
    expect(rows.size() == 2 && rows[0].planet == 2 && rows[1].planet == 3 && rows[0].tick < rows[1].tick
        && rows[0].types == Types{1}, "a fleet links to each planet of its path with its members in it");
    // A path planet the fleet may not enter is skipped without a link.
    auto closed = setup(); closed.movement->access[1].accessible = false;
    rows = same_for_workers(closed, {far}, "the links of a path with a closed planet are equal on 1/2/4/8 workers");
    expect(links(rows, 10, 2) == 0 && links(rows, 10, 3) == 1, "a closed planet on the path is no link");

    const gc::GameCommand split{{0, gc::SeatId{1}, 1}, gc::TransferFleetMembers{{{10, 20}}, 0, 2}};
    auto pair = setup(); pair.fleets[0].members = {{20, 1}, {23, 1}};
    rows = same_for_workers(pair, {split}, "a fleet order's link is equal on 1/2/4/8 workers");
    expect(rows.size() == 1 && rows[0].kind == Kind::arrived && rows[0].planet == 1 && rows[0].owner == 1 && rows[0].types.empty()
        && !rows[0].stealth, "a fleet order's new fleet links before its unit joins it");
    const gc::GameCommand merge{{0, gc::SeatId{1}, 1}, gc::TransferFleetMembers{{{10, 20}}, 11, 0}};
    expect(story_rows(pair, {merge}, 1).empty(), "a unit that joins a standing fleet links nothing");

    auto left = setup(); left.movement->types[0].squadron_capacity = 1;
    left.fleets[0].members = {{20, 1}, {23, 2}, {24, 2}}; left.movement->contents = {{23, {{100, 3}}}, {24, {{101, 3}}}};
    rows = same_for_workers(left, {{{0, gc::SeatId{1}, 1}, gc::MoveFleet{10, {1, 2}, {}}}}, "a remnant's link is equal on 1/2/4/8 workers");
    const auto remnant = one_row(rows, 102, 1);
    expect(links(rows, 102, 1) == 1 && remnant.types.empty() && remnant.owner == 1 && links(rows, 10, 2) == 1,
        "the remnant a departure leaves behind links while it is still empty");

    // Fleet 10 starts a battle at planet 3. It does not pull in fleets 11 and 12: each arrives by itself and tells its own link (WGM-36).
    auto battle = setup(); battle.movement->access[2].potential_conflict = true;
    battle.fleets[0].orbit = 2; battle.fleets[1].motion.facing = {f(1), {}, {}};
    const std::vector<gc::GameCommand> orders{{{0, gc::SeatId{1}, 1}, gc::MoveFleet{10, {2, 3}, {}}},
        {{0, gc::SeatId{1}, 2}, gc::MoveFleet{11, {1, 2, 3}, {}}}, {{0, gc::SeatId{2}, 1}, gc::MoveFleet{12, {2, 3}, {}}}};
    rows = same_for_workers(battle, orders, "a battle's links are equal on 1/2/4/8 workers");
    expect(links(rows, 10, 3) == 1 && links(rows, 11, 3) == 1 && links(rows, 12, 3) == 1, "each fleet tells its own arrival at a battle");
    auto stealthy = battle;
    auto hidden = stealthy.movement->types[0]; hidden.type = 5; hidden.skips_combat = true; stealthy.movement->types.push_back(hidden);
    stealthy.fleet_control->types.push_back({5, false, true, false}); stealthy.fleets[1].members = {{21, 5}};
    rows = same_for_workers(stealthy, orders, "a stealthy fleet's links are equal on 1/2/4/8 workers");
    expect(links(rows, 11, 3) == 1 && one_row(rows, 11, 3).stealth, "a stealthy fleet that arrives after the battle started is told as stealthy");

    // An orbit recheck (a script's conflict test, the relink after a unit reward) unlinks the fleet and links it again.
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = gc::GalacticSession::create(setup()).value();
        std::vector<StoryRow> heard;
        game.set_fleet_story_handler([&](const gc::GalacticSession::FleetStoryNotice& n) {
            heard.push_back({0, n.kind, n.fleet, n.planet, n.owner, n.types, n.stealth});
            return eawr::core::Result<void>::success();
        });
        expect(bool(game.recheck_native_orbit(1, 10)) && bool(game.step(executor)), "the recheck and its step run");
        expect(heard == std::vector<StoryRow>{{0, Kind::arrived, 10, 1, 1, {1}, false}}, "an orbit recheck is one link");
    }
}
// WST-31: a battle's return links fleets and delivers the links in a step without a story service, so the reward of an event that
// hears one waits for the next step. A save in between keeps it: both continuations run the reward once and stay equal.
void waiting_link_reward_survives_a_save() {
    using Game = eawr::campaign::GameSession;
    namespace ck = eawr::checkpoint;
    const auto config = setup();
    const auto bind = [](Game& owner) {
        gc::story::EventDef stop;
        stop.name = "STOP"; stop.type = "STORY_ENTER"; stop.reward_type = "PAUSE_GALACTIC";
        stop.params[0] = {"HERE"}; stop.params[2] = {"SHIP"};
        gc::story::SubPlotDef plot; plot.name = "links.xml"; plot.owner = 1; plot.events = {stop};
        owner.set_story_identities({{1, "HERE"}}, {}, {{1, "SHIP"}});
        return owner.install_story({}, {{1, plot.name}}, {plot});
    };
    std::string reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto live = take(Game::create(config));
        take(bind(live));
        const auto ids = ck::game_identities(config);
        const auto quiet = take(live.step(executor));
        expect(quiet.story_triggers.empty() && !live.story_engine()->triggered("links.xml", "STOP"), "the start's empty link names no ship");
        // The world calls of a returning battle's step: a link, then finish_step's delivery without a story service.
        take(live.configure_native_replay_owners([](gc::GalacticSession& world) {
            if (auto link = world.recheck_native_orbit(1, 10); !link) return link;
            return world.deliver_orbit_links();
        }));
        expect(live.story_engine()->triggered("links.xml", "STOP") && live.story_engine()->waiting().rewards.size() == 1,
            "the link fires the event and its reward waits");
        const auto bytes = take(ck::save_game_checkpoint(live, ids));
        ck::GameLoadOptions options;
        options.script_requirement = eawr::campaign::ScriptRequirement::none;
        options.configure_session = bind;
        auto restored = take(ck::load_game_checkpoint(bytes, ids, options, executor));
        expect(restored.session.story_engine()->waiting() == live.story_engine()->waiting(), "the save keeps the waiting reward");
        const auto on = take(live.step(executor)), back = take(restored.session.step(executor));
        expect(on.story_triggers.size() == 1 && back.story_triggers == on.story_triggers, "both continuations run the waiting reward once");
        expect(live.galaxy().clock().pause_depth != 0 && restored.session.galaxy().clock().pause_depth == live.galaxy().clock().pause_depth, "and both galaxies pause");
        expect(live.story_engine()->waiting().empty() && live.state_sha256() == restored.session.state_sha256(), "the continuations are equal");
        if (workers == 1U) reference = live.state_sha256();
        expect(live.state_sha256() == reference, "the waiting reward is equal on 1/2/4/8 workers");
    }
}
// WST-34: objects lost in a battle result reach the story after the commit, in ascending object id, with the owner,
// the planet they stood at and their type.
void battle_loss_story_notices() {
    auto game = gc::GalacticSession::create(setup()).value();
    std::vector<gc::GalacticSession::LossStoryNotice> rows;
    game.set_loss_story_handler([&](const gc::GalacticSession::LossStoryNotice& n) {
        rows.push_back(n); return eawr::core::Result<void>::success();
    });
    const std::array<eawr::sim::EntityId, 2> lost{20, 22};
    expect(bool(game.apply_battle_losses(lost)), "the losses commit");
    expect(rows.size() == 2 && rows[0].actor == 20 && rows[0].owner == 1 && rows[0].planet == 1 && rows[0].type == 1 && rows[0].original_type == 1
        && rows[1].actor == 22 && rows[1].owner == 2 && rows[1].planet == 2,
        "each loss is announced once, in ascending object id, with its owner, planet and type");
    auto quiet = gc::GalacticSession::create(setup()).value();
    expect(bool(quiet.apply_battle_losses(lost)), "a session without a story hook commits the same losses");
}
void arrival() {
    const gc::GameCommand invalid_slot{{0, gc::SeatId{1}, 1}, gc::MoveFleet{10, {1, 2}, std::uint8_t{3}}};
    auto refused_slot = eawr::campaign::GameSession::create(setup()).value();
    expect(!refused_slot.submit(invalid_slot), "in-process invalid destination slot refuses at input validation");
    const eawr::sim::InlineExecutor executor;
    expect(bool(refused_slot.step(executor)), "invalid input leaves session healthy");
    const auto ids = eawr::checkpoint::game_identities(setup());
    const auto saved_slot = eawr::checkpoint::save_game_checkpoint(refused_slot, ids).value();
    expect(bool(eawr::checkpoint::load_game_checkpoint(saved_slot, ids, {}, executor)),
        "refused destination slot never enters checkpoint history");
    const gc::GameCommand retreat{{0, gc::SeatId{1}, 1}, gc::MoveFleet{10, {1, 1}, {}}};
    expect(gc::decode_payload(gc::CommandLayer::galactic, gc::galactic_opcodes::move_fleet, gc::encode_payload(retreat.payload)).has_value(), "WGM-99 source/source fallback survives command decoding");
    const auto canceled = run(setup(), {retreat}, 1);
    expect(fleet(canceled).orbit == 1 && !fleet(canceled).motion.transit && event(canceled, gc::GalacticEventKind::movement_canceled), "source/source fallback cancels departure without unlinking");
    const gc::GameCommand move{{0, gc::SeatId{1}, 1}, gc::MoveFleet{10, {1, 2, 3}, {}}};
    auto s = setup(); s.movement->access[2].accessible = false;
    auto snap = run(s, {move}, 6);
    expect(event(snap, gc::GalacticEventKind::movement_bounced) && fleet(snap).orbit == 0 && fleet(snap).motion.transit->path == std::vector<gc::PlanetId>{3, 2}, "inaccessible final bounces to prior planet, without linking");
    snap = run(s, {move}, 13); expect(fleet(snap).orbit == 2 && !fleet(snap).motion.transit, "bounced travel arrives at previous planet");
    s = setup(); s.movement->access[1].accessible = false;
    snap = run(s, {move}, 3); expect(fleet(snap).orbit == 0 && fleet(snap).motion.transit->hop == 1, "inaccessible intermediate skipped without orbit linkage");
    s = setup(); s.movement->access[1].potential_conflict = true;
    snap = run(s, {move}, 2); expect(fleet(snap).orbit == 2 && !fleet(snap).motion.transit && event(snap, gc::GalacticEventKind::movement_conflict), "intermediate conflict stops and publishes admission seam");
    {
        // GST-U01 / WGM-32/104/163: a stealth-only fleet (every member skips combat) neither stops at nor fights in a
        // hostile intermediate hop, and still arrives at its endpoint.
        auto stealth = s; stealth.movement->types[0].skips_combat = true;
        const auto passing = run(stealth, {move}, 3);
        expect(fleet(passing).orbit == 0 && fleet(passing).motion.transit->hop == 1
            && !event(passing, gc::GalacticEventKind::movement_conflict), "stealth-only fleet passes a hostile intermediate hop without a conflict");
        const auto arrived = run(stealth, {move}, 30);
        expect(fleet(arrived).orbit == 3 && !fleet(arrived).motion.transit, "stealth-only fleet reaches its endpoint through the hostile hop");
    }
    s.movement->players[0].benefits_from_corruption = true;
    snap = run(s, {move}, 3); expect(fleet(snap).orbit == 0 && fleet(snap).motion.transit->hop == 1, "corruption faction suppresses intermediate conflict without testing endpoint corruption");
    s.movement->access[2].potential_conflict = true;
    snap = run(s, {move}, 6); expect(fleet(snap).orbit == 3 && event(snap, gc::GalacticEventKind::movement_conflict), "final conflict never uses intermediate corruption suppression");
    s = setup(); s.movement->planets[0].corrupted = true; s.movement->planets[1].corrupted = true;
    s.movement->players[0].benefits_from_corruption = true;
    snap = run(s, {move}, 1); expect(fleet(snap).motion.transit->speed == f(6), "corruption/route speed bonuses use maximum, never product");
    s = setup(); s.movement->access[2].potential_conflict = true;
    s.fleets[0].orbit = 2;
    const gc::GameCommand first{{0, gc::SeatId{1}, 1}, gc::MoveFleet{10, {2, 3}, {}}};
    const gc::GameCommand far{{0, gc::SeatId{1}, 2}, gc::MoveFleet{11, {1, 2, 3}, {}}};
    s.fleets[2].orbit = 1;
    const gc::GameCommand defender{{0, gc::SeatId{2}, 1}, gc::MoveFleet{12, {1, 2, 3}, {}}};
    snap = run(s, {first, far, defender}, 5);
    expect(fleet(snap).orbit == 3 && event(snap, gc::GalacticEventKind::movement_conflict),
        "first arrival starts the conflict");
    for (const auto id : {11U, 12U}) {
        const auto& inbound = fleet(snap, id);
        expect(!inbound.orbit && inbound.motion.transit && inbound.motion.transit->hop == 1
            && !event(snap, gc::GalacticEventKind::movement_finished, id),
            "WGM-36 attacker and planet owner still on the last leg stay in transit");
    }
    s = setup(); s.planets[1].owner = 2; s.movement->access[1].potential_conflict = true;
    s.fleets[0].motion.facing = {f(1), {}, {}};
    snap = run(s, {{{0, gc::SeatId{1}, 1}, gc::MoveFleet{10, {1, 2}, {}}},
        {{0, gc::SeatId{1}, 2}, gc::MoveFleet{11, {1, 2}, {}}}}, 1);
    expect(fleet(snap).orbit == 2 && !fleet(snap, 11).orbit && fleet(snap, 11).motion.transit
        && fleet(snap, 11).motion.transit->hop == 0, "direct route still turning at departure cannot join");
    s = setup(); s.fleets[1].orbit = 2; s.fleets[1].orbit_slot = 2;
    const gc::GameCommand slot{{0, gc::SeatId{1}, 1}, gc::MoveFleet{10, {1, 2}, std::uint8_t{2}}};
    snap = run(s, {slot}, 3); expect(snap.fleets().size() == 2 && fleet(snap, 11).members.size() == 2, "explicit nonzero slot merges into first equal owner fleet");
    s.fleets[1].owner = 2;
    snap = run(s, {slot}, 3); expect(snap.fleets().size() == 3 && fleet(snap).orbit == 2, "slot merge refuses different owner identity");
    s = setup(); s.fleets[1].orbit = 2;
    snap = run(s, {{{0, gc::SeatId{1}, 1}, gc::MoveFleet{10, {1, 2}, std::uint8_t{0}}}}, 3);
    expect(snap.fleets().size() == 3, "explicit slot zero never selects automatic merge target");
    s = setup(); s.fleets[1].orbit = 2;
    snap = run(s, {{{0, gc::SeatId{1}, 1}, gc::MoveFleet{10, {1, 2}, {}}}}, 2);
    expect(fleet(snap).orbit_slot == 1, "default chooser avoids equal-owner occupant in previous slot");
    s.fleets[1].owner = 2;
    snap = run(s, {{{0, gc::SeatId{1}, 1}, gc::MoveFleet{10, {1, 2}, {}}}}, 2);
    expect(fleet(snap).orbit_slot == 0, "different owner does not block default slot preference");
    s = setup(); s.movement->types[0].squadron_capacity = 1;
    s.movement->types.push_back({4, {}, f(60), 0, false, true, false, false});
    s.fleet_control->types.push_back({4, false, true, true});
    s.fleets[0].members = {{20, 1}, {23, 2}, {24, 4}};
    s.movement->contents = {{23, {{100, 3}}}, {24, {{101, 3}}}};
    snap = run(s, {{{0, gc::SeatId{1}, 1}, gc::MoveFleet{10, {1, 2}, {}}}}, 1);
    expect(fleet(snap).members == std::vector<gc::FleetMember>{{20, 1}, {24, 4}}
        && fleet(snap, 102).members == std::vector<gc::FleetMember>{{23, 2}}
        && fleet(snap, 102).orbit == 1 && fleet(snap).motion.transit->packed == std::vector<eawr::sim::EntityId>{24},
        "departure commits packed and left-behind existing identities; allocator covers live children");
    // Strict threshold: after first displacement remainder equals 2*speed, so no snap.
    s = setup(); s.routes.clear(); s.planets[1].position.x = f(8);
    snap = run(s, {{{0, gc::SeatId{1}, 1}, gc::MoveFleet{10, {1, 2}, {}}}}, 2);
    expect(fleet(snap).orbit == 0 && fleet(snap).motion.position.x == f(3), "arrival comparison is strict less-than, not less-or-equal");
    snap = run(s, {{{0, gc::SeatId{1}, 1}, gc::MoveFleet{10, {1, 2}, {}}}}, 3);
    expect(fleet(snap).orbit == 2, "strict threshold arrives on next displacement");
}
// WGM-218: a movement block's one-hop order flies planet position to planet position; a route keeps the WGM-28 trim.
void straight_hops() {
    auto s = setup(); s.routes.clear(); s.planets[1].position.x = f(8);
    auto snap = run(s, {{{0, gc::SeatId{1}, 1}, gc::MoveFleet{10, {1, 2}, {}, false, {}, true}}}, 1);
    expect(fleet(snap).orbit == 0 && fleet(snap).motion.position.x == f(0) && fleet(snap).motion.transit
        && fleet(snap).motion.transit->desired.x == f(8), "WGM-218 a straight hop starts at the source planet and aims at the target planet");
    snap = run(s, {{{0, gc::SeatId{1}, 1}, gc::MoveFleet{10, {1, 2}, {}}}}, 1);
    expect(fleet(snap).motion.position.x == f(1) && fleet(snap).motion.transit && fleet(snap).motion.transit->desired.x == f(7),
        "WGM-28 a route hop keeps the bounds trim at both ends");
    snap = run(s, {{{0, gc::SeatId{1}, 1}, gc::MoveFleet{10, {1, 2}, {}, false, {}, true}}}, 3);
    expect(fleet(snap).orbit == 0 && fleet(snap).motion.position.x == f(4), "WGM-218 the straight hop is still in flight where a route hop has arrived");
    snap = run(s, {{{0, gc::SeatId{1}, 1}, gc::MoveFleet{10, {1, 2}, {}, false, {}, true}}}, 4);
    expect(fleet(snap).orbit == 2, "WGM-218 the straight hop arrives one displacement later");
    const gc::MoveFleet straight{10, {1, 2}, {}, false, {}, true};
    const auto decoded = gc::decode_payload(gc::CommandLayer::galactic, gc::galactic_opcodes::move_fleet, gc::encode_payload(straight));
    expect(decoded && std::get<gc::MoveFleet>(*decoded) == straight, "WGM-218 the straight flag survives command coding");
    const auto longer = gc::encode_payload(gc::MoveFleet{10, {1, 2, 3}, {}, false, {}, true});
    expect(!gc::decode_payload(gc::CommandLayer::galactic, gc::galactic_opcodes::move_fleet, longer).has_value(),
        "WGM-218 a straight order names exactly one hop");
    const gc::MoveFleet route{10, {1, 2}, {}};
    auto plain = gc::encode_payload(route);
    expect(plain.size() + 1 == gc::encode_payload(straight).size(), "WGM-218 only a straight order carries the flag byte");
    plain.push_back(0);
    expect(!gc::decode_payload(gc::CommandLayer::galactic, gc::galactic_opcodes::move_fleet, plain).has_value(),
        "WGM-218 a flag byte other than 1 is refused");
}
void orbit_placement_and_recheck() {
    std::vector<std::string> reference; std::optional<std::string> native_reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto s = setup();
        for (auto& planet : s.planets) { planet.position.y = f(7); planet.position.z = f(9); }
        s.movement->planets[1].bounds_half_z = f(3); s.movement->planets[2].bounds_half_z = f(4);
        s.movement->access[2].potential_conflict = true;
        s.fleets[0].orbit = 2;
        s.fleets[1].motion.facing = {f(1), {}, {}};
        auto game = take(eawr::campaign::GameSession::create(s));
        expect(bool(game.submit({{0, {1}, 1}, gc::MoveFleet{10, {2, 3}, {}}})), "distinct-endpoint arrival submits");
        expect(bool(game.submit({{0, {1}, 2}, gc::MoveFleet{11, {1, 2, 3}, {}}})), "second fleet earlier hop submits");
        std::vector<std::string> hashes;
        auto tick = take(game.step(executor)); hashes.push_back(tick.state_sha256);
        expect(fleet(*tick.galaxy, 11).motion.transit && fleet(*tick.galaxy, 11).motion.transit->desired.x == f(20),
            "second fleet installs its final leg");
        tick = take(game.step(executor)); hashes.push_back(tick.state_sha256);
        const eawr::sim::math::Vec3 position{f(42), f(17), f(9)}, facing{{}, f(1), {}};
        for (const auto id : {10U, 11U}) {
            const auto& actor = fleet(*tick.galaxy, id);
            expect(actor.orbit == 3 && actor.motion.position == position && actor.motion.facing == facing
                && !actor.motion.transit, "WGM-153 orbit position, facing and cleared velocity/path differ from planet and hop endpoints");
            expect(event(*tick.galaxy, gc::GalacticEventKind::movement_finished, id)
                && event(*tick.galaxy, gc::GalacticEventKind::movement_conflict, id),
                "each same-tick arrival finishes independently");
        }
        const auto ids = eawr::checkpoint::game_identities(s);
        const auto saved = take(eawr::checkpoint::save_game_checkpoint(game, ids));
        auto restored = take(eawr::checkpoint::load_game_checkpoint(saved, ids, {}, executor)).session;
        expect(restored.state_sha256() == game.state_sha256()
            && fleet(*restored.galaxy().snapshot(), 11).motion == fleet(*game.galaxy().snapshot(), 11).motion,
            "checkpoint retains arrived fleet position/facing and absent transit");
        game = std::move(restored);
        tick = take(game.step(executor)); hashes.push_back(tick.state_sha256);
        expect(fleet(*tick.galaxy, 11).motion.position == position, "arrived fleet stays in orbit after restore");
        if (reference.empty()) reference = hashes; else expect(reference == hashes, "same-tick arrival and restore equal on 1/2/4/8 workers");

        s = setup(); s.seats.push_back({{99}, 1, gc::SeatKind::script, 0, true, 0});
        s.fleets[0].orbit = 3; s.fleets[0].motion.position = {f(100), {}, {}};
        s.fleets[1].orbit = 2;
        s.players.push_back({3, 3, 0}); s.seats.push_back({{3}, 3, gc::SeatKind::ai, 2, true, 0});
        s.planets.push_back({4, {f(36), {}, {}}, 3}); s.routes.clear();
        std::sort(s.seats.begin(), s.seats.end(), [](const auto& a, const auto& b) { return a.seat_id < b.seat_id; });
        s.movement->players.push_back({3, f(1), f(1), false}); s.movement->planets.push_back({4, f(1), false});
        s.movement->access.clear();
        for (const auto& player : s.players) for (const auto& planet : s.planets)
            s.movement->access.push_back({player.player_id, planet.id, true, planet.id == 3});
        s.fleets.push_back({13, 3, 2, {{23, 1}}});
        s.fleets.push_back({14, 1, 2, {{24, 1}}});
        s.fleets.push_back({15, 1, 1, {{25, 1}}});
        auto world = take(gc::GalacticSession::create(s));
        expect(bool(world.submit({{0, {1}, 1}, gc::MoveFleet{11, {2, 3}, {}}})), "recheck inbound fleet submits");
        expect(bool(world.submit({{0, {2}, 1}, gc::MoveFleet{12, {2, 3}, {}}})), "defender gather candidate submits");
        expect(bool(world.submit({{0, {3}, 1}, gc::MoveFleet{13, {2, 3}, {}}})), "third-owner gather control submits");
        expect(bool(world.submit({{0, {1}, 2}, gc::MoveFleet{14, {2, 3, 4}, {}}})), "different-final gather control submits");
        expect(bool(world.submit({{0, {1}, 3}, gc::MoveFleet{15, {1, 2, 3}, {}}})), "different-current-hop gather control submits");
        expect(bool(world.step(executor)), "recheck candidate stays enroute before the forced test");
        expect(!world.recheck_native_orbit(2, 10) && !world.recheck_native_orbit(1, 11),
            "native recheck refuses wrong owner and a lane actor without planet parent");
        auto staged = take(gc::GalacticSession::from_replay(world.record()));
        (void)take(staged.step(executor));
        const auto initial = staged.snapshot(); const auto owner_bytes = staged.canonical_state_bytes();
        auto stale = take(world.begin_native_actions(1, 16));
        std::vector<gc::GalacticEvent> direct_notices, staged_notices;
        world.set_native_movement_listener([&](const auto& notice) { direct_notices.push_back(notice); });
        staged.set_native_movement_listener([&](const auto& notice) {
            staged_notices.push_back(notice);
            expect(staged.snapshot()->canonical_bytes() == initial->canonical_bytes(), "recheck listeners observe the preceding publication until relink and gather finish");
        });
        expect(bool(world.recheck_native_orbit(1, 10)), "native AI no-hop provider relinks at an existing planet");
        const auto stale_commit = world.commit_native_actions(stale);
        expect(!stale_commit && stale_commit.error().message.find("stale, unordered") != std::string::npos,
            "a genuinely replaced base snapshot is still rejected before replay");
        const auto profiling = eawr::gc_profile::enabled.exchange(true);
        const auto index = static_cast<std::size_t>(eawr::gc_profile::Phase::make_snapshot);
        const auto before_calls = eawr::gc_profile::snapshot()[index].calls;
        const std::array<gc::PlayerId, 2> players{1, 2};
        auto barrier = take(staged.begin_native_barrier(players, 16));
        expect(bool(barrier->select_player(1)), "select orbit-recheck player");
        expect(!staged.recheck_native_orbit(2, 10) && !staged.recheck_native_orbit(1, 11),
            "staged recheck preserves owner and planet-parent admission");
        expect(bool(staged.recheck_native_orbit(1, 10)), "staged orbit recheck starts the conflict");
        expect(staged.snapshot()->canonical_bytes() == world.snapshot()->canonical_bytes()
            && staged.canonical_state_bytes() == owner_bytes && staged_notices == direct_notices,
            "same-chain recheck reads and listener order match the oracle while the live owner stays unchanged");
        const auto lower = staged.snapshot();
        expect(bool(barrier->select_player(2)) && staged.snapshot()->canonical_bytes() == lower->canonical_bytes(),
            "later player inherits the staged recheck");
        expect(bool(barrier->commit()), "orbit recheck cannot replace a live barrier base or cause stale-base refusal");
        const auto calls = eawr::gc_profile::snapshot()[index].calls - before_calls;
        eawr::gc_profile::enabled.store(profiling);
        expect(calls == 1 && staged_notices == direct_notices,
            "orbit rechecks build one full snapshot per barrier and never redeliver movement listeners at commit");
        expect(staged.canonical_state_bytes() == world.canonical_state_bytes() && staged.record() == world.record(),
            "staged recheck committed state and record bytes equal the unbatched oracle");
        barrier.reset();
        expect(!fleet(*world.snapshot(), 11).orbit && fleet(*world.snapshot(), 11).motion.transit && event(*world.snapshot(), gc::GalacticEventKind::movement_conflict)
            && fleet(*world.snapshot()).motion.position.x == f(42), "only the relinked actor moves to orbit");
        expect(!fleet(*world.snapshot(), 12).orbit && fleet(*world.snapshot(), 12).motion.transit
            && fleet(*world.snapshot(), 13).motion.transit && fleet(*world.snapshot(), 14).motion.transit
            && fleet(*world.snapshot(), 15).motion.transit, "planet owner and controls remain enroute after recheck");
        if (!native_reference) native_reference = world.state_sha256();
        else expect(*native_reference == world.state_sha256(), "native recheck/filter state equal on 1/2/4/8 workers");
        auto replayed = take(gc::GalacticSession::from_replay(world.record()));
        expect(bool(replayed.step(executor)) && bool(replayed.replay_native_barrier(executor)), "native orbit journal reconstructs its barrier");
        expect(replayed.state_sha256() == world.state_sha256(), "native gather journal replay matches the world");

        // Planet dispatch selects orbit-list order, not fleet identity. A negative
        // predicate still relinks but does not finish a matching inbound candidate.
        s = setup(); s.seats.push_back({{99}, 1, gc::SeatKind::script, 0, true, 0});
        s.fleets[0].orbit = 3; s.fleets[1].orbit = 2;
        s.fleets[2].orbit = 3;
        s.movement->access[5].potential_conflict = false;
        world = take(gc::GalacticSession::create(s));
        expect(bool(world.recheck_native_orbit(1, 10)), "relink first fleet behind later orbit entry without injecting runtime order into setup");
        expect(bool(world.submit({{0, {1}, 1}, gc::MoveFleet{11, {2, 3}, {}}})), "negative recheck candidate submits");
        expect(bool(world.submit({{0, {99}, 1}, gc::RecheckOrbit{3}})), "planet recheck submits through script seat");
        expect(bool(world.step(executor)), "planet recheck executes in the command phase");
        expect(fleet(*world.snapshot(), 12).motion.position.x == f(42) && fleet(*world.snapshot(), 11).motion.transit
            && !event(*world.snapshot(), gc::GalacticEventKind::movement_conflict, 12),
            "first orbit entry rechecks and negative result does not gather inbound fleets");
        expect(bool(world.submit({{1, {1}, 2}, gc::RecheckOrbit{10}})), "human recheck structurally submits");
        expect(bool(world.step(executor)) && event(*world.snapshot(), gc::GalacticEventKind::command_rejected), "orbit recheck command is script-seat only");
        expect(bool(world.submit({{2, {99}, 2}, gc::RecheckOrbit{11}})), "lane recheck submits");
        expect(bool(world.step(executor)) && fleet(*world.snapshot(), 11).motion.transit
            && !event(*world.snapshot(), gc::GalacticEventKind::movement_conflict, 11), "lane recheck cannot invent an encounter point");
        expect(bool(world.submit({{3, {99}, 3}, gc::RecheckOrbit{1}}))
            && bool(world.submit({{3, {99}, 4}, gc::RecheckOrbit{20}})), "empty orbit and fleetless member controls submit");
        expect(bool(world.step(executor)) && !event(*world.snapshot(), gc::GalacticEventKind::movement_conflict)
            && event(*world.snapshot(), gc::GalacticEventKind::command_rejected, 20), "empty orbit has no encounter and an ordinary member is not a fleet receiver");
    }
    const gc::CommandPayload command = gc::RecheckOrbit{777};
    const auto bytes = gc::encode_payload(command);
    expect(gc::layer_of(command) == gc::CommandLayer::galactic && gc::opcode_of(command) == gc::galactic_opcodes::recheck_orbit
        && gc::decode_payload(gc::CommandLayer::galactic, gc::galactic_opcodes::recheck_orbit, bytes) == command, "orbit recheck opcode roundtrips");
    expect(!gc::decode_payload(gc::CommandLayer::galactic, gc::galactic_opcodes::recheck_orbit, std::vector<std::uint8_t>(bytes.begin(), bytes.end() - 1)), "truncated orbit request refuses");
    expect(!gc::decode_payload(gc::CommandLayer::galactic, gc::galactic_opcodes::recheck_orbit, gc::encode_payload(gc::RecheckOrbit{})), "zero orbit target refuses");
}

// #9970: a console move of a fleet into an orbit, and a console change of a planet's owner, run the same orbit test as an
// arrival, so the battle prompt is queued (a movement_conflict event). The control is the owner's workaround: a fleet that
// arrives by an ordinary move at the same planet. Without a potential conflict nothing is raised. Equal on 1/2/4/8 workers.
void console_orbit_recheck() {
    std::optional<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto conflicts = [](const gc::GalacticSnapshot& snapshot) {
            return std::count_if(snapshot.events().begin(), snapshot.events().end(),
                [](const auto& e) { return e.kind == gc::GalacticEventKind::movement_conflict; });
        };
        const auto base = [&](const bool hostile) {
            auto s = setup(); s.debug_commands = true;
            s.fleets = {{10, 1, 1, {{20, 1}}}, {12, 2, 2, {{22, 1}}}};
            s.movement->access[1].potential_conflict = hostile; // player 1 at planet 2: the enemy fleet is there
            s.movement->access[4].potential_conflict = hostile; // player 2 at planet 2
            return s;
        };
        // Console fleet move onto the enemy fleet.
        auto s = base(true);
        auto game = take(gc::GalacticSession::create(s));
        expect(bool(game.submit({{0, {1}, 1}, gc::DebugSetFleetOrbit{10, 2}})), "console fleet move submits");
        auto tick = take(game.step(executor));
        expect(fleet(*tick.snapshot, 10).orbit == 2 && event(*tick.snapshot, gc::GalacticEventKind::movement_conflict, 10),
            "#9970: a console move onto an enemy fleet queues the battle like an arrival");
        const auto hash = game.state_sha256();
        if (!reference) reference = hash; else expect(*reference == hash, "console move conflict is equal on 1/2/4/8 workers");
        auto replayed = take(gc::GalacticSession::from_replay(game.record()));
        (void)take(replayed.step(executor));
        expect(replayed.state_sha256() == game.state_sha256(), "console move conflict replays to the same state");
        // No potential conflict at the planet: nothing is raised.
        auto quiet = take(gc::GalacticSession::create(base(false)));
        expect(bool(quiet.submit({{0, {1}, 1}, gc::DebugSetFleetOrbit{10, 2}})), "quiet console move submits");
        tick = take(quiet.step(executor));
        expect(fleet(*tick.snapshot, 10).orbit == 2 && conflicts(*tick.snapshot) == 0, "a console move without a hostile presence raises no battle");
        // Control: an ordinary fleet arrival at the same planet starts the battle (the owner's workaround).
        auto arrival = take(gc::GalacticSession::create(base(true)));
        expect(bool(arrival.submit({{0, {1}, 1}, gc::MoveFleet{10, {1, 2}, {}}})), "control move submits");
        bool arrived = false;
        for (int i = 0; i < 40 && !arrived; ++i) {
            tick = take(arrival.step(executor));
            arrived = event(*tick.snapshot, gc::GalacticEventKind::movement_conflict, 10);
        }
        expect(arrived, "control: an arriving fleet queues the battle");
        // Console owner change: the first fleet in the planet's orbit is tested, like a planet-form recheck.
        auto owner = take(gc::GalacticSession::create(base(true)));
        expect(bool(owner.submit({{0, {1}, 1}, gc::DebugSetPlanetOwner{2, 2}})), "console owner change submits");
        tick = take(owner.step(executor));
        expect(conflicts(*tick.snapshot) == 1, "#9970: a console owner change that leaves opposing forces queues the battle");
        auto owner_quiet = take(gc::GalacticSession::create(base(false)));
        expect(bool(owner_quiet.submit({{0, {1}, 1}, gc::DebugSetPlanetOwner{2, 2}})), "quiet console owner change submits");
        tick = take(owner_quiet.step(executor));
        expect(conflicts(*tick.snapshot) == 0, "a console owner change without a hostile presence raises no battle");
    }
}

// The subjects of the conflicts at planet 2 that the conflict tail of one step sees.
std::vector<gc::FleetId> tail_conflicts(gc::GalacticSession& world, const eawr::sim::PartitionExecutor& executor, const bool pending = false) {
    std::vector<gc::FleetId> subjects;
    world.set_conflict_tail_handler([&](gc::GalacticSession& owner) {
        for (const auto& row : owner.snapshot()->events())
            if (row.kind == gc::GalacticEventKind::movement_conflict) {
                expect(row.value == 2 && row.tick == owner.completed_tick(), "a carried conflict names its planet and the step that reads it");
                subjects.push_back(row.subject);
            }
        return eawr::core::Result<void>::success();
    });
    (void)take(world.step(executor, pending));
    world.set_conflict_tail_handler({});
    return subjects;
}

// #11377: an orbit recheck outside the step leaves its conflict to the next step's conflict tail. The conflict waits while another
// battle is pending, survives a save and a replay, is one per planet, and names a fleet of its invader that stands at the planet.
void carried_orbit_recheck() {
    const eawr::platform::ThreadWorkerAdapter executor(2);
    const auto base = [](const bool enemy_conflict) {
        auto s = setup();
        s.fleets = {{10, 1, 2, {{20, 1}}}, {11, 1, 2, {{21, 1}}}, {12, 2, 2, {{22, 1}}}};
        s.movement->access[1].potential_conflict = true;           // player 1 at planet 2
        s.movement->access[4].potential_conflict = enemy_conflict; // player 2 at planet 2
        return s;
    };
    const auto tail = [&](gc::GalacticSession& world, const bool pending = false) { return tail_conflicts(world, executor, pending); };
    using Subjects = std::vector<gc::FleetId>;
    auto world = take(gc::GalacticSession::create(base(false)));
    expect(tail(world).empty(), "no conflict before the recheck");
    expect(bool(world.recheck_native_orbit_for_next_step(1, 10, executor)) && bool(world.recheck_native_orbit_for_next_step(1, 11, executor)),
        "two rechecks at one planet between two steps");
    const auto recorded = world.record();
    const auto saved = take(world.save_checkpoint_state());
    auto restored = take(gc::GalacticSession::from_replay(recorded));
    expect(bool(restored.load_checkpoint_state(saved)), "a save between the recheck and the next step loads");
    auto replayed = take(gc::GalacticSession::from_replay(recorded));
    expect(tail(replayed).empty() && bool(replayed.replay_native_barrier(executor)), "the replay repeats the rechecks at their barrier");
    expect(tail(world) == Subjects{10} && tail(world).empty(), "the next step starts one battle at the planet, once");
    expect(tail(restored) == Subjects{10} && tail(restored).empty(), "the loaded game starts the same battle");
    expect(tail(replayed) == Subjects{10} && tail(replayed).empty(), "the replayed game starts the same battle");
    expect(restored.canonical_state_bytes() == world.canonical_state_bytes() && replayed.canonical_state_bytes() == world.canonical_state_bytes(),
        "live, loaded and replayed games agree");

    world = take(gc::GalacticSession::create(base(false)));
    expect(bool(world.recheck_native_orbit_for_next_step(1, 10, executor)), "recheck under a pending battle");
    expect(tail(world, true).empty() && tail(world, true).empty() && tail(world) == Subjects{11},
        "the conflict waits for the pending battle to end and names the first fleet of the orbit list");

    // WST-40: the reward's owner starts the battle, also when the rechecked fleet is the enemy's.
    world = take(gc::GalacticSession::create(base(true)));
    expect(tail(world).empty() && bool(world.recheck_native_orbit_for_next_step(1, 12, executor)), "a recheck of the enemy's fleet for player 1");
    const auto other = world.record();
    expect(tail(world) == Subjects{10}, "the event names the invader's fleet, not the rechecked one");
    replayed = take(gc::GalacticSession::from_replay(other));
    expect(tail(replayed).empty() && bool(replayed.replay_native_barrier(executor)) && tail(replayed) == Subjects{10}, "the replay keeps the invader");
    world = take(gc::GalacticSession::create(base(false)));
    expect(bool(world.recheck_native_orbit_for_next_step(1, 12, executor)) && tail(world).empty(), "the rechecked fleet's own row decides the conflict");
    expect(!world.recheck_native_orbit_for_next_step(99, 12, executor), "an unknown invader refuses");
    expect(!world.recheck_native_orbit(1, 12), "an ordinary recheck still needs the fleet's owner");

    // WGM-32: the access rows are brought up to date before the recheck, not left at their last refresh.
    world = take(gc::GalacticSession::create(base(false)));
    world.set_movement_access_provider([](const gc::GalacticSnapshot& snapshot, const auto&) {
        auto rows = snapshot.movement()->access;
        for (auto& row : rows) row.potential_conflict = std::any_of(snapshot.fleets().begin(), snapshot.fleets().end(),
            [&](const auto& present) { return present.orbit == row.planet && present.owner != row.player; });
        return eawr::core::Result<std::vector<gc::MovementAccess>>::success(std::move(rows));
    });
    expect(bool(world.recheck_native_orbit_for_next_step(1, 12, executor)) && tail(world) == Subjects{10}, "the recheck reads fresh access rows");

    // A fleet leaves in the step that reads the conflict: another fleet of the invader stands in, else nothing starts.
    const auto leaves = [&](gc::GalacticSetup s, const gc::FleetId leaving) {
        auto owner = take(gc::GalacticSession::create(s));
        expect(bool(owner.recheck_native_orbit_for_next_step(1, 10, executor)), "recheck before the fleet leaves");
        expect(bool(owner.submit({{0, {1}, 1}, gc::MoveFleet{leaving, {2, 1}, {}}})), "a fleet of the invader is ordered away");
        const auto subjects = tail(owner);
        expect(fleet(*owner.snapshot(), leaving).motion.transit.has_value(), "the fleet left the planet");
        return subjects;
    };
    expect(leaves(base(false), 11) == Subjects{10}, "the invader's other fleet carries the conflict");
    auto alone = base(true); alone.fleets.erase(alone.fleets.begin() + 1);
    expect(leaves(alone, 10).empty(), "without a fleet of the invader there no battle starts");
}

// A waiting battle keeps the invader, but needs a current enemy when released.
void release_waiting_conflict() {
    using Subjects = std::vector<gc::FleetId>;
    auto s = setup();
    s.debug_commands = true;
    s.seats.push_back({{99}, 1, gc::SeatKind::script, 0, true, 0});
    s.fleets[0].orbit = 2;
    s.fleets[1].orbit = 2;
    s.players.push_back({3, 3, 0});
    s.movement->players.push_back({3, f(1), f(3), false});
    for (const auto& planet : s.planets) s.movement->access.push_back({3, planet.id, true, false});
    s.fleets[1].owner = 3;
    // Fleet 11 remains in orbit when 10 goes. Only the replacement case makes its owner an enemy too.
    const auto provide = [](gc::GalacticSession& world, bool third_enemy = false) {
        world.set_movement_access_provider([third_enemy](const gc::GalacticSnapshot& snapshot, const auto&) {
            auto rows = snapshot.movement()->access;
            for (auto& row : rows) row.potential_conflict = std::ranges::any_of(snapshot.fleets(), [&](const auto& present) {
                return present.orbit == row.planet && ((row.player == 2 && (present.owner == 1 || (third_enemy && present.owner == 3)))
                    || (row.player == 1 && present.owner == 2));
            });
            return eawr::core::Result<std::vector<gc::MovementAccess>>::success(std::move(rows));
        });
    };
    namespace campaign = eawr::campaign;
    gc::ProductionSetup production;
    production.nested_creation.emplace().relations = {{2, 1, true}, {2, 3, false}};
    gc::GalacticSnapshot snapshot(0, {}, s.players, s.planets, {}, s.fleets, {}, {}, {}, {}, {}, {}, {}, production);
    gc::GalacticEvent arrival{0, gc::GalacticEventKind::movement_conflict, {}, 12, 0, 2};
    campaign::LayerPresence presence;
    presence.invader = 2;
    presence.attached_fleets = {{3, {}, {{}}}, {1, {}, {{}}}};
    const auto defender = [&] {
        return campaign::resolve_conflict_parties(&snapshot, {.arrival = &arrival, .presence = &presence}).defender;
    };
    expect(defender() == 3, "the first other fleet defends even when its owner is not an enemy");
    presence.attached_fleets.clear();
    presence.starbase_level = 1; presence.starbase_owner = 3;
    expect(defender() == 3, "another player's starbase defends without an alliance test");

    const auto orbit_defender = [&](const gc::GalacticSession& game) {
        return take(campaign::collect_conflict_presence(*game.snapshot(), arrival,
            [](const gc::FleetMember& member, gc::PlayerId owner, eawr::sim::EntityId parent) {
                campaign::AdmissionForce row;
                row.force = {member.id, member.type, owner, parent};
                return eawr::core::Result<campaign::AdmissionForce>::success(row);
            }, [](const gc::Fleet&) {
                return eawr::core::Result<campaign::OuterFleetFacts>::success({false, true, true, false});
            })).defender;
    };

    enum class Enemy { stays, leaves, dies };
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto replacement = take(gc::GalacticSession::create(s)); provide(replacement, true);
        expect(bool(replacement.recheck_native_orbit_for_next_step(2, 12, executor)) && orbit_defender(replacement) == 1,
            "player 1 holds the first defending fleet when the request is queued");
        expect(tail_conflicts(replacement, executor, true).empty(), "the two-enemy request waits");
        const std::array<eawr::sim::EntityId, 1> lost{20};
        expect(bool(replacement.apply_battle_losses(lost)), "the first defender loses its only ship");
        expect(tail_conflicts(replacement, executor) == Subjects{12} && orbit_defender(replacement) == 3,
            "another enemy can defend on release because the request retains only planet and invader");

        auto world = take(gc::GalacticSession::create(s)); provide(world);
        expect(bool(world.recheck_native_orbit_for_next_step(2, 12, executor)), "queue the invader's orbit test");
        expect(tail_conflicts(world, executor, true).empty(), "an existing battle holds the request");
        const auto saved = take(world.save_checkpoint_state());
        const auto recorded = world.record();
        for (const auto enemy : {Enemy::stays, Enemy::leaves, Enemy::dies}) {
            auto loaded = take(gc::GalacticSession::from_replay(recorded)); provide(loaded);
            expect(bool(loaded.load_checkpoint_state(saved)), "load while the battle waits");
            auto replayed = take(gc::GalacticSession::from_replay(recorded)); provide(replayed);
            expect(tail_conflicts(replayed, executor, true).empty(), "replay carries the request");
            const auto release = [&](gc::GalacticSession& game) {
                if (enemy == Enemy::leaves)
                    expect(bool(game.submit({{1, {1}, 1}, gc::DebugSetFleetOrbit{10, 1}})), "enemy leaves on release");
                if (enemy == Enemy::dies) {
                    const std::array<eawr::sim::EntityId, 1> losses{20};
                    expect(bool(game.apply_battle_losses(losses)), "enemy lost while waiting");
                }
                const auto expected = enemy == Enemy::stays ? Subjects{12} : Subjects{};
                expect(tail_conflicts(game, executor) == expected && tail_conflicts(game, executor).empty(),
                    "only a remaining enemy allows one battle");
            };
            auto live = take(gc::GalacticSession::create(s)); provide(live);
            expect(bool(live.recheck_native_orbit_for_next_step(2, 12, executor))
                && tail_conflicts(live, executor, true).empty(), "live request waits");
            release(live); release(loaded); release(replayed);
            expect(loaded.canonical_state_bytes() == live.canonical_state_bytes(), "live and loaded release agree");
            expect(loaded.canonical_state_bytes() == replayed.canonical_state_bytes(), "load and replay agree on release");
        }

        // A resident service must not remove the earlier command's event at the same planet.
        world.set_pre_mode_service([](const auto&, const std::function<void()>& publish) {
            publish(); return eawr::core::Result<void>::success();
        });
        expect(bool(world.submit({{1, {99}, 1}, gc::RecheckOrbit{10}})), "command raises the opposite invader");
        expect(tail_conflicts(world, executor, true) == Subjects{10} && world.has_carried_conflict(),
            "the command reaches the tail and the earlier request still waits");
        auto still_present = take(gc::GalacticSession::from_replay(world.record())); provide(still_present);
        expect(tail_conflicts(still_present, executor, true).empty()
            && tail_conflicts(still_present, executor, true) == Subjects{10}
            && tail_conflicts(still_present, executor) == Subjects{12},
            "the replay releases the waiting invader if the enemy stays");
        expect(bool(world.apply_battle_losses(lost)) && world.has_carried_conflict(),
            "the command's fleet is lost while the request waits");
        expect(tail_conflicts(world, executor).empty() && !world.has_carried_conflict(),
            "release drops the waiting request once the last enemy is gone");

        auto legacy = recorded;
        // The old receipt had zero target and pending fields after the player and fleet.
        auto& payload = legacy.native_effects.at(0).payload;
        std::fill_n(payload.begin() + 12, 9, std::uint8_t{});
        auto old = take(gc::GalacticSession::from_replay(legacy)); provide(old);
        expect(bool(old.refresh_movement_access(executor)) && bool(old.replay_native_barrier(executor))
            && event(*old.snapshot(), gc::GalacticEventKind::movement_conflict, 12)
            && tail_conflicts(old, executor).empty(), "a planetless recording relinks without carrying its event");
    }
}

// #11580: a story script's Move_To that ends in orbit (WST-132) and the galactic AI's movement without a next hop (WGM-154) test the
// orbit after the step's conflict tail too. The next step starts their battle, once, also from a save and in a replay.
void movement_end_starts_its_battle() {
    namespace auth = eawr::script::authoritative;
    namespace campaign = eawr::campaign;
    namespace ga = eawr::script::foc::galactic_ai;
    using Subjects = std::vector<gc::FleetId>;
    // Player 1's fleet 10 and player 2's fleet 12 stand at planet 2, and no battle has been asked for yet. The access rows come from a
    // provider, as in the game.
    const auto base = [](const bool enemy) {
        auto s = arrival_setup();
        s.fleets = {{10, 1, 2, {{20, 1}}}};
        s.census->objects = {{10, 1, 1, 2, 2, false, false, 1, 0, gc::ActorCombatRole::fleet, {}, {}},
            {20, 1, 1, 2, 10, false, false, 1, 0, gc::ActorCombatRole::ordinary, {}, {}}};
        if (enemy) {
            s.fleets.push_back({12, 2, 2, {{22, 1}}});
            s.census->objects.push_back({12, 1, 2, 2, 2, false, false, 1, 0, gc::ActorCombatRole::fleet, {}, {}});
            s.census->objects.push_back({22, 1, 2, 2, 12, false, false, 1, 0, gc::ActorCombatRole::ordinary, {}, {}});
            std::ranges::sort(s.census->objects, {}, &gc::CensusObject::id);
        }
        return s;
    };
    const auto provide = [](gc::GalacticSession& world) {
        world.set_movement_access_provider([](const gc::GalacticSnapshot& snapshot, const auto&) {
            auto rows = snapshot.movement()->access;
            for (auto& row : rows) row.potential_conflict = std::any_of(snapshot.fleets().begin(), snapshot.fleets().end(),
                [&](const auto& present) { return present.orbit == row.planet && present.owner != row.player; });
            return eawr::core::Result<std::vector<gc::MovementAccess>>::success(std::move(rows));
        });
    };
    enum class Orders { finish, both, leave };
    const auto script_move = [](gc::GalacticSession& world, Orders orders = Orders::finish) {
        campaign::GalacticWorldImmediateRules rules;
        rules.credit_multipliers.emplace(1, f(1));
        campaign::add_galactic_fleet_move_rules(rules, [] { return false; });
        auto host = campaign::make_galactic_world_immediate_host(world, std::move(rules), 32);
        const auto object = [](std::uint64_t id) { return auth::Value{auth::Handle{eawr::script::foc::handle_game_object, id}}; };
        auto batch = take(host->capture());
        const auto move = [&](gc::PlanetId destination, bool finished) {
            const auto block = take(batch->apply("galactic.story_move", {object(10), object(destination)}));
            const auto* handle = block.size() == 1 ? std::get_if<auth::Handle>(&block[0].data) : nullptr;
            expect(handle && (handle->aux == 0) == finished, "the first block finishes and the second stays open");
        };
        if (orders != Orders::leave) move(2, true);
        if (orders != Orders::finish) move(1, false);
        const auto published = host->publish(std::move(batch));
        if (!published) std::cerr << published.error().message << '\n';
        expect(bool(published), "the finished Move_To publishes its orbit test");
    };
    const auto ai_move = [](gc::GalacticSession& world, const bool staged, Orders orders = Orders::finish, bool enemy = false) {
        ga::NativeActions actions(world, std::make_shared<eawr::script::foc::ai::GalacticFunding>(), {}, {});
        bind_arrival_movement(actions, world);
        ga::ActionRequest request; request.kind = ga::ActionKind::move; request.player = 1; request.object = 10; request.target = 2;
        const std::array<gc::PlayerId, 1> players{1};
        decltype(take(world.begin_native_barrier(players, 16))) barrier{};
        if (staged) { barrier = take(world.begin_native_barrier(players, 16)); expect(bool(barrier->select_player(1)), "the AI's layer opens"); }
        if (orders != Orders::leave) {
            const auto admitted = take(actions.admit(request));
            expect(admitted.admitted && take(actions.poll_movement(admitted.request)).finished, "the AI's move finishes without a next hop");
        }
        if (orders != Orders::finish) {
            request.target = 1;
            const auto next = take(actions.admit(request));
            expect(next.admitted, "the second AI movement registers");
            const auto movement = take(actions.poll_movement(next.request));
            expect(!movement.finished && movement.advance_requested == enemy, "only the held AI order requests another advance");
        }
        if (staged) expect(bool(barrier->commit()), "the AI's layer commits");
    };
    struct Path { const char* name; std::function<void(gc::GalacticSession&)> end; };
    const std::vector<Path> paths{{"story Move_To", [&](auto& world) { script_move(world); }}, {"AI movement", [&](auto& world) { ai_move(world, false); }},
        {"AI movement in its layer", [&](auto& world) { ai_move(world, true); }}};
    for (const auto& path : paths) {
        const auto check = [&](const bool ok, const char* what) {
            if (!ok) std::cerr << path.name << ": " << what << '\n';
            expect(ok, what);
        };
        std::string reference;
        for (const unsigned workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers), other(workers == 8 ? 1 : workers * 2);
            auto world = take(gc::GalacticSession::create(base(true))); provide(world);
            check(tail_conflicts(world, executor).empty(), "standing together asks for no battle by itself");
            path.end(world);
            check(!world.native_effects().empty() && world.native_effects().back().kind == gc::NativeEffectKind::orbit_recheck, "the orbit test is journaled");
            const auto recorded = world.record();
            const auto saved = take(world.save_checkpoint_state());
            auto restored = take(gc::GalacticSession::from_replay(recorded)); provide(restored);
            check(bool(restored.load_checkpoint_state(saved)), "a save between the orbit test and the next step loads");
            auto replayed = take(gc::GalacticSession::from_replay(recorded)); provide(replayed);
            check(tail_conflicts(replayed, other).empty() && bool(replayed.replay_native_barrier(other)), "the replay repeats the orbit test");
            check(tail_conflicts(world, executor) == Subjects{10}, "the next step starts the battle the orbit test raised");
            check(tail_conflicts(restored, other) == Subjects{10}, "the loaded game starts it too");
            check(tail_conflicts(replayed, other) == Subjects{10}, "the replayed game starts it too");
            check(tail_conflicts(world, executor).empty() && tail_conflicts(restored, other).empty() && tail_conflicts(replayed, other).empty(),
                "the battle is asked for once");
            check(restored.canonical_state_bytes() == world.canonical_state_bytes() && replayed.canonical_state_bytes() == world.canonical_state_bytes(),
                "live, loaded and replayed games agree");
            if (reference.empty()) reference = world.state_sha256(); else check(reference == world.state_sha256(), "equal on 1/2/4/8 workers");

            auto busy = take(gc::GalacticSession::create(base(true))); provide(busy);
            (void)tail_conflicts(busy, executor);
            path.end(busy);
            check(tail_conflicts(busy, executor, true).empty() && tail_conflicts(busy, executor) == Subjects{10}, "it waits while another battle is pending");
            auto quiet = take(gc::GalacticSession::create(base(false))); provide(quiet);
            (void)tail_conflicts(quiet, executor);
            path.end(quiet);
            check(tail_conflicts(quiet, executor).empty(), "without an enemy there no battle starts");
        }
    }

    // Two calls in one service, then the same orders split by a checkpoint at publication.
    enum class Caller { story, direct, staged };
    for (const auto caller : {Caller::story, Caller::direct, Caller::staged}) for (const bool enemy : {false, true}) {
        std::string reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            const auto serve = [&](gc::GalacticSession& game, Orders orders) {
                if (caller == Caller::story) script_move(game, orders);
                else ai_move(game, caller == Caller::staged, orders, enemy);
            };
            const auto open = [&] {
                auto game = take(gc::GalacticSession::create(base(enemy))); provide(game);
                (void)tail_conflicts(game, executor);
                return game;
            };
            auto live = open();
            serve(live, Orders::both);
            auto repeated = take(gc::GalacticSession::from_replay(live.record())); provide(repeated);
            repeated.mark_repeated_step(true);
            (void)tail_conflicts(repeated, executor);
            if (caller == Caller::story) serve(repeated, Orders::both);
            repeated.mark_repeated_step(false);

            auto split = open();
            serve(split, Orders::finish);
            const auto saved = take(split.save_checkpoint_state());
            auto loaded = take(gc::GalacticSession::from_replay(split.record())); provide(loaded);
            expect(bool(loaded.load_checkpoint_state(saved)), "load between movement orders");
            serve(loaded, Orders::leave);
            for (auto* game : {&live, &repeated, &loaded}) {
                expect(fleet(*game->snapshot()).motion.transit.has_value() == !enemy, "only a clear orbit permits the second hop");
                expect(tail_conflicts(*game, executor) == (enemy ? Subjects{10} : Subjects{}), "the second order preserves the battle");
            }
            expect(live.canonical_state_bytes() == repeated.canonical_state_bytes(), "two orders replay identically");
            if (reference.empty()) reference = live.state_sha256();
            else expect(reference == live.state_sha256(), "two movement orders agree on 1/2/4/8 workers");
        }
    }

    // Both computer players act in one service. The second player inherits the first player's
    // orbit test before the barrier has committed anything to the galaxy.
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = take(gc::GalacticSession::create(base(true))); provide(game);
        (void)tail_conflicts(game, executor);
        ga::NativeActions actions(game, std::make_shared<eawr::script::foc::ai::GalacticFunding>(), {}, {});
        bind_arrival_movement(actions, game);
        const std::array<gc::PlayerId, 2> players{1, 2};
        auto barrier = take(game.begin_native_barrier(players, 16));
        expect(bool(barrier->select_player(1)), "the first computer player acts");
        ga::ActionRequest request; request.kind = ga::ActionKind::move;
        request.player = 1; request.object = 10; request.target = 2;
        const auto first = take(actions.admit(request));
        expect(first.admitted && take(actions.poll_movement(first.request)).finished, "the first player ends its move beside an enemy");
        expect(bool(barrier->select_player(2)), "the second computer player acts in the same service");
        request.player = 2; request.object = 12; request.target = 1;
        const auto second = take(actions.admit(request));
        expect(second.admitted, "the second player's move registers");
        const auto held = take(actions.poll_movement(second.request));
        expect(!held.finished && held.advance_requested, "the first player's battle holds the second player's move for retry");
        expect(bool(barrier->commit()), "both players commit together");
        expect(!fleet(*game.snapshot(), 12).motion.transit && tail_conflicts(game, executor) == Subjects{10},
            "the second fleet stays and the first player remains the invader");
    }

    // A resident plot's scripts run inside the step, before its conflict tail: the same step starts the battle, and no later one again.
    const eawr::platform::ThreadWorkerAdapter executor(2);
    auto world = take(gc::GalacticSession::create(base(true))); provide(world);
    expect(tail_conflicts(world, executor).empty(), "no battle before the resident script runs");
    world.set_pre_mode_service([&](const auto&, const std::function<void()>& publish) {
        publish(); script_move(world);
        return eawr::core::Result<void>::success();
    });
    expect(tail_conflicts(world, executor) == Subjects{10}, "a resident script's Move_To starts its battle in the same step");
    world.set_pre_mode_service({});
    const auto recorded = world.record();
    expect(tail_conflicts(world, executor).empty(), "and the next step does not start it again");
    auto replayed = take(gc::GalacticSession::from_replay(recorded)); provide(replayed);
    expect(tail_conflicts(replayed, executor).empty() && tail_conflicts(replayed, executor) == Subjects{10} && tail_conflicts(replayed, executor).empty()
        && replayed.canonical_state_bytes() == world.canonical_state_bytes(), "the replay starts the resident script's battle in that step too");
}

void transports() {
    auto s = setup();
    s.fleet_control->types.push_back({4, true, true, false});
    s.movement->types.push_back({4, f(3), {}, 1, true, false, false, true, true});
    s.fleets[0].members = {{20, 4}};
    s.movement->contents = {{20, {{100, 1}, {101, 3}}}};
    auto departure = gc::prepare_fleet_departure(s.fleets[0], *s.movement);
    expect(departure && departure.value().base_speed == f(3), "transport travels at own speed, ignoring carried troops' speed and eligibility");
    auto invalid = s; invalid.movement->types.back().fleet_container = true;
    expect(!gc::validate_setup(invalid), "transport and fleet roles are mutually exclusive");
    invalid = s; invalid.movement->contents.clear();
    expect(!gc::validate_setup(invalid), "transport requires explicit live contents, including empty list");
    // #3188: troops on a transport qualify its fleet for an explicit destination slot (WGM-83 breakdown) and for a
    // slot change; a transport carrying only ability-dependent units does not.
    const gc::GameCommand slotted{{0, gc::SeatId{1}, 1}, gc::MoveFleet{10, {1, 2}, std::uint8_t{2}}};
    auto snap = run(s, {slotted}, 8);
    expect(fleet(snap).orbit == 2 && fleet(snap).orbit_slot == 2 && !event(snap, gc::GalacticEventKind::command_rejected),
        "loaded transport arrives in the requested destination slot");
    snap = run(s, {{{0, gc::SeatId{1}, 1}, gc::SetFleetOrbitSlot{10, 2}}}, 1);
    expect(fleet(snap).orbit_slot == 2 && !event(snap, gc::GalacticEventKind::command_rejected),
        "loaded transport changes its orbit slot");
    auto unloaded = s; unloaded.movement->contents[0].children = {{101, 3}};
    snap = run(unloaded, {slotted}, 1);
    expect(fleet(snap).orbit == 1 && !fleet(snap).motion.transit && event(snap, gc::GalacticEventKind::command_rejected),
        "transport carrying only ability-dependent units refuses an explicit destination slot");
    s.movement->access[1].potential_conflict = true;
    const gc::GameCommand move{{0, gc::SeatId{1}, 1}, gc::MoveFleet{10, {1, 2}, {}}};
    snap = run(s, {move}, 2);
    expect(event(snap, gc::GalacticEventKind::movement_conflict), "transport's own skip flag cannot hide ordinary carried combatants");
    s.movement->types[0].skips_combat = true; s.movement->types[2].skips_combat = true;
    snap = run(s, {move}, 2);
    expect(!event(snap, gc::GalacticEventKind::movement_conflict), "all skipping carried troops suppress transport conflict");
    s.movement->contents[0].children.clear();
    s.fleets[0].members.push_back({102, 1});
    snap = run(s, {move}, 2);
    expect(event(snap, gc::GalacticEventKind::movement_conflict), "empty transport does not skip combat");
    // Tick-zero checkpoint and replay continuation retain both codec forms.
    for (const bool with_transport : {false, true}) {
        gc::GalacticReplay r; r.setup = with_transport ? s : setup(); r.final_tick_count = 10; r.commands = {move};
        const auto bytes = gc::write_replay(r).value();
        expect(gc::parse_replay(bytes).value() == r, "movement replay round-trip with and without transport role tail");
        if (with_transport) {
            // Find the length-delimited movement payload in the public replay envelope.
            const auto integer = [&](std::size_t offset, std::size_t width) {
                std::uint32_t value{};
                for (std::size_t i = 0; i < width; ++i) value |= std::uint32_t{bytes.at(offset + i)} << (8 * i);
                return value;
            };
            std::size_t offset = 100;
            for (std::uint32_t i = 0; i < integer(96, 4); ++i) {
                const auto tag = integer(offset, 2), size = integer(offset + 2, 4);
                if (tag == 4) {
                    auto unordered = bytes;
                    // Mode modifier and type count precede the fixed-width type rows.
                    const auto first_type = offset + 6 + 12;
                    for (std::size_t byte = 0; byte < 8; ++byte) {
                        unordered[first_type + byte] = bytes[first_type + 32 + byte];
                        unordered[first_type + 32 + byte] = bytes[first_type + byte];
                    }
                    expect(!gc::parse_replay(unordered), "unordered movement types refuse before transport-tail lookup");
                    const auto tail = offset + 6 + size - 14; // one transport ID, then absent raid policy
                    expect(bytes[tail] == 1 && integer(tail + 1, 4) == 1 && bytes[offset + 6 + size - 1] == 0,
                        "located the movement transport table before the raid-policy flag");
                    auto corrupt = bytes; corrupt[tail] = 2;
                    expect(!gc::parse_replay(corrupt), "unknown movement transport-tail version refuses");
                    corrupt = bytes; corrupt[tail + 1] = 0;
                    expect(!gc::parse_replay(corrupt), "transport count omitting the encoded ID refuses");
                    corrupt = bytes; corrupt[tail + 5] = 99;
                    expect(!gc::parse_replay(corrupt), "unknown movement transport type refuses");
                    corrupt = bytes; corrupt[offset + 6 + size - 1] = 2;
                    expect(!gc::parse_replay(corrupt), "non-boolean movement raid-policy flag refuses");
                }
                offset += 6 + size;
            }
        }
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto game = eawr::campaign::GameSession::create(r.setup).value();
            const auto ids = eawr::checkpoint::game_identities(r.setup);
            const auto saved = eawr::checkpoint::save_game_checkpoint(game, ids).value();
            auto restored = eawr::checkpoint::load_game_checkpoint(saved, ids, {}, executor).value().session;
            expect(restored.state_sha256() == game.state_sha256(), "tick-zero checkpoint retains transport roles and live contents");
            expect(bool(game.submit(move)) && bool(restored.submit(move)), "restored transport move submits");
            std::vector<std::string> hashes;
            for (std::uint64_t tick = 0; tick < r.final_tick_count; ++tick) {
                hashes.push_back(game.step(executor).value().state_hash.get());
                expect(restored.step(executor).value().state_hash.get() == hashes.back(), "transport checkpoint continuation matches uninterrupted run");
            }
            if (workers == 1) reference = hashes;
            else expect(reference == hashes, "transport roles and contents retain 1/2/4/8 worker equality");
        }
    }
}
void generate(const std::filesystem::path& directory) {
    std::filesystem::create_directories(directory);
    const auto r = replay(); auto game = eawr::campaign::GameSession::create(r.setup).value();
    for (const auto& c : r.commands) if (!game.submit(c)) throw std::runtime_error("generator submit");
    std::ofstream hashes(directory / "fleet-travel.hashes.csv", std::ios::binary); hashes << "tick,sha256\n";
    const eawr::sim::InlineExecutor executor;
    for (std::uint64_t i = 0; i < r.final_tick_count; ++i) { const auto step = game.step(executor).value(); hashes << step.completed_tick << ',' << step.state_hash.get() << '\n'; }
    const auto bytes = gc::write_replay(game.record()).value();
    std::ofstream out(directory / "fleet-travel.eawr-gcreplay", std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!out || !hashes) throw std::runtime_error("generator write");
}
void adapter() {
    eawr::units::GalacticTypeTable types;
    eawr::units::GalacticType ship; ship.name = "Ship"; ship.file = "units.xml"; ship.line = 9;
    ship.hyperspace_speed = f(7); ship.squadron_capacity = 3;
    eawr::units::GalacticType squadron; squadron.name = "Squadron"; squadron.build_cost_credits = f(100); squadron.hyperspace_speed = f(9);
    types.types = {ship, squadron};
    eawr::data::galactic::GalacticData data;
    data.constants = {{"Object_Max_Speed_Multiplier_Galactic", "", f(5)}, {"Corruption_Hyperspace_Bonus", "", f(3)}};
    eawr::data::galactic::Faction faction; faction.name = "Faction";
    faction.hyperspace_speed_factor = Fixed::from_ratio(1, 10).value(); faction.benefits_from_corruption = true;
    data.factions = {faction};
    const std::vector<eawr::campaign::MovementTypeBinding> bindings{{1, "ship", true, false, false, false}, {2, "Squadron", false, true, false, false}};
    const std::vector<eawr::campaign::MovementPlayerBinding> players{{1, "faction"}};
    auto built = eawr::campaign::build_movement_inputs(types, data, bindings, players);
    expect(built && built.value().base_mode_modifier == f(5) && built.value().types[0].hyperspace_speed == f(7)
        && built.value().types[0].squadron_capacity == 3 && built.value().types[1].build_cost == f(100)
        && built.value().types[1].hyperspace_speed == f(9)
        && built.value().players[0].corruption_bonus == f(3), "authored original-type/faction/initialized-mode inputs, no copied stock values");
    auto signed_types = types;
    signed_types.types[0].hyperspace_speed = f(-7);
    signed_types.types[1].build_cost_credits = f(-1);
    auto signed_data = data;
    signed_data.constants[0].number = f(-5);
    signed_data.constants[1].number = f(-3);
    signed_data.factions[0].hyperspace_speed_factor = f(-2);
    const auto signed_inputs = eawr::campaign::build_movement_inputs(signed_types, signed_data, bindings, players);
    expect(signed_inputs && signed_inputs.value().types[0].hyperspace_speed == f(-7)
        && signed_inputs.value().types[1].build_cost == f(-1) && signed_inputs.value().base_mode_modifier == f(-5)
        && signed_inputs.value().players[0].hyperspace_factor == f(-2)
        && signed_inputs.value().players[0].corruption_bonus == f(-3), "all signed movement authoring reaches campaign inputs unchanged");
    {   // GC-BRIBE-NEG: a negative Cheap/Expensive_Bribe_Cost loads as authored with a note, never an abort.
        auto bribe_types = types;
        bribe_types.types[0].cheap_bribe_cost = f(-5);
        bribe_types.types[0].expensive_bribe_cost = f(-9);
        eawr::core::LoadNoteBuffer buffer;
        const auto bribed = eawr::campaign::build_movement_inputs(bribe_types, data, bindings, players, &buffer);
        eawr::core::LoadNoteCollector collector; collector.merge(buffer);
        const auto notes = collector.snapshot();
        expect(bribed && bribed.value().types[0].cheap_bribe == f(-5) && bribed.value().types[0].expensive_bribe == f(-9)
            && notes.size() == 2 && notes[0].code == "EAWR-LOAD-1037" && notes[0].file == "units.xml" && notes[0].line == 9
            && notes[0].tag == "Cheap_Bribe_Cost" && notes[0].action == eawr::core::LoadAction::accepted
            && notes[1].tag == "Expensive_Bribe_Cost", "negative bribe costs keep the authored value and note it");
        expect(bool(eawr::campaign::build_movement_inputs(bribe_types, data, bindings, players)), "negative bribe cost loads without a note buffer");
    }
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto config = setup();
        config.rules.maximum_fleet_movement_distance = f(-1);
        config.movement->mode_modifier = f(-1);
        config.movement->types[0].hyperspace_speed = f(-2);
        config.movement->types[1].build_cost = f(-1);
        config.movement->players[0].hyperspace_factor = f(-1);
        config.movement->players[0].corruption_bonus = f(-3);
        auto game = gc::GalacticSession::create(config).value();
        expect(bool(game.submit({{0, gc::SeatId{1}, 1}, gc::MoveFleet{10, {1, 2}, {}}})), "signed speed move reaches command admission");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        expect(bool(game.step(executor)), "signed speed campaign steps without a negative-duration or speed failure");
        expect(!fleet(*game.snapshot()).motion.transit, "nonpositive movement factors reject departure at the consumer");
    }
    auto omitted = data; omitted.constants.erase(omitted.constants.begin());
    const auto defaulted = eawr::campaign::build_movement_inputs(types, omitted, bindings, players);
    expect(defaulted && defaulted.value().base_mode_modifier == f(1), "an omitted mode multiplier keeps the code default of 1");
    auto unreadable = data; unreadable.constants[0].text = "text"; unreadable.constants[0].number.reset();
    expect(!eawr::campaign::build_movement_inputs(types, unreadable, bindings, players), "a present non-numeric mode multiplier refuses");
    types.types[0].squadron_capacity.reset(); built = eawr::campaign::build_movement_inputs(types, data, bindings, players);
    expect(built && built.value().types[0].squadron_capacity == 0, "WGS-92 omitted capacity uses the shared zero default");
    types.types[1].build_cost_credits.reset();
    built = eawr::campaign::build_movement_inputs(types, data, bindings, players);
    expect(built && built.value().types[1].build_cost == Fixed{} && !types.types[1].build_cost_credits,
        "WGEP-92 squadron omission consumes zero without changing authored cost");
    auto transport_binding = bindings; transport_binding[0].transport = true;
    built = eawr::campaign::build_movement_inputs(types, data, transport_binding, players);
    expect(built && built.value().types[0].transport && built.value().types[0].hyperspace_speed == f(7),
        "explicit transport binding retains its own authored travel quantities");
}
void installed() {
    std::optional<std::string> root = eawr::testing::game_root(eawr::testing::EmptyEnvironment::present);
    if (!root) { eawr::testing::skip_installed("SKIPPED: stock movement inputs need EAWR_EAW_GAME_ROOT\n", 0, std::cout); return; }
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}}) {
        auto mount = eawr::vfs::resolve_manifest_mount(id, std::filesystem::path(*root) / folder / "Data");
        expect(bool(mount), "stock movement manifest mount"); if (!mount) return;
        mounts.push_back(std::move(mount).value().mount);
    }
    const auto filesystem = eawr::vfs::Vfs::mount(mounts).value();
    const auto catalog = eawr::data::load_catalog(filesystem, eawr::data::Profile::foc).value();
    const auto data = eawr::data::galactic::load_galactic_data(filesystem, catalog.catalog).value();
    const auto types = eawr::units::galactic_type_table(catalog.catalog);
    std::vector<eawr::campaign::MovementTypeBinding> bindings;
    for (const auto& t : types.types) if (t.object_class == "SpaceUnit" && t.hyperspace_speed && t.squadron_capacity)
        bindings.push_back({bindings.size() + 1, t.name, true, false, false, false});
    const std::vector<eawr::campaign::MovementPlayerBinding> players{{1, "Empire"}, {2, "Rebel"}, {3, "Underworld"}};
    const auto inputs = eawr::campaign::build_movement_inputs(types, data, bindings, players);
    expect(inputs && !bindings.empty(), "stock original-type carrier inputs and all playable faction factors load");
    if (!inputs) { std::cerr << eawr::core::format_diagnostic(inputs.error()) << '\n'; return; }
    expect(inputs.value().base_mode_modifier == *data.constant("Object_Max_Speed_Multiplier_Galactic")->number,
        "stock initialized modifier follows loaded constant");
    for (std::size_t i = 0; i < bindings.size(); ++i) {
        const auto* original = types.find(bindings[i].original_type);
        expect(inputs.value().types[i].hyperspace_speed == *original->hyperspace_speed &&
            inputs.value().types[i].squadron_capacity == static_cast<std::uint32_t>(*original->squadron_capacity), "stock carrier movement reads original values");
    }
    std::cout << "stock movement types=" << bindings.size() << " initialized-modifier=" << inputs.value().base_mode_modifier.raw() << '\n';

    // #5093: exercise the actual stock hero and live combat-skip initialization,
    // without AI decisions or a viewer supplying movement commands.
    namespace cp = eawr::campaign;
    constexpr std::string_view campaign = "Sandbox_Equal_Footing_Empire";
    auto referenced_types = cp::campaign_referenced_types(data, campaign);
    referenced_types.push_back("Boba_Fett_Team");
    const auto stock_types = eawr::units::galactic_type_table(catalog.catalog, false, referenced_types);
    cp::CampaignSetupOptions options; options.seed = 42;
    for (const auto& faction : data.factions) {
        const auto id = static_cast<gc::PlayerId>(options.players.size() + 1);
        const bool local = faction.name == "Empire";
        options.players.push_back({{id, id, 0}, faction.name, true});
        if (local) options.solo_reference_human = id;
        if (!faction.is_neutral.value_or(false)) options.seats.push_back({{id}, id,
            local ? gc::SeatKind::human : gc::SeatKind::ai, id - 1, true, local ? id : 0});
    }
    std::vector<std::string> names;
    for (const auto& type : stock_types.types) names.push_back(type.name);
    std::sort(names.begin(), names.end());
    for (const auto& name : names) options.types.push_back({options.types.size() + 1, name});
    const auto unseeded_plan = take(cp::plan_live_campaign_setup(filesystem, data, stock_types, campaign, options, "Normal_Default"));
    const auto unseeded_services = take(cp::prepare_live_campaign_services(filesystem, catalog.catalog, data,
        stock_types, unseeded_plan, "Normal_Default"));
    auto unseeded_root = take(cp::CampaignRoot::create(unseeded_plan, unseeded_services));
    const auto& owned_planets = unseeded_root.game()->galaxy().setup().planets;
    const auto owned_planet = std::find_if(owned_planets.begin(), owned_planets.end(),
        [&](const auto& row) { return row.owner == *options.solo_reference_human; });
    expect(owned_planet != owned_planets.end(), "stock Empire campaign initializes an owned planet");
    if (owned_planet == owned_planets.end()) return;
    const auto site = std::find_if(unseeded_plan.locations().begin(), unseeded_plan.locations().end(),
        [&](const auto& row) { return row.planet && row.planet->id == owned_planet->id; });
    expect(site != unseeded_plan.locations().end(), "stock Empire campaign has an owned hero construction site");
    if (site == unseeded_plan.locations().end()) return;
    // Equal Footing has no named stealth hero. Seed the authored team through
    // the stock constructor, which qualifies its real payload and abilities.
    auto hero_data = data;
    const auto source = std::find_if(hero_data.campaigns.begin(), hero_data.campaigns.end(),
        [&](const auto& row) { return row.name == campaign; });
    expect(source != hero_data.campaigns.end(), "stock Empire campaign source resolves");
    if (source == hero_data.campaigns.end()) return;
    source->starting_forces.push_back({"Empire", site->original_type, "Boba_Fett_Team"});
    const auto plan = take(cp::plan_live_campaign_setup(filesystem, hero_data, stock_types, campaign, options, "Normal_Default"));
    const auto services = take(cp::prepare_live_campaign_services(filesystem, catalog.catalog, hero_data, stock_types, plan, "Normal_Default"));
    auto root_owner = take(cp::CampaignRoot::create(plan, services));
    const auto stock = root_owner.game()->galaxy().setup();
    const auto boba = std::find_if(options.types.begin(), options.types.end(), [](const auto& row) { return row.original_type == "Boba_Fett"; });
    expect(boba != options.types.end(), "stock Boba type resolves"); if (boba == options.types.end()) return;
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto game = take(gc::GalacticSession::create(stock));
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto initial = game.snapshot();
        const auto hero = std::find_if(initial->actor_records().begin(), initial->actor_records().end(),
            [&](const auto& row) { return row.original_type == boba->id && row.owner == *options.solo_reference_human && !row.dead; });
        expect(hero != initial->actor_records().end(), "stock Empire campaign contains Boba");
        if (hero == initial->actor_records().end()) return;
        auto member = hero->id; auto parent = hero->container; gc::FleetId id{};
        for (std::size_t remaining = initial->actor_records().size(); parent && remaining; --remaining) {
            if (std::any_of(initial->planets().begin(), initial->planets().end(), [&](const auto& row) { return row.id == parent; })) break;
            const auto at = std::find_if(initial->fleets().begin(), initial->fleets().end(), [&](const auto& row) { return row.id == parent; });
            if (at != initial->fleets().end()) { id = at->id; break; }
            const auto actor = std::find_if(initial->actor_records().begin(), initial->actor_records().end(), [&](const auto& row) { return row.id == parent; });
            if (actor == initial->actor_records().end()) break;
            member = parent; parent = actor->container;
        }
        if (!id) {
            const auto launched = take(game.launch_native_transport(*options.solo_reference_human, member));
            expect(launched.admitted, "landed Boba launches through the ordinary transport owner");
            if (!launched.admitted) return;
            id = launched.object;
        }
        if (fleet(*game.snapshot(), id).members.size() > 1) {
            const auto detached = take(game.admit_native_fleet(*options.solo_reference_human,
                gc::TransferFleetMembers{{{id, member}}, 0, 2}, false));
            expect(detached.admitted, "Boba separates from ordinary combatants"); if (!detached.admitted) return;
            id = detached.object;
        }
        const auto skip = game.snapshot()->fleet_combat_skip(id);
        expect(skip && skip.value(), "stock Boba fleet has live recursive combat skipping"); if (!skip || !skip.value()) return;
        const auto origin = fleet(*game.snapshot(), id).orbit;
        const auto maximum = stock.rules.maximum_fleet_movement_distance;
        expect(maximum.has_value(), "stock campaign supplies its movement graph distance"); if (!maximum) return;
        const auto graph = take(gc::PlanetGraph::build(stock.planets, stock.routes, *maximum));
        std::vector<gc::PathPlanet> access;
        for (const auto& planet : stock.planets) { gc::PathPlanet row; row.id = planet.id; access.push_back(row); }
        gc::PathOptions path_options; path_options.multiplayer = true;
        path_options.allow_neutral = path_options.allow_hostile = path_options.allow_defended = path_options.allow_bad_final = true;
        std::vector<gc::PlanetId> path;
        for (const auto& target : stock.planets) {
            const auto admitted = std::find_if(stock.movement->access.begin(), stock.movement->access.end(),
                [&](const auto& row) { return row.player == *options.solo_reference_human && row.planet == target.id; });
            if (target.owner == *options.solo_reference_human || admitted == stock.movement->access.end()
                || !admitted->accessible || !admitted->potential_conflict) continue;
            auto candidate = take(gc::find_planet_path(graph, origin, target.id, access, path_options)).planets;
            if (!candidate.empty() && (path.empty() || candidate.size() < path.size())) path = std::move(candidate);
        }
        expect(path.size() >= 2, "stock Boba has a reachable hostile defended destination"); if (path.size() < 2) return;
        std::vector<std::string> hashes;
        const auto seat = gc::SeatId{*options.solo_reference_human};
        for (const auto sequence : {1ULL, 2ULL}) {
            take(game.submit({{game.completed_tick(), seat, sequence}, gc::MoveFleet{id, path, {}}}));
            (void)take(game.step(executor));
            expect(fleet(*game.snapshot(), id).motion.transit.has_value(), "stock Boba move begins, including the second move");
            for (unsigned tick = 0; tick < 20000 && fleet(*game.snapshot(), id).motion.transit; ++tick)
                (void)take(game.step(executor));
            const auto snapshot = game.snapshot(); const auto& arrived = fleet(*snapshot, id);
            std::cout << "5093 workers=" << workers << " move=" << sequence << " fleet=" << id
                << " orbit=" << arrived.orbit << " transit=" << bool(arrived.motion.transit)
                << " ability_preparations=" << (game.ability_state() ? game.ability_state()->preparations.size() : 0)
                << " raid=" << arrived.raid_destination.value_or(0) << '\n';
            expect(arrived.orbit == path.back() && !arrived.motion.transit, "stock Boba arrives and clears transit");
            expect(!game.ability_state() || game.ability_state()->preparations.empty(), "ordinary stealth travel leaves no pending hero mission");
            hashes.push_back(game.state_sha256());
            std::reverse(path.begin(), path.end());
        }
        if (reference.empty()) reference = hashes;
        else expect(reference == hashes, "stock stealth round trip is identical on 1/2/4/8 workers");
    }
}
void pathfinder_movement() {
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto world = gc::GalacticSession::create(setup()).value();
        expect(bool(world.submit({{0, gc::SeatId{1}, 1}, gc::SetFleetPathfinder{10, 20}})), "movement pathfinder assigns");
        expect(bool(world.submit({{0, gc::SeatId{1}, 2}, gc::MoveFleet{10, {1, 2}, {}}})), "pathfinder fleet receives movement");
        expect(bool(world.submit({{0, gc::SeatId{1}, 3}, gc::SetFleetPathfinder{10, 0}})), "transit clear reaches admission");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        for (unsigned tick = 0; tick < 12; ++tick) {
            auto stepped = world.step(executor);
            expect(bool(stepped), "pathfinder fleet movement steps"); if (!stepped) return;
            expect(fleet(*world.snapshot()).members.front().pathfinder, "pathfinder flag survives transit and arrival");
            if (tick == 0) expect(event(*world.snapshot(), gc::GalacticEventKind::command_rejected)
                && fleet(*world.snapshot()).motion.transit.has_value(), "in-transit slot change refuses before changing the selection");
        }
    }
}

} // namespace
int case_galactic_movement_tests(int argc, const char* const argv[]) {
    try {
        if (argc == 3 && std::string_view(argv[1]) == "--generate") { generate(argv[2]); return 0; }
        if (argc == 2 && std::string_view(argv[1]) == "--installed") { installed(); return galactic_test::failures == 0 ? 0 : 1; }

        new_orbit_fleets();
        staged_arrival_recheck_contracts(); native_movement_layers(); departure(); mixed_squadron_packing(); move_after_merge(); roundtrip_and_parity(); arrival(); straight_hops(); contents_walk_cycle(); fleet_story_notices(); orbit_link_story_notices(); waiting_link_reward_survives_a_save(); battle_loss_story_notices(); orbit_placement_and_recheck(); console_orbit_recheck(); carried_orbit_recheck(); release_waiting_conflict(); movement_end_starts_its_battle(); transports(); pathfinder_movement(); adapter();
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
    return galactic_test::failures == 0 ? 0 : 1;
}
