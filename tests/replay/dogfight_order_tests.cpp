#include "dogfight_support.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace dogfight_test_support {

// OR-22/23/25: stock TIE-bomber flight and torpedo timing, with synthetic frigate
// geometry to distinguish an explicit far attachment from both autonomous choices.
void test_bomber_hardpoint_approach() {
    for (const std::string variant : {"far", "fogged", "other-destroyed", "moving", "in-range", "ordered-destroyed",
             "fog-lost", "autonomous"}) {
        std::vector<std::string> reference;
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            const auto label = "bomber hardpoint " + variant + "/" + std::to_string(workers);
            const bool fogged = variant == "fogged";
            const bool moving = variant == "moving";
            const bool lost = variant == "ordered-destroyed";
            const bool fog_lost = variant == "fog-lost";
            const bool autonomous = variant == "autonomous";
            tactical::TacticalSetup setup;
            setup.seed = seed;
            setup.players = players();
            const auto start = variant == "in-range" || autonomous ? -300 : -1500;
            setup.units = {unit(10, trio_type, empire, at(start, 0)),
                unit(11, craft_type, empire, at(start, 0)), unit(12, craft_type, empire, at(start - 20, 20)),
                unit(13, craft_type, empire, at(start - 20, -20)), unit(14, craft_type, empire, at(start - 40, 0)),
                unit(20, frigate_type, rebel, at(0, 0))};
            setup.squadrons = {{10, {11, 12, 13, 14}}};
            auto flight = motion();
            auto& bomber = flight.squadrons.craft.front();
            bomber.max_speed = units(3);
            bomber.min_speed = units(2);
            bomber.rate_of_turn = Fixed::from_raw(one * 13 / 10);
            bomber.lift = units(3);
            bomber.thrust = units(1);
            bomber.roll_rate = units(3);
            bomber.bank_angle = units(30);
            bomber.strafe_distance = units(500);
            auto& team = flight.squadrons.squadrons.front();
            team.members.push_back(craft_type);
            team.offsets.push_back(at(-40, 0));
            if (moving) {
                tactical::MotionProfile ship;
                ship.type_id = frigate_type;
                ship.max_speed = ship.acceleration = ship.deceleration = units(1);
                ship.rate_of_turn = units(90);
                ship.turn_in_place_slowdown = units(1);
                flight.profiles = {ship};
            }
            auto health = durability(1000000);
            health.damage.emplace();
            health.damage->shield_recharge_frames = 30;
            tactical::HardpointProfile point;
            point.role = tactical::HardpointRole::weapon;
            point.destroyable = true;
            point.max_health = units(100000);
            health.profiles.back().hardpoints = {point, point, point};
            auto guns = combat();
            // 0 is nearest, 1 is highest ranked, and the ordered 2 is neither.
            guns.priority_sets.front().hardpoint_ranks = {units(1000), units(2), units(1), units(3)};
            auto& weapon = guns.profiles.front().weapons.front();
            weapon.range = units(700);
            weapon.min_recharge_hundredths = weapon.max_recharge_hundredths = 800;
            weapon.pulse_count = 2;
            weapon.pulse_delay_frames = 4;
            weapon.cone_width = weapon.cone_height = units(30);
            auto& frigate = guns.profiles.back();
            frigate.hardpoints = {{0, at(-80, 0), true, 1}, {1, at(0, -60), true, 2}, {2, at(80, 40), true, 3}};
            frigate.collision = tactical::CollisionBox{at(-100, -100, -100), at(100, 100, 100)};
            frigate.aimed_routes = {0, 1, 2};
            const auto reveal = fog_lost ? 100 : (fogged ? 900 : 8000);
            std::vector<tactical::SensorProfile> sight{{craft_type, units(reveal)},
                {trio_type, units(reveal)}, {frigate_type, units(8000)}};
            if (fog_lost) {
                // A short reveal radius can still contact the ship as the craft fly past.
                // Disable both friendly reveal sources to keep this loss control fogged.
                sight[0].reveals = sight[1].reveals = false;
            }
            auto made = tactical::TacticalSession::create(setup, sight, health, flight, std::nullopt, guns);
            expect(static_cast<bool>(made), label + ": session builds");
            if (!made) continue;
            auto session = std::move(made).value();
            if (!autonomous) expect(static_cast<bool>(session.submit({{0, empire, 1}, {10}, tactical::AttackPayload{20, 2}})),
                label + ": order submits");
            if (moving) expect(static_cast<bool>(session.submit({{0, rebel, 1}, {20}, tactical::MovePayload{at(1200, 0)}})),
                label + ": target move submits");
            if (variant == "other-destroyed" || lost) expect(static_cast<bool>(session.submit({{50, empire, 2}, {20},
                tactical::DamagePayload{units(100000), lost ? 2U : 0U}})), label + ": destruction submits");
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            bool kept = true, aimed = true, hit = true, fell_back = false, released = false;
            std::set<EntityId> shooters, hitters;
            for (int tick = 0; tick < 1500; ++tick) {
                const auto step = session.step(executor);
                expect(static_cast<bool>(step), label + ": step succeeds");
                if (!step) break;
                if (workers == 1) reference.push_back(step.value().state_sha256);
                else expect(static_cast<std::size_t>(tick) < reference.size() && step.value().state_sha256 == reference[tick],
                    label + ": hashes match one worker");
                if (fog_lost) {
                    for (const auto& instance : step.value().snapshot->instances()) {
                        if (instance.entity_id == 20) expect((instance.visible_to & 1U) == 0,
                            label + ": the loss control remains fogged to the attacking player");
                    }
                }
                // FO-03: the command reaches the craft in their next service.
                if (step.value().completed_tick == 1) continue;
                const auto state = session.squadron_state(10);
                const bool standing = !lost || step.value().completed_tick <= 50;
                for (const EntityId id : {EntityId{11}, EntityId{12}, EntityId{13}, EntityId{14}}) {
                    const auto craft = session.combat_state(id);
                    const bool retains = craft && craft->attack_target == 20 && craft->direct && craft->attack_hardpoint == 2;
                    if (autonomous) {
                        kept = kept && craft && !craft->direct && craft->attack_hardpoint != 2;
                    } else if (fog_lost && state && !state->approach && state->target == 0) {
                        released = true;
                        kept = kept && craft && !craft->direct && craft->attack_hardpoint == tactical::no_hardpoint;
                    } else if (standing && !retains) {
                        if (kept) std::cout << label << " first loss tick=" << step.value().completed_tick << " craft=" << id
                            << " target=" << (craft ? craft->attack_target : 0) << " direct=" << (craft && craft->direct)
                            << " hardpoint=" << (craft ? craft->attack_hardpoint : tactical::no_hardpoint)
                            << " team-hardpoint=" << (state ? state->target_hardpoint : tactical::attack_hull) << '\n';
                        kept = false;
                    }
                }
                for (const auto& event : step.value().snapshot->combat_events()) {
                    if (event.target != 20 || event.shooter < 11 || event.shooter > 14) continue;
                    if (event.kind == tactical::CombatEventKind::weapon_fired) {
                        shooters.insert(event.shooter);
                        if (standing) aimed = aimed && event.target_hardpoint == (autonomous ? 1U : 2U);
                        else fell_back = fell_back || event.target_hardpoint != 2;
                    }
                    if (event.kind == tactical::CombatEventKind::projectile_hit && standing) {
                        hitters.insert(event.shooter);
                        hit = hit && event.target_hardpoint == (autonomous ? 1U : 2U);
                    }
                }
            }
            expect(kept, label + ": every craft preserves the active order and clears it when lost");
            expect(aimed && hit, label + ": every shot and hit names the standing ordered hardpoint");
            if (fog_lost) expect(released && shooters.empty() && hitters.empty(),
                label + ": fog still blocks fire and ends an approach that never reveals its target");
            else expect(shooters.size() == 4 && (lost || hitters.size() == 4), label + ": all four bombers fire and hit");
            expect(!lost || fell_back, label + ": destroying the ordered hardpoint permits fallback");
            std::cout << label << " kept=" << kept << " aimed=" << aimed << " hit=" << hit
                << " shooters=" << shooters.size() << " hitters=" << hitters.size() << '\n';
        }
    }
}

