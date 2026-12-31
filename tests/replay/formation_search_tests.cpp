#include "formation_support.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace formation_test_support {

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

// #503: the path searches due together in different layers (AV-01) run in the partitioned
// `plan-searches` phase: the front corvette and Nebulon-B in the order's tick, the second pair
// two frames later (FM-08), and in no other tick. The hashes stay the serial ones (the C-12
// pins in test_group_session and its worker equality).
void test_plan_searches_phase() {
    const auto replay = group_replay();
    const auto reference = run(replay, 1, false);
    auto created = tactical::TacticalSession::from_replay(replay, {}, {}, foc_table());
    expect(created && reference, "the plan-searches session replays");
    if (!created || !reference) return;
    auto session = std::move(created).value();
    const PhaseRecorder recorder;
    std::vector<std::uint64_t> searched;
    for (std::uint64_t tick = 0; tick < 60; ++tick) {
        recorder.calls.clear();
        const auto stepped = session.step(recorder);
        expect(stepped && stepped.value().state_sha256 == reference->hashes[tick], "the recorded step hashes like 1 worker");
        for (const auto& [name, partitions] : recorder.calls) {
            if (name != "plan-searches") continue;
            expect(partitions == eawr::sim::tick_partition_count, "plan-searches is partitioned");
            searched.push_back(tick);
        }
    }
    expect(searched == std::vector<std::uint64_t>{30, 32}, "plan-searches runs in the order's tick and the staggered one");
}

// PC-07 (#520): single moves of ships in different layers, in one tick, search side by side in
// the partitioned `plan-searches` phase (one lane per layer), with the serial hashes.
void test_single_lanes() {
    tactical::TacticalReplay replay;
    replay.setup = setup({
        {1, corvette_type, 1, at(-1800, -1500, -20), yaw(0), {}},
        {3, frigate_type, 1, at(-2100, -2100, -90), yaw(0), {}},
        {7, corvette_type, 1, at(-1800, -900, -20), yaw(0), {}},
    });
    replay.final_tick_count = 60;
    replay.commands = {
        {{30, 1, 0}, {1}, tactical::MovePayload{at(1200, -1500, 0)}},
        {{30, 1, 1}, {7}, tactical::MovePayload{at(1200, -900, 0)}},
        {{30, 1, 2}, {3}, tactical::MovePayload{at(1200, -2100, 0)}},
    };
    const auto reference = run(replay, 1, false);
    auto created = tactical::TacticalSession::from_replay(replay, {}, {}, foc_table());
    expect(created && reference, "the single-lanes session replays");
    if (!created || !reference) return;
    auto session = std::move(created).value();
    const PhaseRecorder recorder;
    std::vector<std::uint64_t> searched;
    for (std::uint64_t tick = 0; tick < replay.final_tick_count; ++tick) {
        recorder.calls.clear();
        const auto stepped = session.step(recorder);
        expect(stepped && stepped.value().state_sha256 == reference->hashes[tick], "the lanes step hashes like 1 worker");
        for (const auto& [name, partitions] : recorder.calls) {
            if (name == "plan-searches") searched.push_back(tick);
        }
    }
    // The first corvette and the frigate together, then the second corvette after the first's plan.
    expect(searched == std::vector<std::uint64_t>{30}, "single moves of two layers search in plan-searches in their tick");
    const auto path = [&](const eawr::sim::EntityId id) {
        const auto state = session.motion_state(id);
        return state && state->kind == tactical::MotionKind::path;
    };
    expect(path(1) && path(3) && path(7), "every single move planned in its tick");
    for (const std::size_t workers : {std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
        const auto again = run(replay, workers, true);
        expect(again && again->hashes == reference->hashes, "the lanes hash alike on scrambled workers");
    }
}

void test_movement_commands() {
    using Part = tactical::MovementPart;
    const auto edit = [](const Part part, tactical::TypeId value) {
        return tactical::BattleCheatPayload{tactical::BattleCheatKind::movement, static_cast<std::uint32_t>(part), value};
    };
    const tactical::SpaceMovementRules initial;
    const auto check = [&](Part part, tactical::TypeId value, auto field, auto setting) {
        auto expected = initial;
        expected.*field = setting;
        expect(tactical::movement_change(initial, initial, edit(part, value)) == expected, "movement changes just its own rule");
    };
    using Rules = tactical::SpaceMovementRules;
    check(Part::parking, 1, &Rules::parking_room, true);
    check(Part::formation, 1, &Rules::keep_formation, true);
    check(Part::groupdodge, 0, &Rules::no_group_dodging, true);
    check(Part::formationturn, 1, &Rules::formation_turns, true);
    check(Part::together, 1, &Rules::arrive_together, true);
    check(Part::slowturn, 1, &Rules::slow_only_while_turning, true);
    check(Part::routebox, 3, &Rules::route_box, tactical::SpaceRouteBox::always);
    check(Part::hullfactor, Fixed::scale, &Rules::parking_hull_factor, units(1));
    check(Part::turnfactor, Fixed::scale, &Rules::parking_turning_factor, units(1));
    check(Part::minturnspeed, Fixed::scale / 2, &Rules::minimum_turning_speed, decimal("0.5"));
    check(Part::sides, Fixed::scale, &Rules::sides, units(1));
    check(Part::scatter, 4 * Fixed::scale, &Rules::scatter_factor, units(4));
    auto table = foc_table();
    const Vec2 model{units(120), units(30)};
    auto& boxes = table.route_boxes[corvette_type];
    boxes.fill({units(40), units(20)});
    boxes[3] = model;
    const std::array<tactical::SensorProfile, 1> sensors{{{corvette_type, units(200)}}};
    tactical::TacticalReplay replay;
    replay.setup = setup({{1, corvette_type, 1, at(0, 0, 0), yaw(0), {}}});
    replay.setup.debug_permitted = true;
    replay.final_tick_count = 15;
    replay.commands = {{{2, 1, 0}, {}, edit(Part::routebox, 3)}, {{4, 1, 1}, {}, edit(Part::parking, 1)},
        {{5, 1, 2}, {}, edit(Part::sides, Fixed::scale / 2)}, {{10, 1, 3}, {}, edit(Part::reset, 0)}};
    for (auto& command : replay.commands) command.debug = true;
    const auto bytes = tactical::write_replay(replay);
    expect(static_cast<bool>(bytes), "movement encodes");
    if (!bytes) return;
    const auto decoded = tactical::parse_replay(bytes.value());
    expect(decoded && decoded.value() == replay, "movement survives the debug wrapper");
    if (!decoded) return;
    auto first = tactical::TacticalSession::from_replay(replay, sensors, {}, table);
    auto second = tactical::TacticalSession::from_replay(decoded.value(), sensors, {}, table);
    expect(first && second, "movement replay sessions start");
    if (!first || !second) return;
    const eawr::sim::InlineExecutor executor;
    for (std::uint64_t tick = 0; tick < replay.final_tick_count; ++tick) {
        const auto a = first.value().step(executor);
        const auto b = second.value().step(executor);
        expect(a && b && a.value().state_sha256 == b.value().state_sha256, "movement hashes agree after reload");
        if (tick == 6) {
            const auto saved = first.value().save_checkpoint_state();
            expect(saved && second.value().load_checkpoint_state(saved.value())
                && second.value().space_movement_rules().sides == decimal("0.5")
                && second.value().space_movement_rules().parking_room && second.value().sensors().front().half_extents == model,
                "live route box and parking survive a save");
        }
    }
    expect(second.value().space_movement_rules() == second.value().initial_space_movement_rules()
        && second.value().sensors().front().half_extents == Vec2{}, "reset restores file geometry and setup rules");
    // Kit.8 did not write tag 27 when parking was turned on after launch.
    auto live = replay;
    live.commands.resize(2);
    auto journal = tactical::write_replay(live).value();
    const std::array<std::uint8_t, 8> marker{27, 0, 4, 0, 15, 0, 0, 0};
    const auto tag_at = std::search(journal.begin(), journal.end(), marker.begin(), marker.end());
    expect(tag_at != journal.end(), "live movement in an off battle identifies the new parking rules");
    if (tag_at != journal.end()) {
        // Recover a value 3 battle with live edits. Once resumed, even a
        // tick with only an ordinary move must retain the turn transition.
        tag_at[4] = 3;
        const auto side = tactical::parse_replay(journal).value();
        for (const int version : {3, 10, 11, 12, 13}) {
            auto fixture = side;
            fixture.setup.space_fleet_grouping = version == 10 || version == 12;
            fixture.setup.circle_parking = version == 12;
            if (version >= 12) fixture.parking_transition = 1;
            if (version != 3) fixture.turn_transition = 5;
            auto current = tactical::TacticalSession::from_replay(fixture, sensors, {}, table).value();
            for (int i = 0; i < 6; ++i) (void)current.step(executor).value();
            if (version == 3) {
                auto restored = tactical::TacticalSession::from_replay(fixture, sensors, {}, table).value();
                expect(static_cast<bool>(restored.load_checkpoint_state(current.save_checkpoint_state().value())),
                    "a value 3 battle with movement edits resumes");
                current = std::move(restored);
            }
            expect(static_cast<bool>(current.submit({{7, 1, 0}, {1}, tactical::MovePayload{at(500, 0, 0)}})),
                "submit a normal move after the transition");
            (void)current.step(executor).value();
            (void)current.step(executor).value();
            const auto fragment = current.record_last_tick();
            const auto encoded = tactical::write_replay(fragment);
            expect(encoded && fragment.commands.size() == 1 && fragment.turn_transition == (version == 3 ? 6U : 5U)
                && tactical::parse_replay(encoded.value()).value() == fragment, "ordinary last-tick move retains the turn transition");
        }
        journal.erase(tag_at, tag_at + 8);
        journal[10] -= 8;
        --journal[104];
        auto legacy = tactical::parse_replay(journal);
        expect(legacy && tactical::write_replay(legacy.value()).value() == journal, "untagged kit.8 log round trips");
        if (legacy) {
            auto original = tactical::TacticalSession::from_replay(legacy.value(), sensors, {}, table).value();
            for (int i = 0; i < 6; ++i) (void)original.step(executor).value();
            expect(original.space_movement_rules().parking_room && original.space_movement_rules().sides == units(1),
                "untagged live enable plays with circles");
            auto resumed = tactical::TacticalSession::from_replay(legacy.value(), sensors, {}, table).value();
            auto early = tactical::TacticalSession::from_replay(live, sensors, {}, table).value();
            for (int i = 0; i < 6; ++i) (void)early.step(executor).value();
            const auto early_save = early.save_checkpoint_state().value();
            auto untagged = tactical::TacticalSession::from_replay(legacy.value(), sensors, {}, table).value();
            expect(untagged.load_checkpoint_state(early_save) && untagged.record() == early.record()
                && untagged.save_checkpoint_state().value() == early_save, "the side layout bit disambiguates early untagged saves");
            const auto state = original.save_checkpoint_state().value();
            expect(resumed.load_checkpoint_state(state) && resumed.save_checkpoint_state().value() == state,
                "old live movement fields restore exactly");
            (void)resumed.step(executor).value();
            expect(resumed.space_movement_rules().sides == initial.sides, "live-enabled save adopts side room");
            const auto log = tactical::parse_replay(tactical::write_replay(resumed.record()).value()).value();
            auto playback = tactical::TacticalSession::from_replay(log, sensors, {}, table).value();
            for (int i = 0; i < 7; ++i) (void)playback.step(executor).value();
            expect(playback.state_sha256() == resumed.state_sha256(), "live migration plays at its recorded tick");
        }
    }
    replay.setup.space_fleet_grouping = true;
    auto old = tactical::write_replay(replay);
    if (old) {
        const std::array<std::uint8_t, 8> tag{27, 0, 4, 0, 14, 0, 0, 0};
        auto& data = old.value();
        const auto at_tag = std::search(data.begin(), data.end(), tag.begin(), tag.end());
        expect(at_tag != data.end(), "fleet turns write version fourteen");
        if (at_tag != data.end()) {
            at_tag[4] = 1;
            const auto legacy = tactical::parse_replay(data);
            expect(legacy && legacy.value().setup.circle_parking, "a circle-only fleet replay keeps circles");
        }
    } else expect(false, "fleet replay encodes");
    replay.commands.front().payload = edit(Part::minturnspeed, 0);
    expect(!tactical::write_replay(replay), "the journal refuses out-of-range movement values");
}

void test_fleet_replan() {
    // At half width the first 400-unit step becomes 200, exactly the
    // other ship's destination. Only the leading ship changes speed.
    auto initial = setup({{1, corvette_type, 1, at(-1800, 0, 0), yaw(0), {}},
                          {2, corvette_type, 1, at(-2000, 0, 0), yaw(0), {}},
                          {3, frigate_type, 1, at(0, 1500, 0), yaw(0), {}}});
    initial.space_fleet_grouping = initial.debug_permitted = true;
    tactical::AbilityProfile boost;
    boost.kind = tactical::AbilityKind::turbo;
    boost.expiration_frames = 600;
    boost.recharge_frames = 1500;
    boost.modifiers.speed = units(2);
    tactical::AbilityTable abilities;
    abilities.profiles = {{corvette_type, {boost}, false}};
    abilities.humans = abilities.autofire_defaults = {1};
    for (const unsigned budget : {1U, 100000U}) {
        auto table = foc_table();
        table.avoidance->destination_search_increment = units(400);
        table.avoidance->search_budget = budget;
        table.avoidance->search_slice = 1;
        table.footprints.front().hull_sweep = units(100);
        table.footprints.front().hull_side = units(50);
        auto& blocker = table.footprints.back();
        blocker.layer = tactical::SpaceLayer::corvette;
        blocker.x_extent = blocker.y_extent = units(10);
        blocker.hull_sweep = units(40);
        auto created = tactical::TacticalSession::create(initial, {}, {}, table, {}, {}, {}, abilities);
        expect(static_cast<bool>(created), "fleet speed session created");
        if (!created) return;
        auto& session = created.value();
        tactical::PlayerCommand sides{{0, 1, 0}, {}, tactical::BattleCheatPayload{tactical::BattleCheatKind::movement,
            static_cast<std::uint32_t>(tactical::MovementPart::sides), Fixed::scale / 2}};
        sides.debug = true;
        expect(session.submit(sides)
            && session.submit({{1, 1, 1}, {1, 2}, tactical::MovePayload{at(-100, 0, 0), false, false, units(0)}})
            && session.submit({{12, 1, 2}, {3}, tactical::ScriptTeleportPositionPayload{at(0, 0, 0)}})
            && session.submit({{15, 1, 3}, {1}, tactical::AbilityPayload{tactical::AbilityKind::turbo,
                tactical::AbilityAction::activate}}), "fleet replan orders submit");
        const eawr::sim::InlineExecutor executor;
        bool sliced = false;
        for (unsigned tick = 0; tick < 32; ++tick) {
            const auto step = session.step(executor);
            expect(static_cast<bool>(step), "speed change steps");
            if (!step) return;
            if (tick >= 15 && !sliced && session.sliced_searches().searches) {
                sliced = true;
                const auto saved = session.save_checkpoint_state();
                expect(saved && session.load_checkpoint_state(saved.value()), "speed replan restores in flight");
            }
        }
        const auto a = session.motion_state(1), b = session.motion_state(2);
        expect(sliced == (budget == 1) && a && b && !a->nodes.empty() && !b->nodes.empty()
            && a->start_tick > b->start_tick && near(b->target, at(-200, 0, 0), units(1))
            && distance(a->nodes.back().position, b->nodes.back().position) >= units(100)
            && distance(a->nodes.back().position, at(0, 0, 0)) >= units(70),
            "speed replan keeps its fleet reservations without restarting the other ship");
    }
}

void test_closed_fleet() {
    // No in-bounds point clears even one full beam. The circle planner
    // still flies to the clamped point. All repairs complete at the common landing.
    auto table = foc_table();
    table.avoidance->search_budget = 1;
    table.footprints.front().hull_sweep = units(3500);
    auto initial = setup({{1, corvette_type, 1, at(600, 0, 0), yaw(180), {}},
                          {2, corvette_type, 1, at(900, 0, 0), yaw(180), {}},
                          {3, corvette_type, 1, at(1200, 0, 0), yaw(180), {}}});
    initial.space_fleet_grouping = true;
    tactical::MapBox box;
    box.move_bounds = tactical::MoveBounds{units(-1000), units(-200), units(1300), units(200)};
    const eawr::sim::InlineExecutor executor;
    std::vector<Vec3> targets;
    for (const bool circle : {true, false}) {
        initial.circle_parking = circle;
        auto created = tactical::TacticalSession::create(initial, {}, {}, table, {}, {}, {}, {}, {}, box);
        expect(static_cast<bool>(created), "closed fleet starts");
        if (!created) return;
        auto& session = created.value();
        expect(static_cast<bool>(session.submit({{1, 1, 0}, {1, 2, 3},
            tactical::MovePayload{at(-1000, 0, 0), false, false, units(180)}})), "closed fleet move submits");
        for (unsigned tick = 0; tick < 145; ++tick) {
            const auto step = session.step(executor);
            expect(static_cast<bool>(step), "closed fleet advances");
            if (!step) return;
            if (tick == 1 + table.avoidance->search_delay && !circle) {
                const auto saved = session.save_checkpoint_state();
                expect(saved && session.load_checkpoint_state(saved.value()), "a closed fleet saves immediately after landing");
            }
        }
        for (const auto id : {1U, 2U, 3U}) {
            const auto path = session.motion_state(id);
            expect(path && !path->nodes.empty() && path->start_tick == 2 + table.avoidance->search_delay,
                "every ship moves without restarting after the retry interval");
            if (!path || path->nodes.empty()) return;
            if (circle) targets.push_back(path->target);
            else expect(path->target == targets[id - 1], "closed repair uses the original full-circle destination");
        }
    }
}

void test_fleet_pad() {
    // Mixed hulls, no hand-supplied places. The map forces the fleet
    // to bend below a pad before returning to a close pair of endpoints.
    auto table = foc_table();
    auto& large = table.footprints.front();
    large.hull_sweep = units(100);
    large.hull_side = units(50);
    auto& small = table.footprints.back();
    small.layer = tactical::SpaceLayer::corvette;
    small.x_extent = small.y_extent = units(28);
    small.radius = units(40);
    small.hull_sweep = units(80);
    small.hull_side = units(55);
    table.footprints.push_back({.type_id = 9001, .layer = tactical::SpaceLayer::static_object,
        .radius = decimal("206.25"), .obstacle = true});
    auto initial = setup({{1, corvette_type, 1, at(-1800, 0, 0), yaw(0), {}},
                          {2, frigate_type, 1, at(-1800, 110, 0), yaw(0), {}},
                          {3, 9001, 1, at(-600, 0, 0), yaw(0), {}}});
    initial.space_fleet_grouping = initial.debug_permitted = true;
    tactical::MapBox box;
    box.move_bounds = tactical::MoveBounds{units(-5000), units(-5000), units(5000), units(120)};
    auto created = tactical::TacticalSession::create(initial, {}, {}, table, {}, {}, {}, {}, {}, box);
    expect(static_cast<bool>(created), "mixed pad session starts");
    if (!created) return;
    auto& session = created.value();
    tactical::PlayerCommand sides{{0, 1, 0}, {}, tactical::BattleCheatPayload{tactical::BattleCheatKind::movement,
        static_cast<std::uint32_t>(tactical::MovementPart::sides), Fixed::scale / 2}};
    sides.debug = true;
    expect(session.submit(sides) && session.submit({{1, 1, 1}, {1, 2}, tactical::MovePayload{at(0, 55, 0)}}),
        "mixed pad fleet ordered");
    const eawr::sim::InlineExecutor executor;
    for (unsigned tick = 0; tick < 1800; ++tick) {
        const auto step = session.step(executor);
        expect(static_cast<bool>(step), "mixed pad move steps");
        if (!step) return;
    }
    const auto a = session.unit_state(1), b = session.unit_state(2);
    if (!a || !b) { expect(false, "both pad ships survive"); return; }
    const auto radians = [](const auto& ship) {
        return static_cast<double>(tactical::yaw_degrees(ship.rotation).value().raw()) / Fixed::scale * std::acos(-1.0) / 180;
    };
    const auto first = radians(*a), second = radians(*b);
    const auto dx = static_cast<double>(a->position.x.raw() - b->position.x.raw()) / Fixed::scale;
    const auto dy = static_cast<double>(a->position.y.raw() - b->position.y.raw()) / Fixed::scale;
    bool clear = false;
    for (const auto angle : {first, second, first + std::acos(-1.0) / 2, second + std::acos(-1.0) / 2}) {
        const auto projection = [](double delta, double length, double beam) {
            return length * std::abs(std::cos(delta)) + beam * std::abs(std::sin(delta));
        };
        clear |= std::abs(dx * std::cos(angle) + dy * std::sin(angle)) >=
            projection(first - angle, 86, 50) + projection(second - angle, 58, 55);
    }
    const auto left = session.motion_state(1), right = session.motion_state(2);
    expect(a->position.x > units(-500) && b->position.x > units(-500) && clear
        && left && right && left->kind == tactical::MotionKind::none
        && right->kind == tactical::MotionKind::none, "mixed hulls separate at rest beyond the pad");
}

void test_fleet_edge() {
    // All three offsets clamp to the low edge or just inside it. The two
    // leftmost ships would otherwise receive identical frozen destinations.
    auto table = foc_table();
    table.avoidance->search_slice = 1;
    table.footprints.front().hull_sweep = units(100);
    table.footprints.front().hull_side = units(50);
    auto initial = setup({{1, corvette_type, 1, at(600, 0, 0), yaw(180), {}},
                          {2, corvette_type, 1, at(900, 0, 0), yaw(180), {}},
                          {3, corvette_type, 1, at(1200, 0, 0), yaw(180), {}}});
    initial.space_fleet_grouping = true;
    tactical::MapBox box;
    box.move_bounds = tactical::MoveBounds{units(-1000), units(-3000), units(3000), units(3000)};
    std::vector<std::string> reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto created = tactical::TacticalSession::create(initial, {}, {}, table, {}, {}, {}, {}, {}, box);
        expect(static_cast<bool>(created), "fleet edge session starts");
        if (!created) return;
        auto& session = created.value();
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        expect(static_cast<bool>(session.submit({{1, 1, 0}, {1, 2, 3},
            tactical::MovePayload{at(-1000, 0, 0), false, false, units(180)}})), "fleet edge move accepted");
        std::vector<std::string> hashes;
        for (unsigned tick = 0; tick < 12; ++tick) {
            const auto step = session.step(executor);
            expect(static_cast<bool>(step), "fleet edge move steps");
            if (!step) return;
            hashes.push_back(step.value().state_sha256);
            if (tick == 2 && workers != 1) {
                const auto saved = session.save_checkpoint_state();
                expect(session.sliced_searches().searches == 3 && saved && session.load_checkpoint_state(saved.value()),
                    "all three fleet searches resume before reconciliation");
            }
        }
        if (workers == 1) reference = hashes;
        else expect(hashes == reference, "restored fleet places agree on every worker count");
        std::vector<Vec3> places;
        for (const auto id : {1U, 2U, 3U}) {
            const auto plan = session.motion_state(id);
            expect(plan && !plan->nodes.empty(), "each edge ship gets an open place");
            if (!plan || plan->nodes.empty()) continue;
            const auto point = plan->nodes.back().position;
            for (const auto& other : places)
                expect(distance(point, other) >= units(130), "fleet destinations clear both beams at the edge");
            places.push_back(point);
        }
    }
}

