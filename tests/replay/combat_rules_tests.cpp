// Targeting and weapon-service rules pinned one by one (legacy #746, #754): each case cites its rule
// and fails when the rule's branch is removed. The multi-unit cases run the shared session fixture;
// the draw cases step one unit in a hand-built world, so the expected draw can be repeated here.
#include "combat_support.hpp"
#include "../../src/sim/tactical/combat_internal.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <set>
#include <string>
#include <vector>

namespace combat_test_support {

namespace {

namespace detail = tactical::detail;

// One shooter (unit 1, player 1) at the origin and one target (unit 2, player 2).
struct Duel {
    std::vector<tactical::Player> players{{1, 1, 1, tactical::player_flag_commandable},
        {2, 2, 2, tactical::player_flag_commandable}};
    std::vector<tactical::SnapshotPlayer> relationships{{1, 1, false}, {2, 2, false}};
    tactical::CombatTable content;
    tactical::CombatProfile shooter;
    tactical::CombatProfile victim;
    tactical::CombatState state;
    detail::CombatWorld world;

    explicit Duel(const tactical::WeaponProfile& weapon, const math::Vec3 target_position) {
        shooter.type_id = shooter_type;
        shooter.category_bits = fighter_bit;
        shooter.weapons = {weapon};
        victim.type_id = bomber_type;
        victim.category_bits = bomber_bit;
        state.attack_target = 2;
        state.direct = true;
        state.weapons.resize(1);
        state.weapons[0].pulses_left = weapon.pulse_count;
        world.players = players;
        world.relationships = relationships;
        world.table = &content;
        world.seed = 754;
        detail::CombatUnit self;
        self.id = 1;
        self.owner = self.team = 1;
        self.profile = &shooter;
        self.combat = &state;
        self.transform = math::identity_matrix();
        detail::CombatUnit target;
        target.id = 2;
        target.owner = target.team = 2;
        target.visible_to = 1;
        target.position = target.previous_position = target_position;
        target.transform = math::to_matrix(math::identity_quat(), target_position).value();
        target.profile = &victim;
        world.units = {self, target};
    }
    Duel(const Duel&) = delete;
    Duel& operator=(const Duel&) = delete;

    std::vector<tactical::CombatEvent> step(const std::uint64_t frame) {
        world.frame = frame;
        const auto stepped = detail::step_combat(world, world.units.front());
        expect(static_cast<bool>(stepped), "a rule duel steps");
        if (!stepped) return {};
        state = stepped.value().state;
        return stepped.value().events;
    }
};

[[nodiscard]] std::size_t shots_at(const std::vector<Shot>& events, const eawr::sim::EntityId shooter,
    const eawr::sim::EntityId target) {
    return static_cast<std::size_t>(std::count_if(events.begin(), events.end(), [&](const Shot& shot) {
        return shot.kind == tactical::CombatEventKind::weapon_fired && shot.shooter == shooter && shot.target == target;
    }));
}

} // namespace

// WCC-12 (T-05): a scan skips every player of the owner's team, starts at a drawn player and keeps the
// best of the last visited player that has one, whatever an earlier player's best scored. The unit's first
// scan comes one scan period after its creation (FC-06): until then it takes no target.
void test_scan_across_players() {
    const auto content = table();
    std::set<eawr::sim::EntityId> taken;
    for (std::uint64_t seed = 1; seed <= 24; ++seed) {
        auto staged = setup({unit(1, gunship_type, 1, at(0, 0)), unit(2, transport_type, 3, at(100, 0)),
            unit(3, bomber_type, 2, at(200, 0)), unit(4, fighter_type, 2, at(250, 0)), unit(5, fighter_type, 4, at(600, 0))});
        staged.seed = seed;
        staged.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable},
            {3, 1, 1, tactical::player_flag_commandable}, {4, 2, 2, tactical::player_flag_commandable}};
        auto value = session(staged, content);
        // FC-06: created at frame 0, the unit draws the frame of its first scan, 30 + 0..15.
        tactical::CombatRandom creation(seed, 0, 1, tactical::first_scan_slot);
        const std::uint64_t scan_frame = 30 + creation.uniform(0, 15);
        for (std::uint64_t frame = 0; frame < scan_frame; ++frame) {
            static_cast<void>(run(value, 1));
            const auto waiting = value.combat_state(1);
            expect(waiting && waiting->attack_target == 0 && waiting->next_scan_frame == scan_frame,
                "FC-06: no target is taken before the first scan; seed " + std::to_string(seed) + ", frame "
                    + std::to_string(frame));
        }
        static_cast<void>(run(value, 1));
        // The scan's draws, keyed by its own frame: the next scan's delay, then the first player's index.
        tactical::CombatRandom random(seed, scan_frame, 1, tactical::ship_slot);
        const auto delay = random.uniform(0, 15);
        const auto first = random.uniform(0, 3);
        // Players 1 to 4 in a cycle: from 1 or 2 the last hostile one is 4, from 3 or 4 it is 2.
        const eawr::sim::EntityId expected = first < 2 ? 5 : 3;
        const auto state = value.combat_state(1);
        expect(state && state->attack_target == expected && !state->direct,
            "WCC-12: the last visited hostile player's best is taken; seed " + std::to_string(seed) + " took "
                + std::to_string(state ? state->attack_target : 0) + ", expected " + std::to_string(expected));
        expect(state && state->next_scan_frame == scan_frame + 30 + delay, "WCC-12: the scan sets the next one 30 to 45 frames on");
        if (state) taken.insert(state->attack_target);
    }
    expect(taken == std::set<eawr::sim::EntityId>{3, 5}, "WCC-12: the seeds cover both visiting orders, never the ally");
}