// the rebels then order 20 onto hardpoint 1 of the empire frigate 40. The service turns 20 back
// on squadron 10 (FD-04, its target no longer a craft of a squadron), and the ordered hardpoint
// would name a hardpoint of another target: neither the squadron's state nor its craft's weapons
// may keep it.
void test_retarget_clears_the_hardpoint() {
    auto fixture = trio_fight();
    fixture.setup.units.push_back(unit(40, frigate_type, empire, at(0, 2500)));
    tactical::HardpointProfile hardpoint;
    hardpoint.role = tactical::HardpointRole::weapon;
    hardpoint.destroyable = true;
    hardpoint.max_health = units(100);
    for (auto& profile : fixture.durability.profiles) {
        if (profile.type_id == frigate_type) profile.hardpoints = {hardpoint, hardpoint};
    }
    for (auto& profile : fixture.weapons.profiles) {
        if (profile.type_id == frigate_type) profile.hardpoints = {{0, at(0, -30), true}, {1, at(0, 30), true}};
    }
    constexpr std::uint64_t order_tick = 500;
    fixture.orders.push_back({rebel, 20, tactical::AttackPayload{40, 1}, {}, order_tick});
    bool fighting = false;
    bool retargeted = false;
    bool stale = false;
    bool craft_stale = false;
    const auto hashes = run(fixture, 1, 700, [&](const tactical::TacticalSession& session, const tactical::TacticalTick& tick) {
        const auto rebels = session.squadron_state(20);
        const auto empires = session.squadron_state(10);
        if (!rebels || !empires) return;
        if (tick.completed_tick + 1 == order_tick) {
            fighting = rebels->joined && empires->joined && rebels->cell == empires->cell;
        }
        if (tick.completed_tick < order_tick) return;
        retargeted = retargeted || rebels->target == 10;
        stale = stale || (rebels->target_hardpoint != tactical::attack_hull && rebels->target != 40);
        for (const EntityId craft : {EntityId{21}, EntityId{22}, EntityId{23}}) {
            const auto combat_state = session.combat_state(craft);
            craft_stale = craft_stale
                || (combat_state && combat_state->direct && combat_state->attack_hardpoint != tactical::no_hardpoint
                    && combat_state->attack_target != 40);
        }
    });
    expect(hashes.size() == 700, "C-29: 700 ticks");
    expect(fighting, "C-29: the squadrons fight in one cell when the order comes");
    expect(retargeted, "C-29 (FD-04): the dogfight turns the ordered squadron back on its attacker");
    expect(!stale, "C-29 (OR-23): a retarget clears the squadron's ordered hardpoint");
    expect(!craft_stale, "C-29 (OR-23): no craft keeps a hardpoint of a target it was retargeted from");
    expect_workers(fixture, 700, hashes, "C-29");
}

// FM-28: a squadron sent to attack together with a ship first escorts that ship and takes the attack only once the ship
// has stopped. A move is never held back, with or without a ship, and neither is an attack without one.
void test_group_escort() {
    const auto fixture = [](const bool with_ship, const bool attack) {
        Session value;
        value.setup.seed = seed;
        value.setup.players = players();
        value.setup.units = {unit(10, trio_type, empire, at(-1500, 300)), unit(11, craft_type, empire, at(-1500, 300)),
            unit(12, craft_type, empire, at(-1520, 320)), unit(13, craft_type, empire, at(-1520, 280)),
            unit(30, frigate_type, empire, at(-1600, 0)), unit(40, frigate_type, rebel, at(-700, 700))};
        value.setup.squadrons = {{10, {11, 12, 13}}};
        value.motion = motion();
        tactical::MotionProfile ship;
        ship.type_id = frigate_type;
        ship.max_speed = ship.acceleration = ship.deceleration = units(1);
        ship.rate_of_turn = units(90);
        ship.turn_in_place_slowdown = units(1);
        value.motion.profiles = {ship};
        value.durability = durability(1000000);
        std::vector<EntityId> more;
        if (with_ship) more.push_back(30);
        if (attack) value.orders = {{empire, 10, tactical::AttackPayload{40}, more}};
        else value.orders = {{empire, 10, tactical::MovePayload{at(-900, 0)}, more}};
        return value;
    };
    for (const auto& [with_ship, attack] : {std::pair{true, false}, std::pair{false, false}, std::pair{true, true}, std::pair{false, true}}) {
        const auto label = std::string("FM-28 ") + (attack ? "attack" : "move") + (with_ship ? " with a ship" : " alone");
        const auto session = fixture(with_ship, attack);
        bool seen_first = false, escorted_at_first = false, waited = false, took_order = false, at_once = false;
        const auto hashes = run(session, 1, 900, [&](const tactical::TacticalSession& live, const tactical::TacticalTick& tick) {
            const auto state = live.squadron_state(10);
            if (!state) return;
            if (!seen_first && state->group_order) {
                seen_first = true;
                escorted_at_first = state->mode == tactical::SquadronMode::escort && state->escorted == 30;
            }
            if (state->group_order) waited = true;
            const bool ordered = attack ? state->target == 40 || (state->formation && state->formation->attack_target == 40)
                : state->mode == tactical::SquadronMode::move;
            if (ordered && !took_order) {
                took_order = true;
                const auto ship = position_of(*tick.snapshot, 30);
                // The ship moves at most 1 unit a frame from x = -1600.
                at_once = !ship || ship->x < units(-1590);
            }
        });
        if (with_ship && attack) {
            expect(escorted_at_first, label + ": the squadron first escorts the ship and keeps the attack");
            expect(waited && took_order && !at_once, label + ": it takes the attack once the ship has stopped");
        } else if (!attack) {
            expect(!waited && took_order && at_once, label + ": the squadron flies the move at once");
        } else {
            expect(!waited && took_order, label + ": a squadron sent alone flies the order at once");
        }
        expect_workers(session, 300, std::vector<std::string>(hashes.begin(), hashes.begin() + std::min<std::size_t>(300, hashes.size())), label);
    }
}