void test_pass_intervals() {
    // At every multiple of eight frames the centres are at least eight units
    // apart. They coincide four ticks into the first interval.
    const auto straight = [](int x, int speed) {
        tactical::MotionState route;
        route.kind = tactical::MotionKind::path;
        route.start_position = at(x, 0, 0);
        route.start_speed = units(speed);
        route.target = at(x + 1024 * speed, 0, 0);
        route.nodes = {{{}, route.start_position, {}, route.start_speed},
                       {units(1024), route.target, {}, route.start_speed}};
        return route;
    };
    auto rear = straight(0, 3), front = straight(8, 1);
    const tactical::MotionProfile limits{corvette_type, units(4), units(1), units(1), units(5), units(1)};
    const Vec2 hull{units(1), units(1)};
    std::vector<tactical::FleetPass> group{{1, &rear, limits, tactical::SpaceLayer::corvette, {}, hull, units(2)},
        {2, &front, limits, tactical::SpaceLayer::corvette, {}, hull, units(2)}};
    const eawr::sim::InlineExecutor executor;
    tactical::FleetPassBudget budget;
    budget.remaining = 2;
    const auto dropped = tactical::fleet_pass(executor, group, {}, {}, &budget);
    expect(dropped && !dropped.value() && budget.remaining == 0 && rear == straight(0, 3) && front == straight(8, 1),
        "a tick with no work left keeps the searched paths");
    budget = {};
    const auto checked = tactical::fleet_pass(executor, group, {}, {}, &budget);
    expect(checked && budget.contacts == 1, "the pass sees contact at tick four between the old samples");
    rear = straight(0, 2);
    rear.target = at(255, 0, 0);
    rear.nodes = {{{}, {}, {}, units(2)}, {units(127), at(254, 0, 0), {}, units(2)},
                  {units(128), rear.target, {}, {}}};
    front = straight(0, 1);
    front.start_position = at(0, -140, 0);
    front.target = at(0, 116, 0);
    front.start_position.x = front.target.x = decimal("252.5");
    front.start_yaw = units(90);
    front.nodes = {{{}, front.start_position, units(90), units(1)},
                   {units(256), front.target, units(90), units(1)}};
    group.front().limits.deceleration = units(2);
    budget = {};
    const auto waiting = tactical::fleet_pass(executor, group, {}, {}, &budget);
    expect(waiting && budget.contacts == 1, "the waiting hull stays at x=254 when the other ship passes at tick 140");
    const auto remaining = budget.remaining;
    group.resize(1024);
    const auto oversized = tactical::fleet_pass(executor, group, {}, {}, &budget);
    expect(oversized && !oversized.value() && budget.remaining == remaining, "a 1024-ship group skips passing before scanning");
}