// WCC-13 (T-01): a ship-level target that is fogged to the owner is dropped at once, ordered or not, and
// the drop ends that targeting turn: no scan follows although one is due and another enemy is in sight.
void test_fogged_ship_target_drop() {
    for (const bool ordered : {false, true}) {
        // The gunship sees 100 units; the ally at the target sees it until it leaves.
        const std::vector<tactical::SensorProfile> eyes{{shooter_type, units(300)}, {bomber_type, units(100)},
            {gunship_type, units(100)}};
        std::vector<std::string> reference;
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            auto created = tactical::TacticalSession::create(setup({unit(1, gunship_type, 1, at(0, 0)),
                unit(2, bomber_type, 2, at(500, 0), true), unit(3, shooter_type, 1, at(500, 200))}),
                eyes, {}, {}, std::nullopt, table());
            expect(static_cast<bool>(created), "WCC-13: the spotter session is created");
            if (!created) return;
            auto value = std::move(created).value();
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            const auto advance = [&](const unsigned ticks) {
                for (unsigned tick = 0; tick < ticks; ++tick) {
                    const auto stepped = value.step(executor);
                    expect(static_cast<bool>(stepped), "WCC-13: the spotter session steps");
                    if (stepped) hashes.push_back(stepped.value().state_sha256);
                }
            };
            if (ordered) {
                expect(static_cast<bool>(value.submit({{0, 1, 0}, {1}, tactical::AttackPayload{2}})), "WCC-13: the order submits");
            }
            advance(60);
            auto state = value.combat_state(1);
            expect(state && state->attack_target == 2 && state->direct == ordered, "WCC-13: a target in sight is held");
            expect(static_cast<bool>(value.stage_remove(3)), "WCC-13: the spotter leaves");
            advance(2); // the spotter leaves with the first frame; the next one reads its fog
            state = value.combat_state(1);
            expect(state && state->attack_target == 0 && !state->direct, "WCC-13: a fogged target is dropped at once");
            advance(60);
            state = value.combat_state(1);
            expect(state && state->attack_target == 0, "WCC-13: a fogged enemy is not taken again");
            if (reference.empty()) reference = hashes;
            else expect(hashes == reference, "WCC-13: the fog drop is identical on 1/2/4/8 workers");
        }
    }
    auto gun = ion();
    gun.hardpoint = tactical::object_weapon;
    gun.has_fire_b = false;
    gun.cone_width = gun.cone_height = units(360);
    Duel duel(gun, at(300, 0));
    duel.shooter.max_attack_distance = units(1000);
    auto other = duel.world.units.back();
    other.id = 3;
    other.position = other.previous_position = at(400, 0);
    duel.world.units.push_back(other);
    std::vector<tactical::SpaceBody> bodies;
    for (const auto& entry : duel.world.units) bodies.push_back({entry.id, entry.owner, entry.position});
    duel.world.index = tactical::SpaceIndex::build(bodies).value();
    duel.world.units[1].visible_to = 0;
    duel.state.direct = false;
    duel.state.next_scan_frame = 10;
    expect(duel.step(100).empty() && duel.state.attack_target == 0 && duel.state.next_scan_frame == 10,
        "WCC-13: the drop ends the targeting turn without the due scan");
    static_cast<void>(duel.step(101));
    expect(duel.state.attack_target == 3 && duel.state.next_scan_frame >= 131, "WCC-13: the next turn scans");
}

