// WMV-17 (space-fighters FT-08): how far a squadron follows a target it took itself, what it does once it
// gives up, and the damage record (WTA-30) that extends the range against an attacker.
#include "fighter_support.hpp"
#include "../../src/sim/tactical/combat_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace fighter_test_support {
namespace {

enum class ChaseOrder { none, guard_unit, attack_move };

constexpr tactical::TypeId wing_type = 210; // an unarmed craft that tracks its damage

// Squadron 10 at the origin (a lone craft, or a team with craft 11) and the rebel frigate 20 at (gap, 0), which
// flies away along +x at `speed` from tick 0. The Empire corvette 30 stands at the origin for the guard.
struct ChaseCase {
    bool team{};
    Fixed range{};
    Fixed extension{};
    std::int64_t gap{};
    Fixed speed{};
    int ticks{};
    ChaseOrder order{ChaseOrder::none};
    bool armed{}; // the frigate shoots back
    bool sideways{}; // it flies along +y instead
    bool ambush{}; // the corvette is a rebel that comes down the y axis and shoots; the frigate does not
    std::optional<int> kill{}; // the tick the frigate dies
    std::int64_t sight{8000};
    std::int64_t ambush_from{3500};
    std::optional<math::Vec3> second{}; // where squadron 12 with craft 13 starts, under the same order
    std::optional<int> second_dies{};   // the tick craft 13 dies
    bool second_idle{};                 // squadron 12 gets no order and holds its own point
    bool wing{};                        // squadron 10 has a second craft, 14
    bool guarded_turns{};               // the corvette turns about where it stands, one degree a tick
    bool tracked_wing{};                // with `wing`: craft 14 is an unarmed wing_type that alone tracks damage and, with the
                                        // frigate, alone can be hit
    std::int64_t start{};               // squadron 10 and its craft start this far along +x
    int flees_at{};                     // the tick the frigate's flight is given
};

struct ChaseTick {
    eawr::sim::EntityId destination{};
    bool diverted{}; // to the frigate
    bool approach{};
    tactical::SquadronMode mode{};
    std::uint64_t due{};
    math::Vec3 at{};
    math::Vec3 hold{};
    math::Vec3 target{};
    math::Vec3 planned{}; // where the target was when the squadron's path was planned
    bool waiting{}; // the diversion is lost and the way back has not begun
    std::optional<tactical::SquadronFlight> flight{};
    bool idle_cell{};
    math::Vec3 circles{}; // the point it holds in that cell
    double fastest{};     // the longest step one of its craft makes in this tick
};

struct ChaseRun {
    std::vector<std::string> hashes;
    std::vector<ChaseTick> ticks;
    std::vector<ChaseTick> second; // squadron 12, while it lives
    bool corvette_hit{};
    std::size_t remembered{}; // the most attackers the squadron's craft remembered at once
    std::size_t wing_remembered{}; // the same for craft 14
    std::optional<std::size_t> wing_hit{}; // the first recorded tick craft 14 remembers an attacker
    // The last tick the squadron was diverted, if it ever was.
    [[nodiscard]] std::optional<std::size_t> last_diverted() const {
        for (auto index = ticks.size(); index != 0; --index)
            if (ticks[index - 1].diverted) return index - 1;
        return std::nullopt;
    }
};

[[nodiscard]] double gap_between(const math::Vec3& a, const math::Vec3& b) {
    const double dx = static_cast<double>(a.x.raw() - b.x.raw()) / static_cast<double>(one);
    const double dy = static_cast<double>(a.y.raw() - b.y.raw()) / static_cast<double>(one);
    return std::sqrt(dx * dx + dy * dy);
}

struct ChaseContent {
    tactical::TacticalSetup setup;
    tactical::MotionTable motion;
    tactical::DurabilityTable durability;
    tactical::CombatTable combat;
};

[[nodiscard]] ChaseContent chase_content(const ChaseCase& chase) {
    ChaseContent content;
    auto& setup = content.setup;
    setup.seed = seed;
    setup.players = players();
    if (chase.team) {
        setup.units = {unit(10, squadron_b, empire, at(chase.start, 0)), unit(11, craft_type, empire, at(chase.start, 0))};
        setup.squadrons = {{10, {11}}};
    } else {
        setup.units = {unit(10, craft_type, empire, at(0, 0))};
    }
    if (chase.second) {
        setup.units.push_back(unit(12, squadron_b, empire, *chase.second));
        setup.units.push_back(unit(13, craft_type, empire, *chase.second));
        setup.squadrons.push_back({12, {13}});
    }
    if (chase.wing) {
        setup.units.front().type_id = squadron_a;
        setup.units.push_back(unit(14, chase.tracked_wing ? wing_type : craft_type, empire, at(chase.start - 10, 10)));
        setup.squadrons.front().members.push_back(14);
    }
    setup.units.push_back(unit(20, frigate_type, rebel, at(chase.gap, 0)));
    if (chase.ambush) setup.units.push_back(unit(30, corvette_type, rebel, at(0, chase.ambush_from)));
    if (chase.order == ChaseOrder::guard_unit) setup.units.push_back(unit(30, corvette_type, empire, at(0, 0)));

    auto& table = content.motion;
    table = motion();
    table.squadrons.spawners.clear();
    table.squadrons.space_idle_speed = Fixed{};
    auto& rows = table.squadrons.squadrons;
    rows.insert(rows.begin(), tactical::SquadronProfile{craft_type, {craft_type}, {at(0, 0)}, {}, {}, {}, units(20)});
    for (auto& row : rows) {
        row.guard_chase_range = row.idle_chase_range = row.attack_move_response_range = chase.range;
        row.autonomous_move_extension_vs_attacker = chase.extension;
    }
    if (chase.tracked_wing) {
        auto wing = table.squadrons.craft.front();
        wing.type_id = wing_type;
        table.squadrons.craft.push_back(wing);
    }
    table.rules.arc_degrees = units(15);
    table.rules.expansion_distance = units(300);
    tactical::MotionProfile ship;
    ship.type_id = frigate_type;
    ship.max_speed = ship.acceleration = ship.deceleration = chase.speed;
    ship.rate_of_turn = units(90);
    ship.turn_in_place_slowdown = units(1);
    table.profiles = {ship};
    if (chase.ambush) {
        ship.type_id = corvette_type;
        ship.max_speed = ship.acceleration = ship.deceleration = units(18);
        table.profiles.push_back(ship);
        std::sort(table.profiles.begin(), table.profiles.end(),
            [](const auto& left, const auto& right) { return left.type_id < right.type_id; });
    }

    if (chase.guarded_turns) {
        ship.type_id = corvette_type;
        ship.rate_of_turn = units(1);
        table.profiles.push_back(ship);
        std::sort(table.profiles.begin(), table.profiles.end(),
            [](const auto& left, const auto& right) { return left.type_id < right.type_id; });
    }

    content.durability = durability();
    content.combat = combat();
    if (chase.tracked_wing) {
        for (auto profile : content.durability.profiles) {
            if (profile.type_id != craft_type) continue;
            profile.type_id = wing_type;
            content.durability.profiles.push_back(profile);
            break;
        }
        for (auto profile : content.combat.profiles) {
            if (profile.type_id != craft_type) continue;
            profile.type_id = wing_type;
            profile.weapons.clear();
            content.combat.profiles.push_back(profile);
            break;
        }
        const auto by_type = [](const auto& left, const auto& right) { return left.type_id < right.type_id; };
        std::sort(content.durability.profiles.begin(), content.durability.profiles.end(), by_type);
        std::sort(content.combat.profiles.begin(), content.combat.profiles.end(), by_type);
    }
    if (chase.guarded_turns) {
        for (auto& profile : content.durability.profiles)
            if (profile.type_id == corvette_type) profile.damage_tracking = true;
    }
    if (chase.second) {
        for (auto& profile : content.combat.profiles)
            profile.collision = tactical::CollisionBox{at(-20, -20, -20), at(20, 20, 20)};
    }
    if (chase.armed) {
        tactical::DamageRules rules;
        rules.shield_recharge_frames = 90;
        rules.energy_recharge_frames = 150;
        rules.energy_to_shield = units(5);
        rules.damage_types = 1;
        rules.armor_types = 1;
        rules.armor_mods = {units(1)};
        rules.diminishing = {{units(0), units(1)}, {units(1), units(1)}, {units(2), units(1)}, {units(3), units(1)}};
        rules.attacker_decay = Fixed::from_raw(one / 1000);
        content.durability.damage = rules;
        for (auto& profile : content.durability.profiles) {
            if (profile.type_id != craft_type && profile.type_id != wing_type) continue;
            profile.max_hull = units(1000);
            profile.damage_tracking = !chase.tracked_wing || profile.type_id == wing_type;
        }
        tactical::WeaponProfile gun;
        gun.range = units(chase.ambush ? 800 : 3000);
        gun.cone_width = units(720);
        gun.cone_height = units(720);
        gun.min_recharge_hundredths = gun.max_recharge_hundredths = 50;
        gun.shot = tactical::ShotProfile{units(1), 0, units(1000), units(5000), true, true, {}};
        for (auto& profile : content.combat.profiles) {
            if (!chase.tracked_wing || (profile.type_id != craft_type && profile.type_id != corvette_type))
                profile.collision = tactical::CollisionBox{at(-20, -20, -20), at(20, 20, 20)};
            if (profile.type_id == craft_type) profile.weapons.front().shot = gun.shot;
            if (profile.type_id != (chase.ambush ? corvette_type : frigate_type)) continue;
            profile.priority_set = 0;
            profile.max_attack_distance = gun.range;
            profile.weapons = {gun};
        }
        if (chase.ambush) content.combat.unit_ai_types = {squadron_b};
    }
    return content;
}

[[nodiscard]] std::vector<tactical::SensorProfile> sight_of(const ChaseCase& chase) {
    auto rows = sensors();
    if (chase.tracked_wing) {
        rows.push_back({wing_type, units(8000)});
        std::sort(rows.begin(), rows.end(), [](const auto& left, const auto& right) { return left.type_id < right.type_id; });
    }
    for (auto& row : rows) row.reveal_range = units(chase.sight);
    return rows;
}

[[nodiscard]] ChaseRun run_chase(const std::size_t workers, const ChaseCase& chase,
    const std::optional<int> saved_at = std::nullopt) {
    ChaseRun run;
    // Every unit of the chase takes its first scan (FC-06) in one tick, under a seed whose draws give that; the
    // chase's orders and events, its saves and its recorded ticks count from that tick.
    auto content = chase_content(chase);
    std::vector<eawr::sim::EntityId> scanners;
    for (const auto& unit : content.setup.units) {
        const bool container = unit.entity_id == 12 || (unit.entity_id == 10 && chase.team);
        if (!container) scanners.push_back(unit.entity_id);
    }
    content.setup.seed = seed_scanning_together(content.setup.seed, scanners);
    const std::uint64_t lead = first_scan(content.setup.seed, scanners.front());
    auto made = tactical::TacticalSession::create(content.setup, sight_of(chase), content.durability, content.motion,
        std::nullopt, content.combat);
    expect(static_cast<bool>(made), "WMV-17: the chase session builds" + (made ? std::string{} : ": " + made.error().message));
    if (!made) return run;
    auto session = std::move(made).value();
    const auto flee = [&](const int tick) {
        const auto given = session.submit({{static_cast<std::uint64_t>(tick), rebel, 2}, {20},
            tactical::MovePayload{chase.sideways ? at(chase.gap, 20000) : at(20000, 0)}});
        expect(static_cast<bool>(given), "WMV-17: the target's flight submits" + (given ? std::string{} : ": " + given.error().message));
    };
    if (chase.order == ChaseOrder::guard_unit)
        expect(static_cast<bool>(session.submit({{lead, empire, 1}, {10}, tactical::GuardPayload{{}, 30}})), "WMV-17: the guard submits");
    if (chase.order == ChaseOrder::guard_unit && chase.second && !chase.second_idle)
        expect(static_cast<bool>(session.submit({{lead, empire, 2}, {12}, tactical::GuardPayload{{}, 30}})), "FT-09: the second guard submits");
    if (chase.guarded_turns)
        expect(static_cast<bool>(session.submit({{lead, empire, 3}, {30}, tactical::FacePayload{at(-1000, 0)}})), "WMV-17: the corvette's turn submits");
    if (chase.order == ChaseOrder::attack_move)
        expect(static_cast<bool>(session.submit({{lead, empire, 1}, {10}, tactical::AttackMovePayload{at(0, 4000), 0}})),
            "WMV-17: the attack-move submits");
    if (chase.ambush)
        expect(static_cast<bool>(session.submit({{lead, rebel, 1}, {30}, tactical::MovePayload{at(0, 300)}})), "WTA-29: the corvette's move submits");
    const eawr::platform::ThreadWorkerAdapter executor(workers);
    std::map<eawr::sim::EntityId, math::Vec3> before;
    for (int tick = 0; tick < static_cast<int>(lead) + chase.ticks; ++tick) {
        const int at_tick = tick - static_cast<int>(lead);
        if (saved_at && at_tick == *saved_at) {
            const auto saved = session.save_checkpoint_state();
            auto fresh = tactical::TacticalSession::from_replay(session.record(), sight_of(chase), content.durability,
                content.motion, std::nullopt, content.combat);
            expect(saved && fresh, "WMV-17: the mid-chase save and a fresh session exist");
            if (!saved || !fresh) return run;
            const auto live = session.canonical_state_bytes();
            auto restored = std::move(fresh).value();
            expect(static_cast<bool>(restored.load_checkpoint_state(saved.value())), "WMV-17: the mid-chase save loads");
            expect(restored.canonical_state_bytes() == live, "WMV-17: the restored chase is the live one");
            session = std::move(restored);
        }
        if (chase.flees_at == at_tick) flee(tick);
        if (chase.kill == at_tick)
            expect(static_cast<bool>(session.submit({{static_cast<std::uint64_t>(tick), rebel, 3}, {20}, tactical::DamagePayload{units(6000)}})),
                "FD-09: the frigate's end submits");
        if (chase.second_dies == at_tick)
            expect(static_cast<bool>(session.submit({{static_cast<std::uint64_t>(tick), empire, 4}, {13}, tactical::DamagePayload{units(6000)}})),
                "FT-09: the second squadron's end submits");
        const auto stepped = session.step(executor);
        if (!stepped) {
            expect(false, "WMV-17: the chase steps: " + stepped.error().message);
            break;
        }
        run.hashes.push_back(stepped.value().state_sha256);
        const auto state = session.squadron_state(10);
        const auto* squadron = instance(*stepped.value().snapshot, 10);
        const auto* target = instance(*stepped.value().snapshot, 20);
        const bool killed = chase.kill && at_tick >= *chase.kill;
        expect(state && state->formation && squadron != nullptr && (target != nullptr || killed), "WMV-17: both sides live through the chase");
        if (!state || !state->formation || squadron == nullptr || (target == nullptr && !killed)) break;
        if (at_tick < 0) continue;
        const auto seen = [&](const tactical::SquadronState& one, const tactical::TacticalInstance& container) {
            const auto& held = *one.formation;
            return ChaseTick{held.attack_target, held.attack_target == 20, one.approach, one.mode,
                one.attack_path ? one.attack_path->next_refresh_frame - lead : 0, position(container), held.base_position, target != nullptr ? position(*target) : math::Vec3{},
                one.attack_path ? one.attack_path->cached_position : math::Vec3{}, held.wait.has_value(), held.flight,
                one.idle_cell.has_value(), tactical::idle_hold(one), 0.0};
        };
        run.ticks.push_back(seen(*state, *squadron));
        for (const eawr::sim::EntityId id : {11U, 14U}) {
            const auto* craft = chase.team ? instance(*stepped.value().snapshot, id) : nullptr;
            if (craft == nullptr) continue;
            const auto now = position(*craft);
            if (const auto last = before.find(id); last != before.end())
                run.ticks.back().fastest = std::max(run.ticks.back().fastest, gap_between(now, last->second));
            before[id] = now;
        }
        if (chase.second) {
            const auto other = session.squadron_state(12);
            const auto* container = instance(*stepped.value().snapshot, 12);
            if (other && other->formation && container != nullptr) run.second.push_back(seen(*other, *container));
        }
        if (const auto health = session.durability_state(30)) run.corvette_hit |= health->hull < units(1000);
        if (const auto health = session.durability_state(chase.team ? 11 : 10))
            run.remembered = std::max(run.remembered, health->attackers.size());
        if (const auto health = chase.wing ? session.durability_state(14) : std::nullopt) {
            run.wing_remembered = std::max(run.wing_remembered, health->attackers.size());
            if (!run.wing_hit && !health->attackers.empty()) run.wing_hit = run.ticks.size() - 1;
        }
    }
    return run;
}

void expect_worker_equality(const ChaseCase& chase, const ChaseRun& reference, const std::string& label) {
    for (const std::size_t workers : {2U, 4U, 8U})
        expect(run_chase(workers, chase).hashes == reference.hashes,
            label + ": " + std::to_string(workers) + " workers hash like one");
}

} // namespace