void test_fleet_move() {
    test_pass_intervals();
    test_closed_fleet();
    {
        // Three groups reverse together in flight. The third is cancelled
        // while it waits for the second to begin searching.
        tactical::TacticalReplay queued;
        queued.setup = setup({});
        queued.setup.space_fleet_grouping = true;
        queued.final_tick_count = 55;
        for (unsigned g = 0; g < 3; ++g) {
            const int y = 1600 * static_cast<int>(g) - 1600;
            const auto id = 2 * g + 1;
            queued.setup.units.push_back({id, corvette_type, 1, at(0, y - 70, 0), yaw(0), {}});
            queued.setup.units.push_back({id + 1, corvette_type, 1, at(0, y + 70, 0), yaw(0), {}});
            queued.commands.push_back({{1, 1, g}, {id, id + 1}, tactical::MovePayload{at(2000, y, 0)}});
        }
        for (unsigned g = 0; g < 3; ++g)
            queued.commands.push_back({{30, 1, g}, {2 * g + 1, 2 * g + 2},
                tactical::MovePayload{at(-2000, 1600 * static_cast<int>(g) - 1600, 0)}});
        queued.commands.push_back({{31, 1, 0}, {5, 6}, tactical::StopPayload{}});
        const auto first = run(queued, 1, false);
        if (!first) { expect(false, "waiting turns start"); return; }
        const auto& plans = first->motion_at_40;
        expect(plans[0] && plans[2] && plans[0]->start_tick + 1 == plans[2]->start_tick
            && plans[0]->target.x < Fixed{} && plans[2]->target.x < Fixed{}
            && (!plans[4] || plans[4]->kind != tactical::MotionKind::path || plans[4]->target.x >= Fixed{}),
            "turn groups start in order and a stop replaces the last wait");
        for (unsigned tick = 30; tick <= 32; ++tick) {
            const auto* a = unit_of(first->units[tick - 1], 3);
            const auto* b = unit_of(first->units[tick], 3);
            expect(a && b && a->position.x < b->position.x, "waiting ships keep moving forward");
        }
        for (const auto workers : {2U, 4U, 8U}) {
            const auto other = run(queued, workers, true);
            expect(other && other->hashes == first->hashes, "turn queue is independent of workers and storage order");
        }
        auto resumed = tactical::TacticalSession::from_replay(queued, {}, {}, foc_table()).value();
        const eawr::sim::InlineExecutor inline_executor;
        for (unsigned tick = 0; tick < queued.final_tick_count; ++tick) {
            const auto result = resumed.step(inline_executor);
            expect(result && result.value().state_sha256 == first->hashes[tick], "turn wait resumes exactly");
            if (tick == 30) {
                const auto save = resumed.save_checkpoint_state();
                expect(save && resumed.load_checkpoint_state(save.value()), "turn queue saves before dispatch");
            }
        }
    }
    test_fleet_pad();
    test_fleet_replan();
    test_fleet_edge();
    test_movement_commands();
    tactical::SpaceMovementRules rules;
    rules.formation_turns = true;
    std::vector<tactical::FormationMember> line;
    for (int index = 0; index < 3; ++index) {
        auto ship = member(static_cast<eawr::sim::EntityId>(index + 1), corvette_type, at(0, (index - 1) * 100, 0));
        ship.hull = {units(40), units(20)};
        ship.occupation_radius = units(60);
        line.push_back(ship);
    }
    {
        // DEV-66: two columns, lanes 200 apart, ids 1-3 and 4-6 from rear to front.
        std::vector<tactical::FormationMember> pair;
        for (int i = 0; i < 6; ++i) {
            auto ship = line.front();
            ship.entity = static_cast<eawr::sim::EntityId>(i + 1);
            ship.type_id = corvette_type;
            ship.position = at((i % 3 - 1) * 150, i < 3 ? -100 : 100, 0);
            pair.push_back(ship);
        }
        const auto places = [](const std::vector<tactical::FormationMember>& ships) {
            std::vector<std::pair<std::int64_t, std::int64_t>> result;
            for (const auto& ship : ships) result.emplace_back(ship.offset.x.raw(), ship.offset.y.raw());
            std::sort(result.begin(), result.end());
            return result;
        };
        const auto turn = [&](std::vector<tactical::FormationMember> ships, int degrees = 180) {
            const auto angle = tactical::fleet_layout(ships, at(-2000, 0, 0), {}, units(degrees), rules);
            expect(angle.has_value(), "the columns keep their formation");
            return ships;
        };
        const auto along = [](const std::vector<tactical::FormationMember>& ships, std::array<int, 6> x, const char* what) {
            bool same = ships.size() == x.size();
            for (std::size_t i = 0; same && i < x.size(); ++i)
                same = near(ships[i].offset.x, units(x[i]), decimal("0.01"));
            expect(same, what);
        };
        constexpr std::array<int, 6> kept{-150, 0, 150, -150, 0, 150};
        constexpr std::array<int, 6> traded{150, 0, -150, 150, 0, -150};
        auto untyped = pair;
        for (auto& ship : untyped) ship.type_id = {};
        along(turn(untyped), kept, "without types every ship keeps its own place");
        along(turn(pair), traded, "equal ships in a column trade fore and aft");
        expect(places(turn(pair)) == places(turn(untyped)), "the exchange leaves the set of places alone");
        along(turn(pair, 135), kept, "a wheel never exchanges places");
        auto mixed = pair;
        mixed[4].type_id = frigate_type;
        along(turn(mixed), kept, "one mixed column keeps every column in place");
        auto alone = pair;
        alone.push_back(pair.front());
        alone.back().entity = 7;
        alone.back().type_id = frigate_type;
        alone.back().position = at(0, 300, 0);
        const auto beside = turn(alone);
        expect(near(beside[0].offset.x, units(150), decimal("0.01")) && near(beside[3].offset.x, units(150), decimal("0.01"))
            && near(beside[6].offset.x, units(0), decimal("0.01")), "a ship alone in its column blocks no exchange");
        for (const int shift : {4, 8}) {
            auto crooked = pair;
            crooked[0].position.y = units(-100 + shift);
            const auto turned = turn(crooked);
            auto same = crooked;
            for (auto& ship : same) ship.type_id = {};
            expect(places(turned) == places(turn(same))
                && near(turned[0].offset.x, units(shift == 4 ? 150 : -150), decimal("0.01")),
                "a column bent by more than a quarter of a half width keeps every ship in place");
        }
        for (const std::size_t slow : {0U, 2U}) {
            auto damaged = pair;
            damaged[slow].max_speed = units(1);
            for (std::size_t i = 0; i < damaged.size(); ++i) if (i != slow) damaged[i].max_speed = units(3);
            // Either end: ship 0 would be sent farther by an exchange, ship 2 less far.
            along(turn(damaged), kept, "a column with a slowed ship keeps every column in place");
        }
        auto west = pair;
        const auto heading = tactical::fleet_layout(west, at(-2000, 0, 0), {}, units(180), rules);
        const auto before = places(west);
        auto again = west;
        const auto repeated = tactical::fleet_layout(again, at(-3000, 0, 0), heading, units(180), rules);
        expect(repeated && places(again) == before && again[0].offset == west[0].offset,
            "a repeated order exchanges nothing");
        auto tied = west;
        for (auto& ship : tied) ship.position = at(-2000, 0, 0);
        const auto east = tactical::fleet_layout(tied, at(2000, 0, 0), heading, units(0), rules);
        expect(east && tied[0].offset.x < tied[1].offset.x && tied[1].offset.x < tied[2].offset.x,
            "ships level with each other are ranked by entity id");
        for (auto& ship : west) ship.position = tactical::fleet_destination(at(-2000, 0, 0), ship.offset, units(180));
        west.erase(west.begin() + 1);
        const auto back = tactical::fleet_layout(west, at(2000, 0, 0), heading, units(0), rules);
        expect(back && near(west[0].offset.x, units(-150), decimal("0.01"))
            && near(west[1].offset.x, units(150), decimal("0.01")), "two about-faces restore the column after a loss");
    }
    const auto layout = [&](const Vec3 click, const std::optional<Fixed> facing, const Vec3 last) {
        auto ships = line;
        const auto angle = tactical::fleet_layout(ships, click, {}, facing, rules);
        expect(angle && near(tactical::fleet_destination(click, ships.back().offset, *angle), last, decimal("0.01")),
            "a line stays across the heading and a short correction keeps the layout");
    };
    layout(at(1000, 0, 0), {}, at(1000, 100, 0));
    layout(at(0, 1000, 0), {}, at(-100, 1000, 0));
    layout(at(-1000, 0, 0), {}, at(-1000, 100, 0));
    for (const int side : {-1, 1}) {
        for (const int degrees : {0, 90, 134, 135, 136, 180}) {
            auto ships = line;
            ships.front().position.x = units(-50);
            ships.back().position.x = units(50);
            const auto click = at(1000, 0, 0);
            auto front = tactical::fleet_layout(ships, click, {}, units(side * degrees), rules);
            const int sign = degrees > 135 ? -1 : 1;
            expect(front && ships.back().offset == Vec2{units(50), units(sign * 100)},
                "given facing mirrors only across the heading beyond 135 degrees");
            ships.erase(ships.begin() + 1);
            front = tactical::fleet_layout(ships, click, front, units(0), rules);
            expect(front && ships.back().offset == Vec2{units(50), units(100)},
                "survivors reverse twice without changing places");
        }
        auto ships = line;
        const auto diagonal = tactical::fleet_layout(ships, at(-1000, side * 1000, 0), {}, {}, rules);
        expect(diagonal && *diagonal == units(side * 135) && ships.back().offset.y == units(100),
            "an exact diagonal bearing wheels");
        std::optional<Fixed> front;
        for (int i = 1; i <= 12; ++i) {
            front = tactical::fleet_layout(ships, at(0, 0, 0), front, units(side * (135 * i % 360)), rules);
            expect(front && ships.back().offset.y == units(100), "repeated 135 degree turns always wheel");
        }
    }
    layout(at(1000, 0, 0), units(90), at(900, 0, 0));
    layout(at(0, 50, 0), {}, at(0, 150, 0));
    rules.formation_turns = false;
    layout(at(-1000, 0, 0), units(180), at(-1000, 100, 0));
    layout(at(0, 1000, 0), {}, at(0, 1100, 0));
    rules.formation_turns = true;
    line[1].yaw = units(120);
    line[2].yaw = units(-120);
    layout(at(0, 1000, 0), {}, at(0, 1100, 0));
    line[1].yaw = line[2].yaw = {};
    line[1].layer = tactical::SpaceLayer::frigate;
    layout(at(0, 1000, 0), {}, at(-100, 1000, 0));
    auto tight = line;
    tight[1].layer = tight[0].layer;
    tight[0].position.y = units(-10);
    tight[2].position.y = units(10);
    const auto ahead = tactical::fleet_layout(tight, at(1000, 0, 0), {}, {}, rules);
    expect(ahead && near(tight.front().offset.y, units(-40), decimal("0.01"))
        && near(tight.back().offset.y, units(40), decimal("0.01")), "one common expansion just separates the hulls");
    tight.front().position.y = units(-2000);
    expect(!tactical::fleet_layout(tight, at(1000, 0, 0), {}, {}, rules), "a scattered selection gathers");
    auto memory = tactical::fleet_layout(line, at(1000, 0, 0), {}, {}, rules);
    line.erase(line.begin() + 1);
    for (int i = 0; i < 10; ++i) {
        line.front().position = at(i * 10, i * 5, 0);
        memory = tactical::fleet_layout(line, at(0, 2000, 0), memory, units(90), rules);
        expect(memory && near(line.front().offset.y, units(-100), decimal("0.01"))
            && near(line.back().offset.y, units(100), decimal("0.01")), "survivors remember both offsets on rapid orders");
    }

    auto table = foc_table();
    table.rules.max_waypoints = 4;
    {
        auto models = table;
        auto& body = models.footprints.front();
        body.x_extent = body.y_extent = units(100);
        const Vec2 planning{units(100), units(100)};
        expect(tactical::fleet_hull(models, body) == planning, "ships without model bounds keep the planning size");
        auto& boxes = models.route_boxes[body.type_id];
        boxes.fill(planning);
        boxes[static_cast<std::size_t>(tactical::SpaceRouteBox::always)] = {units(2443), units(500)};
        auto column = line;
        column[0].position = at(-500, 0, 0);
        column[1].position = at(500, 0, 0);
        for (auto& ship : column) {
            ship.hull = tactical::fleet_hull(models, body);
            ship.occupation_radius = units(2664);
        }
        const auto angle = tactical::fleet_layout(column, at(0, 8000, 0), {}, {}, rules);
        expect(angle && near(column[0].offset.x, units(-2443), decimal("0.01"))
            && near(column[1].offset.x, units(2443), decimal("0.01")),
            "a 200 by 200 planning box cannot let two 4886 long model hulls overlap");
    }
    {
        auto body = table.footprints.front();
        body.parking_room = units(60);
        tactical::CollisionWorld world{90, {}, nullptr};
        const auto plan = [&](Vec3 target) {
            return tactical::plan_space_move(table, table.profiles.front(), body, world, 1, 0,
                at(0, 0, 0), {}, {}, target);
        };
        const auto goal = at(2000, 0, 0);
        const auto alone = plan(goal);
        tactical::TrackingLayerView layer;
        const Vec2 middle{units(1000), {}};
        const Vec2 end{goal.x, goal.y};
        tactical::TrackedLeaf peer{2, middle, middle, {units(1), {}}, units(100), units(100),
            units(100), tactical::collision_static, units(120)};
        layer.windows.assign(45, {peer});
        world.layers[2] = &layer;
        world.fleet = {1, 2};
        world.ignore_fleet_in_transit = true;
        const auto crossing = plan(goal);
        expect(alone && crossing && crossing.value() == alone.value(), "a member crossing the route is ignored");
        peer.start = peer.end = end;
        layer.windows.assign(45, {peer});
        const auto together = plan(goal);
        expect(together && together.value().target == goal, "a member at the endpoint does not displace a slot");
        world.fleet = {1};
        const auto outside = plan(goal);
        const auto clear = plan(at(2000, 500, 0));
        expect(outside && outside.value().target != goal && clear && clear.value().target == at(2000, 500, 0),
            "an outsider displaces only the blocked slot");
    }
    table.avoidance->search_slice = 1;
    tactical::TacticalReplay replay;
    replay.setup = setup({{1, corvette_type, 1, at(0, -100, 0), yaw(0), {}},
                          {2, frigate_type, 1, at(0, 100, 0), yaw(0), {}}});
    replay.setup.space_fleet_grouping = true;
    replay.final_tick_count = 2400;
    replay.commands = {{{1, 1, 0}, {1, 2}, tactical::MovePayload{at(-1000, 0, 0)}},
                       {{2, 1, 0}, {1, 2}, tactical::MovePayload{at(-1000, 1000, 0), false, true, units(90)}},
                       {{3, 1, 0}, {1, 2}, tactical::MovePayload{at(0, 1000, 0), false, true, units(0)}}};
    // Value 6 was recorded before equal ships exchanged places: a column keeps every ship in its
    // own place, also after a save. Value 14 exchanges the two ships of the column.
    {
        auto column = replay;
        column.setup = setup({{1, corvette_type, 1, at(-100, 0, 0), yaw(0), {}},
                              {2, corvette_type, 1, at(100, 0, 0), yaw(0), {}}});
        column.setup.space_fleet_grouping = true;
        column.commands.resize(1);
        column.final_tick_count = 45;
        for (const bool exchange : {false, true}) {
            column.setup.legacy_fleet_places = !exchange;
            const auto wire = tactical::write_replay(column).value();
            const std::array<std::uint8_t, 8> tag{27, 0, 4, 0, static_cast<std::uint8_t>(exchange ? 14 : 6), 0, 0, 0};
            expect(std::search(wire.begin(), wire.end(), tag.begin(), tag.end()) != wire.end(),
                "the exchange has its own recording value");
            const auto decoded = tactical::parse_replay(wire).value();
            expect(decoded.setup.legacy_fleet_places == !exchange, "the recording keeps the exchange rule");
            const auto trace = run(decoded, 1, false, table);
            const auto rear = at(exchange ? -1100 : -900, 0, 0), front = at(exchange ? -900 : -1100, 0, 0);
            expect(trace && trace->motion_at_40.size() >= 2 && trace->motion_at_40[0] && trace->motion_at_40[1]
                && near(trace->motion_at_40[0]->target, rear, units(1))
                && near(trace->motion_at_40[1]->target, front, units(1)), "only the new value exchanges the column");
            auto source = tactical::TacticalSession::from_replay(decoded, {}, {}, table).value();
            auto resumed = tactical::TacticalSession::from_replay(decoded, {}, {}, table).value();
            const eawr::sim::InlineExecutor executor;
            (void)source.step(executor).value();
            expect(static_cast<bool>(resumed.load_checkpoint_state(source.save_checkpoint_state().value())),
                "a column saved before its turn resumes");
            for (unsigned tick = 1; tick < 45; ++tick) {
                (void)source.step(executor).value();
                (void)resumed.step(executor).value();
            }
            expect(resumed.state_sha256() == source.state_sha256()
                && resumed.record().setup.legacy_fleet_places != exchange,
                "a resumed battle keeps its exchange rule");
        }
    }
    // Kit 0.3.16-preview.2.kit.8 and Preview 3 both wrote extension 27
    // value 1. Its turn must wheel even when the new rule would mirror.
    {
        auto turnaround = replay;
        turnaround.commands.resize(1);
        turnaround.final_tick_count = 45;
        for (const int version : {1, 2, 4, 6, 8, 10, 12, 14, 16}) {
            const bool wheel = version <= 4;
            turnaround.setup.circle_parking = version == 1 || version == 4 || version == 8 || version == 12
                || version == 16;
            turnaround.setup.legacy_fleet_wheel = version == 2 || version == 4 || version == 10 || version == 12;
            turnaround.setup.legacy_fleet_places = version > 1 && version < 14;
            turnaround.parking_transition = turnaround.setup.circle_parking && version != 1
                ? std::optional<std::uint64_t>{0} : std::nullopt;
            turnaround.turn_transition = version == 10 || version == 12 ? std::optional<std::uint64_t>{1} : std::nullopt;
            const auto wire = tactical::write_replay(turnaround).value();
            const auto decoded = tactical::parse_replay(wire).value();
            expect(tactical::write_replay(decoded).value() == wire, "legacy wheel and resumed turns preserve their tags");
            if (version == 2 || version == 4) {
                auto source = tactical::TacticalSession::from_replay(decoded, {}, {}, table).value();
                const eawr::sim::InlineExecutor executor;
                (void)source.step(executor).value();
                auto resumed = tactical::TacticalSession::from_replay(decoded, {}, {}, table).value();
                expect(static_cast<bool>(resumed.load_checkpoint_state(source.save_checkpoint_state().value())),
                    "a side-parking save still loads");
                for (unsigned tick = 1; tick < 45; ++tick) (void)resumed.step(executor).value();
                const auto journal = tactical::parse_replay(tactical::write_replay(resumed.record()).value()).value();
                const auto resumed_trace = run(journal, 1, false, table);
                expect(journal.turn_transition == 1 && resumed_trace && !resumed_trace->motion_at_40.empty()
                    && resumed_trace->motion_at_40[0]
                    && near(resumed_trace->motion_at_40[0]->target, at(-1000, -100, 0), units(1)),
                    "a save from main mirrors the next order and records the switch");
            }
            const auto trace = run(decoded, 1, false, table);
            expect(trace && trace->motion_at_40.size() >= 2 && trace->motion_at_40[0] && trace->motion_at_40[1]
                && near(trace->motion_at_40[0]->target, at(-1000, wheel ? 100 : -100, 0), units(1))
                && near(trace->motion_at_40[1]->target, at(-1000, wheel ? -100 : 100, 0), units(1)),
                "legacy turns wheel and new turns mirror after the recorded transition");
            for (const std::size_t workers : {2U, 4U, 8U}) {
                const auto again = run(decoded, workers, true, table);
                expect(trace && again && trace->hashes == again->hashes, "reversal playback agrees across worker counts");
            }
        }
    }
    // Before #13655 a route stored an optional CommandKey, two Q24 offsets, a Q24
    // heading and a bool. Check that exact wire image on both sides of PC-08.
    for (const auto resume : {2U, 10U}) {
        auto legacy = replay;
        legacy.setup.circle_parking = true;
        legacy.commands.resize(1);
        legacy.commands.front() = {{1, 1, 0}, {1, 2}, tactical::MovePayload{at(1000, 0, 0), false, false, units(0)}};
        legacy.final_tick_count = 45;
        auto before = tactical::TacticalSession::from_replay(legacy, {}, {}, table).value();
        const eawr::sim::InlineExecutor inline_executor;
        for (unsigned tick = 0; tick < resume; ++tick) expect(static_cast<bool>(before.step(inline_executor)), "legacy step");
        auto bytes = before.save_checkpoint_state().value();
        std::vector<std::uint8_t> route{1};
        const auto append = [&](std::uint64_t value, unsigned size) {
            for (unsigned i = 0; i < size; ++i) {
                route.push_back(static_cast<std::uint8_t>(value & 255U));
                value >>= 8U;
            }
        };
        append(1, 8);
        append(1, 4);
        append(0, 8);
        append(0, 8);
        append(static_cast<std::uint64_t>(units(-100).raw()), 8);
        append(0, 8);
        route.push_back(resume == 2 ? 1U : 0U);
        const auto found = std::search(bytes.begin(), bytes.end(), route.begin(), route.end());
        expect(found != bytes.end(), "legacy route has the exact Boolean pacing byte");
        if (found == bytes.end()) continue;
        auto loaded = tactical::TacticalSession::from_replay(legacy, {}, {}, table).value();
        expect(loaded.load_checkpoint_state(bytes) && loaded.save_checkpoint_state().value() == bytes,
            "old fleet state round trips unchanged");
        legacy.parking_transition = resume;
        const auto uninterrupted = run(legacy, 1, false, table);
        expect(uninterrupted.has_value(), "legacy reference with transition");
        if (uninterrupted) for (auto tick = resume; tick < legacy.final_tick_count; ++tick) {
            const auto step = loaded.step(inline_executor);
            expect(step && step.value().state_sha256 == uninterrupted->hashes[tick], "legacy fleet continuation");
        }
        found[static_cast<std::ptrdiff_t>(route.size() - 1)] = 4;
        const auto rejected = before.load_checkpoint_state(bytes);
        expect(!rejected && rejected.error().message.find("invalid fleet pacing") != std::string::npos,
            "unknown pacing fails with the field name");
    }
    const auto reference = run(replay, 1, false, table);
    expect(reference.has_value(), "a mixed fleet flies three legs");
    if (!reference) return;
    const auto& plans = reference->motion_at_40;
    expect(plans.size() >= 2 && plans[0] && plans[1] && !plans[0]->nodes.empty() && !plans[1]->nodes.empty()
        && plans[0]->start_tick == plans[1]->start_tick && near(plans[0]->nodes.back().frame, plans[1]->nodes.back().frame, units(30)),
        "the faster ship leaves and arrives with the slower ship");
    const auto& final_units = reference->units.back();
    expect(distance(final_units[0].position, at(0, 1100, 0)) < units(8)
        && distance(final_units[1].position, at(0, 900, 0)) < units(8), "two queued quarter turns keep the reversed offsets");
    for (const std::size_t workers : {2U, 4U, 8U}) {
        auto wider = table;
        wider.avoidance->search_slice = 100;
        auto again = run(replay, workers, true, wider);
        expect(again && again->hashes == reference->hashes, "fleet worker count and slice size preserve every hash");
    }
    auto session = tactical::TacticalSession::from_replay(replay, {}, {}, table);
    expect(static_cast<bool>(session), "fleet checkpoint session starts");
    if (!session) return;
    const eawr::sim::InlineExecutor executor;
    for (std::size_t tick = 0; tick < reference->hashes.size(); ++tick) {
        const auto step = session.value().step(executor);
        if (!step || step.value().state_sha256 != reference->hashes[tick]) {
            expect(false, "fleet checkpoint continues with the same hashes");
            break;
        }
        if (tick == 3 || tick == 80) {
            const auto saved = session.value().save_checkpoint_state();
            expect(saved && session.value().load_checkpoint_state(saved.value()), "fleet saves while searching and moving");
        }
    }
}

