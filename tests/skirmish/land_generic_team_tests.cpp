#include "eawr/checkpoint/tactical.hpp"
#include "eawr/core/tick_profile.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "land_test_support.hpp"
#include "../support/reverse_partition_executor.hpp"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <span>

namespace {
using namespace eawr;
using namespace sim::tactical;
using namespace land_test;
testing::Checker checks;
void expect(bool ok, const char* message) { checks.check(ok, message, std::cerr); }
template<class T> T take(core::Result<T> result) {
    if (!result) throw std::runtime_error(result.error().message);
    return std::move(result).value();
}
void must(core::Result<void> result) { if (!result) throw std::runtime_error(result.error().message); }

void independent_motion() {
    auto field = make_field(std::vector<std::string>(20, std::string(40, '.')));
    LandMovement::Checkpoint saved;
    LandMovingSquad team;
    team.object = 100; team.position = at(60, 100); team.generic_team = true;
    // A deliberately unusable wrapper cap must have no effect on LC-83 member motion.
    team.maximum_speed = {};
    saved.squads.push_back(team);
    for (const auto id : {2U, 1U}) {
        LandMovingMember member;
        member.object = id; member.mask = walker; member.position = at(60, 100);
        member.profile = {whole(id == 1 ? 60 : 30), whole(900), whole(900), whole(2), {}, false, id == 1 ? eawr::units::LandCollisionGroup::giant_vehicle : eawr::units::LandCollisionGroup::infantry};
        member.source.locomotor = "synthetic-walking";
        saved.members.push_back(member);
    }
    auto moving = LandMovement::from_checkpoint(saved).value();
    LandPath path; path.status = LandPathStatus::found; path.nodes = {team.position, at(400, 100), at(400, 200)};
    expect(moving.install_path(0, path, 0), "LC-83 path propagates to generic members");
    sim::InlineExecutor executor;
    const auto dt = Fixed::from_ratio(1, 30).value();
    for (int tick = 0; tick < 60; ++tick) must(moving.step(field.occupancy, executor, dt));
    expect(moving.members()[1].position.x.raw() - moving.members()[0].position.x.raw() > 40 * Fixed::scale,
        "members use their own speeds instead of a wrapper displacement or the slowest member cap");
    expect(moving.squads()[0].position == moving.members()[1].position
        && moving.squads()[0].facing == moving.members()[1].facing,
        "wrapper follows lowest member ID despite reversed member storage");
    const auto stopped = moving.checkpoint();
    expect(moving.drop_order(0), "generic stop dispatch accepts the team");
    for (int tick = 0; tick < 30; ++tick) must(moving.step(field.occupancy, executor, dt));
    for (std::size_t i = 0; i < moving.members().size(); ++i)
        expect(moving.members()[i].position == stopped.members[i].position && moving.members()[i].speed == Fixed{}
            && moving.members()[i].state == LandWalkState::stopped, "stop reaches every member locomotor");
    path.nodes.front() = moving.squads()[0].position;
    expect(moving.install_path(0, path, 0), "generic team can receive a replacement order");
    for (int tick = 0; tick < 700; ++tick) must(moving.step(field.occupancy, executor, dt));
    expect(moving.squads()[0].order == LandMoveOrder::reached, "all independent trackers finish a multi-segment route");
    for (const auto& m : moving.members()) expect(m.position == at(400, 200) && m.speed == Fixed{},
        "both different-speed members arrive and stop");
    saved = moving.checkpoint(); saved.members[0].next_node = path.nodes.size() + 1;
    expect(!LandMovement::from_checkpoint(saved), "checkpoint rejects a member tracker outside the shared path");

    // Start admission combines member gates while retaining each member's starting state.
    saved = stopped;
    for (auto& m : saved.members) { m.state = LandWalkState::stopped; m.speed = {}; m.profile.walk_transition = true; }
    saved.members[0].gates.start_almost_finished = true;
    moving = LandMovement::from_checkpoint(saved).value();
    must(moving.step(field.occupancy, executor, dt));
    expect(moving.members()[0].position == saved.members[0].position
        && moving.members()[1].position == saved.members[1].position, "one blocked start gate holds the propagated start");
    auto gates = saved.members[1].gates; gates.start_almost_finished = true;
    expect(moving.set_gates(1, gates), "last member start gate opens");
    must(moving.step(field.occupancy, executor, dt));
    expect(moving.members()[0].position != saved.members[0].position
        && moving.members()[1].position != saved.members[1].position, "all eligible members start after the combined gate opens");
}

TacticalContent content(const Field& field, bool generic, std::size_t count = 3) {
    TacticalContent result;
    result.domain = BattleDomain::land; result.land_terrain = field.terrain; result.land.clear_bit = clear;
    result.land.contacts = {4096, 1, Fixed::from_ratio(1, 3).value(), whole(1)};
    LandCompanyBinding binding;
    binding.type = 11; binding.company.id = "synthetic-company";
    binding.company.max_squad_size = static_cast<std::uint32_t>(count);
    binding.company.team_locomotor = generic ? "TEAM_LOCOMOTOR" : "LAND_TEAM_CONTAINER_LOCOMOTOR";
    if (!generic) binding.effective_team_max_speed = whole(60);
    for (std::size_t i = 0; i < count; ++i) {
        units::LandCompanyMember member;
        member.type = "synthetic-member"; member.kind = units::LandObjectKind::infantry;
        member.create_team = true; member.movement_class = "walker"; member.locomotor = "synthetic-walking";
        binding.company.members.push_back(member);
        LandMemberBinding physical;
        physical.type = 12;
        physical.locomotion = {whole(i % 2 ? 40 : 80), whole(120), whole(150), whole(2), whole(1), false, eawr::units::LandCollisionGroup::bike};
        physical.hard_x = whole(1); physical.hard_y = whole(2);
        binding.members.push_back(physical);
    }
    result.land.companies.push_back(std::move(binding));
    return result;
}
TacticalSetup setup(std::size_t count = 4) {
    TacticalSetup result; result.domain = BattleDomain::land; result.content_identity[0] = 79;
    result.players = {{1, 1, 1, player_flag_commandable}, {2, 2, 2, player_flag_commandable}};
    for (std::size_t i = 0; i < count; ++i) {
        UnitState unit; unit.entity_id = static_cast<sim::EntityId>(i + 1); unit.type_id = 11;
        unit.owner = i < count / 2 ? 1U : 2U;
        unit.position = {whole(60 + static_cast<std::int64_t>(i % 10) * 180),
            whole(60 + static_cast<std::int64_t>(i / 10) * 240), {}};
        result.units.push_back(unit);
    }
    return result;
}
std::vector<std::uint8_t> save(const TacticalSession& session) {
    return take(checkpoint::save_tactical_checkpoint(session, session.pending_commands(),
        checkpoint::default_seats(session.record().setup), checkpoint::tactical_identities(session.record().setup.content_identity)));
}

// Exercise the ordinary step in isolation, just before the last member finishes braking.
void arrival_guards(Field& field, const LandMovement::Checkpoint& braking) {
    sim::InlineExecutor serial;
    const auto step = [&](LandMovement::Checkpoint state, std::span<const LandPadBody> pads = {}) {
        auto moving = LandMovement::from_checkpoint(std::move(state), pads).value();
        must(moving.step(field.occupancy, serial, Fixed::from_ratio(1, logical_frames_per_second).value()));
        return moving.checkpoint();
    };
    expect(step(braking).squads[0].order == LandMoveOrder::reached, "LC-83 control settles on this step");
    auto signalled = braking;
    signalled.members[0].gates.stop_point = true;
    expect(step(signalled).squads[0].order == LandMoveOrder::following, "a partial stop signal keeps its normal gate");

    auto displaced = braking;
    displaced.members[1].position = at(199, 60);
    expect(step(displaced).squads[0].order == LandMoveOrder::following,
        "an exhausted sibling tracker away from the destination cannot release the path");
    auto& sibling = displaced.members[1];
    --sibling.next_node;
    sibling.speed = sibling.speed_limit();
    sibling.state = LandWalkState::moving;
    expect(step(displaced).members[1].position == at(200, 60), "the last step reaches the destination on open ground");
    const LandPadBody pad{100, at(202, 60), {}, whole(1), whole(1)};
    const auto blocked = step(displaced, {&pad, 1});
    expect(blocked.squads[0].order == LandMoveOrder::following && blocked.members[1].speed == Fixed{}
        && blocked.members[1].state == LandWalkState::stopping && blocked.members[1].position == sibling.position
        && blocked.members[1].next_node == sibling.next_node, "pair veto rolls back the final step and keeps the base path");

    auto temporary = braking;
    LandContact owner;
    owner.first = owner.route_actor = temporary.members[0].object;
    owner.state = LandContactState::resolving;
    owner.search = LandContactSearch::installed;
    owner.installed = owner.search_succeeded = true;
    temporary.contacts = {owner};
    auto& team = temporary.squads[0];
    team.temporary_first = owner.first;
    team.temporary_path = team.path;
    team.temporary_next = team.path.nodes.size();
    temporary.members[0].temporary_next = temporary.members[1].temporary_next = team.temporary_next;
    const auto held = step(temporary);
    expect(held.squads[0].order == LandMoveOrder::following && held.squads[0].path == team.path
        && held.squads[0].temporary_first == owner.first, "a completed temporary route still belongs to its contact");
}

void transition_arrival() {
    auto field = make_field(std::vector<std::string>(24, std::string(32, '.')));
    auto tables = content(field, true, 2);
    auto& profile = tables.land.companies.front().members.front().locomotion;
    profile.walk_transition = true; profile.start_clock = true; profile.start_clip_ticks = 2;
    auto initial = setup(2);
    initial.units[1].position = {whole(60), whole(300), {}};
    const auto run = [&](const sim::PartitionExecutor& executor, bool resume) {
        auto session = take(TacticalSession::create(initial, tables));
        const auto roster = session.land_movement()->members();
        testing::require(roster.size() >= 2 && roster[0].squad == 0 && roster[1].squad == 0
            && session.land_movement()->squads()[0].generic_team, "LC-83 needs two members in the first generic team");
        const auto restore = [&] {
            const auto bytes = save(session);
            auto loaded = take(checkpoint::load_tactical_checkpoint(bytes, checkpoint::tactical_identities(initial.content_identity),
                [&](const TacticalReplay& replay) { return TacticalSession::from_replay(replay, tables); }, executor));
            expect(loaded.work.resimulated_ticks == 0 && save(loaded.session) == bytes, "LC-83 restores the exact arrival state");
            session = std::move(loaded.session);
        };
        const auto step = [&] { expect(take(session.step(executor)).diagnostics.empty(), "LC-83 accepts the move"); };
        must(session.submit({{0, 1, 1}, {1}, MovePayload{{whole(200), whole(60), {}}}}));
        const auto end = at(200, 60);
        bool started = false, leader_braked = false, waited = false, braking = false;
        LandMovement::Checkpoint last_brake;
        for (int tick = 0; tick < 200; ++tick) {
            step();
            const auto& movement = *session.land_movement();
            const auto& team = movement.squads()[0];
            const auto& leader = movement.members()[0];
            const auto& slow = movement.members()[1];
            if (team.order == LandMoveOrder::reached) break;
            started |= leader.state == LandWalkState::starting && leader.transition_frame > Fixed{}
                && leader.position == at(60, 60) && leader.speed == Fixed{};
            leader_braked |= leader.position == end && leader.state == LandWalkState::stopping && leader.speed > Fixed{};
            if (leader.position != end || leader.speed != Fixed{}) continue;
            expect(team.order == LandMoveOrder::following && !team.path.nodes.empty()
                && leader.next_node == team.path.nodes.size() && leader.state == LandWalkState::stopping,
                "the settled leader waits for its sibling");
            waited |= slow.next_node < team.path.nodes.size() && slow.speed > Fixed{};
            if (slow.position == end && slow.state == LandWalkState::stopping && slow.speed > Fixed{}) {
                testing::require(slow.next_node == team.path.nodes.size() && !team.path.nodes.empty()
                    && team.formation == 0 && !team.temporary_first, "both trackers finished the ordinary path before release");
                if (!resume) last_brake = movement.checkpoint();
                if (resume && !braking) restore();
                braking = true;
            }
        }
        testing::require(started && leader_braked && waited && braking,
            "LC-83 observes the start clock, leader braking, slower sibling and final braking");
        const auto& team = session.land_movement()->squads()[0];
        const auto members = session.land_movement()->members();
        expect(team.order == LandMoveOrder::reached && team.path.nodes.empty() && team.next_node == 0
            && members[0].position == end && members[1].position == end && members[0].next_node == 0 && members[1].next_node == 0
            && members[0].speed == Fixed{} && members[1].speed == Fixed{} && members[1].state == LandWalkState::stopped
            && members[0].state == LandWalkState::stopping && members[0].gates == LandMotionGates{},
            "LC-83 clears every tracker at rest without completing the leader's walk transition");
        if (resume) restore();
        else arrival_guards(field, last_brake);
        step();
        expect(session.land_movement()->squads()[0].order == LandMoveOrder::reached
            && session.land_movement()->members()[0].state == LandWalkState::stopping, "arrival stays settled");
        must(session.submit({{session.completed_tick(), 1, 2}, {1}, MovePayload{{whole(300), whole(60), {}}}}));
        for (int tick = 0; tick < 30 && session.land_movement()->squads()[0].order != LandMoveOrder::following; ++tick) step();
        const auto& restarted = session.land_movement()->members()[0];
        expect(restarted.state == LandWalkState::moving && restarted.position.x > end.x && restarted.transition_frame == Fixed{},
            "the replacement path moves immediately without a new start hold");
        return save(session);
    };
    sim::InlineExecutor serial;
    const auto baseline = run(serial, false);
    test_support::ReverseOrderExecutor reverse(8);
    expect(run(reverse, true) == baseline, "LC-83 continuation agrees after restores during braking and after release");
}

std::vector<std::uint8_t> session_run(const TacticalSetup& initial, const TacticalContent& tables,
    const sim::PartitionExecutor& executor, bool restore) {
    auto session = take(TacticalSession::create(initial, tables));
    for (const auto tick : {0U, 75U, 90U}) for (const auto& unit : initial.units) {
        if (tick == 75) must(session.submit({{tick, unit.owner, unit.entity_id + 100}, {unit.entity_id}, StopPayload{}}));
        else must(session.submit({{tick, unit.owner, unit.entity_id + (tick == 0 ? 0U : 200U)}, {unit.entity_id},
            MovePayload{{whole(1200), unit.position.y, {}}}}));
    }
    for (int tick = 0; tick < 300; ++tick) {
        expect(take(session.step(executor)).diagnostics.empty(), "generic session accepts path/start/stop commands");
        if (restore && (tick == 12 || tick == 75 || tick == 149)) {
            const auto bytes = save(session);
            auto resumed = take(checkpoint::load_tactical_checkpoint(bytes, checkpoint::tactical_identities(initial.content_identity),
                [&](const TacticalReplay& replay) { return TacticalSession::from_replay(replay, tables); }, executor));
            expect(save(resumed.session) == bytes && resumed.work.resimulated_ticks == 0,
                "section 18 v3 restores independent member trackers without replaying");
            session = std::move(resumed.session);
        }
    }
    auto playback = take(TacticalSession::from_replay(take(parse_replay(take(write_replay(session.record())))), tables));
    for (int tick = 0; tick < 300; ++tick) take(playback.step(executor));
    expect(save(playback) == save(session), "generic-team replay reproduces the entire checkpoint");
    expect(session.land_movement()->squads().front().position.x > initial.units.front().position.x,
        "generic session members physically move");
    return save(session);
}
// WPR-51 / LC-14: the wrapper and its one physical member deliberately share a type. Buy while moving,
// retain the first tier alongside a combined tier, then deploy another copy from the same producer.
void paid_speed() {
    auto field = make_field(std::vector<std::string>(48, std::string(64, '.')));
    auto tables = content(field, false, 1);
    auto& binding = tables.land.companies.front();
    binding.company.direct_object = true;
    binding.company.members.front().create_team = false;
    binding.members.front().type = binding.type;
    binding.members.front().locomotion.acceleration = whole(4000);
    binding.company.population_value = 1;
    binding.company.landing.present = true;
    binding.company.landing.type = "synthetic-transport";
    auto& rules = tables.land.reinforcement;
    rules.enabled = true; rules.use_points = false; rules.base_capacity = 4;
    rules.caps = {{1, 4}, {2, 4}}; rules.delay_frames = 2; rules.unload_frames = 3;
    auto initial = setup(2);
    initial.units[1].position = {whole(60), whole(300), {}};
    UnitState producer;
    producer.entity_id = 3; producer.type_id = 21; producer.owner = 1;
    producer.position = {whole(60), whole(600), {}};
    initial.units.push_back(producer);
    tables.land.point_objects = {producer.type_id};
    auto& economy = tables.economy;
    economy.players = {{1, whole(1000), 0}, {2, whole(1000), 0}};
    StationMenu menu;
    menu.station = producer.type_id; menu.faction = 1;
    constexpr TypeId first = 41, combined = 42;
    for (const auto type : {binding.type, first, combined}) {
        BuildOption option;
        option.type = type; option.available = true;
        option.kind = type == binding.type ? BuildKind::unit : BuildKind::upgrade;
        option.queue = type == binding.type ? BuildQueue::units : BuildQueue::upgrades;
        option.price = whole(100); option.build_frames = option.ai_build_frames = 10;
        if (type == combined) option.requirements.prerequisites = {first};
        menu.options.push_back(option);
        if (type == binding.type) continue;
        UpgradeProfile upgrade;
        upgrade.type = type;
        UpgradeBonus bonus;
        bonus.applicable = {binding.type}; bonus.stacking_category = 3;
        bonus.percentages[5] = Fixed::from_ratio(1, type == first ? 8 : 4).value();
        if (type == combined) bonus.percentages[1] = Fixed::from_ratio(1, 4).value();
        upgrade.bonuses.push_back(bonus);
        economy.upgrades.push_back(upgrade);
    }
    economy.menus = {menu};
    const auto run = [&](const sim::PartitionExecutor& executor, bool resume) {
        auto session = take(TacticalSession::create(initial, tables));
        must(session.submit({{0, 1, 1}, {1}, MovePayload{{whole(1100), whole(60), {}}}}));
        must(session.submit({{0, 2, 1}, {2}, MovePayload{{whole(1100), whole(300), {}}}}));
        must(session.submit({{2, 1, 2}, {3}, BuyPayload{first}}));
        must(session.submit({{16, 1, 3}, {3}, BuyPayload{combined}}));
        must(session.submit({{30, 1, 4}, {3}, BuyPayload{binding.type}}));
        must(session.submit({{50, 1, 5}, {}, ReinforcePayload{binding.type, {whole(500), whole(600), {}}}}));
        for (int tick = 0; tick < 80; ++tick) {
            expect(take(session.step(executor)).diagnostics.empty(), "paid speed orders accepted");
            const auto members = session.land_movement()->members();
            const auto cap = whole(tick < 12 ? 80 : tick < 26 ? 90 : 100);
            expect(members.size() >= 2 && members[0].speed_limit() == cap && members[1].speed_limit() == whole(80),
                "completion changes one team's cap at the purchase boundary");
            if (tick == 24 || tick == 45 || tick == 79)
                expect(members[0].speed == cap && members[1].speed == whole(80)
                    && members[0].position.x > members[1].position.x, "the running order uses the winning tier once");
            if (tick >= 60) expect(members.size() == 3 && members.back().speed_limit() == whole(100),
                "a later deployment inherits the combined tier");
            if (resume && (tick == 12 || tick == 24 || tick == 45 || tick == 60)) {
                const auto bytes = save(session);
                auto restored = take(checkpoint::load_tactical_checkpoint(bytes, checkpoint::tactical_identities(initial.content_identity),
                    [&](const TacticalReplay& replay) { return TacticalSession::from_replay(replay, tables); }, executor));
                expect(restored.work.resimulated_ticks == 0 && save(restored.session) == bytes
                    && restored.session.land_movement()->state() == session.land_movement()->state(),
                    "direct restore reconstructs effective limits and the moving roster");
                session = std::move(restored.session);
            }
        }
        return save(session);
    };
    sim::InlineExecutor serial;
    const auto baseline = run(serial, false);
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        expect(run(executor, true) == baseline, "paid speed and arrivals agree across worker counts");
    }
    test_support::ReverseOrderExecutor reverse(8);
    expect(run(reverse, true) == baseline, "paid speed agrees across reversed partitions");
}