void test_chase_range_rule() {
    tactical::SquadronAttackPath path;
    path.target = 20;
    path.next_refresh_frame = 100;
    path.cached_position = at(1000, 0);
    tactical::SquadronAttackRoute route;
    route.nodes = {at(0, 0), at(1000, 0)};
    path.stack = {route};
    tactical::SquadronAttackRefresh seen;
    seen.diverted = true;
    seen.may_plan_on = false;
    seen.effective_reach = units(500);
    seen.target_position = at(1251, 0);
    const auto ends = [&](const tactical::SquadronAttackRefresh& value, const std::uint64_t frame = 100) {
        return tactical::squadron_diversion_ends(path, frame, value);
    };
    expect(ends(seen) && !ends(seen, 99), "WMV-17: a target out of range ends the diversion at the once-a-second check only");
    auto one_case = seen;
    one_case.diverted = false;
    expect(!ends(one_case), "WMV-17: an ordered attack has no chase range");
    one_case = seen;
    one_case.may_plan_on = true;
    expect(!ends(one_case), "WMV-17: a target still in range is followed");
    one_case = seen;
    one_case.target_position = at(1250, 0);
    expect(!ends(one_case), "WMV-17: the range is not tested before the target has moved half the weapon reach");
    one_case.completed_or_stopping = true;
    expect(ends(one_case), "WMV-17: a stopped craft out of reach is tested without that");
    one_case.in_attack_reach = true;
    expect(!ends(one_case), "WMV-17: a stopped craft in reach is not");
    one_case = seen;
    one_case.in_attack_reach = true;
    expect(ends(one_case), "WMV-17: under way, weapon reach does not keep the target");
    one_case = seen;
    one_case.shared_cell = true;
    expect(!ends(one_case), "WMV-17: a dogfight in one combat cell goes on");
    one_case.shared_cell = false;
    one_case.engaged_by_target = true;
    expect(!ends(one_case), "WMV-17: a lone craft keeps a squadron that attacks it");
    one_case = seen;
    one_case.shared_cell = true;
    one_case.holds_unit = true;
    expect(ends(one_case), "WMV-17: an escort returns to its unit out of a dogfight too");
    one_case = seen;
    one_case.arrived = true;
    expect(ends(one_case), "WMV-17: after the path a lone craft out of reach gives up");
    one_case.in_attack_reach = true;
    expect(!ends(one_case), "WMV-17: after the path a craft in reach stays on its target");
    one_case.in_attack_reach = false;
    one_case.counts_in_reach = true;
    expect(!ends(one_case), "WMV-17: after the path a team holding a point is never measured");
    one_case.holds_unit = true;
    expect(ends(one_case), "WMV-17: after the path an escort is");
    one_case = seen;
    one_case.may_plan_on = true;
    one_case.visible = false;
    expect(ends(one_case), "WMV-17: a target lost in the fog is given up");

    auto refreshed = path;
    expect(!tactical::refresh_squadron_attack_path(refreshed, 100, seen), "FC-71: no new path beyond the chase range");
    refreshed = path;
    one_case = seen;
    one_case.may_plan_on = true;
    expect(tactical::refresh_squadron_attack_path(refreshed, 100, one_case), "FC-71: a new path within it");
    refreshed = path;
    one_case.arrived = one_case.counts_in_reach = true;
    expect(!tactical::refresh_squadron_attack_path(refreshed, 100, one_case), "FC-71: a team whose fight has begun plans no new path");
}