void test_turn_fallbacks() {
    auto table = foc_table();
    const auto& hull = table.footprints.front();
    auto limits = table.profiles.front();
    limits.max_speed = units(3);
    limits.acceleration = limits.deceleration = decimal("0.035");
    limits.rate_of_turn = decimal("0.055");
    limits.turning_floor = decimal("0.1");
    // At speed 3 a stop takes 128.57 units. A tight budget rules out circling
    // back, but the AV-17 braking step lands in the destination cell [104, 139).
    table.rules.expansion_distance = units(52);
    auto& rules = *table.avoidance;
    rules.failure_forward = {};
    rules.failure_expansions = units(1);
    rules.max_expansions = 3;
    const tactical::CollisionWorld world{90, {}, nullptr};
    const auto goal = at(112, 0, 0);
    tactical::PathSearchStats stats;
    const auto route = tactical::plan_space_move(table, limits, hull, world, 1, 0, {}, {}, units(3), goal, &stats);
    expect(route && route.value().kind == tactical::MotionKind::path && stats.tries == 6,
        "only the half-speed retry reaches the destination cell");
    if (!route || !stats.expansions) return;
    tactical::SlicedPathSearch search(table, limits, hull, world, 1, 0, {}, {}, units(3), goal);
    expect(!search.run(stats.expansions, &stats) && stats.tries == 6, "save during the one-speed retry");
    auto restored = tactical::SlicedPathSearch::from_checkpoint(table, search.checkpoint());
    expect(restored && restored.value().run(100) && restored.value().result()
        && restored.value().result().value() == route.value(), "restored retry preserves the entire route");

    // Exactly 64 units to brake. At the tangent boundary the scored and
    // stepped arcs round independently. Exercise both sides at several radii.
    limits.max_speed = units(2);
    limits.deceleration = decimal("0.03125");
    limits.turning_floor = units(1);
    bool used_fallback = false;
    for (int i = 1; i <= 16; ++i) {
        limits.rate_of_turn = Fixed::from_raw(i * one / 32);
        const auto target = at(-64, 0, 0);
        const auto path = tactical::plan_move(limits, table.rules, 7, {}, {}, units(2), target);
        auto legacy = limits;
        legacy.turning_floor = {};
        const auto original = tactical::plan_move(legacy, table.rules, 7, {}, {}, units(2), target);
        expect(path && path.value().kind == tactical::MotionKind::path, "a short final straight keeps the order");
        if (path && original && path.value() == original.value()) used_fallback = true;
    }
    expect(used_fallback, "a braking boundary reproduces the original plan");
}