// FM-28: squadrons moved together pace each other on shared lanes (FO-10, FO-11); with a ship in the move they only take
// their places.
void test_group_move_lanes() {
    for (const bool with_ship : {false, true}) {
        Session value;
        value.setup.seed = seed;
        value.setup.players = players();
        value.setup.units = {unit(10, trio_type, empire, at(-1500, 40)), unit(11, craft_type, empire, at(-1500, 40)),
            unit(12, craft_type, empire, at(-1520, 60)), unit(13, craft_type, empire, at(-1520, 20)),
            unit(20, trio_type, empire, at(-1500, -40)), unit(21, craft_type, empire, at(-1500, -40)),
            unit(22, craft_type, empire, at(-1520, -20)), unit(23, craft_type, empire, at(-1520, -60)),
            unit(30, frigate_type, empire, at(-1600, 0))};
        value.setup.squadrons = {{10, {11, 12, 13}}, {20, {21, 22, 23}}};
        value.motion = motion();
        tactical::MotionProfile ship;
        ship.type_id = frigate_type;
        ship.max_speed = ship.acceleration = ship.deceleration = units(1);
        ship.rate_of_turn = units(90);
        ship.turn_in_place_slowdown = units(1);
        value.motion.profiles = {ship};
        value.durability = durability(1000000);
        std::vector<EntityId> more{20};
        if (with_ship) more.push_back(30);
        value.orders = {{empire, 10, tactical::MovePayload{at(900, 0)}, more}};
        bool moving = false, laned = false;
        static_cast<void>(run(value, 1, 30, [&](const tactical::TacticalSession& live, const tactical::TacticalTick&) {
            for (const EntityId id : {EntityId{10}, EntityId{20}}) {
                const auto state = live.squadron_state(id);
                if (!state || state->mode != tactical::SquadronMode::move) continue;
                moving = true;
                laned = laned || state->lane.has_value();
            }
        }));
        expect(moving, "FM-28 lanes: the squadrons take the move");
        expect(laned != with_ship, with_ship ? "FM-28 lanes: no shared lanes with a ship in the move"
                                             : "FM-28 lanes: squadrons alone keep their lanes");
    }
}

// FM-28: a lone fighter (a hero ship with no squadron) moved together with a ship flies straight to the point at its own
// speed, ahead of the slower ship.
void test_solo_group_move() {
    constexpr tactical::TypeId hero_type = 210;
    Session value;
    value.setup.seed = seed;
    value.setup.players = players();
    value.setup.units = {unit(14, hero_type, empire, at(-1500, -300)), unit(30, frigate_type, empire, at(-1600, 0))};
    value.motion = motion();
    auto hero = value.motion.squadrons.craft.front();
    hero.type_id = hero_type;
    hero.max_speed = units(4);
    hero.min_speed = units(1);
    value.motion.squadrons.craft.insert(value.motion.squadrons.craft.begin() + 1, hero);
    value.motion.squadrons.squadrons.insert(value.motion.squadrons.squadrons.begin(),
        {hero_type, {hero_type}, {at(0, 0)}, units(1000), units(200), units(300), units(20)});
    value.motion.squadrons.space_idle_speed = {};
    tactical::MotionProfile ship;
    ship.type_id = frigate_type;
    ship.max_speed = ship.acceleration = ship.deceleration = units(2);
    ship.rate_of_turn = units(90);
    ship.turn_in_place_slowdown = units(1);
    value.motion.profiles = {ship};
    value.durability = durability(1000000);
    value.orders = {{empire, 14, tactical::MovePayload{at(900, 0)}, {30}}};
    int frames = 0;
    double hero_left = 1e9, ship_left = 0;
    const auto hashes = run(value, 1, 800, [&](const tactical::TacticalSession&, const tactical::TacticalTick& tick) {
        const auto hero_at = position_of(*tick.snapshot, 14);
        const auto ship_at = position_of(*tick.snapshot, 30);
        if (!hero_at || !ship_at || ++frames != 750) return;
        hero_left = distance(*hero_at, at(900, 0));
        ship_left = distance(*ship_at, at(900, 0));
    });
    // The ship needs about 1250 frames for the 2500 units, the fighter about 600.
    expect(hero_left < 400, "FM-28 solo: the lone fighter is at the destination long before the ship");
    expect(ship_left > 600, "FM-28 solo: the ship is still on its way");
    expect_workers(value, 300, std::vector<std::string>(hashes.begin(), hashes.begin() + std::min<std::size_t>(300, hashes.size())),
        "FM-28 solo");
}

// WSQ-05a: a solo craft whose type authors Create_Team has a team of one: left alone it circles its point as a
// squadron does; without a team it follows the team-less idle rule and, at idle speed 0, stands still (WSQ-05).
void test_solo_team_idle() {
    constexpr tactical::TypeId hero_type = 210;
    for (const bool team : {true, false}) {
        Session value;
        value.setup.seed = seed;
        value.setup.players = players();
        value.setup.units = {unit(14, hero_type, empire, at(-1500, -300))};
        value.motion = motion();
        auto hero = value.motion.squadrons.craft.front();
        hero.type_id = hero_type;
        hero.min_speed = units(1);
        value.motion.squadrons.craft.insert(value.motion.squadrons.craft.begin() + 1, hero);
        tactical::SquadronProfile solo{hero_type, {hero_type}, {at(0, 0)}, units(1000), units(200), units(300), units(20)};
        solo.creates_team = team;
        value.motion.squadrons.squadrons.insert(value.motion.squadrons.squadrons.begin(), solo);
        value.motion.squadrons.space_idle_speed = {};
        value.durability = durability(1000000);
        tactical::SensorProfile sensor{hero_type, {}};
        sensor.reveals = false;
        sensor.team_of_one_range = units(800);
        value.extra_sensors = {sensor};
        std::optional<math::Vec3> earlier;
        int frames = 0;
        double travelled = 0, farthest = 0;
        bool revealed = true;
        static_cast<void>(run(value, 1, 900, [&](const tactical::TacticalSession&, const tactical::TacticalTick& tick) {
            for (const auto& instance : tick.snapshot->instances())
                if (instance.entity_id == 14) revealed = revealed && instance.reveal_range == units(800);
            const auto now = position_of(*tick.snapshot, 14);
            if (!now) return;
            if (++frames > 600) {
                if (earlier) travelled += distance(*earlier, *now);
                earlier = now;
                farthest = std::max(farthest, distance(*now, at(-1500, -300, now->z.raw() / one)));
            }
        }));
        expect(revealed, "V-03: the session publishes the lone craft's team-of-one reveal range");
        if (team) expect(travelled > 100 && farthest < 250, "WSQ-05a: a solo craft with a team circles its point");
        else expect(travelled < 1, "WSQ-05: a team-less solo craft stands still at idle speed 0");
    }
}