void test_attacker_memory() {
    namespace d = tactical::detail;
    tactical::DurabilityProfile profile;
    profile.max_hull = units(64);
    profile.max_shields = units(16);
    tactical::DurabilityState state;
    tactical::remember_attacker(state, 7, units(6));
    tactical::remember_attacker(state, 3, units(5));
    tactical::remember_attacker(state, 7, units(4));
    tactical::remember_attacker(state, 9, Fixed{});
    expect(state.attackers == std::vector<tactical::AttackerDamage>{{3, units(5)}, {7, units(10)}},
        "WTA-30: the damage adds up per attacker, in ascending order, without empty entries");
    tactical::decay_attackers(profile, Fixed::from_raw(one / 16), state);
    expect(state.attackers.size() == 1 && state.attackers.front().attacker == 7 && !tactical::damaged_by(state, 3),
        "WTA-30: one service takes the authored share of the maximum hull and shield off each; an entry at zero leaves");
    tactical::decay_attackers(profile, units(1), state);
    expect(state.attackers.empty(), "WTA-30: a step of 1 forgets every attacker at once");

    tactical::DurabilityState own, other, escort;
    d::FormationAttackContext formation{true, true, false, nullptr};
    formation.attacker_extension = units(500);
    const std::vector<const tactical::DurabilityState*> team{&own, &other};
    formation.members = team;
    const auto range = [&] { return d::diversion_range(formation, 20, units(1000)); };
    expect(range() == units(1000), "WMV-17: the plain range against a target that has done no damage");
    tactical::remember_attacker(other, 20, units(1));
    expect(range() == units(1500), "WMV-17: the extension against one that damaged another member of the team");
    other = {};
    tactical::remember_attacker(own, 20, units(1));
    expect(range() == units(1500), "WMV-17: the extension against one that damaged the craft");
    formation.escort = &escort;
    formation.escort_moving = true;
    expect(!range(), "WMV-17: an escort of a moving unit leaves only for that unit's attackers");
    formation.escort_moving = false;
    expect(range() == units(1500), "WMV-17: an escort of a unit at rest defends itself");
    tactical::remember_attacker(escort, 20, units(1));
    formation.escort_moving = true;
    expect(range() == units(1500), "WMV-17: the extension against one that damaged the escorted unit");
}