// DEV-66. Closed-form open-space targets at 30 logical frames per second.
void test_slow_turns() {
    const auto table = foc_table();
    const auto& hull = table.footprints.front();
    auto limits = table.profiles.front();
    limits.turning_floor = decimal("0.1");
    tactical::CollisionWorld world{90, {}, nullptr};
    const auto plan = [&](Vec3 target, Fixed speed = {}, tactical::PathSearchStats* stats = nullptr) {
        return tactical::plan_space_move(table, limits, hull, world, 1, 0, {}, {}, speed, target, stats);
    };
    const auto check = [&](Vec3 goal, int seconds, int length) {
        const auto result = plan(goal);
        expect(result && result.value().nodes.size() >= 3, "the open turn reaches its destination");
        if (!result || result.value().nodes.size() < 3) return;
        const auto& route = result.value().nodes;
        std::int64_t traveled{};
        for (std::size_t i = 1; i < route.size(); ++i) {
            traveled += distance(route[i - 1].position, route[i].position).raw();
            expect(route[i].position != route[i - 1].position && route[i].frame > route[i - 1].frame,
                "every step advances without pivoting");
            if (i + 1 < route.size()) expect(route[i].speed.raw() > 0, "no stop inside a turn");
        }
        expect(route.back().speed == Fixed{} && route.back().position == goal, "the route stops at the goal");
        expect(near(route.back().frame, units(seconds * 30), Fixed::from_raw(units(seconds * 30).raw() / 20)),
            "turn time within five percent of tangent estimate");
        expect(near(Fixed::from_raw(traveled), units(length), Fixed::from_raw(units(length).raw() / 20)),
            "turn distance within five percent of tangent estimate");
    };
    const auto behind = at(-4000, 0, 0);
    const auto side = at(0, 4000, 0);
    limits.max_speed = decimal("1.68");
    limits.rate_of_turn = decimal("0.36");
    limits.acceleration = limits.deceleration = decimal("0.024");
    check(behind, 98, 4100);
    check(side, 86, 4200);
    limits.max_speed = units(3);
    limits.rate_of_turn = decimal("0.055");
    limits.acceleration = limits.deceleration = decimal("0.035");
    check(behind, 162, 5000);
    check(side, 101, 4500);
    const auto close = plan(at(39, 0, 0));
    expect(close && close.value().kind == tactical::MotionKind::none, "under forty units stays complete");
    const auto ahead = at(4000, 0, 0);
    const auto clear = plan(ahead);
    expect(clear && clear.value().nodes.size() >= 3
        && std::all_of(clear.value().nodes.begin(), clear.value().nodes.end(), [](const auto& node) {
            return node.yaw == Fixed{} && node.position.y == Fixed{};
        }), "straight ahead stays straight");
    tactical::TrackingLayerView layer;
    layer.windows.resize(45);
    // At frame 709.5 the ship has accelerated and covered 2000 units.
    layer.windows[7].push_back({2, {units(2000), units(-159)}, {units(2000), units(21)}, {{}, units(1)},
        units(50), units(50), units(50), tactical::collision_moving});
    world.layers[2] = &layer;
    tactical::PathSearchStats stats;
    const auto blocked = plan(ahead, {}, &stats);
    expect(blocked && clear && stats.narrow > 0 && blocked.value() != clear.value(),
        "crossing traffic on the accelerated straight changes the plan");
    world.layers[2] = nullptr;
    const auto moving = plan(behind, units(3));
    expect(moving && moving.value().nodes.size() >= 4, "a second order plans while moving");
    if (!moving || moving.value().nodes.size() < 4) return;
    auto paced = moving.value();
    const auto finish = Fixed::from_raw(paced.nodes.back().frame.raw() + units(900).raw());
    tactical::pace_fleet_path(paced, limits, finish);
    const auto first = tactical::sample_motion(paced, 1, {}, {});
    expect(first && paced.start_speed == units(3) && paced.nodes.front().speed == units(3)
        && near(first.value().speed, units(3), Fixed::from_raw(limits.deceleration.raw() + 16)),
        "a paced moving ship brakes at its own rate on the first frame");
    expect(near(paced.nodes.back().frame, finish, units(30)), "arrival within one second");
    const auto arcs = [](const tactical::MotionState& route) {
        std::vector<std::pair<Vec3, Vec3>> result;
        for (std::size_t i = 1; i < route.nodes.size(); ++i) {
            if (route.nodes[i].yaw != route.nodes[i - 1].yaw)
                result.emplace_back(route.nodes[i - 1].position, route.nodes[i].position);
        }
        return result;
    };
    expect(!arcs(paced).empty() && arcs(paced) == arcs(moving.value()), "pacing preserves the turn curve");
}

// PC-07, PC-08 (#520): a layer searches in a tick only within its budget. With a budget of 1
// every search passes it: the first of each layer is given up at the budget and the others do
// not start; each runs in slices from where its unit will be search_delay (4) frames later and
// lands then. Until the landing the ships keep their plan (here: at rest); a stop in between
// drops the search. The slice size changes no result, and neither does the worker count.
void test_search_budget() {
    test_turn_fallbacks();
    test_slow_turns();
    test_fleet_move();
    tactical::TacticalReplay replay;
    replay.setup = setup({
        {1, corvette_type, 1, at(-1800, -1500, -20), yaw(0), {}},
        {2, corvette_type, 1, at(-1800, -1000, -20), yaw(0), {}},
        {3, frigate_type, 1, at(-2100, -2100, -90), yaw(0), {}},
        {7, corvette_type, 1, at(-1800, -500, -20), yaw(0), {}},
    });
    replay.final_tick_count = 60;
    replay.commands = {
        {{30, 1, 0}, {1}, tactical::MovePayload{at(1200, -1500, 0)}},
        {{30, 1, 1}, {2}, tactical::MovePayload{at(1200, -1000, 0)}},
        {{30, 1, 2}, {7}, tactical::MovePayload{at(1200, -500, 0)}},
        {{30, 1, 3}, {3}, tactical::MovePayload{at(1200, -2100, 0)}},
        {{32, 1, 0}, {7}, tactical::StopPayload{}},
    };
    auto table = foc_table();
    table.avoidance->search_budget = 1;
    // The units with a path after each of ticks 30 to 35, and every tick's hash.
    std::vector<std::size_t> in_flight;
    const auto trace = [&](const tactical::MotionTable& with, std::vector<std::string>& hashes) {
        in_flight.clear();
        std::vector<std::vector<eawr::sim::EntityId>> planned;
        auto created = tactical::TacticalSession::from_replay(replay, {}, {}, with);
        expect(static_cast<bool>(created), "the budget session starts");
        if (!created) return planned;
        auto session = std::move(created).value();
        const eawr::sim::InlineExecutor executor;
        for (std::uint64_t tick = 0; tick < replay.final_tick_count; ++tick) {
            const auto stepped = session.step(executor);
            expect(static_cast<bool>(stepped), "the budget session steps");
            if (!stepped) return planned;
            if (tick == 31 && replay.setup.space_fleet_grouping && session.sliced_searches().searches) {
                const auto saved = session.save_checkpoint_state();
                expect(saved && session.load_checkpoint_state(saved.value()), "restore sliced room inputs");
            }
            hashes.push_back(stepped.value().state_sha256);
            if (tick < 30 || tick > 35) continue;
            // PC-08: a search lives from its start to its landing or its drop, no longer.
            in_flight.push_back(session.sliced_searches().searches);
            planned.emplace_back();
            for (const eawr::sim::EntityId id : {1, 2, 3, 7}) {
                const auto state = session.motion_state(id);
                if (state && state->kind == tactical::MotionKind::path) planned.back().push_back(id);
            }
        }
        return planned;
    };
    std::vector<std::string> hashes;
    const auto planned = trace(table, hashes);
    const std::vector<std::vector<eawr::sim::EntityId>> expected{{}, {}, {}, {}, {1, 2, 3}, {1, 2, 3}};
    expect(planned == expected, "every search lands 4 frames after its order; the stopped ship's is dropped");
    expect(in_flight == std::vector<std::size_t>{4, 4, 3, 3, 0, 0}, "the searches live until their landing or their drop");
    for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
        const auto again = run(replay, workers, workers > 1, table);
        expect(again && again->hashes == hashes, "the sliced searches hash alike on every worker count");
    }
    for (const std::uint64_t slice : {std::uint64_t{1}, std::uint64_t{50}}) {
        auto sliced = table;
        sliced.avoidance->search_slice = slice;
        std::vector<std::string> other;
        static_cast<void>(trace(sliced, other));
        expect(other == hashes, "the slice size changes no hash");
    }
    replay.setup.space_fleet_grouping = true;
    const auto grouped = run(replay, 1, false, table);
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const auto again = run(replay, workers, true, table);
        expect(grouped && again && grouped->hashes == again->hashes, "parking is independent of worker count");
    }
    std::vector<std::string> restored;
    static_cast<void>(trace(table, restored));
    expect(grouped && grouped->hashes == restored, "sliced save resumes identically");
    replay.setup.circle_parking = true;
    std::vector<std::string> migrated;
    static_cast<void>(trace(table, migrated));
    replay.parking_transition = 32;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const auto again = run(replay, workers, true, table);
        expect(again && again->hashes == migrated, "frozen circle searches survive migration on all worker counts");
    }
    replay.parking_transition.reset();
    replay.setup.circle_parking = false;
    replay.setup.space_fleet_grouping = false;
    auto pair = replay;
    pair.setup.units.resize(2);
    pair.final_tick_count = 1500;
    const auto click = at(1200, -1250, 0);
    pair.commands = {{{30, 1, 0}, {1}, tactical::MovePayload{click}}, {{30, 1, 1}, {2}, tactical::MovePayload{click}}};
    const auto off = run(pair, 1, false);
    auto alternative = foc_table();
    alternative.footprints.front().hull_sweep = units(180);
    alternative.footprints.front().hull_side = units(180);
    const auto unchanged = run(pair, 2, true, alternative);
    expect(off && unchanged && off->hashes == unchanged->hashes, "without the rule sweep data changes no hash");
    pair.setup.space_fleet_grouping = true;
    for (unsigned scenario = 0; scenario < 4; ++scenario) {
        auto orders = pair;
        if (scenario == 1) orders.commands[1] = {{100, 1, 0}, {2}, tactical::MovePayload{click}};
        if (scenario == 2) orders.commands = {{{30, 1, 0}, {1, 2}, tactical::MovePayload{click}}};
        if (scenario == 3) {
            orders.commands[1] = {{30, 1, 1}, {2}, tactical::MovePayload{at(-500, -1000, 0)}};
            orders.commands.push_back({{31, 1, 0}, {2}, tactical::MovePayload{click, false, true}});
        }
        auto result = run(orders, 2, false, alternative);
        expect(result && distance(result->units.back()[0].position, result->units.back()[1].position) >= units(360),
            "same tick, later, group and waypoint destinations respect both rooms");
    }
    // The default budget plans all four in the order's tick, as FoC does (PC-02).
    std::vector<std::string> plain;
    const auto base = trace(foc_table(), plain);
    const std::vector<eawr::sim::EntityId> all{1, 2, 3, 7};
    expect(base.size() == 6 && base[0] == all && base[1] == all, "the default budget plans every single move in its tick");
}