// WSQ-05, MV-52: a team-less solo craft idles toward SpaceIdleMovementSpeed only on the map; off it, it idles
// toward a stop.
void test_teamless_idle_off_map() {
    constexpr tactical::TypeId hero_type = 210;
    for (const bool inside : {true, false}) {
        Session value;
        value.setup.seed = seed;
        value.setup.players = players();
        value.setup.units = {unit(14, hero_type, empire, at(-1500, -300))};
        value.motion = motion();
        auto hero = value.motion.squadrons.craft.front();
        hero.type_id = hero_type;
        hero.min_speed = units(1);
        value.motion.squadrons.craft.insert(value.motion.squadrons.craft.begin() + 1, hero);
        tactical::SquadronProfile solo{hero_type, {hero_type}, {at(0, 0)}, units(1000), units(200), units(300), units(20)};
        value.motion.squadrons.squadrons.insert(value.motion.squadrons.squadrons.begin(), solo);
        value.motion.squadrons.space_idle_speed = units(1);
        value.durability = durability(1000000);
        value.box.move_bounds = inside ? tactical::MoveBounds{units(-5000), units(-5000), units(5000), units(5000)}
                                       : tactical::MoveBounds{units(-1000), units(-1000), units(1000), units(1000)};
        std::optional<math::Vec3> earlier;
        int frames = 0;
        double travelled = 0;
        static_cast<void>(run(value, 1, 900, [&](const tactical::TacticalSession&, const tactical::TacticalTick& tick) {
            const auto now = position_of(*tick.snapshot, 14);
            if (!now) return;
            if (++frames > 600) {
                if (earlier) travelled += distance(*earlier, *now);
                earlier = now;
            }
        }));
        if (inside) expect(travelled > 250, "WSQ-05: on the map a team-less craft drifts at SpaceIdleMovementSpeed");
        else expect(travelled < 1, "WSQ-05, MV-52: off the map a team-less craft idles toward a stop");
    }
}

// FO-07, FO-08 (legacy #742): the edges of the merge box and of the speed test, and the row's width. FoC's share of
// the distance is unread between 0.33 and a third, so the 371 case pins the remake's 0.33.
void test_group_merge_box() {
    tactical::GroupSquadron far;
    far.position = at(-1000, 0);
    far.radius = units(30);
    far.max_speed = units(10);
    far.min_speed = units(2);
    far.type = trio_type;
    far.attack_distance = units(500);
    const auto joined = [](const tactical::GroupSquadron& first, const tactical::GroupSquadron& second) {
        const std::array<tactical::GroupSquadron, 2> pair{first, second};
        const auto slots = tactical::squadron_group_slots(pair, at(0, 0));
        expect(slots && slots.value()[0].lane && slots.value()[1].lane, "FO-07: the pair maps");
        return slots && slots.value()[0].lane && slots.value()[1].lane
            && slots.value()[0].lane->formation == slots.value()[1].lane->formation;
    };
    // A third of 1000 units (0.33) plus the other's radius of 40.
    auto other = far;
    other.radius = units(40);
    other.position = at(-900, 369);
    expect(joined(far, other), "FO-07: a radius that reaches the box joins");
    other.position = at(-900, 371);
    expect(!joined(far, other), "FO-07: one that stops short of it flies alone");
    // Close to the destination the box is the radius doubled: 2 x 60 + 40.
    auto close = far;
    close.radius = units(60);
    close.position = at(-100, 0);
    other.position = at(59, 0);
    expect(joined(close, other), "FO-07: near the destination the doubled radius is the box");
    other.position = at(61, 0);
    expect(!joined(close, other), "FO-07: and nothing past it joins");
    // Each one's Min_Speed is at most 0.9 of the other's Max_Speed, tested both ways.
    other.position = at(-900, 0);
    for (const bool swap : {false, true}) {
        auto slow = far;
        auto fast = other;
        fast.max_speed = units(20);
        const auto pair = [&](const std::int64_t minimum) {
            fast.min_speed = Fixed::from_raw(units(minimum).raw() / 10);
            auto first = slow;
            auto second = fast;
            if (swap) {
                std::swap(first, second);
                std::swap(first.position, second.position);
            }
            return joined(first, second);
        };
        expect(pair(89), "FO-07: a minimum of 0.89 of the other's maximum joins");
        expect(!pair(91), "FO-07: a minimum of 0.91 of the other's maximum does not");
    }
    // FO-08: four squadrons of radius 30 cover 4 x 60 x 60, so a row is 1.1 x 120 = 132 wide: two of 60 with three
    // gaps of 4, their centres 32 either side of the path, and the rows' centres 30 either side of the point.
    std::vector<tactical::GroupSquadron> four(4, far);
    for (std::size_t index = 0; index < four.size(); ++index) {
        four[index].position = at(-600, -150 + 100 * static_cast<std::int64_t>(index));
    }
    const auto slots = tactical::squadron_group_slots(four, at(600, 0));
    expect(static_cast<bool>(slots), "FO-08: the four map");
    if (!slots) return;
    for (const auto& slot : slots.value()) {
        expect(slot.lane && std::abs(std::abs(as_double(slot.lane->aside)) - 32.0) < 0.001
                && std::abs(std::abs(as_double(slot.lane->ahead)) - 30.0) < 0.001,
            "FO-08: a row is 1.1 times the root of the summed areas wide");
    }
}