void test_chase_range_session() {
    // The lone craft with no chase range: the target it took in reach escapes, and it returns to its post.
    const ChaseCase zero{false, {}, {}, 150, units(8), 900};
    const auto dropped = run_chase(1, zero);
    expect(dropped.ticks.size() == 900 && dropped.ticks[10].diverted, "WMV-17: a craft without a chase range attacks what is in its reach");
    if (dropped.ticks.size() != 900) return;
    const auto last = dropped.last_diverted();
    expect(last && *last < 240, "WMV-17: it gives up once the target is out of reach");
    double farthest = 0.0;
    for (const auto& tick : dropped.ticks) farthest = std::max(farthest, gap_between(tick.at, at(0, 0)));
    expect(farthest < 1500.0, "WMV-17: it stays near its post, " + std::to_string(farthest) + " away at most");
    if (last) expect(dropped.ticks[*last + 1].mode == tactical::SquadronMode::move && !dropped.ticks[*last + 1].waiting,
        "WMV-17: called back out of its fight it turns at once");
    expect(dropped.ticks.back().mode == tactical::SquadronMode::idle && gap_between(dropped.ticks.back().at, at(0, 0)) < 200.0,
        "WMV-17: it is at its post again, " + std::to_string(gap_between(dropped.ticks.back().at, at(0, 0))) + " from it");
    expect_worker_equality(zero, dropped, "WMV-17 range 0");

    auto wide = zero;
    wide.range = units(100000);
    const auto followed = run_chase(1, wide);
    expect(followed.ticks.size() == 900 && followed.ticks.back().diverted, "WMV-17: within its range it follows the same target");

    // S-99: a team holding a point. Its fight has begun, so nothing ends the chase.
    auto team = zero;
    team.team = true;
    const auto kept = run_chase(1, team);
    expect(kept.ticks.size() == 900 && kept.ticks.back().diverted && gap_between(kept.ticks.back().at, at(0, 0)) > 3000.0,
        "WMV-17, S-99: a team whose fight has begun chases past its range");
    expect_worker_equality(team, kept, "WMV-17 S-99 team");
}

// The smallest range that holds `at` strictly inside it.
[[nodiscard]] Fixed range_around(const math::Vec3& at, const math::Vec3& hold) {
    std::int64_t low = 1, high = units(10000).raw();
    while (low < high) {
        const auto middle = low + (high - low) / 2;
        if (tactical::strictly_within_range(at, hold, Fixed::from_raw(middle), tactical::RangeMetric::planar)) high = middle;
        else low = middle + 1;
    }
    return Fixed::from_raw(low);
}