// FSC-70/FD-64: exhausted initialization retains B/C and admits a retry at t+61 only.
void test_failed_path_retry() {
    class SearchCounter final : public tactical::PathSearchProbe {
    public:
        std::uint64_t now() noexcept override { return 0; }
        void searched(const tactical::PathSearchStats& stats) noexcept override {
            if (!stats.slot && stats.entity == 1) ++calls;
        }
        std::atomic<std::uint64_t> calls{};
        ~SearchCounter() override { tactical::set_path_search_probe(nullptr); }
    };
    constexpr tactical::TypeId wall_type = 9001;
    constexpr std::array<std::uint8_t, 4> retry_tag{'R', 'T', 'R', 'Y'};
    const auto contains_retry = [&](const tactical::TacticalSession& session,
                                    const std::optional<std::uint64_t> failure = std::nullopt,
                                    std::uint64_t* const captured_failure = nullptr) {
        const auto bytes = session.canonical_state_bytes();
        const auto found = std::search(bytes.begin(), bytes.end(), retry_tag.begin(), retry_tag.end());
        if (found == bytes.end()) return false;
        const auto offset = static_cast<std::size_t>(found - bytes.begin());
        expect(bytes.size() - offset >= 96, "FSC-70: RTRY includes the retained failure history");
        if (bytes.size() - offset < 96) return true;
        const auto read = [&](const std::size_t relative, const std::size_t count) {
            std::uint64_t value = 0;
            for (std::size_t i = 0; i < count; ++i)
                value |= static_cast<std::uint64_t>(bytes[offset + relative + i]) << (8U * i);
            return value;
        };
        expect(read(4, 4) == 1 && read(8, 8) == 1 && read(16, 8) == 1,
            "FSC-70: versioned RTRY contains the failed unit only");
        expect(read(24, 8) == read(88, 8) + 61,
            "FSC-70: canonical state retains failure frame and strict retry deadline");
        if (captured_failure) *captured_failure = read(88, 8);
        if (failure) expect(read(88, 8) == *failure,
            "FSC-70: engine disable/recovery does not reset the failure frame");
        return true;
    };
    for (const std::uint64_t budget : {std::uint64_t{100000}, std::uint64_t{1}}) {
        auto table = foc_table();
        table.rules.max_waypoints = 6;
        table.avoidance->search_budget = budget;
        table.avoidance->max_expansions = 128;
        // AV-11 permits blocked bounded steps near the start at a penalty. Make the
        // enclosing shell thicker than even the later attempts' first forward step,
        // while leaving the start and both destinations clear.
        table.footprints.push_back({.type_id = wall_type, .layer = tactical::SpaceLayer::static_object,
            .radius = units(800), .obstacle = true});
        tactical::TacticalReplay replay;
        replay.setup = setup({{1, corvette_type, 1, at(0, 0, 0), yaw(0), {}},
            {9, wall_type, 1, at(1000, 0, 0), yaw(0), {}},
            {10, wall_type, 1, at(-1000, 0, 0), yaw(0), {}},
            {11, wall_type, 1, at(0, 1000, 0), yaw(0), {}},
            {12, wall_type, 1, at(0, -1000, 0), yaw(0), {}}});
        std::vector<tactical::TrackedLeaf> cage;
        for (std::size_t i = 1; i < replay.setup.units.size(); ++i) {
            const auto& obstacle = replay.setup.units[i];
            const tactical::Prediction still{obstacle.position, {}};
            const auto leaf = tactical::tracking_leaf(obstacle.entity_id, *table.footprint(wall_type), still, still);
            expect(static_cast<bool>(leaf), "FSC-70: cage obstacles have valid tracking leaves");
            if (leaf) cage.push_back(leaf.value());
        }
        bool exhausted = false;
        tactical::PathSearchStats blocked_stats;
        const auto blocked = tactical::plan_space_move(table, *table.find(corvette_type), *table.footprint(corvette_type),
            tactical::CollisionWorld{90, {}, &cage}, 1, 0, at(0, 0, 0), {}, {}, at(2400, 0, 0), &blocked_stats,
            tactical::PathSearchMode::bounded, false, std::nullopt, &exhausted);
        expect(blocked && exhausted && blocked_stats.tries == table.avoidance->tries,
            "FSC-70: shell exhausts every planner attempt before testing retained state");
        bool control_exhausted = true;
        const auto control = tactical::plan_space_move(table, *table.find(corvette_type), *table.footprint(corvette_type),
            tactical::CollisionWorld{90, {}, nullptr}, 1, 0, at(0, 0, 0), {}, {}, at(2400, 0, 0), nullptr,
            tactical::PathSearchMode::bounded, false, std::nullopt, &control_exhausted);
        expect(control && !control_exhausted && control.value().kind == tactical::MotionKind::path,
            "FSC-70: the same unblocked route succeeds");
        // AV-14 can accept a half-speed later attempt. Leave enough travel time for B
        // after the cooldown; the retry boundary assertions below remain at +60/+61.
        replay.final_tick_count = 2000;
        replay.commands = {{{0, 1, 0}, {1}, tactical::MovePayload{at(0, 0, 0), false, true}},
            {{0, 1, 1}, {1}, tactical::MovePayload{at(2400, 0, 0), false, true}},
            {{0, 1, 2}, {1}, tactical::MovePayload{at(3000, 0, 0), false, true}}};
        std::vector<std::string> reference;
        for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
            auto created = tactical::TacticalSession::from_replay(replay, {}, {}, table);
            expect(static_cast<bool>(created), "FSC-70: blocked route starts");
            if (!created) continue;
            auto session = std::move(created).value();
            SearchCounter counter;
            tactical::set_path_search_probe(&counter);
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::optional<std::uint64_t> failed;
            bool retried = false, reached_c = false;
            std::vector<std::string> hashes;
            for (std::uint64_t tick = 0; tick < replay.final_tick_count; ++tick) {
                counter.calls = 0;
                const auto stepped = session.step(executor);
                expect(static_cast<bool>(stepped), "FSC-70: exhaustion never fails the battle step");
                if (!stepped) break;
                hashes.push_back(stepped.value().state_sha256);
                const auto state = session.units().front();
                if (!failed && contains_retry(session)) {
                    failed = tick;
                    expect(budget == 1 ? tick > 1U : tick == 1U,
                        "FSC-70: close A completes without failure; only B exhaustion stamps the clock");
                    expect(state.order.destination == at(2400, 0, 0), "FSC-70: A completed; failed B is current");
                    for (const auto obstacle : {9U, 10U, 11U, 12U})
                        expect(static_cast<bool>(session.stage_remove(obstacle)), "FSC-70: remove obstruction during cooldown");
                }
                if (failed && tick <= *failed + 60) {
                    expect(contains_retry(session) && state.order.destination == at(2400, 0, 0)
                        && state.position == at(0, 0, 0), "FSC-70: B is retained through equality t+60");
                    if (tick > *failed) expect(counter.calls == 0,
                        "FSC-70: no centre-path attempt at t+1, t+2 or t+60");
                }
                if (failed && tick == *failed + 61) {
                    retried = !contains_retry(session);
                    expect(retried && counter.calls > 0 && state.order.destination == at(2400, 0, 0),
                        "FSC-70: t+61 admits B, preserving pending C");
                    if (budget == 1) expect(session.sliced_searches().searches == 1,
                        "FSC-70: budgeted retry starts sliced at t+61");
                    else expect(session.motion_state(1) && session.motion_state(1)->kind == tactical::MotionKind::path,
                        "FSC-70: unbudgeted retry installs B at t+61");
                }
                reached_c |= state.order.destination == at(3000, 0, 0);
                session.scramble_storage_for_testing();
            }
            expect(failed.has_value() && retried, "FSC-70: failed B is retained and retries");
            expect(reached_c, "FSC-70: successful B eventually continues to C");
            if (reference.empty()) reference = hashes;
            else expect(hashes == reference, "FSC-70: retained retries equal on 1/2/4/8 workers");
        }
        // EN-08/09 + UFS-33: a real draining hit and its expiry preserve the failed B wait.
        constexpr tactical::TypeId shooter_type = 9002;
        tactical::DurabilityTable health;
        tactical::DamageRules damage;
        damage.shield_recharge_frames = 90;
        damage.depleted_disable_seconds = units(5);
        damage.depleted_regen_cap = decimal("0.25");
        damage.diminishing = {{units(0), units(1)}, {units(2), units(1)}};
        damage.damage_types = 1;
        damage.armor_types = 1;
        damage.armor_mods = {units(1)};
        damage.energy_recharge_frames = 150;
        damage.energy_to_shield = units(5);
        health.damage = damage;
        health.rules.engines_disabled_speed = decimal("0.4");
        tactical::DurabilityProfile durable;
        durable.type_id = corvette_type;
        durable.max_hull = units(1000);
        durable.max_speed = table.find(corvette_type)->max_speed;
        durable.powered = true;
        durable.max_energy = units(300);
        durable.armor_type = 0;
        health.profiles = {durable};
        tactical::WeaponProfile weapon;
        weapon.range = units(700);
        weapon.min_recharge_hundredths = 100;
        weapon.max_recharge_hundredths = 100;
        weapon.pulse_count = 1;
        weapon.cone_width = units(360);
        weapon.cone_height = units(180);
        weapon.opportunity_when_idle = true;
        weapon.opportunity_when_targeting = true;
        weapon.shot = tactical::ShotProfile{units(15), 0, units(100), units(700), true, false, {}};
        weapon.shot->energy_damage = true;
        weapon.shot->disable_engines_frames = 10;
        tactical::CombatProfile target;
        target.type_id = corvette_type;
        target.category_bits = 1;
        target.collision = tactical::CollisionBox{at(-20, -10, -10), at(20, 10, 10)};
        tactical::CombatProfile shooter;
        shooter.type_id = shooter_type;
        shooter.category_bits = 2;
        shooter.max_attack_distance = units(700);
        shooter.weapons = {weapon};
        shooter.collision = target.collision;
        tactical::CombatTable combat;
        combat.profiles = {target, shooter};
        const std::vector<tactical::SensorProfile> sensors{{shooter_type, units(3000)}};
        auto engine_replay = replay;
        engine_replay.setup.players.push_back({2, 2, 2, tactical::player_flag_commandable});
        reference.clear();
        for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
            auto created = tactical::TacticalSession::from_replay(engine_replay, sensors, health, table,
                std::nullopt, combat);
            expect(static_cast<bool>(created), "FSC-70: engine cooldown session starts");
            if (!created) continue;
            auto session = std::move(created).value();
            SearchCounter counter;
            tactical::set_path_search_probe(&counter);
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::optional<std::uint64_t> failed, shooter_id, recovery;
            std::uint64_t failure_frame{};
            bool disabled = false, recovered = false, retried = false;
            std::vector<std::string> hashes;
            for (std::uint64_t tick = 0; tick < 1000; ++tick) {
                counter.calls = 0;
                const auto stepped = session.step(executor);
                expect(static_cast<bool>(stepped), "FSC-70: engine cooldown steps successfully");
                if (!stepped) break;
                hashes.push_back(stepped.value().state_sha256);
                if (!failed && contains_retry(session, std::nullopt, &failure_frame)) {
                    failed = tick;
                    for (const auto obstacle : {9U, 10U, 11U, 12U})
                        expect(static_cast<bool>(session.stage_remove(obstacle)), "FSC-70: clear cage before engine hit");
                    const auto spawned = session.stage_spawn({0, shooter_type, 2, at(-100, 0, 0), yaw(0), {}});
                    expect(static_cast<bool>(spawned), "FSC-70: spawn ion shooter during cooldown");
                    if (spawned) shooter_id = spawned.value();
                }
                const auto durability = session.durability_state(1);
                if (durability && durability->engines_disabled_until && !disabled) {
                    disabled = true;
                    recovery = durability->engines_disabled_until;
                    expect(failed && tick > *failed && tick < *failed + 60 && durability->energy < units(300),
                        "EN-08: positive projectile drain disables engines inside the failure cooldown");
                    if (shooter_id) expect(static_cast<bool>(session.stage_remove(*shooter_id)),
                        "FSC-70: remove shooter after one disabling hit");
                }
                if (recovery && tick == *recovery) {
                    recovered = durability && !durability->engines_disabled_until;
                    expect(recovered && failed && tick < *failed + 60,
                        "EN-09: engines recover inside the failure cooldown");
                }
                if (failed && tick <= *failed + 60) {
                    const auto state = session.units().front();
                    const auto motion = session.motion_state(1);
                    expect(contains_retry(session, failure_frame) && motion && motion->kind == tactical::MotionKind::none
                            && state.position == at(0, 0, 0) && state.order.destination == at(2400, 0, 0),
                        "FSC-70: disabling hit and recovery retain B and its rest state through t+60");
                    if (tick > *failed) expect(counter.calls == 0,
                        "FSC-70: engine transitions admit no search before t+61");
                }
                if (failed && tick == *failed + 61) {
                    const auto state = session.units().front();
                    retried = counter.calls > 0 && !contains_retry(session);
                    expect(retried && state.order.destination == at(2400, 0, 0),
                        "FSC-70: disabled/recovered B retries at the original failure +61");
                    break;
                }
                session.scramble_storage_for_testing();
            }
            expect(failed && disabled && recovered && retried,
                "FSC-70: both engine transitions are exercised before the strict retry");
            if (reference.empty()) reference = hashes;
            else expect(hashes == reference, "FSC-70: engine cooldown retries equal on 1/2/4/8 workers");
        }
        // An ordinary initial Move shares the producer; a second exhausted attempt renews it.
        replay.commands = {{{0, 1, 0}, {1}, tactical::MovePayload{at(2400, 0, 0)}}};
        auto repeated = tactical::TacticalSession::from_replay(replay, {}, {}, table);
        expect(static_cast<bool>(repeated), "FSC-70: repeated failure control starts");
        if (repeated) {
            auto& session = repeated.value();
            SearchCounter counter;
            tactical::set_path_search_probe(&counter);
            const eawr::sim::InlineExecutor executor;
            std::optional<std::uint64_t> first_failure, second_failure;
            bool retry_started = false, renewed_retry = false;
            for (std::uint64_t tick = 0; tick < 1000U; ++tick) {
                counter.calls = 0;
                const auto stepped = session.step(executor);
                expect(static_cast<bool>(stepped), "FSC-70: repeated exhausted searches step successfully");
                if (!stepped) break;
                if (!first_failure && contains_retry(session)) first_failure = tick;
                if (first_failure && tick == *first_failure + 61U) {
                    retry_started = counter.calls > 0;
                    expect(retry_started, "FSC-70: blocked route attempts again at first failure +61");
                }
                if (first_failure && !second_failure && tick >= *first_failure + 61U && contains_retry(session)) {
                    second_failure = tick;
                    for (const auto obstacle : {9U, 10U, 11U, 12U})
                        expect(static_cast<bool>(session.stage_remove(obstacle)), "FSC-70: clear obstruction after second failure");
                }
                if (second_failure && tick > *second_failure && tick <= *second_failure + 60U)
                    expect(counter.calls == 0 && contains_retry(session), "FSC-70: renewed cooldown remains strict");
                if (second_failure && tick == *second_failure + 61U) {
                    renewed_retry = counter.calls > 0 && !contains_retry(session);
                    expect(renewed_retry, "FSC-70: renewed cooldown retries at +61");
                    break;
                }
            }
            expect(first_failure && second_failure && retry_started && renewed_retry,
                "FSC-70: two actual exhausted searches renew the retained failure clock");
        }
    }
}