// C-27 (#552, #599, FO-07 to FO-11): four squadrons moved together by one command take four
// slots around the destination and fly their formation's lanes there; moved one by one they
// converge on the one point.
void test_group_move() {
    tactical::GroupSquadron member;
    member.radius = units(30);
    member.max_speed = units(5);
    member.min_speed = units(2);
    member.type = trio_type;
    member.attack_distance = units(500);
    std::vector<tactical::GroupSquadron> four(4, member);
    for (std::size_t index = 0; index < four.size(); ++index) {
        four[index].position = at(-600, -150 + 100 * static_cast<std::int64_t>(index));
    }
    const auto slots = tactical::squadron_group_slots(four, at(600, 0, 7));
    expect(static_cast<bool>(slots), "FO-08: the slots map");
    if (slots) {
        double closest = 1e9;
        for (std::size_t a = 0; a < slots.value().size(); ++a) {
            const auto& slot = slots.value()[a];
            expect(slot.point.z == units(7), "FO-08: a slot keeps the destination's height");
            expect(slot.lane && slot.lane->formation == 0 && slot.lane->direction == at(1, 0),
                "FO-10: every squadron flies the formation's path, started by the first");
            for (std::size_t b = a + 1; b < slots.value().size(); ++b) {
                closest = std::min(closest, distance(slot.point, slots.value()[b].point));
            }
        }
        // Two 60-unit-wide squadrons a row, rows one squadron deep: centres a width apart.
        expect(closest >= 59.0, "FO-09: slots lie a squadron's width apart, closest " + std::to_string(closest));
        // The squadron furthest left of the move (largest y) keeps the left.
        expect(slots.value()[3].point.y > slots.value()[0].point.y, "FO-09: squadrons keep their side of the move");
    }
    // FO-09: a row runs from the right of the move to its left in the order its squadrons stand,
    // and the frontmost fill the first row: moved east from a two-by-two block, each squadron
    // keeps its corner.
    auto block = four;
    block[0].position = at(-600, -50);
    block[1].position = at(-600, 50);
    block[2].position = at(-500, 50);
    block[3].position = at(-500, -50);
    if (const auto corners = tactical::squadron_group_slots(block, at(600, 0)); corners) {
        const auto& c = corners.value();
        expect(c[2].point.x > c[1].point.x && c[3].point.x > c[0].point.x && c[2].point.y > c[3].point.y
                && c[1].point.y > c[0].point.y,
            "FO-09: a two-by-two block keeps its corners");
    } else {
        expect(false, "FO-09: the block maps");
    }
    // FO-09: squadrons of another type fill their own rows (the shorter attack distance first).
    auto mixed = four;
    mixed[1].type = single_type;
    mixed[1].attack_distance = units(300);
    if (const auto rows = tactical::squadron_group_slots(mixed, at(600, 0)); rows) {
        const auto& r = rows.value();
        expect(r[1].lane && r[0].lane && r[1].lane->ahead > r[0].lane->ahead && std::abs(as_double(r[1].lane->aside)) < 0.01,
            "FO-09: a squadron of a shorter-ranged type heads its own row");
    } else {
        expect(false, "FO-09: the mixed formation maps");
    }
    auto far_apart = four;
    far_apart[3].position = at(-600, 3000);
    const auto split = tactical::squadron_group_slots(far_apart, at(600, 0));
    expect(split && split.value()[3].point == at(600, 0) && split.value()[3].lane
            && split.value()[3].lane->origin == far_apart[3].position
            && split.value()[3].lane->ahead == Fixed{} && split.value()[3].lane->aside == Fixed{},
        "FO-07: a squadron far from the others flies alone to the point");

    // WMV-49: only the container's raw type maximum changes merge compatibility.
    for (const auto maximum : {0, 3, 4}) {
        Session fixture;
        fixture.setup.seed = seed;
        fixture.setup.players = players();
        fixture.motion = motion();
        auto& team = fixture.motion.squadrons.squadrons.front();
        team.formation_min_speed = units(3);
        team.formation_merge_max_speed = units(maximum);
        fixture.durability = durability(1000000);
        for (const auto id : {10U, 20U}) {
            const auto y = id == 10 ? 0 : 60;
            fixture.setup.units.push_back(unit(id, trio_type, empire, at(-600, y)));
            fixture.setup.units.push_back(unit(id + 1, craft_type, empire, at(-600, y)));
            fixture.setup.units.push_back(unit(id + 2, craft_type, empire, at(-620, y + 20)));
            fixture.setup.units.push_back(unit(id + 3, craft_type, empire, at(-620, y - 20)));
            fixture.setup.squadrons.push_back({id, {id + 1, id + 2, id + 3}});
        }
        fixture.orders = {{empire, 10, tactical::MovePayload{at(600, 0)}, {20}}};
        std::set<EntityId> formations;
        const auto hashes = run(fixture, 1, 2, [&](const auto& session, const auto& tick) {
            if (tick.completed_tick != 2) return;
            for (const auto id : {10U, 20U}) {
                const auto state = session.squadron_state(id);
                expect(state && state->lane, "WMV-49: both teams retain a movement lane");
                if (state && state->lane) formations.insert(state->lane->formation);
            }
        });
        expect(formations.size() == (maximum == 4 ? 1U : 2U),
            "WMV-49: authored maximum, including zero, controls merge admission independently of child speed");
        expect_workers(fixture, 2, hashes, "WMV-49 container maximum " + std::to_string(maximum));
    }

    // WMV-48: vary only the container's minimum. Merge refusal and row correction
    // must react while every child's own flight profile remains identical.
    std::vector<math::Vec3> zero_positions;
    for (const auto minimum : {0, 4, 6}) {
        Session fixture;
        fixture.setup.seed = seed;
        fixture.setup.players = players();
        fixture.motion = motion();
        fixture.motion.squadrons.squadrons.front().formation_min_speed = units(minimum);
        fixture.durability = durability(1000000);
        for (std::int64_t index = 0; index < 4; ++index) {
            const auto id = static_cast<EntityId>(10 + 10 * index);
            const auto y = -150 + 100 * index;
            fixture.setup.units.push_back(unit(id, trio_type, empire, at(-600, y)));
            fixture.setup.units.push_back(unit(id + 1, craft_type, empire, at(-600, y)));
            fixture.setup.units.push_back(unit(id + 2, craft_type, empire, at(-620, y + 20)));
            fixture.setup.units.push_back(unit(id + 3, craft_type, empire, at(-620, y - 20)));
            fixture.setup.squadrons.push_back({id, {id + 1, id + 2, id + 3}});
        }
        fixture.orders = {{empire, 10, tactical::MovePayload{at(600, 0)}, {20, 30, 40}}};
        std::set<EntityId> formations;
        std::vector<math::Vec3> positions;
        const auto hashes = run(fixture, 1, 30, [&](const auto& session, const auto& tick) {
            if (tick.completed_tick == 2) {
                for (const auto id : {10U, 20U, 30U, 40U}) {
                    const auto state = session.squadron_state(id);
                    expect(state && state->lane, "WMV-48: each moving team has a lane");
                    if (state && state->lane) formations.insert(state->lane->formation);
                }
            }
            if (tick.completed_tick == 30) {
                for (const auto id : {11U, 21U, 31U, 41U}) {
                    if (const auto position = position_of(*tick.snapshot, id)) positions.push_back(*position);
                }
            }
        });
        expect(formations.size() == (minimum == 6 ? 4U : 1U),
            "WMV-48: merge speed compatibility uses the container minimum");
        expect(positions.size() == 4, "WMV-48: the minimum-speed case retains every leader");
        if (minimum == 0) zero_positions = positions;
        if (minimum == 4) expect(positions == zero_positions,
            "WMV-48: the container minimum decides grouping only, not the pace of grouped teams");
        expect_workers(fixture, 30, hashes, "WMV-48 container minimum " + std::to_string(minimum));
    }

    // WMV-48, FO-11: a squadron 600 ahead of its place on a shared move slows to its craft's `Min_Speed` (1.8)
    // and no further, though its team container authors no minimum.
    {
        Session fixture;
        fixture.setup.seed = seed;
        fixture.setup.players = players();
        fixture.motion = motion();
        fixture.durability = durability(1000000);
        for (const auto id : {10U, 20U}) {
            const auto x = id == 10 ? 0 : -600;
            const auto y = id == 10 ? 0 : 60;
            fixture.setup.units.push_back(unit(id, trio_type, empire, at(x, y)));
            fixture.setup.units.push_back(unit(id + 1, craft_type, empire, at(x, y)));
            fixture.setup.units.push_back(unit(id + 2, craft_type, empire, at(x - 20, y + 20)));
            fixture.setup.units.push_back(unit(id + 3, craft_type, empire, at(x - 20, y - 20)));
            fixture.setup.squadrons.push_back({id, {id + 1, id + 2, id + 3}});
        }
        fixture.orders = {{empire, 10, tactical::MovePayload{at(2400, 0)}, {20}}};
        std::optional<math::Vec3> previous;
        double slowest = 1e9;
        double paced = 0.0;
        // From tick 40 the leading squadron has turned onto the path; the other is still behind at tick 120.
        const auto hashes = run(fixture, 1, 120, [&](const auto&, const auto& tick) {
            const auto position = position_of(*tick.snapshot, 11);
            if (position && previous && tick.completed_tick > 40) {
                const double step = distance(*position, *previous);
                slowest = std::min(slowest, step);
                if (tick.completed_tick > 80) paced = std::max(paced, step);
            }
            previous = position;
        });
        expect(slowest > 1.5, "FO-11: the squadron ahead never stops, slowest step " + std::to_string(slowest));
        expect(paced < 3.5, "FO-11: the squadron ahead still slows for the one behind, step " + std::to_string(paced));
        expect_workers(fixture, 120, hashes, "FO-11 squadron ahead on a shared move");
    }

    {
        tactical::SquadronProfile parent;
        auto table = motion().squadrons;
        auto second = table.craft.front();
        second.type_id = craft_type + 1;
        second.min_speed = units(4);
        table.craft = {table.craft.front(), second};
        std::sort(table.craft.begin(), table.craft.end(),
            [](const auto& left, const auto& right) { return left.type_id < right.type_id; });
        expect(tactical::formation_member_minimum(table, nullptr, units(2)) == units(2),
            "FO-11: a missing team profile falls back to the leader craft minimum");
        parent.members = {craft_type, craft_type + 1};
        expect(tactical::formation_member_minimum(table, &parent, units(2)) == units(4),
            "WMV-48: a squadron paces down to the largest minimum of its craft, not its container's 0");
        parent.formation_type_max_speed = units(8);
        parent.formation_deceleration = units(2);
        const auto roster = tactical::formation_member_deceleration(parent, units(4), units(1));
        const auto modified = tactical::formation_member_deceleration(parent, units(4), units(2));
        const auto surviving = tactical::formation_member_deceleration(parent, units(8), units(1));
        expect(roster && modified && surviving && roster.value() == units(1)
            && modified.value() == units(2) && surviving.value() == units(2),
            "WMV-44: live team base speed and the member's own speed modifier scale its override");
        parent.formation_type_max_speed = Fixed{};
        const auto raw_override = tactical::formation_member_deceleration(parent, units(4), units(2));
        expect(raw_override && raw_override.value() == units(2),
            "WMV-44: explicitly zero type maximum bypasses both roster and modifier scaling");
    }
    // FO-10, FO-11: the lane steer and the row keeping.
    // WMV-42/44: independently exercise the forward and sideways correction ceilings.
    {
        std::vector<tactical::LaneMember> lanes(2);
        for (auto& lane : lanes) {
            lane.lane.direction = at(1, 0);
            lane.max_speed = units(30);
        }
        lanes[1].max_speed = units(2);
        lanes[1].position = at(24, 0);
        const auto absent = tactical::formation_lane_flight(lanes, Fixed{}, units(1));
        expect(absent && absent.value()[0].speed == units(2),
            "WMV-42: absent deceleration caps forward correction at formation speed");
        lanes[0].deceleration = Fixed::from_raw(one / 12);
        const auto authored = tactical::formation_lane_flight(lanes, Fixed{}, units(1));
        expect(authored && std::abs(as_double(authored.value()[0].speed) - 4.0) < 1e-5,
            "WMV-42: forward limit is formation speed plus sqrt(twice deceleration times error)");
        lanes[1].position = at(0, 0);
        lanes[0].lane.aside = units(4);
        lanes[0].deceleration = Fixed::from_raw(one / 2);
        const auto side = tactical::formation_lane_flight(lanes, Fixed{}, units(1));
        // Base forward speed 2; shift 4. Length sqrt(17); side ceiling 2+sqrt(4)=4.
        expect(side && std::abs(as_double(side.value()[0].speed) - std::sqrt(17.0)) < 1e-5,
            "WMV-42: positive sideways component respects its own error-based ceiling");
        lanes[0].deceleration = Fixed{};
        const auto zero = tactical::formation_lane_flight(lanes, Fixed{}, units(1));
        expect(zero && std::abs(as_double(zero.value()[0].speed) - std::sqrt(17.0) / 2) < 1e-5,
            "WMV-42: zero deceleration also caps positive sideways correction");
        lanes[0].lane.aside = units(-4);
        const auto negative = tactical::formation_lane_flight(lanes, Fixed{}, units(1));
        expect(negative && std::abs(as_double(negative.value()[0].speed) - 2 * std::sqrt(17.0)) < 1e-5,
            "WMV-42: debug-build sideways ceiling tests the signed positive component");
        lanes[0].lane.aside = Fixed::from_raw(1);
        const auto tiny = tactical::formation_lane_flight(lanes, Fixed{}, units(1));
        expect(tiny && tiny.value()[0].speed == units(2),
            "WMV-42: a tiny nonbinding side correction does not overflow the ceiling quotient");
    }
    // SMS-02: a lone squadron flies at each craft's own maximum, unless its team's speed override paces it.
    {
        std::vector<tactical::LaneMember> lone(1);
        lone[0].lane.direction = at(1, 0);
        lone[0].max_speed = units(2);
        const auto own = tactical::formation_lane_flight(lone, Fixed{}, units(1));
        expect(own && own.value()[0].individual_speed, "SMS-02: a lone squadron without an override flies its craft's own speed");
        lone[0].paced = true;
        const auto paced = tactical::formation_lane_flight(lone, Fixed{}, units(1));
        expect(paced && !paced.value()[0].individual_speed && paced.value()[0].speed == units(2),
            "SMS-02: a lone squadron under its team's speed override flies at that speed");
    }
    // SMS-02: a team's override and the space speed multiplier reach the lane through lane preparation, and a lane's
    // maximum speed is never negative.
    {
        std::vector<tactical::LaneMember> lone(1);
        lone[0].lane.direction = at(1, 0);
        lone[0].max_speed = units(-1);
        lone[0].paced = true;
        expect(!tactical::formation_lane_flight(lone, Fixed{}, units(1)),
            "SMS-02: a lane with a negative maximum speed is refused");
        const auto lone_team = [](const std::optional<Fixed> override_speed, const Fixed multiplier) {
            Session fixture;
            fixture.setup.seed = seed;
            fixture.setup.players = players();
            fixture.motion = motion();
            fixture.motion.rules.speed_multiplier = multiplier;
            fixture.durability = durability(1000000);
            fixture.setup.units = {unit(10, single_type, empire, at(-600, 0)), unit(11, craft_type, empire, at(-600, 0))};
            fixture.setup.squadrons.push_back({10, {11}});
            if (override_speed) fixture.orders.push_back({empire, 10, tactical::ScriptMaxSpeedOverridePayload{true, *override_speed}});
            fixture.orders.push_back({empire, 10, tactical::MovePayload{at(600, 0)}, {}, 2});
            return fixture;
        };
        const auto travel = [](const Session& fixture, bool& laned) {
            double moved = -1;
            laned = false;
            const auto hashes = run(fixture, 1, 120, [&](const auto& session, const auto& tick) {
                if (tick.completed_tick == 60) {
                    const auto state = session.squadron_state(10);
                    laned = state && state->lane;
                }
                if (tick.completed_tick != 120) return;
                if (const auto where = position_of(*tick.snapshot, 11)) moved = distance(*where, at(-600, 0));
            });
            return std::pair{moved, hashes};
        };
        bool laned_free = false, laned_doubled = false, laned_two = false;
        const auto [free_moved, free_hashes] = travel(lone_team(std::nullopt, units(2)), laned_free);
        const auto doubled_fixture = lone_team(units(1), units(2));
        const auto [doubled_moved, doubled_hashes] = travel(doubled_fixture, laned_doubled);
        const auto [two_moved, two_hashes] = travel(lone_team(units(2), units(1)), laned_two);
        expect(laned_free && laned_doubled && laned_two, "SMS-02: a lone team's move flies a lane");
        expect(doubled_moved > 0 && doubled_moved < free_moved,
            "SMS-02: a lone team under its override moves, slower than at its craft's own speed");
        expect(doubled_moved == two_moved,
            "SMS-02: the multiplier scales the team's override in its lane (1 at multiplier 2 flies as 2 at multiplier 1)");
        expect_workers(doubled_fixture, 120, doubled_hashes, "SMS-02 paced lone team");
        for (const auto bad : {units(-1), Fixed{}}) {
            auto refused = lone_team(units(1), bad);
            std::vector<tactical::SensorProfile> sensors{{craft_type, units(8000)}, {single_type, units(8000)}};
            std::sort(sensors.begin(), sensors.end(), [](const auto& x, const auto& y) { return x.type_id < y.type_id; });
            expect(!tactical::TacticalSession::create(refused.setup, sensors, refused.durability, refused.motion, std::nullopt,
                       refused.weapons),
                "SMS-02: a session refuses a table whose space speed multiplier is not positive");
            auto unbound = refused.motion;
            unbound.footprints.clear();
            eawr::core::LoadNoteBuffer notes;
            const auto owned = tactical::prepare_motion(unbound, notes);
            expect(owned && owned.value().rules.speed_multiplier == Fixed::from_raw(1),
                "SMS-02: normalization raises a non-positive multiplier of a squadron-only table to the least positive value");
        }
    }
    {
        std::vector<tactical::LaneMember> lanes(2);
        for (auto& lane : lanes) {
            lane.lane.direction = at(1, 0);
            lane.max_speed = units(5);
            lane.min_speed = units(2);
        }
        lanes[0].position = at(100, 10);   // 10 left of the path, its lane 40 left: 30 to go
        lanes[0].lane.aside = units(40);
        lanes[1].position = at(100, -60);  // level with the first where its slot lies 60 behind
        lanes[1].lane.aside = units(-60);
        lanes[1].lane.ahead = units(-60);
        const auto flights = tactical::formation_lane_flight(lanes, Fixed::from_raw(one / 10), units(30));
        expect(static_cast<bool>(flights), "FO-11: the lane flight computes");
        if (flights) {
            const auto& f = flights.value();
            // (30 - 0.1) / 30 to the left; the second is on its lane.
            expect(std::abs(as_double(f[0].shift) - 29.9 / 30.0) < 1e-3 && f[1].shift.raw() == 0,
                "FO-10: the side error beyond the minimum over the maximum");
            // Ahead of its place by 60 (at least 12, the largest), it slows to the minimum; the
            // first, behind by as much, may speed up only to its own maximum.
            expect(f[1].speed == units(2), "FO-11: a squadron ahead of its row slows to the minimum speed");
            expect(f[0].speed == units(5), "FO-11: no squadron flies faster than its maximum");
        }
    }

    const auto moved = [](const bool together, std::vector<std::vector<math::Vec3>>& centres) {
        Session fixture;
        fixture.setup.seed = seed;
        fixture.setup.players = players();
        std::vector<EntityId> containers;
        for (std::int64_t index = 0; index < 4; ++index) {
            const auto container = static_cast<EntityId>(10 + 10 * index);
            const std::int64_t y = -150 + 100 * index;
            fixture.setup.units.push_back(unit(container, trio_type, empire, at(-600, y)));
            fixture.setup.units.push_back(unit(container + 1, craft_type, empire, at(-600, y)));
            fixture.setup.units.push_back(unit(container + 2, craft_type, empire, at(-620, y + 20)));
            fixture.setup.units.push_back(unit(container + 3, craft_type, empire, at(-620, y - 20)));
            fixture.setup.squadrons.push_back({container, {container + 1, container + 2, container + 3}});
            containers.push_back(container);
        }
        fixture.motion = motion();
        fixture.durability = durability(1000000);
        if (together) {
            fixture.orders = {{empire, containers[0], tactical::MovePayload{at(600, 0)},
                {containers.begin() + 1, containers.end()}}};
        } else {
            for (const auto container : containers) {
                fixture.orders.push_back({empire, container, tactical::MovePayload{at(600, 0)}});
            }
        }
        double closest = 1e9;
        double apart = 0;
        int samples = 0;
        std::uint64_t landed = 0; // the first tick a squadron is no longer on its move
        bool took_off = false;
        std::set<std::pair<std::int64_t, std::int64_t>> anchors;
        centres.assign(containers.size(), {});
        const auto hashes = run(fixture, 1, 400, [&](const tactical::TacticalSession& session, const tactical::TacticalTick& tick) {
            if (tick.completed_tick == 5) {
                for (const auto container : containers) {
                    if (const auto state = session.squadron_state(container)) {
                        anchors.insert({state->anchor.x.raw(), state->anchor.y.raw()});
                    }
                }
            }
            // In flight: every squadron still on its move. At arrival (FO-02) each claims an idle cell
            // (FM-24, #687) and its container moves to the cell's point, 120 units apart where the
            // slots were 60; squadrons whose slots share a cell may pass each other on the way to
            // their cells, which is not the lane flight FO-10 keeps apart.
            bool flying = true;
            for (const auto container : containers) {
                const auto state = session.squadron_state(container);
                flying = flying && state && state->mode == tactical::SquadronMode::move;
            }
            if (flying) {
                took_off = true;
                for (std::size_t index = 0; index < containers.size(); ++index) {
                    if (const auto centre = position_of(*tick.snapshot, containers[index])) centres[index].push_back(*centre);
                }
            } else if (took_off && landed == 0) {
                landed = tick.completed_tick;
            }
            if (tick.completed_tick >= 300) {
                // Arrival: the nearest other squadron centre of each squadron, averaged.
                for (const auto a : containers) {
                    double nearest = 1e9;
                    for (const auto b : containers) {
                        const auto pa = position_of(*tick.snapshot, a);
                        const auto pb = position_of(*tick.snapshot, b);
                        if (b != a && pa && pb) nearest = std::min(nearest, distance(*pa, *pb));
                    }
                    apart += nearest;
                    ++samples;
                }
            }
            if (tick.completed_tick < 100 || tick.completed_tick > 260 || !flying) return;
            for (const auto a : containers) {
                for (const auto b : containers) {
                    if (b <= a) continue;
                    for (EntityId i = 1; i <= 3; ++i) {
                        for (EntityId j = 1; j <= 3; ++j) {
                            const auto pa = position_of(*tick.snapshot, a + i);
                            const auto pb = position_of(*tick.snapshot, b + j);
                            if (pa && pb) closest = std::min(closest, distance(*pa, *pb));
                        }
                    }
                }
            }
        });
        expect_workers(fixture, 400, hashes, together ? "C-27 together" : "C-27 one by one");
        std::cout << "C-27 " << (together ? "together" : "one by one") << ": every squadron on its move until tick " << landed << '\n';
        return std::tuple{anchors.size(), closest, samples > 0 ? apart / samples : 0.0};
    };
    // A lane crossing: two squadrons swap sides of the move (y, the move runs along x) while
    // they are less than a squadron's width (60) apart along it, so one passes through the other.
    const auto crossings = [](const std::vector<std::vector<math::Vec3>>& centres) {
        int count = 0;
        for (std::size_t a = 0; a < centres.size(); ++a) {
            for (std::size_t b = a + 1; b < centres.size(); ++b) {
                const auto ticks = std::min(centres[a].size(), centres[b].size());
                for (std::size_t t = 1; t < ticks; ++t) {
                    const double before = as_double(centres[a][t - 1].y) - as_double(centres[b][t - 1].y);
                    const double now = as_double(centres[a][t].y) - as_double(centres[b][t].y);
                    const double along = std::abs(as_double(centres[a][t].x) - as_double(centres[b][t].x));
                    if ((before < 0) != (now < 0) && along < 60.0) ++count;
                }
            }
        }
        return count;
    };
    std::vector<std::vector<math::Vec3>> together_centres;
    std::vector<std::vector<math::Vec3>> alone_centres;
    const auto [together_slots, together_closest, together_apart] = moved(true, together_centres);
    const auto [alone_slots, alone_closest, alone_apart] = moved(false, alone_centres);
    const int together_crossings = crossings(together_centres);
    std::cout << "C-27: closest craft of different squadrons, ticks 100-260: together " << together_closest
              << ", one by one " << alone_closest << "; lane crossings together " << together_crossings
              << ", one by one " << crossings(alone_centres) << "; mean nearest squadron centre from tick 300: together "
              << together_apart << ", one by one " << alone_apart << '\n';
    expect(together_slots == 4, "C-27 (FO-08): four squadrons moved together hold four points");
    expect(alone_slots == 1, "C-27: four squadrons moved one by one hold one point");
    // FM-24, FM-26 (#687): arrived, each squadron holds its own idle cell, whose point its container
    // stands on, so those moved one by one hold apart too.
    expect(together_apart >= 119.0, "C-27 (FO-09): squadrons moved together hold apart");
    expect(alone_apart >= 119.0, "C-27 (FM-24): squadrons moved one by one hold their own idle cells");
    // FO-10, FO-11 (#599): in flight too. A craft's soft radius here is under 10 units.
    expect(together_closest > 10.0, "C-27 (FO-10): squadrons moved together keep apart in flight, closest "
        + std::to_string(together_closest));
    expect(together_crossings == 0, "C-27 (FO-10): no squadron flies through another's lane");
}

