#include "../net/fake_transport.hpp"
#include "../support/check.hpp"
#include "../support/result_require.hpp"
#include "../support/reverse_partition_executor.hpp"
#include "eawr/core/build_identity.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/net/desync_monitor.hpp"
#include "eawr/net/setup.hpp"
#include "eawr/net/tactical_adapter.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/tactical/space.hpp"
#include "eawr/skirmish/land_start.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace eawr::land_test {
namespace {
using namespace sim::tactical;
using testing::require;
using testing::result_code_colon::require;

sim::MatchAgreement agreement(const skirmish::LandStart& local) {
    const auto& setup = local.start.setup;
    const auto refusal = net::skirmish_start_refusal(setup);
    require(refusal && refusal->reason == net::SetupReason::land_unsupported,
        "a real land start still requires a network provider");
    require(setup.match_identity == local.start.identity && local.content.land_terrain,
        "land setup must carry its own identity and terrain");
    require(local.content.victory.humans == std::vector<PlayerId>{1, 2}
        && local.content.victory.contenders == local.content.victory.humans,
        "only the two human owners may command the stock start");
    return {std::string(core::build_identity()), *setup.match_identity};
}

bool contains(const std::vector<sim::EntityId>& ids, sim::EntityId id) {
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}

struct Squad {
    std::vector<sim::EntityId> bodies;
    sim::math::Fixed reach{};
    std::uint64_t attack_tick{};
    bool operator==(const Squad&) const = default;
};

// The state digest alone does not check the events or the seats' published sight.
struct Frame {
    std::string hash;
    std::array<std::vector<sim::EntityId>, 2> visible;
    std::vector<Event> events;
    std::vector<CombatEvent> combat;
    std::size_t rejections{};
    std::array<std::size_t, 2> direct_shots{};
    std::array<std::vector<std::optional<sim::math::Fixed>>, 2> hull{};
    bool operator==(const Frame&) const = default;
};

Frame observe(const TacticalTick& tick, const TacticalSession& world,
    std::span<const UnitState> companies, const std::array<Squad, 2>& squads) {
    require(tick.snapshot && !tick.state_sha256.empty(), "missing land publication or tick hash");
    const auto& view = *tick.snapshot;
    const auto events = view.events();
    const auto combat = view.combat_events();
    const auto rejected = std::count_if(tick.diagnostics.begin(), tick.diagnostics.end(),
        [](const auto& row) { return row.code == diagnostic_codes::command_rejected; });
    Frame frame{tick.state_sha256, {view.visible_entities(1), view.visible_entities(2)},
        {events.begin(), events.end()}, {combat.begin(), combat.end()}, static_cast<std::size_t>(rejected)};
    for (std::size_t i = 0; i < squads.size(); ++i) {
        const auto& own = squads[i];
        for (const auto id : own.bodies) {
            const auto health = world.durability_state(id);
            frame.hull[i].push_back(health ? std::optional{health->hull} : std::nullopt);
        }
        if (!own.attack_tick || tick.completed_tick <= own.attack_tick) continue;
        for (const auto& event : combat) {
            if (event.kind != CombatEventKind::weapon_fired || !contains(own.bodies, event.shooter)
                || !contains(squads[1 - i].bodies, event.target)) continue;
            // Sample the firing tick itself. A shooter removed during damage
            // resolution cannot witness the order in the published state.
            const auto root = world.unit_state(companies[i].entity_id);
            const auto member = world.unit_state(event.shooter);
            const auto choice = world.combat_state(event.shooter);
            if (!root || !member || !choice || root->owner != companies[i].owner || member->owner != root->owner
                || root->order.kind != OrderKind::attack || root->order.target != companies[1 - i].entity_id
                || root->order.issued_tick != own.attack_tick || member->order != root->order) continue;
            // LC-90: a visible ordered choice retains the scan frame set by
            // the command. An opportunity scan advances it. The same enemy
            // could still have been selected without the command.
            if (choice->direct && choice->next_scan_frame == own.attack_tick && choice->attack_target == event.target)
                ++frame.direct_shots[i];
        }
    }
    return frame;
}

Squad deployed(const TacticalSession& world, const TacticalContent& content, const UnitState& unit) {
    require(world.fog_cells() && world.land_movement(), "stock contact needs land movement and a fog grid");
    const auto visible = world.snapshot()->visible_entities(unit.owner);
    Squad result;
    for (const auto& member : world.land_movement()->members()) {
        const auto state = world.unit_state(member.object).value();
        require(contains(visible, member.object) == (state.owner == unit.owner),
            "each owner must see only its own stock bodies at deployment");
        if (world.land_movement()->squads()[member.squad].object != unit.entity_id) continue;
        const auto* profile = content.combat.find(state.type_id);
        require(state.owner == unit.owner && profile && profile->max_attack_distance && !profile->weapons.empty(),
            "stock squad needs owned, armed members");
        if (result.bodies.empty()) result.reach = *profile->max_attack_distance;
        result.bodies.push_back(member.object);
    }
    require(!result.bodies.empty() && result.reach > sim::math::Fixed{}, "armed stock squad did not deploy");
    return result;
}

UnitState home_vehicle(const TacticalSession& world, const UnitState& company) {
    const auto* movement = world.land_movement();
    require(movement != nullptr, "missing home vehicle movement");
    std::optional<UnitState> body;
    for (const auto& member : movement->members()) {
        const auto& squad = movement->squads()[member.squad];
        if (squad.object != company.entity_id) continue;
        require(!body && !squad.has_formation && member.object != squad.object
            && member.source.kind == units::LandObjectKind::vehicle,
            "expected one independent vehicle under the selected root");
        body = world.unit_state(member.object).value();
    }
    require(body && body->owner == company.owner, "missing owned vehicle at home");
    return *body;
}

void check_contact(const std::array<Squad, 2>& squads, const std::vector<Frame>& frames) {
    std::size_t hits = 0, losses = 0, damaged = 0;
    for (std::size_t i = 0; i < squads.size(); ++i) {
        const auto& own = squads[i];
        const auto& enemy = squads[1 - i];
        std::vector<sim::EntityId> struck;
        std::size_t shots = 0, sight = 0, before = 0, direct = 0;
        for (std::size_t t = 0; t < frames.size(); ++t) {
            const auto& frame = frames[t];
            direct += frame.direct_shots[i];
            if (!sight && std::any_of(enemy.bodies.begin(), enemy.bodies.end(),
                    [&](auto id) { return contains(frame.visible[i], id); })) sight = t + 1;
            for (const auto& event : frame.combat) {
                if (!contains(own.bodies, event.shooter)) continue;
                // LC-90: targeting consumes the previous publication. A flash from
                // this tick's fire must not retroactively grant permission to fire.
                if (event.kind == CombatEventKind::weapon_fired)
                    require(t && contains(frames[t - 1].visible[i], event.target), "shot at a fogged target");
                if (!contains(enemy.bodies, event.target)) continue;
                if (t < own.attack_tick) {
                    before += event.kind == CombatEventKind::weapon_fired;
                    continue;
                }
                shots += event.kind == CombatEventKind::weapon_fired;
                if (event.kind == CombatEventKind::projectile_hit) {
                    ++hits;
                    if (!contains(struck, event.target)) struck.push_back(event.target);
                }
            }
            // A hit can be redirected or damage can be delayed. Require an
            // actual loss on a struck body, without attributing it to a shot.
            for (std::size_t j = 0; t && j < enemy.bodies.size(); ++j) {
                const auto id = enemy.bodies[j];
                if (!contains(struck, id)) continue;
                const auto& previous = frames[t - 1].hull[1 - i][j];
                const auto& current = frame.hull[1 - i][j];
                if (previous && ((current && *current < *previous)
                    || std::any_of(frame.events.begin(), frame.events.end(), [id](const auto& event) {
                        return event.kind == EventKind::unit_destroyed && event.unit == id;
                    }))) ++damaged;
            }
            for (const auto& event : frame.events)
                if (t >= own.attack_tick && event.kind == EventKind::unit_destroyed && contains(enemy.bodies, event.unit))
                    ++losses;
        }
        std::cout << "land contact player=" << i + 1 << " sight=" << sight << " attack=" << own.attack_tick
                  << " shots=" << shots << " pre_attack_shots=" << before << " direct_shots=" << direct << '\n';
        require(sight && sight <= own.attack_tick && shots, "stock squad must acquire and fire at its ordered opponent");
        require(direct > 0, "no shot matched the active squad order and the shooter's direct target");
    }
    std::cout << "land contact hits=" << hits << " losses=" << losses << " damage_samples=" << damaged << '\n';
    require(hits > 0, "no projectile hit between the two commanded squads");
    require(damaged > 0, "no struck member lost hull or was destroyed at or after impact");
}
}