void direct_production() {
    const sim::InlineExecutor serial;
    auto field = make_field(std::vector<std::string>(48, std::string(64, '.')));
    auto tables = content(field, false, 1);
    auto& binding = tables.land.companies.front();
    const auto type = binding.type;
    binding.company.direct_object = true;
    binding.company.members.front().create_team = false;
    binding.members.front().type = type;
    binding.company.population_value = 1;
    binding.company.landing.present = true;
    binding.company.landing.type = "synthetic-transport";
    auto& rules = tables.land.reinforcement;
    rules.enabled = true; rules.use_points = false; rules.base_capacity = 4;
    rules.caps = {{1, 4}, {2, 4}}; rules.delay_frames = 2; rules.unload_frames = 3;
    auto initial = setup(2);
    UnitState producer;
    producer.entity_id = 3; producer.type_id = 21; producer.owner = 1;
    producer.position = {whole(60), whole(600), {}};
    initial.units.push_back(producer);
    tables.land.point_objects = {producer.type_id};
    tables.economy.players = {{1, whole(1000), 0}, {2, whole(1000), 0}};
    BuildOption option;
    option.type = type; option.available = true; option.price = whole(100);
    option.build_frames = option.ai_build_frames = 10;
    option.requirements.current_player = 2;
    StationMenu menu;
    menu.station = producer.type_id; menu.faction = 1; menu.options = {option};
    tables.economy.menus = {menu};
    auto session = take(TacticalSession::create(initial, tables));
    const auto counts = [&] { return session.production_counts(1, type); };
    expect(counts().owned_player == 1 && counts().current_player == 1 && !counts().lifetime_player
        && session.build_allowed(1, 3, type) && session.ownership_census_matches_recount_for_testing(serial),
        "one direct start leaves one purchase under the cap, with both live rows still counted");
    must(session.submit({{0, 1, 1}, {3}, BuyPayload{type}}));
    take(session.step(serial));
    expect(counts().current_player == 2 && counts().queued_player == 1 && counts().owned_player == 1
        && !session.build_allowed(1, 3, type), "a second copy survives queue validation and reserves the last slot");
    must(session.submit({{1, 1, 2}, {3}, BuyPayload{type}}));
    const auto denied = take(session.step(serial));
    const auto events = denied.snapshot->events();
    expect(std::find(events.begin(), events.end(), Event{1, EventKind::order_rejected, 1, 2, 3,
        OrderKind::buy, RejectReason::cannot_produce}) != events.end() && counts().queued_player == 1,
        "a third copy is refused without displacing the second");
    must(session.submit({{12, 1, 3}, {}, ReinforcePayload{type, {whole(500), whole(600), {}}}}));
    for (int tick = 2; tick <= 20; ++tick) {
        take(session.step(serial));
        expect(counts().current_player == 2, "one slot passes from queue through pool and transport to deployment");
        if (tick != 17 && tick != 20) continue;
        const auto flights = session.land_landings();
        expect(tick == 17 ? flights.size() == 1 && flights.front().deployed.size() == 2 : flights.empty(),
            "the first group stays locked through the hold before handoff");
        const auto deployed = [&] {
            const auto count = counts();
            return count.owned_player == 2 && count.current_player == 2 && count.lifetime_player == 1
                && !count.queued_player && !session.build_allowed(1, 3, type)
                && session.ownership_census_matches_recount_for_testing(serial);
        };
        expect(deployed(), "each direct pair contributes once while locked and after handoff");
        const auto bytes = save(session);
        auto loaded = take(checkpoint::load_tactical_checkpoint(bytes, checkpoint::tactical_identities(initial.content_identity),
            [&](const TacticalReplay& replay) { return TacticalSession::from_replay(replay, tables); }, serial));
        session = std::move(loaded.session);
        expect(!loaded.work.resimulated_ticks && save(session) == bytes && deployed(),
            "an immediate resume rebuilds both direct pairs without changing checkpoint bytes");
    }

    // A uses X as its body while X is also independently purchasable.
    auto other = binding;
    other.type = 31; other.company.id = "synthetic-other"; other.company.direct_object = false;
    tables.land.companies.push_back(other);
    initial.units[1].owner = 1;
    initial.units[1].type_id = other.type;
    auto mixed = take(TacticalSession::create(initial, tables));
    expect(mixed.production_counts(1, type).owned_player == 2 && mixed.production_counts(1, other.type).owned_player == 1
        && !mixed.build_allowed(1, 3, type), "the separate A/X body still consumes its own X slot");
    tables.land.companies.back().company.direct_object = true;
    initial.first_free_entity_id = 4;
    initial.units[1].purchase_type = type;
    auto split = take(TacticalSession::create(initial, tables));
    expect(split.production_counts(1, type).owned_player == 3 && !split.production_counts(1, other.type).owned_player,
        "a split direct root and body keep both rows under a common purchase override");
    tables.land.companies.front().company.direct_object = false;
    auto ordinary = take(TacticalSession::create(initial, tables));
    expect(ordinary.production_counts(1, type).owned_player == 4,
        "an ordinary self-listed company keeps both rows even when their raw types agree");
}