// WSQ-47 (debug build): a new order sets the team's target to none, and with it every member's: no craft keeps the
// escort's own find, so the squadron flies the order and takes a target again only by a fresh scan (WSQ-43). The
// escort's new guard order (as the AI gives it) keeps the target inside the guard reach, the case where a kept target
// would be handed straight back.
void test_order_clears_member_targets() {
    enum class Case { away, past, guard };
    for (const auto variant : {Case::away, Case::past, Case::guard}) {
        const std::string label = std::string("WSQ-47 ")
            + (variant == Case::away ? "move away" : variant == Case::past ? "move past" : "new guard order");
        std::vector<std::string> reference;
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            tactical::TacticalSetup setup;
            setup.seed = seed;
            setup.players = players();
            setup.units = {unit(10, trio_type, empire, at(-1500, 300)), unit(11, craft_type, empire, at(-1500, 300)),
                unit(12, craft_type, empire, at(-1520, 320)), unit(13, craft_type, empire, at(-1520, 280)),
                unit(30, frigate_type, empire, at(-1600, 0)),
                unit(40, frigate_type, rebel, at(variant == Case::away ? -800 : -1100, 0))};
            setup.squadrons = {{10, {11, 12, 13}}};
            const std::vector<tactical::SensorProfile> sensors{{craft_type, units(8000)}, {trio_type, units(8000)},
                {frigate_type, units(8000)}};
            auto created = tactical::TacticalSession::create(setup, sensors, durability(1000000), motion(), std::nullopt, combat());
            expect(static_cast<bool>(created), label + ": the session builds");
            if (!created) continue;
            auto session = std::move(created).value();
            // The guard reach (1000 around the escorted frigate) finds the rebel frigate. Once it is found, the order:
            // a move away, out of the craft's own attack reach (500 and the frigate's extent); a move past it, inside
            // that reach; or the same guard order again.
            expect(static_cast<bool>(session.submit(tactical::PlayerCommand{{0, empire, 1}, {10}, tactical::GuardPayload{{}, 30}})),
                label + ": the guard order submits");
            const tactical::CommandPayload second = variant == Case::away ? tactical::CommandPayload{tactical::MovePayload{at(-5000, 300)}}
                : variant == Case::past ? tactical::CommandPayload{tactical::MovePayload{at(-700, -400)}}
                : tactical::CommandPayload{tactical::GuardPayload{{}, 30}};
            const std::array<EntityId, 3> crafts{11, 12, 13};
            const auto clocks = [&session, &crafts] {
                std::array<std::uint64_t, 3> value{};
                for (std::size_t slot = 0; slot < crafts.size(); ++slot)
                    if (const auto state = session.combat_state(crafts[slot])) value[slot] = state->next_scan_frame;
                return value;
            };
            const auto holds = [&session, &crafts](const EntityId target) {
                for (const auto member : crafts)
                    if (const auto state = session.combat_state(member); state && state->attack_target == target) return true;
                return false;
            };
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            std::optional<std::uint64_t> ordered;
            bool applied = false, checked = false, cleared_after = false, held_after = false, found_again = false;
            std::optional<Fixed> leader_at_order;
            Fixed leader_last{};
            for (int count = 0; count < 300; ++count) {
                const auto before = clocks();
                const auto step = session.step(executor);
                expect(static_cast<bool>(step), label + ": the step completes");
                if (!step) break;
                hashes.push_back(step.value().state_sha256);
                const auto tick = step.value().completed_tick;
                const auto state = session.squadron_state(10);
                const auto leader = position_of(*step.value().snapshot, 11);
                if (!state || !leader) continue;
                const bool team_holds = state->target == 40;
                if (!ordered) {
                    if (!team_holds || !holds(40)) continue;
                    ordered = tick + 1;
                    leader_at_order = leader->x;
                    expect(static_cast<bool>(session.submit(tactical::PlayerCommand{{*ordered, empire, 2}, {10}, second})),
                        label + ": the second order submits");
                    continue;
                }
                // Orders apply after the step's targeting and clear the team's target: the step after the first one
                // without it is the first targeting turn under the order.
                if (!applied) {
                    applied = !team_holds;
                    continue;
                }
                leader_last = leader->x;
                if (!checked) {
                    // WSQ-43: the team holds it again only by a craft's own scan in this step (its clock runs), and a
                    // craft only by such a scan or by the team's share of it.
                    checked = true;
                    const auto after = clocks();
                    bool scanned = false;
                    cleared_after = true;
                    for (std::size_t slot = 0; slot < crafts.size(); ++slot) {
                        const bool fresh = after[slot] != before[slot];
                        scanned = scanned || fresh;
                        const auto member = session.combat_state(crafts[slot]);
                        if (member && member->attack_target == 40 && !fresh && !team_holds) cleared_after = false;
                    }
                    if (team_holds && !scanned) cleared_after = false;
                } else {
                    held_after = held_after || team_holds || holds(40);
                    found_again = found_again || team_holds;
                }
            }
            if (workers == 1) {
                expect(ordered.has_value(), label + ": the escort's own scan finds the rebel frigate");
                expect(checked && cleared_after, label + ": after the order no craft keeps that target, nor the team");
                if (variant == Case::away) {
                    expect(!held_after, label + ": out of the craft's reach no craft takes it again");
                    expect(leader_at_order && as_double(*leader_at_order) - as_double(leader_last) > 600.0,
                        label + ": the squadron flies the move");
                } else {
                    expect(found_again, label + ": a fresh scan finds it again (WSQ-43)");
                }
                reference = hashes;
            } else {
                expect(hashes == reference, label + ": " + std::to_string(workers) + " workers hash like one");
            }
        }
    }
}

// Optional cross-build evidence: the same seeded sessions on the original scan

} // namespace dogfight_test_support