// WCC-20 (W-04): while the ordered target's category is one the weapon may not fire at, the weapon does
// nothing, not even with both opportunity flags on and an enemy it could fire at in its cone.
void test_ordered_restricted_target() {
    const auto staged = setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, fighter_type, 2, at(300, 20), true),
        unit(3, bomber_type, 2, at(420, -30), true)});
    auto value = session(staged, table(bomber_bit));
    expect(static_cast<bool>(value.submit({{0, 1, 0}, {1}, tactical::AttackPayload{3}})), "WCC-20: the order submits");
    expect(run(value, 200).empty(), "WCC-20: a restricted ordered target silences the weapon, opportunity fire included");
    const auto state = value.combat_state(1);
    expect(state && state->direct && state->attack_target == 3, "WCC-20: the order itself stands");
    expect(static_cast<bool>(value.submit({{200, 1, 1}, {1}, tactical::StopPayload{}})), "WCC-20: the stop submits");
    expect(shots_at(run(value, 200), 1, 2) > 0, "WCC-20: without the order the weapon takes the fighter again");
}

// WWP-08, WWP-11 (W-04): Allow_Opportunity_Fire_When_Idle gates the weapon of a unit without an ordered
// target, Allow_Opportunity_Fire_When_Targeting the one whose ordered attempt has just failed.
void test_opportunity_flags() {
    const auto staged = setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, fighter_type, 2, at(300, 20), true),
        unit(3, bomber_type, 2, at(-300, 0), true)});
    for (const bool idle : {false, true}) {
        for (const bool targeting : {false, true}) {
            auto content = table();
            auto& weapon = content.profiles[0].weapons[0];
            weapon.opportunity_when_idle = idle;
            weapon.opportunity_when_targeting = targeting;
            auto free = session(staged, content);
            const auto unordered = run(free, 200);
            expect(idle ? shots_at(unordered, 1, 2) > 0 : unordered.empty(),
                "WWP-08: without an ordered target only the idle flag lets the weapon fire");
            // The bomber stands behind the fixed hardpoint, so every ordered attempt fails.
            auto busy = session(staged, content);
            expect(static_cast<bool>(busy.submit({{0, 1, 0}, {1}, tactical::AttackPayload{3}})), "WWP-11: the order submits");
            const auto ordered = run(busy, 200);
            expect(targeting ? shots_at(ordered, 1, 2) > 0 : ordered.empty(),
                "WWP-11: after a failed ordered attempt only the targeting flag lets the weapon fire");
        }
    }
}

// WWP-02 (W-02): the recharge of a destroyed weapon hardpoint stops where it was.
void test_destroyed_hardpoint_recharge() {
    Duel duel(ion(), at(300, 0));
    tactical::DurabilityProfile body;
    body.type_id = shooter_type;
    body.max_hull = units(1000);
    body.hardpoints = {{tactical::HardpointRole::weapon, true, units(100), {}, {}}};
    auto health = tactical::full_durability(body);
    duel.world.units.front().durability_profile = &body;
    duel.world.units.front().durability = &health;
    duel.state.weapons[0].countdown = 40;
    for (std::uint64_t frame = 100; frame < 110; ++frame) static_cast<void>(duel.step(frame));
    expect(duel.state.weapons[0].countdown == 30, "WWP-02: a standing hardpoint recharges one frame a frame");
    health.hardpoints[0] = Fixed{};
    std::size_t shots = 0;
    for (std::uint64_t frame = 110; frame < 200; ++frame) shots += duel.step(frame).size();
    expect(duel.state.weapons[0].countdown == 30 && shots == 0, "WWP-02: a destroyed one freezes and never fires");
    health.hardpoints[0] = units(100);
    static_cast<void>(duel.step(200));
    expect(duel.state.weapons[0].countdown == 29, "WWP-02: a repaired one goes on from there");
}