void session_contracts() {
    auto field = make_field(std::vector<std::string>(128, std::string(128, '.')));
    auto tables = content(field, true);
    const auto initial = setup();
    sim::InlineExecutor serial;
    const auto baseline = session_run(initial, tables, serial, false);
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        expect(session_run(initial, tables, executor, true) == baseline, "generic session bytes equal on 1/2/4/8 workers");
        test_support::ReverseOrderExecutor reverse(workers);
        expect(session_run(initial, tables, reverse, true) == baseline, "generic session bytes equal with reverse partitions");
    }
}
void stress() {
    auto field = make_field(std::vector<std::string>(128, std::string(128, '.')));
    const auto initial = setup(80);
    for (bool generic : {false, true}) {
        const auto tables = content(field, generic, 10);
        std::vector<std::uint8_t> baseline;
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            auto session = take(TacticalSession::create(initial, tables));
            for (const auto& unit : initial.units) must(session.submit({{0, unit.owner, unit.entity_id}, {unit.entity_id},
                MovePayload{{whole(2200), unit.position.y, {}}}}));
            platform::ThreadWorkerAdapter executor(workers);
            core::tick_profile::Recording timing;
            const auto begin = std::chrono::steady_clock::now();
            {
                core::tick_profile::Capture capture(timing);
                for (int tick = 0; tick < 24; ++tick) take(session.step(executor));
            }
            std::cout << "land generic stress objects=880 generic=" << generic << " workers=" << workers
                << " ms/tick=" << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count() / 24;
            for (const auto name : {"land-path-slices", "land-member-proposals", "land-contacts", "land-occupancy-commit", "land-publication"}) {
                double total = 0;
                for (const auto& row : timing.costs) if (row.name == name) total += row.ms;
                std::cout << ' ' << name << '=' << total / 24;
            }
            std::cout << '\n';
            expect(session.snapshot()->instances().size() == 880, "stress contains eighty teams and eight hundred members");
            const auto bytes = save(session);
            if (baseline.empty()) baseline = bytes;
            expect(bytes == baseline, "880-object stress is deterministic across workers");
        }
    }
}
// WLPA-86: a container-team company spawns as one rows layout per squad, the squads side by side, instead of one long row.
void spawn_rows_layout() {
    auto field = make_field(std::vector<std::string>(128, std::string(128, '.')));
    auto tables = content(field, false, 15);
    auto& company = tables.land.companies.front().company;
    company.team_type_authored = true; company.max_squad_size = 5;
    const auto initial = setup(1);
    auto session = take(TacticalSession::create(initial, tables));
    const auto squads = session.land_movement()->squads();
    const auto members = session.land_movement()->members();
    expect(squads.size() == 3 && members.size() == 15, "WLPA-86 a fifteen-man company spawns as three five-man squads");
    if (squads.size() != 3) return;
    expect(squads[0].position == sim::math::Vec2{initial.units[0].position.x, initial.units[0].position.y},
        "WLPA-86 the first squad's parent stands exactly on the entry point");
    Fixed low[3], high[3];
    for (std::size_t s = 0; s < 3; ++s) {
        bool first = true;
        Fixed rear;
        bool anchored = false;
        for (const auto& m : members) if (m.squad == s) {
            if (first || m.position.y < low[s]) low[s] = m.position.y;
            if (first || m.position.y > high[s]) high[s] = m.position.y;
            first = false;
            rear = std::max(rear, Fixed::from_raw(-m.slot.x.raw()));
            anchored = anchored || m.position == squads[s].position;
        }
        expect(squads[s].has_mapped && rear > Fixed{} && squads[s].rear_extent == rear,
            "WLPA-86 the spawn rows count as mapped and the rear extent follows them");
        expect(anchored, "WLPA-86 the squad stands on one of its members");
    }
    for (std::size_t a = 0; a < 3; ++a) for (std::size_t b = a + 1; b < 3; ++b)
        expect(high[a] < low[b] || high[b] < low[a], "WLPA-86 squads of one company do not interleave");
    Fixed minimum;
    for (std::size_t a = 0; a < members.size(); ++a) for (std::size_t b = a + 1; b < members.size(); ++b) {
        const auto d = distance(members[a].position, members[b].position);
        if ((a == 0 && b == 1) || d < minimum) minimum = d;
    }
    expect(minimum >= whole(2), "WLPA-86 no two spawned members overlap");

    // WLPA-84/95: the first search moves the row-zero anchor off a closed tile. The
    // rear soldiers can still stand on their authored spots, two rows behind the entry.
    // The box is measured from the mapped rows even when the feet are farther apart.
    auto picture = std::vector<std::string>(40, std::string(40, '.'));
    picture[10][10] = '#';
    auto closed = make_field(picture);
    auto displaced = content(closed, false, 9);
    auto& binding = displaced.land.companies.front();
    binding.company.team_type_authored = true;
    for (auto& m : binding.members) m.hard_x = m.hard_y = whole(6);
    auto start = initial;
    start.units[0].position = {whole(200), whole(200), {}};
    auto shifted = take(TacticalSession::create(start, displaced));
    const auto& parent = shifted.land_movement()->squads().front();
    const auto soldiers = shifted.land_movement()->members();
    expect(soldiers.size() == 9 && parent.position.x > whole(210)
        && std::any_of(soldiers.begin(), soldiers.end(), [](const auto& m) { return m.position.x == whole(176); }),
        "the anchor moves to open ground without dragging the rear row with it");
    expect(parent.rear_extent == whole(24) && std::all_of(soldiers.begin(), soldiers.end(), [](const auto& m) {
        return (m.slot.x == Fixed{} || m.slot.x == whole(-12) || m.slot.x == whole(-24))
            && (m.slot.y == whole(-12) || m.slot.y == Fixed{} || m.slot.y == whole(12));
    }), "a displaced soldier cannot inflate the three by three squad box");

    // The entry rule holds for any row geometry: three members of one squad (two in row 0, one in row 1) whose single
    // row-1 member is nearer the layout centre than either row-0 member. The anchor is still a row-0 member, on the entry.
    auto odd = content(field, false, 3);
    auto& odd_company = odd.land.companies.front();
    odd_company.company.team_type_authored = true; odd_company.company.max_squad_size = 3;
    for (auto& member : odd_company.members) { member.hard_x = Fixed::from_ratio(1, 2).value(); member.hard_y = whole(4); }
    auto odd_session = take(TacticalSession::create(initial, odd));
    const auto odd_squads = odd_session.land_movement()->squads();
    expect(odd_squads.size() == 1 && odd_session.land_movement()->members().size() == 3, "WLPA-86 odd geometry spawns one three-man squad");
    if (odd_squads.size() == 1)
        expect(odd_squads[0].position == sim::math::Vec2{initial.units[0].position.x, initial.units[0].position.y},
            "WLPA-86 the first parent stands on the entry even when a row-1 member is nearest the layout centre");
}
}
int main() {
    try {
        independent_motion(); transition_arrival(); paid_speed(); direct_production();
        session_contracts(); spawn_rows_layout(); stress();
        return checks.finish();
    }
    catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
}