void test_chase_range_boundary() {
    // A team on its way to a target that crosses its course: the first check after the target has moved half the weapon
    // reach measures the team from its post. At the range it gives up, one raw unit more keeps the target.
    bool found = false;
    for (std::int64_t gap = 700; gap <= 1000 && !found; gap += 50) {
        ChaseCase chase{true, units(100000), {}, gap, units(4), 240};
        chase.sideways = true;
        const auto probe = run_chase(1, chase);
        for (std::size_t tick = 1; tick < probe.ticks.size() && !found; ++tick) {
            const auto& now = probe.ticks[tick];
            if (!now.approach || !now.diverted || now.due == probe.ticks[tick - 1].due) continue;
            const auto holding = range_around(now.at, now.hold);
            chase.range = Fixed::from_raw(holding.raw() - 1);
            const auto equal = run_chase(1, chase);
            if (tick >= equal.ticks.size() || !equal.ticks[tick - 1].diverted || equal.ticks[tick].diverted) continue;
            chase.range = holding;
            const auto inside = run_chase(1, chase);
            found = tick < inside.ticks.size() && inside.ticks[tick].diverted;
        }
    }
    expect(found, "WMV-17: at its range a team gives its target up, one raw unit inside it goes on");
}

void test_chase_range_escort() {
    // The guard follows a target it can shoot at all along; beyond the range it returns to the guarded unit.
    const ChaseCase guard{true, units(800), {}, 300, units(4), 900, ChaseOrder::guard_unit};
    const auto run = run_chase(1, guard);
    const auto last = run.last_diverted();
    expect(run.ticks.size() == 900 && last, "WMV-17: the guard engages");
    if (run.ticks.size() != 900 || !last) return;
    double farthest = 0.0;
    for (const auto& tick : run.ticks) farthest = std::max(farthest, gap_between(tick.at, at(0, 0)));
    expect(*last < 600 && farthest > 800.0 && farthest < 1400.0,
        "WMV-17: the guard gives up past its range, " + std::to_string(farthest) + " away at most");
    expect(run.ticks.back().mode == tactical::SquadronMode::escort && gap_between(run.ticks.back().at, at(0, 0)) < 400.0,
        "WMV-17: and is back at the guarded unit");
    expect_worker_equality(guard, run, "WMV-17 guard");

    // A unit that turns where it stands follows a path too.
    auto turning = guard;
    turning.speed = units(1);
    turning.ticks = 300;
    const auto first = [](const ChaseRun& one) {
        return std::find_if(one.ticks.begin(), one.ticks.end(), [](const ChaseTick& tick) { return tick.diverted; }) - one.ticks.begin();
    };
    const auto at_rest = first(run_chase(1, turning));
    turning.guarded_turns = true;
    const auto waits = first(run_chase(1, turning));
    expect(at_rest < 100 && waits >= 180 && waits < 260, "WMV-17: a guard waits for its unit's turn in place to end, "
        + std::to_string(at_rest) + " at rest, " + std::to_string(waits) + " turning");
}

void test_chase_range_attack_move() {
    // An attack-move under way takes any target its craft hold (WMV-16), so one that flees costs the squadron its
    // route until it is out of sight.
    ChaseCase chase{true, units(300), {}, 700, units(8), 1500, ChaseOrder::attack_move};
    chase.sight = 1200;
    chase.flees_at = 60;
    const auto run = run_chase(1, chase);
    const auto last = run.last_diverted();
    expect(run.ticks.size() == 1500 && last, "WMV-17: the attack-move diverts");
    if (run.ticks.size() != 1500 || !last) return;
    expect(*last < 600, "WMV-17: it gives the fleeing target up at tick " + std::to_string(*last));
    expect(run.ticks.back().mode == tactical::SquadronMode::idle && gap_between(run.ticks.back().at, at(0, 4000)) < 300.0,
        "WMV-17: and reaches its destination");
    expect_worker_equality(chase, run, "WMV-17 attack-move");

    // WMV-16: called back on its way to the target, its craft still hold that, and an attack-move under way takes any.
    auto approach = chase;
    approach.sight = 8000;
    approach.ticks = 400;
    const auto again = run_chase(1, approach);
    std::size_t called_back = 0, kept = 0;
    for (std::size_t tick = 1; tick + 1 < again.ticks.size(); ++tick) {
        if (!again.ticks[tick].waiting || again.ticks[tick - 1].waiting) continue;
        ++called_back;
        kept += again.ticks[tick + 1].diverted && again.ticks[tick + 1].approach;
        expect(again.ticks[tick + 1].due == again.ticks[tick].due, "WMV-15: an attack-move keeps its clock");
    }
    expect(called_back > 2 && kept == called_back, "WMV-16: a team on its approach takes the same target again, "
        + std::to_string(kept) + " of " + std::to_string(called_back));
}

void test_chase_extension() {
    ChaseCase chase{true, units(600), {}, 1000, units(3), 300, ChaseOrder::none, true};
    const auto plain = run_chase(1, chase);
    expect(plain.ticks.size() == 300 && plain.remembered == 1, "WTA-30: the craft remembers the frigate that hits it");
    const auto given_up = plain.last_diverted();
    expect(given_up && *given_up < 250, "WMV-17: without an extension the team gives up at its range");
    chase.extension = units(5000);
    const auto extended = run_chase(1, chase);
    expect(extended.ticks.size() == 300 && extended.ticks.back().diverted,
        "WMV-17: the extension keeps it on a target that damaged it");
    expect_worker_equality(chase, extended, "WMV-17 extension");
    expect(run_chase(1, chase, 150).hashes == extended.hashes, "WMV-17: a save in mid-chase continues like the live run");
    expect(run_chase(4, chase, 150).hashes == extended.hashes, "WMV-17: and on four workers");
    auto disarmed = chase;
    disarmed.armed = false;
    const auto harmless = run_chase(1, disarmed);
    const auto end = harmless.last_diverted();
    expect(harmless.remembered == 0 && end && *end < 250, "WMV-17: no extension against a target that did no damage");
}