// FM-10: a new move, face or stop replaces a waiting member's staggered plan.
void test_wait_replaced() {
    auto replay = group_replay();
    replay.final_tick_count = 60;
    replay.commands.push_back({{31, 1, 1}, {1, 2}, tactical::StopPayload{}});
    const auto stopped = run(replay, 1, false);
    expect(stopped.has_value(), "the replaced group session runs");
    if (!stopped) return;
    const auto& list = stopped->units.back();
    const auto* first = unit_of(list, 1);
    const auto* second = unit_of(list, 2);
    const auto* start_first = unit_of(stopped->units[31], 1);
    const auto* start_second = unit_of(stopped->units[31], 2);
    expect(first && second && start_first && start_second && distance(first->position, start_first->position) < units(1)
            && distance(second->position, start_second->position) < units(1),
        "a stop in the next tick leaves both corvettes where they were (the waiting one never plans)");
    const auto again = run(replay, 4, true);
    expect(again && again->hashes == stopped->hashes, "the replaced group hashes alike on 4 scrambled workers");
}

void test_disabled_engine_group_session() {
    tactical::DurabilityTable durability;
    durability.rules.engines_disabled_speed = Fixed{};
    tactical::HardpointProfile engine;
    engine.role = tactical::HardpointRole::engine;
    engine.destroyable = true;
    engine.max_health = units(100);
    durability.profiles.push_back({corvette_type, units(1000), decimal("3.72"), false, {engine}});
    tactical::TacticalReplay replay;
    replay.setup = setup({
        {1, corvette_type, 1, at(-500, 0, 0), yaw(0), {}},
        {2, corvette_type, 1, at(0, -100, 0), yaw(0), {}},
        {3, corvette_type, 1, at(-200, 100, 0), yaw(0), {}},
    });
    replay.final_tick_count = 60;
    replay.commands = {
        {{0, 1, 0}, {1}, tactical::DamagePayload{units(100), 0}},
        {{1, 1, 1}, {1, 2, 3}, tactical::MovePayload{at(2000, 0, 0)}},
    };
    std::vector<std::string> reference;
    for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
        auto created = tactical::TacticalSession::from_replay(replay, {}, durability, foc_table());
        expect(static_cast<bool>(created), "the disabled-engine group session starts");
        if (!created) return;
        auto session = std::move(created).value();
        const bool scramble = workers > 1;
        if (scramble) session.scramble_storage_for_testing();
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (std::uint64_t tick = 0; tick < replay.final_tick_count; ++tick) {
            const auto stepped = session.step(executor);
            if (!stepped) {
                std::cerr << stepped.error().message << '\n';
                expect(false, "the disabled-engine group finishes every tick");
                return;
            }
            hashes.push_back(stepped.value().state_sha256);
            if (scramble) session.scramble_storage_for_testing();
        }
        if (workers == 1) reference = hashes;
        else {
            expect(hashes == reference,
                "the disabled-engine group hashes alike on " + std::to_string(workers) + " scrambled workers");
        }
        const auto units_list = session.units();
        expect(unit_of(units_list, 1)->position == at(-500, 0, 0), "the engine-disabled ship stays put");
        expect(unit_of(units_list, 2)->position.x > units(0) && unit_of(units_list, 3)->position.x > units(-200),
            "both movable ships travel after the group's order");
        expect(!session.motion_state(1) || session.motion_state(1)->kind == tactical::MotionKind::none,
            "the engine-disabled ship has no motion plan");
    }
}

// MV-33 (HD-11): a ship plans with the speed factor it has when it plans. With engines out at 0.4 it reaches
// 0.4 of its speed in the same 62 frames, over 0.4 of the distance.
void test_lost_engine_single_move() {
    tactical::DurabilityTable durability;
    durability.rules.engines_disabled_speed = decimal("0.4");
    tactical::HardpointProfile engine;
    engine.role = tactical::HardpointRole::engine;
    engine.destroyable = true;
    engine.max_health = units(100);
    durability.profiles.push_back({corvette_type, units(1000), decimal("3.72"), false, {engine}});
    std::vector<std::string> reference;
    for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
        auto created = tactical::TacticalSession::create(
            setup({{1, corvette_type, 1, at(-1800, 0, 0), yaw(0), {}}}), {}, durability, foc_table());
        expect(static_cast<bool>(created), "MV-33: the session starts");
        if (!created) return;
        auto session = std::move(created).value();
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        const auto step = [&] {
            const auto stepped = session.step(executor);
            expect(static_cast<bool>(stepped), "MV-33: a step succeeds");
            if (stepped) hashes.push_back(stepped.value().state_sha256);
        };
        const auto planned = [&](const Fixed speed, const Fixed distance, const std::string& label) {
            const auto motion = session.motion_state(1);
            expect(motion && motion->kind == tactical::MotionKind::path && motion->nodes.size() >= 2, "MV-33: " + label + " plans");
            if (!motion || motion->nodes.size() < 2) return;
            const auto run = math::subtract(motion->nodes[1].position.x, motion->nodes[0].position.x).value();
            expect(math::length(math::Vec2{math::subtract(motion->nodes[1].speed, speed).value(), Fixed{}}).value() < decimal("0.0001")
                    && math::length(math::Vec2{math::subtract(run, distance).value(), Fixed{}}).value() < decimal("0.01"),
                "MV-33: " + label + " speeds up over its own distance to its own speed");
        };
        expect(static_cast<bool>(session.submit({{0, 1, 0}, {1}, tactical::MovePayload{at(1800, 0, 0)}})), "MV-33: the move submits");
        step();
        planned(decimal("3.72"), decimal("115.32"), "a ship with its engines");
        expect(static_cast<bool>(session.submit({{1, 1, 1}, {1}, tactical::StopPayload{}})), "MV-33: the stop submits");
        for (int tick = 0; tick < 200; ++tick) step();
        expect(static_cast<bool>(session.submit({{201, 1, 2}, {1}, tactical::DamagePayload{units(100), 0}})), "MV-33: the damage submits");
        step();
        expect(static_cast<bool>(session.submit({{202, 1, 3}, {1}, tactical::MovePayload{at(1800, 0, 0)}})), "MV-33: the second move submits");
        step();
        planned(decimal("1.488"), decimal("46.128"), "a ship without them");
        for (int tick = 0; tick < 60; ++tick) step();
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "MV-33: the move hashes alike on " + std::to_string(workers) + " workers");
    }
}

// FM-11: a group move to a position is mapped and planned once; the reevaluation interval, which re-paths a
// move onto a target object, leaves it alone.
void test_group_move_planned_once() {
    auto table = foc_table();
    table.rules.reevaluation_frames = 10;
    auto created = tactical::TacticalSession::create(setup({
        {1, corvette_type, 1, at(-1000, 100, 0), yaw(0), {}},
        {2, corvette_type, 1, at(-1000, -100, 0), yaw(0), {}},
    }), {}, {}, table);
    expect(static_cast<bool>(created), "FM-11: the session starts");
    if (!created) return;
    auto session = std::move(created).value();
    expect(static_cast<bool>(session.submit({{0, 1, 0}, {1, 2}, tactical::MovePayload{at(1000, 0, 0)}})), "FM-11: the group move submits");
    const eawr::sim::InlineExecutor executor;
    std::array<std::vector<tactical::MotionState>, 2> plans;
    for (int tick = 0; tick < 300; ++tick) {
        expect(static_cast<bool>(session.step(executor)), "FM-11: a step succeeds");
        for (std::size_t index = 0; index < plans.size(); ++index) {
            const auto motion = session.motion_state(index + 1);
            if (motion && motion->kind == tactical::MotionKind::path && (plans[index].empty() || plans[index].back() != *motion)) {
                plans[index].push_back(*motion);
            }
        }
    }
    expect(plans[0].size() == 1 && plans[1].size() == 1, "FM-11: each ship of the group flies the one path it was given");
}

// --- A block of 16 (#613) -----------------------------------------------------------------------

// The owner's eye-check order in small: a block of four columns by four rows, 400 apart, the
// corvettes in the two northern rows and the Nebulon-Bs in the two southern ones, all facing +X,
// ordered as one group to a point 3,680 units to the south-east.
constexpr std::int64_t block_spacing = 400;
[[nodiscard]] Vec3 block_position(const std::size_t index) {
    const auto column = static_cast<std::int64_t>(index % 4);
    const auto row = static_cast<std::int64_t>(index / 4);
    return at(block_spacing * column - 600, 600 - block_spacing * row, row < 2 ? -20 : -90);
}
[[nodiscard]] tactical::TypeId block_type(const std::size_t index) { return index < 8 ? corvette_type : frigate_type; }
const Vec3 block_target = at(2600, -2600, 0);