// W-08: a unit enters with a full burst and each weapon's countdown drawn from 0 to
// trunc(Fire_Max_Recharge_Seconds x 30), both bounds included.
void test_initial_countdown() {
    auto content = table();
    auto second = ion();
    second.hardpoint = 1;
    second.max_recharge_hundredths = 119; // 35.7 frames
    second.pulse_count = 5;
    auto& profile = content.profiles[0];
    profile.weapons.push_back(second);
    std::array<std::set<std::uint32_t>, 2> drawn;
    bool full = true;
    for (eawr::sim::EntityId id = 1; id <= 3000; ++id) {
        const auto state = tactical::initial_combat(profile, 754, 0, id);
        for (std::size_t slot = 0; slot < 2; ++slot) {
            drawn[slot].insert(state.weapons[slot].countdown);
            full = full && state.weapons[slot].pulses_left == profile.weapons[slot].pulse_count;
        }
    }
    expect(full, "W-08: every weapon enters with a full burst");
    expect(drawn[0].size() == 106 && *drawn[0].begin() == 0 && *drawn[0].rbegin() == 105,
        "W-08: a 3.5 s recharge draws every countdown from 0 to 105");
    expect(drawn[1].size() == 36 && *drawn[1].begin() == 0 && *drawn[1].rbegin() == 35,
        "W-08: a 1.19 s recharge truncates to 35 frames");
    const auto staged = setup({unit(1, shooter_type, 1, at(0, 0)), unit(2, bomber_type, 2, at(300, 0))});
    const auto value = session(staged, content);
    expect(value.combat_state(1) == tactical::initial_combat(profile, staged.seed, 0, 1),
        "W-08: a session's unit enters with that draw");
}

// WWP-25 (DG-24): a hardpoint's shot is drawn off its led point by up to r on each axis, r = the planar
// distance from the weapon midpoint to the aim point x twice the inaccuracy / the weapon's range. The first
// row that names one of the target's categories counts; without one the shot goes to the point.
void test_hardpoint_scatter() {
    auto gun = ion();
    gun.cone_width = gun.cone_height = units(360);
    gun.shot.emplace();
    gun.shot->speed = units(25);
    gun.shot->max_travel = units(700);
    // Midpoint (5, 0, 0); the aim point is 560 away in the plane and 200 above it.
    const auto aim_point = at(341, 448, 200);
    const auto scatter = [&](const std::vector<tactical::InaccuracyRow>& rows) {
        auto weapon = gun;
        weapon.shot->inaccuracy = rows;
        Duel duel(weapon, aim_point);
        duel.victim.hardpoints = {{0, at(0, 0), true}};
        std::array<std::int64_t, 3> widest{};
        for (std::uint64_t frame = 100; frame < 400; ++frame) {
            duel.state.weapons[0].countdown = 0;
            duel.state.weapons[0].pulses_left = 2;
            const auto events = duel.step(frame);
            expect(events.size() == 1, "WWP-25: the scattered hardpoint fires every frame");
            if (events.size() != 1) break;
            const auto& aim = events.front().aim;
            const std::array<std::int64_t, 3> off{aim.x.raw() - aim_point.x.raw(), aim.y.raw() - aim_point.y.raw(),
                aim.z.raw() - aim_point.z.raw()};
            for (std::size_t axis = 0; axis < 3; ++axis) widest[axis] = std::max<std::int64_t>(widest[axis], std::llabs(off[axis]));
        }
        return widest;
    };
    const auto covers = [&](const std::array<std::int64_t, 3>& widest, const std::int64_t radius) {
        return std::all_of(widest.begin(), widest.end(),
            [&](const std::int64_t value) { return value > radius * one * 9 / 10 && value <= radius * one; });
    };
    // r = 560 x 2 x 30 / 700 = 48 units, and 144 with the second row's 90.
    expect(covers(scatter({{fighter_bit, units(5)}, {bomber_bit, units(30)}, {bomber_bit | fighter_bit, units(90)}}), 48),
        "WWP-25: the first row naming the target's category scatters by its doubled share of the planar distance");
    expect(covers(scatter({{bomber_bit | fighter_bit, units(90)}, {bomber_bit, units(30)}}), 144),
        "WWP-25: the rows count in authored order");
    expect(scatter({{fighter_bit, units(30)}}) == std::array<std::int64_t, 3>{},
        "WWP-25: without a row for the target's category the shot does not scatter");
}

} // namespace combat_test_support