void test_chase_extension_member() {
    // Only the unarmed wing craft 14 can be hit, and only it tracks damage. The team flies in from 800 units out
    // to guard the corvette at the origin. The frigate stands in the armed craft 11's scan box on that way but
    // beyond the guard range and 11's reach from its edge; 11 alone can take it, and must count 14's record.
    ChaseCase chase{true, units(600), units(5000), 1500, units(1), 300, ChaseOrder::guard_unit, true};
    chase.wing = chase.tracked_wing = true;
    chase.start = 800;
    const auto run = run_chase(1, chase);
    expect(run.ticks.size() == 300 && run.wing_remembered == 1 && run.remembered == 0,
        "WTA-30: only the wing craft remembers the frigate, " + std::to_string(run.wing_remembered) + " and "
            + std::to_string(run.remembered));
    const auto taken = std::find_if(run.ticks.begin(), run.ticks.end(), [](const auto& tick) { return tick.diverted; });
    expect(taken != run.ticks.end(),
        "WMV-17: an undamaged craft's scan extends against an attacker that damaged another member of its team, wing hit at "
            + (run.wing_hit ? std::to_string(*run.wing_hit) : std::string{"none"}));
    expect_worker_equality(chase, run, "WMV-17 member extension");
    auto plain = chase;
    plain.extension = {};
    const auto unextended = run_chase(1, plain);
    expect(unextended.wing_remembered == 1 && !unextended.last_diverted(), "WMV-17: without the extension the frigate is out of range");
}

void test_return_wait_approach() {
    // Called back on its way to the target, the team flies the path it was on to its end before it turns.
    ChaseCase chase{true, units(600), {}, 1000, units(3), 300, ChaseOrder::none, true};
    const auto run = run_chase(1, chase);
    const auto last = run.last_diverted();
    expect(run.ticks.size() == 300 && last && *last + 2 < run.ticks.size(), "FT-08: the team gives up on its approach");
    if (run.ticks.size() != 300 || !last || *last + 2 >= run.ticks.size()) return;
    const auto& given_up = run.ticks[*last + 1];
    expect(run.ticks[*last].approach && given_up.waiting && given_up.approach && given_up.mode == tactical::SquadronMode::idle,
        "FT-08: and stays on the path");
    auto turned = *last + 1;
    while (turned < run.ticks.size() && run.ticks[turned].waiting) ++turned;
    expect(turned < run.ticks.size() && run.ticks[turned].mode == tactical::SquadronMode::move, "FT-08: the way back follows");
    if (turned == run.ticks.size()) return;
    expect(gap_between(given_up.at, given_up.planned) > 200.0 && gap_between(run.ticks[turned - 1].at, given_up.planned) < 100.0,
        "FT-08: from the end of the path, " + std::to_string(gap_between(run.ticks[turned - 1].at, given_up.planned)) + " from it, "
            + std::to_string(gap_between(given_up.at, given_up.planned)) + " when it gave up");
    const auto middle = static_cast<int>((*last + turned) / 2);
    expect(run_chase(1, chase, middle).hashes == run.hashes, "FT-08: a save on that path continues like the live run");
    expect_worker_equality(chase, run, "FT-08 wait");
}

void test_chase_return_ambush() {
    // The team gives the frigate up. On its way back it meets the corvette within its range of the point it held.
    ChaseCase chase{true, units(600), units(5000), 1000, units(3), 400, ChaseOrder::none, true};
    chase.ambush = true;
    const auto run = run_chase(1, chase);
    const auto found = std::find_if(run.ticks.begin(), run.ticks.end(), [](const auto& tick) { return tick.destination == 30; });
    expect(run.ticks.size() == 400 && found != run.ticks.begin() && found != run.ticks.end(), "FT-08: a team on its way back takes a target");
    if (run.ticks.size() != 400 || found == run.ticks.begin() || found == run.ticks.end()) return;
    const auto& before = *std::prev(found);
    expect(before.mode == tactical::SquadronMode::move && gap_between(found->at, found->hold) > 100.0,
        "FT-08: before it is back, " + std::to_string(gap_between(found->at, found->hold)) + " from its point");
    expect(run.ticks.back().hold == before.hold, "FT-08: the point it returns to stays the same");
    expect(run.corvette_hit && run.remembered == 1, "FT-08: the two fight");
    expect_worker_equality(chase, run, "FT-08 return");
    const auto at_return = static_cast<int>(found - run.ticks.begin());
    expect(run_chase(1, chase, at_return - 5).hashes == run.hashes, "FT-08: a save on the way back continues like the live run");
    std::size_t begun = 0;
    for (std::size_t tick = 0; tick < run.ticks.size(); ++tick) {
        const auto& now = run.ticks[tick];
        if (now.destination == 0 || (tick != 0 && now.destination == run.ticks[tick - 1].destination)) continue;
        ++begun;
        expect(now.due >= tick + 32 && now.due <= tick + 61, "WMV-15: diversion " + std::to_string(begun) + " starts a clock, first check "
            + std::to_string(now.due - tick - 1) + " frames on");
    }
    expect(begun == 2, "WMV-15: the team diverts twice, " + std::to_string(begun));

    // The corvette comes earlier, while the team still waits.
    chase.ambush_from = 2500;
    const auto early = run_chase(1, chase);
    const auto taken = std::find_if(early.ticks.begin(), early.ticks.end(), [](const auto& tick) { return tick.destination == 30; });
    expect(early.ticks.size() == 400 && taken != early.ticks.begin() && taken != early.ticks.end()
            && std::prev(taken)->waiting && !taken->waiting && taken->approach && taken->hold == std::prev(taken)->hold,
        "FT-08: a target found in the wait ends it");
    expect_worker_equality(chase, early, "FT-08 wait ambush");
}

void test_diversion_return() {
    // An idle squadron whose target dies far from the point it held goes back to that point.
    for (const bool team : {false, true}) {
        ChaseCase chase{team, units(100000), {}, 400, units(5), 900};
        chase.kill = 300;
        const std::string label = team ? "FD-09 team" : "FD-09 lone craft";
        const auto run = run_chase(1, chase);
        expect(run.ticks.size() == 900 && run.ticks[299].diverted, label + ": it follows the target until that dies");
        if (run.ticks.size() != 900) return;
        const auto away = gap_between(run.ticks[300].at, run.ticks[300].hold);
        expect(away > 500.0, label + ": far from its point, " + std::to_string(away));
        expect(run.ticks[301].waiting && run.ticks[303].waiting && run.ticks[303].mode == tactical::SquadronMode::idle,
            label + ": it waits for its craft's next scans first");
        expect(gap_between(run.ticks[303].at, run.ticks[300].at) < 100.0, label + ": where the fight ended");
        // The wait lasts until its craft scanned, and while it still flies the approach it had planned to the target.
        const auto back = std::find_if(run.ticks.begin() + 301, run.ticks.end(), [](const auto& tick) { return !tick.waiting; });
        const auto back_at = back - run.ticks.begin();
        expect(back != run.ticks.end() && back->mode == tactical::SquadronMode::move
                && (back_at <= 350 || run.ticks[350].approach),
            label + ": then it flies back, waiting until " + std::to_string(back_at) + ", approach "
                + std::to_string(run.ticks[350].approach));
        expect(run_chase(1, chase, 303).hashes == run.hashes, label + ": a save in the wait continues like the live run");
        expect(run.ticks.back().mode == tactical::SquadronMode::idle
                && gap_between(run.ticks.back().at, run.ticks[299].hold) < 200.0,
            label + ": it is back, " + std::to_string(gap_between(run.ticks.back().at, run.ticks[299].hold)) + " from its point");
        expect_worker_equality(chase, run, label);
        expect(run_chase(1, chase, 320).hashes == run.hashes, label + ": a save on the way back continues like the live run");
    }
}