[[nodiscard]] double real(const Fixed value) { return static_cast<double>(value.raw()) / static_cast<double>(one); }

// FM-02 to FM-09 on the block, against the rule rather than by hand: each layer maps on its own
// around the target; every ship's slot lies on the ray from the target along its own XY offset
// from its layer's centroid (world space: no turn to the move's heading, no rows); the ship
// nearest the centroid sits one occupation radius out, and each later one at the first 50-unit
// step (max(50, r / 4)) along its ray that clears every other slot of its layer by the two
// radii; the layers plan frigates first, each front first along the centroid's shift to the
// target, two frames apart; each ship plans with its maximum speed times its time over the
// group's time.
void test_block_slots() {
    std::vector<tactical::FormationMember> members;
    for (std::size_t index = 0; index < 16; ++index) {
        members.push_back(member(static_cast<eawr::sim::EntityId>(index + 1), block_type(index), block_position(index)));
    }
    const auto mapped = tactical::map_group_move(members, block_target, tactical::CollisionWorld{90, {}, nullptr}, 31,
        *foc_table().avoidance);
    expect(mapped && mapped.value().size() == 16, "the block maps sixteen slots");
    if (!mapped || mapped.value().size() != 16) return;
    const auto& slots = mapped.value();
    Fixed slowest{};
    for (const auto& ship : members) slowest = std::max(slowest, tactical::time_to_reach(ship, block_target).value());
    for (const auto layer_type : {frigate_type, corvette_type}) {
        double cx = 0;
        double cy = 0;
        for (std::size_t index = 0; index < 16; ++index) {
            if (block_type(index) != layer_type) continue;
            cx += real(members[index].position.x) / 8;
            cy += real(members[index].position.y) / 8;
        }
        const double shift_x = real(block_target.x) - cx;
        const double shift_y = real(block_target.y) - cy;
        std::vector<const tactical::FormationSlot*> layer_slots;
        for (const auto& slot : slots) {
            if (block_type(slot.entity - 1) == layer_type) layer_slots.push_back(&slot);
        }
        expect(layer_slots.size() == 8, "each layer maps its eight ships");
        double previous_ahead = 1e18;
        double nearest = 1e18;
        for (std::size_t order = 0; order < layer_slots.size(); ++order) {
            const auto& slot = *layer_slots[order];
            const auto& ship = members[slot.entity - 1];
            const double ox = real(ship.position.x) - cx;
            const double oy = real(ship.position.y) - cy;
            nearest = std::min(nearest, std::hypot(ox, oy));
            const double sx = real(slot.destination.x) - real(block_target.x);
            const double sy = real(slot.destination.y) - real(block_target.y);
            const std::string name = "ship " + std::to_string(slot.entity);
            // FM-03, FM-05: on its own ray, in world space.
            const double along = (sx * ox + sy * oy) / std::hypot(ox, oy);
            expect(std::abs(sx * oy - sy * ox) / std::hypot(ox, oy) < 0.01 && along > 0,
                name + "'s slot lies on the ray along its offset from its layer's centroid");
            expect(slot.destination.z == block_target.z, name + "'s slot keeps the target's height");
            // FM-05: slots of a layer clear each other by the two radii; the step before a slot
            // on its ray (if any) would not.
            for (const auto* other : layer_slots) {
                if (other == &slot) continue;
                const auto& other_ship = members[other->entity - 1];
                const double gap = std::hypot(real(slot.destination.x) - real(other->destination.x),
                    real(slot.destination.y) - real(other->destination.y));
                expect(gap >= real(ship.occupation_radius) + real(other_ship.occupation_radius) - 0.01,
                    name + " and ship " + std::to_string(other->entity) + " sit two radii apart");
            }
            const double step = std::max(50.0, real(ship.occupation_radius) / 4);
            const double steps = along / step;
            const bool first_mapped = std::abs(along - real(ship.occupation_radius)) < 0.01;
            expect(first_mapped || std::abs(steps - std::round(steps)) < 0.001,
                name + "'s slot is one radius out or a whole number of steps along its ray");
            if (!first_mapped && along > step / 2) {
                const double back_x = real(block_target.x) + sx * (along - step) / along;
                const double back_y = real(block_target.y) + sy * (along - step) / along;
                bool blocked = false;
                for (const auto* other : layer_slots) {
                    if (other == &slot) continue;
                    const double gap = std::hypot(back_x - real(other->destination.x), back_y - real(other->destination.y));
                    blocked = blocked || gap < real(ship.occupation_radius) + real(members[other->entity - 1].occupation_radius);
                }
                expect(blocked, name + " takes the first free step on its ray");
            }
            // FM-07, FM-08: front first along the shift, two frames apart.
            const double ahead = (ox * shift_x + oy * shift_y) / std::hypot(shift_x, shift_y);
            expect(ahead <= previous_ahead + 0.001, name + " plans after every ship ahead of it");
            previous_ahead = ahead;
            expect(slot.delay == 2 * order, name + " plans two frames after the ship before it");
            // FM-09: the group arrives together.
            const auto time = tactical::time_to_reach(ship, block_target).value();
            const auto expected = time < slowest ? math::multiply(ship.max_speed, math::divide(time, slowest).value()).value()
                                                 : ship.max_speed;
            expect(near(slot.max_speed, expected, decimal("0.0001")), name + " plans with its speed matched to the group");
        }
        for (const auto* slot : layer_slots) {
            const auto& ship = members[slot->entity - 1];
            const double along = std::hypot(real(slot->destination.x) - real(block_target.x),
                real(slot->destination.y) - real(block_target.y));
            if (std::abs(along - real(ship.occupation_radius)) < 0.01) {
                expect(std::abs(std::hypot(real(ship.position.x) - cx, real(ship.position.y) - cy) - nearest) < 0.001,
                    "the ship one radius out is one of those nearest the centroid");
            }
        }
    }
    expect(block_type(slots.front().entity - 1) == frigate_type && block_type(slots[8].entity - 1) == corvette_type,
        "the frigate layer plans before the corvettes (FM-02)");
}

// The block's approach in a session (FM-10, AV-19, PC-04, PC-08, PC-09): every ship flies to the
// end of its plan, none falls back behind where it started, measured along the order's direction,
// and none moves away from its slot on the way. With the default budget the searches plan in their frames as in FoC
// (PC-02); with a budget of 1 each runs sliced and lands 4 frames later (PC-08), which must not
// change the route a later ship of the layer takes around one whose search has not landed yet.
// Hash-identical on 1, 2, 4 and 8 workers.
void test_block_approach() {
    tactical::TacticalReplay replay;
    std::vector<tactical::UnitState> ships;
    std::vector<eawr::sim::EntityId> group;
    for (std::size_t index = 0; index < 16; ++index) {
        const auto id = static_cast<eawr::sim::EntityId>(index + 1);
        ships.push_back({id, block_type(index), 1, block_position(index), yaw(0), {}});
        group.push_back(id);
    }
    replay.setup = setup(ships);
    replay.final_tick_count = 1900;
    replay.commands = {{{30, 1, 0}, group, tactical::MovePayload{block_target}}};
    std::vector<tactical::FormationMember> members;
    for (std::size_t index = 0; index < 16; ++index) {
        members.push_back(member(static_cast<eawr::sim::EntityId>(index + 1), block_type(index), block_position(index)));
    }
    const auto mapped = tactical::map_group_move(members, block_target, tactical::CollisionWorld{90, {}, nullptr}, 31,
        *foc_table().avoidance);
    expect(mapped.has_value(), "the block maps");
    if (!mapped) return;
    const double dx = real(block_target.x) / std::hypot(real(block_target.x), real(block_target.y));
    const double dy = real(block_target.y) / std::hypot(real(block_target.x), real(block_target.y));
    for (const std::uint64_t budget : {std::uint64_t{1000}, std::uint64_t{1}}) {
        auto table = foc_table();
        table.avoidance->search_budget = budget;
        const std::string config = budget == 1 ? " (every search sliced)" : "";
        const auto reference = run(replay, 1, false, table);
        expect(reference.has_value(), "the block session runs" + config);
        if (!reference) continue;
        for (const std::size_t workers : {std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
            const auto other = run(replay, workers, true, table);
            expect(other && other->hashes == reference->hashes,
                "the block hashes alike on " + std::to_string(workers) + " scrambled workers" + config);
        }
        for (const auto& slot : mapped.value()) {
            const auto& start = members[slot.entity - 1].position;
            const double start_gap = std::hypot(real(slot.destination.x) - real(start.x), real(slot.destination.y) - real(start.y));
            double worst_back = 0;
            double worst_away = 0;
            for (std::size_t tick = 30; tick < reference->units.size(); ++tick) {
                const auto* ship = unit_of(reference->units[tick], slot.entity);
                if (ship == nullptr) break;
                const double px = real(ship->position.x) - real(start.x);
                const double py = real(ship->position.y) - real(start.y);
                worst_back = std::min(worst_back, px * dx + py * dy);
                const double gap = std::hypot(real(slot.destination.x) - real(ship->position.x),
                    real(slot.destination.y) - real(ship->position.y));
                worst_away = std::max(worst_away, gap - start_gap);
            }
            const std::string name = "ship " + std::to_string(slot.entity);
            expect(worst_back > -25, name + " never falls back along the order (worst " + std::to_string(worst_back) + ")" + config);
            expect(worst_away < 25, name + " never moves away from its slot (worst +" + std::to_string(worst_away) + ")" + config);
            // AV-19: the ship's own search moves its slot to the nearest point no ship of its layer
            // occupies or will cross, so the ships behind stop short of slots the front ships'
            // routes pass through, and a later try of its search may finish on a step short of
            // that point (AV-14). The ship stops where its path ends.
            const auto& plan = reference->motion_at_100[slot.entity - 1];
            const bool heads = plan && plan->kind == tactical::MotionKind::path && !plan->nodes.empty();
            expect(heads, name + " plans a path" + config);
            const auto* last = unit_of(reference->units.back(), slot.entity);
            if (!heads || last == nullptr) continue;
            const auto& end = plan->nodes.back().position;
            const double end_gap = std::hypot(real(end.x) - real(last->position.x), real(end.y) - real(last->position.y));
            expect(end_gap < 1, name + " stops where its path ends (off by " + std::to_string(end_gap) + ")" + config);
        }
    }
}

// PC-09 (#613): two Nebulon-Bs in a line along the move, the rear one 400 behind the front one.
// The rear one has further to go, so it plans faster (FM-09), closes on the front one and passes
// it 63 units aside. With every search sliced (a budget of 1) the front ship's search starts in
// the order's frame, ends in the next and lands 4 frames after the order; the rear ship searches
// 2 frames after the order (FM-08), before that landing. It reads the front ship's published plan
// and passes it as it does when every search plans in its frame (FoC's timing, PC-02), instead
// of steering around it as if it would stay where it stands.
void test_published_plan() {
    tactical::TacticalReplay replay;
    replay.setup = setup({
        {1, frigate_type, 1, at(0, 0, -90), yaw(0), {}},
        {2, frigate_type, 1, at(-400, 0, -90), yaw(0), {}},
    });
    replay.final_tick_count = 400;
    replay.commands = {{{30, 1, 0}, {1, 2}, tactical::MovePayload{at(3000, 0, 0)}}};
    const auto sideways = [&](const std::uint64_t budget) {
        auto table = foc_table();
        table.avoidance->search_budget = budget;
        const auto result = run(replay, 1, false, table);
        expect(result.has_value(), "the line session runs");
        double worst = 0;
        if (!result) return worst;
        for (const auto& list : result->units) {
            if (const auto* rear = unit_of(list, 2)) worst = std::max(worst, std::abs(real(rear->position.y)));
        }
        if (budget == 1) {
            for (const std::size_t workers : {std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
                const auto again = run(replay, workers, true, table);
                expect(again && again->hashes == result->hashes, "the sliced line hashes alike on scrambled workers");
            }
        }
        return worst;
    };
    const double exact = sideways(1'000'000);
    const double sliced = sideways(1);
    expect(exact > 50 && exact < 75, "with FoC's timing the rear ship passes the front one about 63 aside ("
            + std::to_string(exact) + ")");
    expect(std::abs(sliced - exact) < 2, "sliced, the rear ship reads the front one's published plan and passes it alike ("
            + std::to_string(sliced) + " against " + std::to_string(exact) + ")");
}


} // namespace formation_test_support