// Test-only, below SetupSession. Each peer supplies its own mounted-data start.
void two_seat_orders(const skirmish::LandStart& host, const skirmish::LandStart& guest,
    std::span<const sim::tactical::UnitState> companies, bool contact, bool vehicles) {
    const auto agreed = agreement(host);
    if (const auto mismatch = sim::describe_mismatch(agreed, agreement(guest)))
        throw std::runtime_error(mismatch->message);
    require(host.start.setup == guest.start.setup
        && host.content.land_terrain->identity() == guest.content.land_terrain->identity(),
        "independent land setups and terrain must agree before lockstep");
    require(companies.size() == 2 && companies[0].owner == 1 && companies[1].owner == 2,
        "one armed stock company per owner");
    // Seat IDs deliberately differ from the player IDs.
    const std::vector<SeatBinding> bindings{{sim::SeatId{2}, 1, true, false}, {sim::SeatId{1}, 2, true, false}};
    testing::FakeNetwork network(2);
    testing::FakeTransport left(network, 0), right(network, 1);
    net::SessionOptions options;
    options.final_tick_count = contact ? 896 : 96;
    net::DesyncOptions monitor;
    monitor.exchange_every = 16;
    monitor.input_delay = options.input_delay;
    monitor.final_tick = options.final_tick_count;
    monitor.build_identity = agreed.build;
    monitor.match_identity = core::sha256_hex(sim::canonical_match_identity(agreed.content));
    monitor.match_setup = require(write_replay({host.start.setup, 0, {}}));
    net::DesyncMonitor first(left, monitor), second(right, monitor);
    sim::InlineExecutor serial;
    platform::ThreadWorkerAdapter parallel(2);
    std::array sessions{
        require(net::TacticalLockstepSession::create(host.start.setup, host.content, left, serial, bindings, options, &first)),
        require(net::TacticalLockstepSession::create(guest.start.setup, guest.content, right, parallel, bindings, options, &second))};
    require(sessions[0].simulation().state_sha256() == sessions[1].simulation().state_sha256(),
        "tick zero must agree after land placement");

    const auto a = companies[0].position, b = companies[1].position;
    using sim::math::Fixed;
    const sim::math::Vec3 destination{Fixed::from_raw(a.x.raw() / 2 + b.x.raw() / 2),
        Fixed::from_raw(a.y.raw() / 2 + b.y.raw() / 2), {}};
    std::array<Squad, 2> squads;
    std::array<UnitState, 2> tanks;
    if (vehicles) {
        require(host.content.land_terrain != guest.content.land_terrain, "vehicle peers shared a terrain instance");
        for (std::size_t i = 0; i < tanks.size(); ++i) {
            tanks[i] = home_vehicle(sessions[0].simulation(), companies[i]);
            require(tanks[i] == home_vehicle(sessions[1].simulation(), companies[i]),
                "vehicle peers disagree on the physical deployment");
        }
    }
    if (contact) {
        for (std::size_t i = 0; i < squads.size(); ++i) {
            squads[i] = deployed(sessions[0].simulation(), host.content, companies[i]);
            require(squads[i] == deployed(sessions[1].simulation(), guest.content, companies[i]),
                "local stock squad membership or attack reach differs");
        }
    }
    std::array<std::vector<Frame>, 2> frames;
    std::array<sim::math::Vec3, 2> placed{};
    constexpr std::uint64_t stop_tick = 8;
    const auto stop_result = stop_tick + options.input_delay + 1;
    const auto rounds = contact ? 9000U : 1000U;
    for (network.round = 0; network.round < rounds && !(first.agreed_end() && second.agreed_end()); ++network.round) {
        for (std::size_t peer = 0; peer < sessions.size(); ++peer) {
            auto& session = sessions[peer];
            const auto& world = session.simulation();
            const auto own = companies[peer].entity_id;
            const auto enemy = companies[1 - peer].entity_id;
            const auto output = require(session.pump(network.round));
            if (!output.completed) continue;
            const auto& tick = *output.completed;
            require(tick.completed_tick == frames[peer].size() + 1, "land peer skipped or repeated a tick");
            const auto& frame = frames[peer].emplace_back(observe(tick, world, companies, squads));
            if (tick.completed_tick == 1) {
                placed[peer] = world.unit_state(own).value().position;
                const auto key = require(session.submit({{own}, MovePayload{destination}}));
                require(key.seat == bindings[peer].seat && key.tick == tick.completed_tick + options.input_delay,
                    "wrong local land seat or tick");
            }
            // Sample just before the delayed move executes, after any spawn settling.
            if (vehicles && tick.completed_tick == 1 + options.input_delay)
                tanks[peer].position = world.unit_state(tanks[peer].entity_id).value().position;
            if (tick.completed_tick == stop_tick) require(session.submit({{enemy}, StopPayload{}}));
            if (tick.completed_tick == stop_result) {
                require(frame.rejections == 2, "both attempts to stop the other owner's company must be refused");
                for (const auto& company : companies) {
                    const auto unit = world.unit_state(company.entity_id);
                    require(unit && unit->order.kind == OrderKind::move && unit->order.destination == destination,
                        "cross-owner stop replaced an accepted land move");
                }
                if (vehicles) {
                    const auto tank = world.unit_state(tanks[peer].entity_id).value();
                    require(tank.order == world.unit_state(own).value().order,
                        "physical vehicle lost the owner's move after the hostile stop");
                }
            }
            if (contact && tick.completed_tick != stop_result)
                require(!frame.rejections, "unexpected rejection during stock contact");
            auto& squad = squads[peer];
            if (contact && squad.attack_tick && tick.completed_tick == squad.attack_tick + 1) {
                const auto unit = world.unit_state(own);
                require(unit && unit->order.kind == OrderKind::attack && unit->order.target == enemy
                    && unit->order.issued_tick == squad.attack_tick,
                    "the owner's attack must be installed before casualties remove the squad");
            }
            if (squad.attack_tick || tick.completed_tick <= stop_result) continue;
            if (contact) {
                // Attacks do not chase. Keep walking until the other squad and
                // a physical member are in sight, inside both leaders' reach.
                const auto& other = squads[1 - peer];
                if (!contains(frame.visible[peer], enemy) || !std::any_of(other.bodies.begin(), other.bodies.end(),
                        [&](auto id) { return contains(frame.visible[peer], id); })) continue;
                const auto reach = std::min(squad.reach, other.reach);
                if (!within_range(world.unit_state(own).value().position, world.unit_state(enemy).value().position,
                        Fixed::from_raw(reach.raw() * 4 / 5), RangeMetric::planar)) continue;
            } else if (tick.completed_tick != 80) continue;
            const auto position = world.unit_state(own).value().position;
            require(position.x != placed[peer].x || position.y != placed[peer].y, "ordered stock company never moved");
            if (vehicles) {
                const auto tank = home_vehicle(world, companies[peer]);
                const auto& before = tanks[peer];
                std::cout << "land home vehicle player=" << tank.owner << " body=" << tank.entity_id
                          << " from=" << before.position.x.raw() << ',' << before.position.y.raw()
                          << " to=" << tank.position.x.raw() << ',' << tank.position.y.raw() << '\n';
                require(tank.entity_id == before.entity_id
                    && (tank.position.x != before.position.x || tank.position.y != before.position.y),
                    "ordered physical vehicle never moved from home");
            }
            if (contact) require(peer == 0 ? position.x > placed[peer].x : position.x < placed[peer].x,
                "stock contact requires both squads to advance along the approach");
            squad.attack_tick = require(session.submit({{own}, AttackPayload{enemy}})).tick;
        }
    }
    require(first.setup_agreed() && second.setup_agreed() && first.agreed_end() && second.agreed_end(),
        "land peers did not agree from tick zero through the final exchange");
    require(frames[0].size() == options.final_tick_count && frames[0] == frames[1],
        "land peer tick hashes, visibility, rejections or events differ");
    const auto& world = sessions[0].simulation();
    if (contact) check_contact(squads, frames[0]);
    else for (std::size_t i = 0; i < companies.size(); ++i) {
        const auto unit = world.unit_state(companies[i].entity_id);
        require(unit && unit->order.kind == OrderKind::attack && unit->order.target == companies[1 - i].entity_id,
            "land attack did not reach the opposing company");
    }
    const auto recording = require(write_replay(world.record()));
    require(recording == require(write_replay(sessions[1].simulation().record())), "land replay bytes differ");
    const auto replay = require(parse_replay(recording));
    require(replay.commands.size() == 6 && replay.final_tick_count == options.final_tick_count,
        "land replay lost a seat command or tick");
    for (std::size_t i = 0; i < companies.size(); ++i) {
        const auto own = companies[i].entity_id, enemy = companies[1 - i].entity_id;
        const auto recorded = [&]<class Payload>(std::uint64_t tick, sim::EntityId unit, const Payload& payload) {
            return std::any_of(replay.commands.begin(), replay.commands.end(), [&](const auto& command) {
                const auto* actual = std::get_if<Payload>(&command.payload);
                return !command.debug && command.key.tick == tick && command.key.player_id == companies[i].owner
                    && command.units.size() == 1 && command.units.front() == unit && actual && *actual == payload;
            });
        };
        require(recorded(1 + options.input_delay, own, MovePayload{destination})
            && recorded(stop_tick + options.input_delay, enemy, StopPayload{})
            && recorded(squads[i].attack_tick, own, AttackPayload{enemy}),
            "land replay must preserve the owner's move, refused hostile stop and attack");
    }
    const auto play = [&](const sim::PartitionExecutor& executor) {
        auto playback = require(TacticalSession::from_replay(replay, guest.content));
        for (const auto& frame : frames[0])
            require(observe(require(playback.step(executor)), playback, companies, squads) == frame,
                "land replay diverged from lockstep");
    };
    for (const auto workers : {4U, 8U}) play(platform::ThreadWorkerAdapter(workers));
    play(test_support::ReverseOrderExecutor(8));
    std::cout << "land two-seat ticks=" << frames[0].size() << " identity=" << monitor.match_identity
              << " replay=" << core::sha256_hex(recording) << " final=" << frames[0].back().hash << '\n';
}
} // namespace eawr::land_test