void test_return_wait_idles() {
    // FT-08, FM-26: the squadron waits around an idle cell's point, so its craft slow down instead of flying on.
    // The frigate dies soon after they took it, so their next scans are some way off.
    ChaseCase chase{true, units(100000), {}, 400, units(4), 120, ChaseOrder::none};
    chase.wing = true;
    for (const int kill : {10, 14, 18}) {
        chase.kill = kill;
        const auto label = "FT-08: the frigate dies at " + std::to_string(kill);
        const auto run = run_chase(1, chase);
        const auto start = static_cast<std::size_t>(kill) + 1;
        expect(run.ticks.size() == 120 && run.ticks[start - 2].diverted && run.ticks[start].waiting, label + " and the pair waits");
        if (run.ticks.size() != 120) return;
        auto end = start;
        for (; end < run.ticks.size() && run.ticks[end].waiting; ++end)
            expect(run.ticks[end].idle_cell && run.ticks[end].at == run.ticks[end].circles, label + ": its container is on a cell's point (FM-26)");
        expect(end - start >= 20, label + ": it waits " + std::to_string(end - start) + " ticks");
        expect(run.ticks[end - 1].fastest < 1.0 && run.ticks[end - 1].fastest < run.ticks[start - 2].fastest / 2, label + ": its craft slow from "
            + std::to_string(run.ticks[start - 2].fastest) + " to " + std::to_string(run.ticks[end - 1].fastest) + " a tick");
        expect(end < run.ticks.size() && !run.ticks[end].idle_cell, label + ": the cell is free again after the wait (FM-25)");
        expect(run_chase(1, chase, kill + 8).hashes == run.hashes, label + ": a save in the wait continues like the live run");
        expect_worker_equality(chase, run, label);
    }
}

void test_diversion_return_orders() {
    // A guard goes on with its unit, an attack-move with its route.
    ChaseCase guard{true, units(3000), {}, 400, units(5), 900, ChaseOrder::guard_unit};
    guard.kill = 120;
    const auto guarded = run_chase(1, guard);
    expect(guarded.ticks.size() == 900 && guarded.ticks[119].diverted
            && guarded.ticks.back().mode == tactical::SquadronMode::escort
            && gap_between(guarded.ticks.back().at, at(0, 0)) < 400.0,
        "FD-09: a guard whose target dies is back at its unit, "
            + (guarded.ticks.empty() ? std::string{"no run"} : std::to_string(gap_between(guarded.ticks.back().at, at(0, 0))) + " from it"));
    ChaseCase route{true, units(3000), {}, 700, units(2), 1500, ChaseOrder::attack_move};
    route.kill = 200;
    const auto routed = run_chase(1, route);
    expect(routed.ticks.size() == 1500 && routed.ticks[199].diverted
            && routed.ticks.back().mode == tactical::SquadronMode::idle
            && gap_between(routed.ticks.back().at, at(0, 4000)) < 300.0,
        "FD-09: an attack-move whose target dies goes on to its destination");
    expect_worker_equality(guard, guarded, "FD-09 guard");
    expect_worker_equality(route, routed, "FD-09 attack-move");
}

void test_diversion_return_fog() {
    ChaseCase chase{true, units(100000), {}, 400, units(12), 900};
    chase.sight = 900;
    const auto run = run_chase(1, chase);
    const auto last = run.last_diverted();
    expect(run.ticks.size() == 900 && last && *last < 400, "FD-09: a target that outruns the squadron is lost from sight");
    if (run.ticks.size() != 900 || !last) return;
    expect(run.ticks.back().mode == tactical::SquadronMode::idle
            && gap_between(run.ticks.back().at, run.ticks[*last].hold) < 200.0,
        "FD-09: the squadron goes back to its point, " + std::to_string(gap_between(run.ticks.back().at, run.ticks[*last].hold)) + " from it");
    expect_worker_equality(chase, run, "FD-09 fog");
}

void test_flight_rules() {
    const tactical::FlightBox own{at(0, 0, 0), at(20, 40, 10)}; // half sizes 10, 20 and 5
    const auto shifted = [](const Fixed x, const Fixed y, const Fixed z) { // half size 10 each way, the centre off by these
        const auto point = [&](const std::int64_t half) {
            return math::Vec3{Fixed::from_raw(units(10 + half).raw() + x.raw()), Fixed::from_raw(units(20 + half).raw() + y.raw()),
                Fixed::from_raw(units(5 + half).raw() + z.raw())};
        };
        return tactical::FlightBox{point(-10), point(10)};
    };
    const auto raw = Fixed::from_raw(1);
    const auto more = [&](const std::int64_t value) { return Fixed::from_raw(units(value).raw() + raw.raw()); };
    expect(tactical::flight_boxes_meet(own, shifted(units(40), units(60), units(-30))), "FT-09: boxes meet up to twice their summed half sizes");
    expect(!tactical::flight_boxes_meet(own, shifted(more(40), {}, {})) && !tactical::flight_boxes_meet(own, shifted({}, more(60), {}))
            && !tactical::flight_boxes_meet(own, shifted({}, {}, more(30))),
        "FT-09: and not beyond on any axis");
    const auto tenth = [](const std::int64_t value) { return Fixed::from_raw(units(value).raw() / 10); };
    expect(tactical::formation_speeds_suit(tenth(25), tenth(45), tenth(20), tenth(30)), "FT-09: a TIE fighter's and a TIE bomber's speeds suit");
    expect(tactical::formation_speeds_suit(units(9), units(20), units(1), units(10))
            && !tactical::formation_speeds_suit(more(9), units(20), units(1), units(10))
            && !tactical::formation_speeds_suit(units(1), units(10), more(9), units(20))
            && !tactical::formation_speeds_suit({}, {}, units(1), units(10)),
        "FT-09: a minimum above 0.9 of the other's maximum, or no maximum, keeps them apart");
    tactical::SquadronState team;
    team.formation.emplace();
    team.formation->flight = tactical::SquadronFlight{5, 10, 1};
    team.attack_path.emplace();
    team.attack_path->next_refresh_frame = 77;
    tactical::start_own_formation(team);
    expect(!team.formation->flight && team.attack_path->next_refresh_frame == 0, "FT-09: a squadron that diverts by itself leaves its formation");
}

void test_flight_range() {
    // Two squadrons guard the corvette and take the same fleeing frigate, one a little behind the other.
    ChaseCase chase{true, units(100000), {}, 300, units(4), 600, ChaseOrder::guard_unit};
    chase.second = at(-60, 0);
    chase.flees_at = 60;
    const auto joined = [](const ChaseTick& one, const ChaseTick& other) {
        return one.diverted && other.diverted && one.flight && other.flight && one.flight->same(*other.flight);
    };
    const auto middle = [](const ChaseTick& one, const ChaseTick& other) {
        return math::Vec3{Fixed::from_raw((one.at.x.raw() + other.at.x.raw()) / 2), Fixed::from_raw((one.at.y.raw() + other.at.y.raw()) / 2), {}};
    };
    const auto probe = run_chase(1, chase);
    expect(probe.ticks.size() == 600 && probe.second.size() == 600, "FT-09: both guards live");
    if (probe.ticks.size() != 600 || probe.second.size() != 600) return;
    std::size_t together = 0, checks = 0;
    bool one_clock = true;
    for (std::size_t tick = 0; tick < 600; ++tick) {
        if (!joined(probe.ticks[tick], probe.second[tick])) continue;
        ++together;
        one_clock &= probe.ticks[tick].due == probe.second[tick].due && probe.ticks[tick].flight->place != probe.second[tick].flight->place;
    }
    expect(together > 300 && one_clock, "FT-09: they fly as one formation with one clock, " + std::to_string(together) + " ticks");

    std::optional<std::pair<std::size_t, Fixed>> apart; // a check with the first squadron past a range and the middle inside it
    for (std::size_t tick = 1; tick < 600 && !apart; ++tick) {
        const auto& one = probe.ticks[tick];
        const auto& other = probe.second[tick];
        if (!joined(one, other) || !joined(probe.ticks[tick - 1], probe.second[tick - 1]) || one.due == probe.ticks[tick - 1].due) continue;
        ++checks;
        const auto range = range_around(middle(one, other), at(0, 0));
        const auto farther = std::max(range_around(one.at, at(0, 0)).raw(), range_around(other.at, at(0, 0)).raw());
        if (farther <= range.raw() + units(10).raw()) continue;
        chase.range = range;
        const auto inside = run_chase(1, chase);
        chase.range = Fixed::from_raw(range.raw() - 1);
        const auto equal = run_chase(1, chase);
        const bool stays = inside.ticks[tick].diverted && inside.second[tick].diverted;
        const bool called = equal.ticks[tick - 1].diverted && equal.second[tick - 1].diverted && !equal.ticks[tick].diverted && !equal.second[tick].diverted;
        if (stays && called) apart = {tick, range};
    }
    expect(apart.has_value(), "FT-09: at the range of their middle both are called back, one raw unit inside both stay, "
        + std::to_string(checks) + " checks tried");
    if (!apart) return;
    chase.range = apart->second;
    const auto at_check = static_cast<int>(apart->first);
    const auto run = run_chase(1, chase);
    expect(run_chase(1, chase, at_check).hashes == run.hashes, "FT-09: a save with one squadron past the range continues like the live run");
    expect_worker_equality(chase, run, "FT-09 formation");

    // Without its partner the squadron in front is measured alone.
    const bool first_leads = range_around(run.ticks[apart->first].at, at(0, 0)).raw() > chase.range.raw();
    expect(first_leads, "FT-09: the first squadron is the one in front");
    chase.second_dies = at_check - 5;
    const auto alone = run_chase(1, chase);
    expect(alone.second.size() < 600 && alone.ticks[apart->first - 1].diverted && !alone.ticks[apart->first].diverted,
        "FT-09: once the other is dead the one left is measured by itself");
    chase.second_dies.reset();

    // The target dies: both wait, and turn back in the same frame.
    chase.kill = at_check;
    const auto ended = run_chase(1, chase);
    std::size_t first_back = 0, second_back = 0;
    for (std::size_t tick = apart->first + 1; tick < ended.ticks.size() && tick < ended.second.size(); ++tick) {
        if (first_back == 0 && ended.ticks[tick - 1].waiting && !ended.ticks[tick].waiting) first_back = tick;
        if (second_back == 0 && ended.second[tick - 1].waiting && !ended.second[tick].waiting) second_back = tick;
    }
    expect(first_back != 0 && first_back == second_back, "FT-09: both turn back together, at " + std::to_string(first_back)
        + " and " + std::to_string(second_back));
    expect(!ended.ticks.back().flight && !ended.second.back().flight, "FT-09: each on its own again");
}

void test_flight_apart() {
    // The same two, one far to the side, or side by side with one that holds its own point: each keeps its own formation.
    const auto joins = [](const ChaseCase& chase, const std::string& label) {
        const auto run = run_chase(1, chase);
        bool met = false, diverted = false;
        for (std::size_t tick = 0; tick < run.ticks.size() && tick < run.second.size(); ++tick) {
            const auto& one = run.ticks[tick];
            const auto& other = run.second[tick];
            diverted |= one.diverted && other.diverted;
            met |= one.flight && other.flight && one.flight->same(*other.flight);
        }
        expect(diverted, "FT-09: " + label + ": both take the target");
        return met;
    };
    ChaseCase chase{true, units(100000), {}, 300, units(4), 60, ChaseOrder::guard_unit};
    chase.second = at(0, 700);
    expect(!joins(chase, "far apart"), "FT-09: squadrons far apart do not join");
    chase.second = at(-60, 0);
    expect(joins(chase, "side by side"), "FT-09: side by side they join");
    chase.second_idle = true;
    expect(!joins(chase, "one idle"), "FT-09: a squadron that holds its own point joins no guard");
}

} // namespace fighter_test_support
