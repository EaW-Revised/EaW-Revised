#include "eawr/checkpoint/tactical.hpp"
#include "eawr/core/object_type_crc.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/tactical/land_abilities.hpp"
#include "eawr/skirmish/land_fog.hpp"
#include "../support/reverse_partition_executor.hpp"
#include "land_test_support.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <iostream>
#include <optional>
#include <string_view>

// Land garrisons, PR 1 (walk rows LC-37..LC-41, G-01..G-09): admission, slot accounting, the fade and the containment, exit
// placement, a stationary host, host death, and the checkpoint, replay and worker-count contracts of the garrison records.
// PR 2 (LC-101..LC-103): the occupants of a structure fire at the garrisoned range, a transport's occupants do not, and an
// occupant is never a target.
namespace {
using namespace eawr;
using namespace sim::tactical;
using namespace land_test;
using Bytes = std::vector<std::uint8_t>;
testing::Checker checks;
void expect(bool ok, const char* message) { checks.check(ok, message, std::cerr); }
template <class T> T take(core::Result<T> result) {
    if (!result) throw std::runtime_error(result.error().message);
    return std::move(result).value();
}
void must(core::Result<void> result) { if (!result) throw std::runtime_error(result.error().message); }

constexpr TypeId squad_company = 11, squad_member = 12, bunker_type = 21, blocker_type = 22;
constexpr TypeId vehicle_company = 41, vehicle_member = 42, enemy_company = 61, enemy_member = 62;

units::LandGarrisonData entrant_rule(const std::uint32_t value, const char* category = "Infantry") {
    units::LandGarrisonData data;
    data.entrant = true; data.categories = {category}; data.value = value;
    return data;
}
units::LandGarrisonData host_rule(const std::uint32_t slots, const std::int64_t radius, const std::int64_t exit_distance,
    const bool hovering = false, const char* category = "Infantry") {
    units::LandGarrisonData data;
    data.host = true; data.hovering = hovering; data.categories = {category};
    data.slots = slots; data.radius = whole(radius); data.exit_distance = whole(exit_distance);
    return data;
}

LandCompanyBinding infantry_binding(const TypeId company, const TypeId member_type, const char* name, const std::size_t count) {
    LandCompanyBinding binding;
    binding.type = company; binding.company.id = name;
    binding.company.team_max_speed = whole(60); binding.company.max_squad_size = static_cast<std::uint32_t>(count);
    binding.company.team_collision_class = units::LandCollisionGroup::infantry;
    binding.effective_team_max_speed = whole(60);
    binding.formation_spacing = Fixed::from_ratio(1, 5).value();
    for (std::size_t i = 0; i < count; ++i) {
        units::LandCompanyMember member;
        member.type = "synthetic-member"; member.kind = units::LandObjectKind::infantry;
        member.create_team = true; member.movement_class = "walker"; member.max_speed = whole(80);
        member.locomotor = "synthetic-walking";
        binding.company.members.push_back(member);
        binding.members.push_back({member_type, {whole(80), whole(120), whole(150), whole(2), whole(1), false,
            units::LandCollisionGroup::infantry}, 0, {}, {}, {}});
    }
    return binding;
}

// One vehicle in a generic team: it is a garrison host that walks, so it has to stop before its occupants leave.
LandCompanyBinding vehicle_binding() {
    LandCompanyBinding binding;
    binding.type = vehicle_company; binding.company.id = "synthetic-transport";
    binding.company.max_squad_size = 1;
    binding.company.team_locomotor = "TEAM_LOCOMOTOR";
    units::LandCompanyMember member;
    member.type = "synthetic-transport-member"; member.kind = units::LandObjectKind::infantry;
    member.create_team = true; member.movement_class = "walker"; member.locomotor = "synthetic-walking";
    binding.company.members.push_back(member);
    LandMemberBinding physical;
    physical.type = vehicle_member;
    physical.locomotion = {whole(40), whole(120), whole(150), whole(2), whole(3), false, units::LandCollisionGroup::bike};
    physical.hard_x = whole(1); physical.hard_y = whole(2);
    binding.members.push_back(physical);
    return binding;
}

struct Fixture {
    Field field;
    TacticalContent tables;
    TacticalSetup initial;
    sim::EntityId host{}, enemy{}, blocker{};
};

void add_garrison_rows(TacticalContent& tables, std::vector<std::pair<TypeId, units::LandGarrisonData>> rows) {
    std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (auto& row : rows) tables.land.garrisons.push_back({row.first, std::move(row.second)});
}

// `squads` infantry squads of player 1 stand in a column west of a static bunker; an optional armed enemy squad stands south of
// it, and an optional wall block lies at the bunker's exit spot.
Fixture bunker_fixture(const std::size_t squads, const units::LandGarrisonData& entrant, const units::LandGarrisonData& host,
    const bool armed, const bool block_exit = false) {
    Fixture fx{make_field(std::vector<std::string>(40, std::string(64, '.'))), {}, {}, 0, 0, 0};
    auto& tables = fx.tables;
    tables.domain = BattleDomain::land; tables.land_terrain = fx.field.terrain; tables.land.clear_bit = clear;
    tables.land.contacts = {4096, 1, Fixed::from_ratio(1, 3).value(), whole(1)};
    tables.land.companies.push_back(infantry_binding(squad_company, squad_member, "synthetic-company", 3));
    if (armed) tables.land.companies.push_back(infantry_binding(enemy_company, enemy_member, "synthetic-enemy", 3));
    fx.initial.domain = BattleDomain::land;
    fx.initial.seed = 49;
    fx.initial.content_identity[0] = 91;
    fx.initial.players = {{1, 1, 1, player_flag_commandable}, {2, 2, 2, player_flag_commandable}};
    sim::EntityId next = 1;
    for (std::size_t i = 0; i < squads; ++i) {
        UnitState unit;
        unit.entity_id = next++; unit.type_id = squad_company; unit.owner = 1;
        unit.position = {whole(100), whole(60 + 90 * static_cast<std::int64_t>(i)), {}};
        fx.initial.units.push_back(unit);
    }
    if (armed) {
        UnitState unit;
        unit.entity_id = fx.enemy = next++; unit.type_id = enemy_company; unit.owner = 2;
        unit.position = {whole(500), whole(700), {}};
        fx.initial.units.push_back(unit);
    }
    UnitState bunker;
    bunker.entity_id = fx.host = next++; bunker.type_id = bunker_type; bunker.owner = 1;
    bunker.position = {whole(500), whole(300), {}};
    fx.initial.units.push_back(bunker);
    tables.land.static_objects.push_back(bunker_type);
    LandOccupation body; body.object = bunker.entity_id;
    tables.land.occupations.push_back(body);
    if (block_exit) {
        UnitState wall_unit;
        wall_unit.entity_id = fx.blocker = next++; wall_unit.type_id = blocker_type; wall_unit.owner = 1;
        wall_unit.position = {whole(540), whole(300), {}};
        fx.initial.units.push_back(wall_unit);
        tables.land.static_objects.push_back(blocker_type);
        LandOccupation wall_body; wall_body.object = wall_unit.entity_id; wall_body.primary_passability = wall;
        for (std::uint32_t row = 14; row <= 16; ++row) for (std::uint32_t column = 26; column <= 28; ++column)
            wall_body.primary_cells.push_back(row * fx.field.columns + column);
        tables.land.occupations.push_back(wall_body);
    }
    add_garrison_rows(tables, {{squad_company, entrant}, {bunker_type, host}});
    if (armed) {
        DamageRules damage;
        damage.shield_recharge_frames = 30; damage.damage_types = 1; damage.armor_types = 1;
        damage.armor_mods = {whole(1)}; tables.durability.damage = damage;
        DurabilityProfile bunker_health;
        bunker_health.type_id = bunker_type; bunker_health.max_hull = whole(12); bunker_health.allow_diminishing_firepower = false;
        tables.durability.profiles.push_back(bunker_health);
        auto enemy_health = bunker_health; enemy_health.type_id = enemy_member; enemy_health.max_hull = whole(40);
        tables.durability.profiles.push_back(enemy_health);
        CombatProfile gun;
        gun.type_id = enemy_member; gun.max_attack_distance = whole(150); gun.living_projectile_collision = true;
        gun.collision = CollisionBox{{whole(-2), whole(-2), whole(-2)}, {whole(2), whole(2), whole(4)}};
        WeaponProfile weapon;
        weapon.range = whole(150); weapon.min_recharge_hundredths = weapon.max_recharge_hundredths = 100;
        weapon.pulse_count = 1;
        ShotProfile shot; shot.damage = whole(4); shot.speed = whole(4); shot.max_travel = whole(500);
        weapon.shot = shot; gun.weapons.push_back(weapon);
        auto body_profile = gun; body_profile.type_id = bunker_type; body_profile.weapons.clear();
        tables.combat.profiles.push_back(body_profile);
        tables.combat.profiles.push_back(gun);
        // The bunker's footprint extent is 3 by 4: the length 5 is the exit distance a host without an authored one uses.
        tables.combat.footprints.push_back({bunker_type, whole(2), whole(3), whole(4)});
        tables.combat.footprints.push_back({enemy_member, whole(2), whole(2), whole(2)});
    }
    return fx;
}

Bytes checkpoint_bytes(const TacticalSession& session) {
    return take(checkpoint::save_tactical_checkpoint(session, session.pending_commands(),
        checkpoint::default_seats(session.record().setup), checkpoint::tactical_identities(session.record().setup.content_identity)));
}
checkpoint::TacticalSessionFactory factory(const TacticalContent& tables) {
    return [&tables](const TacticalReplay& replay) { return TacticalSession::from_replay(replay, tables); };
}
void roundtrip(TacticalSession& session, const Fixture& fx, const sim::PartitionExecutor& executor, const char* message) {
    const auto saved = checkpoint_bytes(session);
    auto loaded = take(checkpoint::load_tactical_checkpoint(saved,
        checkpoint::tactical_identities(fx.initial.content_identity), factory(fx.tables), executor));
    expect(checkpoint_bytes(loaded.session) == saved, message);
    session = std::move(loaded.session);
}

template <class Predicate>
bool run_until(TacticalSession& session, const sim::PartitionExecutor& executor, const int limit, Predicate&& done) {
    for (int i = 0; i < limit; ++i) {
        static_cast<void>(take(session.step(executor)));
        if (done()) return true;
    }
    return false;
}
bool live(const TacticalSession& session, const sim::EntityId id) { return session.unit_state(id).has_value(); }
std::size_t carried(const TacticalSession& session, const sim::EntityId host) {
    const auto state = session.unit_state(host);
    return state ? state->contained.size() : 0;
}
std::size_t hidden_count(const TacticalSession& session, const std::vector<sim::EntityId>& ids) {
    return static_cast<std::size_t>(std::count_if(ids.begin(), ids.end(), [&session](const sim::EntityId id) { return !live(session, id); }));
}
// Trigonometry and the extent length are fixed-point approximations: a position agrees when it is within a hundredth.
bool close(const sim::math::Vec2 a, const sim::math::Vec2 b) {
    const auto tolerance = Fixed::from_ratio(1, 100).value();
    const auto gap = [](const Fixed x, const Fixed y) { return x < y ? Fixed::from_raw(y.raw() - x.raw()) : Fixed::from_raw(x.raw() - y.raw()); };
    return gap(a.x, b.x) <= tolerance && gap(a.y, b.y) <= tolerance;
}
std::optional<LandMovingSquad> squad_of(const TacticalSession& session, const sim::EntityId id) {
    for (const auto& squad : session.land_movement()->squads()) if (squad.object == id) return squad;
    return std::nullopt;
}

void hidden_script_switch(const bool capture_switch) {
    const sim::InlineExecutor serial;
    auto fx = bunker_fixture(1, entrant_rule(1), host_rule(5, 100, 40), false);
    fx.tables.fog = take(skirmish::land_fog_rules(fx.field.terrain->width(), fx.field.terrain->height(),
        fx.field.terrain->spacing(), whole(20), whole(6)));
    SensorProfile sensor;
    sensor.type_id = squad_member; sensor.reveal_range = whole(60);
    fx.tables.sensors.push_back(sensor);
    const auto enter = [&](const bool disabled) {
        auto session = take(TacticalSession::create(fx.initial, fx.tables));
        std::uint64_t sequence = 1;
        for (const auto& member : session.land_movement()->members()) {
            const CommandPayload payload = capture_switch ? CommandPayload{ScriptCaptureDisablePayload{disabled}}
                : CommandPayload{ScriptEnableBehaviorPayload{script_behavior_reveal, !disabled}};
            must(session.submit({{0, 1, sequence++}, {member.object}, payload}));
        }
        must(session.submit({{1, 1, sequence}, {1}, LandGarrisonPayload{fx.host, 0}}));
        testing::require(run_until(session, serial, 700, [&] { return !live(session, 1); }), "the squad enters");
        for (int i = 0; i < 300; ++i) take(session.step(serial));
        return session;
    };
    auto off = enter(true);
    auto on = enter(false);
    expect(take(off.step(serial)).state_sha256 != take(on.step(serial)).state_sha256,
        capture_switch ? "hidden capture switch affects the state hash" : "hidden reveal switch affects the state hash");
    expect(take(off.save_land_checkpoint_state()) != take(on.save_land_checkpoint_state()),
        "the land checkpoint distinguishes hidden script switches");

    auto loaded = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(off),
        checkpoint::tactical_identities(fx.initial.content_identity), factory(fx.tables), serial));
    for (auto* session : {&off, &loaded.session})
        must(session->submit({{session->completed_tick(), 1, 50}, {fx.host}, LandUnloadPayload{0, true}}));
    bool same_hashes = true;
    for (int i = 0; i < 700; ++i) {
        if (i == 30) for (auto* session : {&off, &loaded.session})
            must(session->submit({{session->completed_tick(), 1, 51}, {1}, MovePayload{{whole(1000), whole(600), {}}}}));
        if (take(off.step(serial)).state_sha256 != take(loaded.session.step(serial)).state_sha256) same_hashes = false;
    }
    expect(same_hashes, capture_switch ? "capture switch survives unloading and walking"
                                      : "reveal switch survives unloading and walking");
    for (const auto* session : {&off, &loaded.session}) {
        testing::require(live(*session, 1) && !session->land_movement()->members().empty(), "the squad exits");
        const auto place = session->unit_state(session->land_movement()->members().front().object)->position;
        expect(place.x > whole(900), "the squad walks away from the bunker");
        expect(session->fog_cells()->revealed(0, place) == capture_switch,
            "only disabling reveal keeps the new position fogged");
    }
}

// G-03: the cost is the container's value, charged per entering squad (never per company or per member), and pending entrants
// reserve nothing: the squad that arrives when the host is full is cleared and keeps standing where it is.
void capacity_contracts() {
    const sim::InlineExecutor serial;
    const std::vector<sim::EntityId> all{1, 2, 3, 4, 5, 6};
    {
        auto fx = bunker_fixture(6, entrant_rule(1), host_rule(5, 100, 40), false);
        auto session = take(TacticalSession::create(fx.initial, fx.tables));
        must(session.submit({{0, 1, 1}, all, LandGarrisonPayload{fx.host, 0}}));
        run_until(session, serial, 700, [] { return false; });
        expect(hidden_count(session, all) == 5, "G-03: a host with five slots takes five one-slot squads and refuses the sixth");
        expect(carried(session, fx.host) == 15, "WHE-06: every member of a contained squad is nested on the host");
        expect(session.land_movement()->squads().size() == 1 && session.land_movement()->members().size() == 3,
            "G-05: contained squads and members leave movement");
        roundtrip(session, fx, serial, "G-05: a full bunker restores byte for byte");
    }
    {
        auto fx = bunker_fixture(3, entrant_rule(2), host_rule(5, 100, 40), false);
        auto session = take(TacticalSession::create(fx.initial, fx.tables));
        must(session.submit({{0, 1, 1}, {1, 2, 3}, LandGarrisonPayload{fx.host, 0}}));
        run_until(session, serial, 700, [] { return false; });
        const auto passengers = session.snapshot()->land_passengers();
        expect(passengers.size() == 2 && passengers[0].host == fx.host && passengers[1].host == fx.host
            && passengers[0].entrant != passengers[1].entrant && passengers[0].slots == 2 && passengers[1].slots == 2,
            "G-03: six bodies give two passenger cards occupying four slots");
        const auto loaded = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(session),
            checkpoint::tactical_identities(fx.initial.content_identity), factory(fx.tables), serial));
        const auto again = loaded.session.snapshot()->land_passengers();
        expect(std::equal(again.begin(), again.end(), passengers.begin(), passengers.end(), [](const auto& a, const auto& b) {
            return a.host == b.host && a.entrant == b.entrant && a.type == b.type && a.slots == b.slots && a.owner == b.owner;
        }), "G-05: the first snapshot after a load names the passengers");
        expect(hidden_count(session, {1, 2, 3}) == 2 && carried(session, fx.host) == 6,
            "G-03: a two-slot squad uses two slots; four of five are used and the third squad does not fit");
    }
    {
        // The last slot goes to the lower entrant id when two reach the fade on the same frame.
        auto fx = bunker_fixture(2, entrant_rule(1), host_rule(1, 100, 40), false);
        auto session = take(TacticalSession::create(fx.initial, fx.tables));
        must(session.submit({{0, 1, 1}, {1, 2}, LandGarrisonPayload{fx.host, 0}}));
        run_until(session, serial, 700, [] { return false; });
        expect(hidden_count(session, {1, 2}) == 1 && carried(session, fx.host) == 3,
            "G-04: two entrants and one slot leave exactly one inside");
    }
}

// LR8-18, LR8-20: players 1 and 3 share a team, player 2 is the enemy. An ally's bunker accepts the squads of player 1, who
// releases only their own; the pointer answers enter, leave or nothing.
void ally_host_contracts() {
    const sim::InlineExecutor serial;
    using Ids = std::vector<sim::EntityId>;
    const auto board = OrderKind::land_garrison;
    const auto release = OrderKind::land_unload;
    const auto fixture = [](const sim::tactical::PlayerId host_owner, const std::uint32_t slots) {
        auto fx = bunker_fixture(2, entrant_rule(1), host_rule(slots, 100, 40), false);
        fx.initial.players.push_back({3, 1, 3, player_flag_commandable});
        fx.initial.units[1].owner = 3;
        fx.initial.units.back().owner = host_owner;
        return fx;
    };
    {
        auto fx = fixture(2, 3);
        auto session = take(TacticalSession::create(fx.initial, fx.tables));
        expect(session.land_garrison_units(1, fx.host, board, Ids{1}).empty()
            && session.land_garrison_pointer(1, fx.host, Ids{1}) == LandGarrisonPointer::none,
            "LR8-18: an enemy's bunker takes nobody and shows no garrison pointer");
    }
    {
        auto fx = fixture(3, 3);
        auto session = take(TacticalSession::create(fx.initial, fx.tables));
        expect(session.land_garrison_units(1, fx.host, board, Ids{1, 2}) == Ids{1}
            && session.land_garrison_pointer(1, fx.host, Ids{1}) == LandGarrisonPointer::enter
            && session.land_garrison_pointer(1, fx.host, Ids{2}) == LandGarrisonPointer::none
            && session.land_garrison_pointer(1, fx.host, Ids{fx.host}) == LandGarrisonPointer::none,
            "LR8-20: an ally's bunker offers entry to the own squad only");
        must(session.submit({{0, 1, 1}, {1}, LandGarrisonPayload{fx.host, 0}}));
        must(session.submit({{0, 3, 1}, {2}, LandGarrisonPayload{fx.host, 0}}));
        expect(run_until(session, serial, 700, [&] { return !live(session, 1) && !live(session, 2); }),
            "LR8-18: an own and an allied squad both enter");
        roundtrip(session, fx, serial, "LR8-18: an allied occupant restores byte for byte");
        expect(session.land_garrison_pointer(1, fx.host, Ids{fx.host}) == LandGarrisonPointer::leave
            && session.land_garrison_units(2, fx.host, release, Ids{fx.host}).empty(),
            "LC-98: an ally with a squad inside can order it out, an enemy cannot");
        must(session.submit({{session.completed_tick(), 1, 2}, {fx.host}, LandUnloadPayload{0, true}}));
        expect(run_until(session, serial, 60, [&] { return live(session, 1); }) && !live(session, 2)
            && session.land_garrison_units(1, fx.host, release, Ids{fx.host}).empty()
            && session.land_garrison_units(3, fx.host, release, Ids{fx.host}) == Ids{fx.host},
            "LR8-18: unloading an ally's bunker releases only the own squad");
    }
    {
        auto fx = fixture(3, 1);
        fx.initial.units[1].owner = 1;
        auto session = take(TacticalSession::create(fx.initial, fx.tables));
        must(session.submit({{0, 1, 1}, {1}, LandGarrisonPayload{fx.host, 0}}));
        expect(run_until(session, serial, 700, [&] { return !live(session, 1); })
            && session.land_garrison_pointer(1, fx.host, Ids{2}) == LandGarrisonPointer::none,
            "LR8-20: a full bunker shows no enter pointer");
    }
    {
        auto fx = fixture(1, 3); // an own bunker with room for both own squads
        fx.initial.units[1].owner = 1;
        auto session = take(TacticalSession::create(fx.initial, fx.tables));
        must(session.submit({{0, 1, 1}, {1}, LandGarrisonPayload{fx.host, 0}}));
        expect(run_until(session, serial, 700, [&] { return !live(session, 1); }), "LC-98: the first squad boards");
        must(session.submit({{session.completed_tick(), 1, 2}, {2}, LandGarrisonPayload{fx.host, 0}}));
        expect(run_until(session, serial, 700, [&] { return !live(session, 2); }), "LC-98: the second squad boards");
        const auto passengers = session.snapshot()->land_passengers();
        expect(passengers.size() == 2 && passengers[0].entrant == 2 && passengers[1].entrant == 1
            && passengers[0].owner == 1 && passengers[1].owner == 1,
            "LC-98: occupants are published newest first, with their owner");
    }
    {
        // #13622 (WTA-46): an occupant's maximum is its own, so an untouched squad of a scaled player shows full health.
        auto fx = bunker_fixture(1, entrant_rule(1), host_rule(5, 100, 40), false);
        DurabilityProfile health;
        health.type_id = squad_member; health.max_hull = whole(40); health.allow_diminishing_firepower = false;
        fx.tables.durability.profiles.insert(fx.tables.durability.profiles.begin(), health);
        fx.tables.durability.difficulty = {{1, Fixed::from_ratio(1, 2).value()}};
        auto session = take(TacticalSession::create(fx.initial, fx.tables));
        must(session.submit({{0, 1, 1}, {1}, LandGarrisonPayload{fx.host, 0}}));
        expect(run_until(session, serial, 700, [&] { return !live(session, 1); }), "WTA-46: the scaled squad boards");
        const auto passengers = session.snapshot()->land_passengers();
        expect(passengers.size() == 1 && !passengers[0].bodies.empty()
            && std::all_of(passengers[0].bodies.begin(), passengers[0].bodies.end(), [&](const auto& body) {
                const auto* profile = fx.tables.durability.find(body.type);
                return profile != nullptr && body.max_hull > Fixed{} && body.max_hull < profile->max_hull
                    && body.hull == body.max_hull;
            }), "WTA-46: an untouched occupant is at its own scaled maximum");
    }
}

// The ordinary squad and the console squad have exactly the same entrant profile.
void console_garrison_contracts() {
    const sim::InlineExecutor serial;
    auto fx = bunker_fixture(1, entrant_rule(1), host_rule(5, 100, 40), false);
    fx.initial.debug_permitted = true;
    fx.tables.economy.players = {{1, whole(1000), 0}, {2, whole(1000), 0}};
    auto& rules = fx.tables.land.reinforcement;
    rules.enabled = true;
    rules.use_points = false;
    rules.base_capacity = 4;
    rules.caps = {{1, 4}, {2, 4}};
    fx.tables.land.companies.front().company.population_value = 1;
    fx.tables.land.companies.front().company.production.current_player = 1;
    fx.tables.land.garrisons.insert(fx.tables.land.garrisons.begin() + 1, {squad_member, host_rule(5, 100, 40)});
    auto session = take(TacticalSession::create(fx.initial, fx.tables));
    const auto root = session.next_entity_id();
    must(session.submit({{0, 1, 1}, {}, ScriptCreateObjectPayload{squad_company, 1,
        {whole(430), whole(300), {}}, console_spawn_reference(1)}, {}, CommandOrigin::ordinary, true}));
    take(session.step(serial));
    if (!live(session, root) || !live(session, root + 3)) throw std::runtime_error("missing console garrison control");
    auto restored = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(session),
        checkpoint::tactical_identities(fx.initial.content_identity), factory(fx.tables), serial));
    for (auto* game : {&session, &restored.session})
        must(game->submit({{1, 1, 2}, {root}, MovePayload{{whole(700), whole(300), {}}}}));
    must(restored.session.submit({{1, 1, 3}, {root, root + 1}, LandGarrisonPayload{fx.host, 0}}));
    take(session.step(serial));
    const auto refused = take(restored.session.step(serial));
    expect(refused.diagnostics.size() == 1 && refused.diagnostics.front().code == diagnostic_codes::command_rejected
        && refused.diagnostics.front().message.starts_with(land_console_refusal_prefix(1))
        && refused.diagnostics.front().message.find("cannot enter a garrison") != std::string::npos
        && session.units() == restored.session.units()
        && take(session.save_land_checkpoint_state()) == take(restored.session.save_land_checkpoint_state()),
        "a restored console root and its body cannot enter or replace an earlier move");
    for (auto* game : {&session, &restored.session}) {
        expect(game->land_garrison_units(1, root + 1, OrderKind::land_garrison, std::vector<sim::EntityId>{1}).empty(),
            "LC-97: a console carrier offers no boarding command for an ordinary squad before or after restore");
        must(game->submit({{2, 1, 4}, {1}, LandGarrisonPayload{root + 1, 0}}));
        const auto hosted = take(game->step(serial));
        expect(hosted.diagnostics.size() == 1 && hosted.diagnostics.front().message.starts_with(land_console_refusal_prefix(1))
            && live(*game, 1) && carried(*game, root + 1) == 0, "a debug body cannot take a real passenger");
        expect(game->land_garrison_units(1, fx.host, OrderKind::land_garrison,
            std::vector<sim::EntityId>{1, root, root + 1}) == std::vector<sim::EntityId>{1},
            "LC-97: a mixed selection keeps only the ordinary squad before and after restore");
        must(game->submit({{3, 1, 5}, {1, root}, LandGarrisonPayload{fx.host, 0}}));
        const auto mixed = take(game->step(serial));
        expect(mixed.diagnostics.size() == 1 && mixed.diagnostics.front().message.starts_with(land_console_refusal_prefix(1)),
            "a mixed order reports the refused console entrant");
        run_until(*game, serial, 700, [] { return false; });
        expect(!live(*game, 1) && carried(*game, fx.host) == 3 && live(*game, root) && live(*game, root + 3),
            "only the ordinary squad enters the bunker");
        roundtrip(*game, fx, serial, "the ordinary occupants and the live console squad restore together");
        std::size_t references = 0;
        for (const auto& unit : game->snapshot()->instances())
            if (unit.entity_id >= root && is_land_console_spawn(unit.script_identity)) ++references;
        expect(references == 4 && game->debug_use().count == 1, "all live console identities survive with one journal entry");
    }
}

// G-02: an incompatible category is refused when the order is given, and nothing moves.
void category_contracts() {
    const sim::InlineExecutor serial;
    auto fx = bunker_fixture(1, entrant_rule(1), host_rule(5, 100, 40, false, "Vehicle"), false);
    auto session = take(TacticalSession::create(fx.initial, fx.tables));
    expect(session.land_garrison_units(1, fx.host, OrderKind::land_garrison, std::vector<sim::EntityId>{1}).empty(),
        "LC-97: a vehicle-only bunker offers no boarding command to infantry");
    must(session.submit({{0, 1, 1}, {1}, LandGarrisonPayload{fx.host, 0}}));
    const auto first = take(session.step(serial));
    expect(first.diagnostics.size() == 1 && first.diagnostics.front().code == diagnostic_codes::command_rejected,
        "G-02: an infantry squad is refused by a vehicle-only host");
    const auto start = squad_of(session, 1)->position;
    run_until(session, serial, 120, [] { return false; });
    expect(live(session, 1) && carried(session, fx.host) == 0 && squad_of(session, 1)->position == start,
        "G-02: a refused squad stays where it stands");
    // Another player's squad and a unit that is not an entrant are refused as well.
    auto other = bunker_fixture(1, entrant_rule(1), host_rule(5, 100, 40), false);
    auto foreign = take(TacticalSession::create(other.initial, other.tables));
    must(foreign.submit({{0, 2, 1}, {1}, LandGarrisonPayload{other.host, 0}}));
    const auto refused = take(foreign.step(serial));
    expect(refused.diagnostics.size() == 1, "G-02: a player cannot garrison a squad or host it does not own");
}

// G-07 / LG-EXITSPOT: the exit spot is the start (the host centre) plus the exit distance along the host heading, and the
// occupant waits while that spot is not open ground.
void exit_contracts() {
    const sim::InlineExecutor serial;
    {
        auto fx = bunker_fixture(1, entrant_rule(1), host_rule(5, 100, 40), false);
        auto& company = fx.tables.land.companies.front();
        company.company.container_occupation_width = 3;
        for (auto& member : company.members) member.locomotion.occupation_width = 2;
        auto session = take(TacticalSession::create(fx.initial, fx.tables));
        must(session.submit({{0, 1, 1}, {1}, LandGarrisonPayload{fx.host, 0}}));
        expect(run_until(session, serial, 700, [&] { return !live(session, 1); }), "G-05: the squad walks in and disappears");
        roundtrip(session, fx, serial, "G-05: a squad inside restores byte for byte");
        must(session.submit({{session.completed_tick(), 1, 2}, {fx.host}, LandUnloadPayload{0, true}}));
        expect(run_until(session, serial, 30, [&] { return live(session, 1); }), "G-07: unload brings the squad out");
        const auto out = squad_of(session, 1);
        expect(out && close(out->position, at(540, 300)), "G-07: the exit spot is the host centre plus the exit distance");
        expect(carried(session, fx.host) == 0 && session.land_movement()->members().size() == 3,
            "G-07: the members leave the host and rejoin movement");
        const auto members = session.land_movement()->members();
        expect(out && out->occupation_width == 3 && std::all_of(members.begin(), members.end(),
            [](const auto& member) { return member.profile.occupation_width == 2; }),
            "G-07: the detached wrapper and members recover their distinct grids from the hidden roster");
        // The point itself is open. The restored three-cell request extends off the map.
        must(session.submit({{session.completed_tick(), 1, 3}, {1}, MovePayload{{whole(0), whole(300), {}}}}));
        const auto edge = take(session.step(serial));
        expect(edge.diagnostics.size() == 1 && edge.diagnostics.front().code == diagnostic_codes::command_rejected,
            "G-07: the first search after unload uses the restored container grid");
    }
    // Keep the static binding and blocked field identical across the three authored host behaviours.
    enum class Host { structure, vehicle, hover };
    for (const auto kind : {Host::structure, Host::vehicle, Host::hover}) {
        auto rule = host_rule(5, 100, 40, kind == Host::hover);
        rule.structure = kind == Host::structure;
        auto fx = bunker_fixture(1, entrant_rule(1), rule, false, true);
        auto session = take(TacticalSession::create(fx.initial, fx.tables));
        must(session.submit({{0, 1, 1}, {1}, LandGarrisonPayload{fx.host, 0}}));
        expect(run_until(session, serial, 700, [&] { return !live(session, 1); }), "G-05: the squad walks in beside a blocked exit");
        const std::vector<sim::EntityId> selected{fx.host};
        expect(session.land_garrison_pointer(1, fx.host, selected) == LandGarrisonPointer::leave,
            "LR8-20: the selected static host offers leave even with a blocked exit");
        const auto hosts = session.land_garrison_units(1, fx.host, OrderKind::land_unload, selected);
        if (kind != Host::structure) {
            expect(hosts.empty(), kind == Host::hover ? "LR8-09: a static hover host refuses a blocked unload"
                                                     : "LR8-09: a static vehicle refuses a blocked unload");
            continue;
        }
        expect(hosts == selected, "LR8-09: a structure's unload has no test of the exits");
        expect(session.land_passenger_exit_open(fx.host, 1), "LC-98: a structure's passenger card skips the exit check");
        must(session.submit({{session.completed_tick(), 1, 2}, {fx.host}, LandUnloadPayload{0, true}}));
        run_until(session, serial, 90, [] { return false; });
        expect(!live(session, 1) && carried(session, fx.host) == 3, "G-07: a blocked exit keeps the occupant waiting inside");
        roundtrip(session, fx, serial, "G-07: an occupant waiting to exit restores byte for byte");
        run_until(session, serial, 30, [] { return false; });
        expect(!live(session, 1), "G-07: the occupant is still waiting after the restore");
    }
    {
        // Two occupants leaving in one tick never share a spot.
        auto fx = bunker_fixture(2, entrant_rule(1), host_rule(5, 100, 40), false);
        auto session = take(TacticalSession::create(fx.initial, fx.tables));
        must(session.submit({{0, 1, 1}, {1, 2}, LandGarrisonPayload{fx.host, 0}}));
        expect(run_until(session, serial, 700, [&] { return !live(session, 1) && !live(session, 2); }), "both squads enter");
        must(session.submit({{session.completed_tick(), 1, 2}, {fx.host}, LandUnloadPayload{0, true}}));
        expect(run_until(session, serial, 30, [&] { return live(session, 1) && live(session, 2); }), "both squads leave together");
        const auto first = squad_of(session, 1), second = squad_of(session, 2);
        expect(first && second && !close(first->position, second->position), "simultaneous exits take different spots");
    }
    {
        // Without an authored exit distance the exit runs the length of the host's footprint extent (3 by 4: five).
        auto fx = bunker_fixture(1, entrant_rule(1), host_rule(5, 100, 0), true);
        auto session = take(TacticalSession::create(fx.initial, fx.tables));
        must(session.submit({{0, 1, 1}, {1}, LandGarrisonPayload{fx.host, 0}}));
        expect(run_until(session, serial, 700, [&] { return !live(session, 1); }), "G-05: the squad enters an armed bunker");
        must(session.submit({{session.completed_tick(), 1, 2}, {fx.host}, LandUnloadPayload{1, false}}));
        expect(run_until(session, serial, 30, [&] { return live(session, 1); }), "G-07: a single occupant can be ordered out");
        const auto out = squad_of(session, 1);
        expect(out && close(out->position, at(505, 300)), "G-07: an unauthored exit distance is the host extent length");
    }
}

// The fade lasts two frames: a restore at every frame of the walk-in catches it, and the digests must not change.
void fade_contracts() {
    const sim::InlineExecutor serial;
    auto fx = bunker_fixture(1, entrant_rule(1), host_rule(5, 100, 40), false);
    auto session = take(TacticalSession::create(fx.initial, fx.tables));
    must(session.submit({{0, 1, 1}, {1}, LandGarrisonPayload{fx.host, 0}}));
    for (int tick = 0; tick < 400 && live(session, 1); ++tick) {
        static_cast<void>(take(session.step(serial)));
        if (tick > 60) roundtrip(session, fx, serial, "G-05: a walking or fading entrant restores byte for byte");
    }
    expect(!live(session, 1), "G-05: the restored session still completes the entrance");
}

// LC-38 (legacy #12467): a squad walking to bunker A takes one order for bunker B, which replaces the walk; the enter pointer
// shows over B meanwhile. A refused second order (a vehicle-only host C) leaves the walk to A as it was, and an order for A
// again only renews it.
void second_host_contracts() {
    const sim::InlineExecutor serial;
    constexpr TypeId vehicle_bunker = 23;
    auto fx = bunker_fixture(1, entrant_rule(1), host_rule(2, 100, 40), false);
    const auto a = fx.host, b = fx.host + 1, c = fx.host + 2;
    auto second = fx.initial.units.back();
    second.entity_id = b; second.position = {whole(500), whole(600), {}};
    auto third = second;
    third.entity_id = c; third.type_id = vehicle_bunker; third.position = {whole(300), whole(600), {}};
    fx.initial.units.push_back(second);
    fx.initial.units.push_back(third);
    fx.tables.land.static_objects.push_back(vehicle_bunker);
    for (const auto id : {b, c}) { LandOccupation body; body.object = id; fx.tables.land.occupations.push_back(body); }
    fx.tables.land.garrisons.push_back({vehicle_bunker, host_rule(5, 100, 40, false, "Vehicle")});
    const std::vector<sim::EntityId> squad{1};
    const auto walk_then = [&](const sim::EntityId next, const char* message) {
        auto session = take(TacticalSession::create(fx.initial, fx.tables));
        must(session.submit({{0, 1, 1}, squad, LandGarrisonPayload{a, 0}}));
        for (int i = 0; i < 30; ++i) static_cast<void>(take(session.step(serial)));
        expect(live(session, 1) && carried(session, a) == 0, "LC-38: the squad is still walking to A");
        const bool offered = session.land_garrison_pointer(1, next, squad) == LandGarrisonPointer::enter;
        expect(offered == (next != c), message);
        must(session.submit({{session.completed_tick(), 1, 2}, squad, LandGarrisonPayload{next, 0}}));
        static_cast<void>(take(session.step(serial)));
        roundtrip(session, fx, serial, "LC-38: the walk a second order leaves restores byte for byte");
        expect(run_until(session, serial, 1500, [&] { return !live(session, 1); }), "LC-38: the squad enters a host");
        return std::pair{carried(session, a), carried(session, b)};
    };
    const auto to_b = walk_then(b, "LC-38: the enter pointer shows over B while the squad walks to A");
    expect(to_b.first == 0 && to_b.second > 0, "LC-38: the squad enters the bunker it was sent to last");
    const auto refused = walk_then(c, "LC-37: a vehicle-only host offers no entry to the walking squad");
    expect(refused.first > 0, "LC-38: a refused second order leaves the walk to A untouched");
    const auto again = walk_then(a, "LC-38: the enter pointer shows over A again while the squad walks to it");
    expect(again.first > 0 && again.second == 0, "LC-38: a second order for the same host still ends inside it");
}

// LC-38 (legacy #13183): a wall structure fills column 30 and bunker B stands 30 cells east of it, past the reachable-zone
// search. The order for B ends the walk's order for A, but the squad walks on to A's door and stays out of A; the order for B is
// kept (also across a save) and its walk is tried again, so the squad enters B once the wall is destroyed.
void unreachable_host_contracts() {
    const sim::InlineExecutor serial;
    auto fx = bunker_fixture(1, entrant_rule(1), host_rule(2, 100, 40), false);
    fx.initial.debug_permitted = true;
    const auto a = fx.host, b = fx.host + 1, wall_id = fx.host + 2;
    auto far = fx.initial.units.back();
    far.entity_id = b; far.position = {whole(1210), whole(300), {}};
    fx.initial.units.push_back(far);
    LandOccupation far_body; far_body.object = b;
    fx.tables.land.occupations.push_back(far_body);
    UnitState wall_unit;
    wall_unit.entity_id = wall_id; wall_unit.type_id = blocker_type; wall_unit.owner = 1;
    wall_unit.position = {whole(610), whole(400), {}};
    fx.initial.units.push_back(wall_unit);
    fx.tables.land.static_objects.push_back(blocker_type);
    LandOccupation wall_body; wall_body.object = wall_id; wall_body.primary_passability = wall;
    for (std::uint32_t row = 0; row < fx.field.rows; ++row) wall_body.primary_cells.push_back(row * fx.field.columns + 30);
    fx.tables.land.occupations.push_back(wall_body);
    DamageRules damage;
    damage.shield_recharge_frames = 30; damage.damage_types = 1; damage.armor_types = 1;
    damage.armor_mods = {whole(1)}; fx.tables.durability.damage = damage;
    DurabilityProfile wall_health;
    wall_health.type_id = blocker_type; wall_health.max_hull = whole(12); wall_health.allow_diminishing_firepower = false;
    fx.tables.durability.profiles.push_back(wall_health);

    const std::vector<sim::EntityId> squad{1};
    const auto distance_to_a = [&](const TacticalSession& session) {
        const auto unit = session.unit_state(1);
        const auto dx = static_cast<double>(unit->position.x.raw() - whole(500).raw());
        const auto dy = static_cast<double>(unit->position.y.raw() - whole(300).raw());
        return std::hypot(dx, dy) / static_cast<double>(Fixed::scale);
    };
    auto session = take(TacticalSession::create(fx.initial, fx.tables));
    must(session.submit({{0, 1, 1}, squad, LandGarrisonPayload{a, 0}}));
    for (int i = 0; i < 30; ++i) static_cast<void>(take(session.step(serial)));
    const auto before = distance_to_a(session);
    must(session.submit({{session.completed_tick(), 1, 2}, squad, LandGarrisonPayload{b, 0}}));
    for (int i = 0; i < 10; ++i) static_cast<void>(take(session.step(serial)));
    expect(distance_to_a(session) < before, "LC-38: the squad walks on toward A after the order for an unreachable B");
    for (int i = 0; i < 400; ++i) static_cast<void>(take(session.step(serial)));
    expect(live(session, 1) && carried(session, a) == 0 && carried(session, b) == 0 && distance_to_a(session) < 150,
        "LC-38: the squad stands at A's door and enters neither host");
    roundtrip(session, fx, serial, "LC-38: the kept order for B restores byte for byte");
    PlayerCommand raze{{session.completed_tick(), 1, 3}, {wall_id}, DamagePayload{whole(1'000'000'000)}};
    raze.debug = true;
    must(session.submit(raze));
    expect(run_until(session, serial, 1500, [&] { return !live(session, 1); }) && carried(session, b) > 0 && carried(session, a) == 0,
        "LC-38: the kept order walks the squad into B once the wall is gone");
}

Fixture transport_fixture() {
    Fixture fx{make_field(std::vector<std::string>(40, std::string(64, '.'))), {}, {}, 0, 0, 0};
    auto& tables = fx.tables;
    tables.domain = BattleDomain::land; tables.land_terrain = fx.field.terrain; tables.land.clear_bit = clear;
    tables.land.contacts = {4096, 1, Fixed::from_ratio(1, 3).value(), whole(1)};
    tables.land.companies.push_back(infantry_binding(squad_company, squad_member, "synthetic-company", 3));
    tables.land.companies.push_back(vehicle_binding());
    fx.initial.domain = BattleDomain::land; fx.initial.seed = 49; fx.initial.content_identity[0] = 92;
    fx.initial.players = {{1, 1, 1, player_flag_commandable}, {2, 2, 2, player_flag_commandable}};
    UnitState foot_squad; foot_squad.entity_id = 1; foot_squad.type_id = squad_company; foot_squad.owner = 1;
    foot_squad.position = {whole(100), whole(300), {}};
    UnitState transport; transport.entity_id = 2; transport.type_id = vehicle_company; transport.owner = 1;
    transport.position = {whole(500), whole(300), {}};
    fx.initial.units = {foot_squad, transport};
    // The transport row is keyed by the host's own type, the entrant row by the squad container's.
    add_garrison_rows(tables, {{squad_company, entrant_rule(1)}, {vehicle_member, host_rule(4, 100, 30)}});
    return fx;
}

const LandMovingMember& transport_host(const TacticalSession& session) {
    for (const auto& member : session.land_movement()->members())
        if (session.land_movement()->squads()[member.squad].object == 2) return member;
    throw std::runtime_error("missing transport member");
}

// RCC-016 on land: the console's `kill` is one debug damage order far beyond any hull. It names what the player selected, so a
// squad's command root stands for its bodies. Each death is the one combat gives: the twin world takes the same loss as
// ordinary damage to the bodies and has to end the tick in the same state with the same destruction events.
void console_kill_contracts() {
    const sim::InlineExecutor serial;
    using Ids = std::vector<sim::EntityId>;
    constexpr sim::EntityId enemy_squad = 4, bunker = 5, walker_team = 6;
    auto fx = bunker_fixture(3, entrant_rule(1), host_rule(5, 100, 40), true);
    fx.initial.debug_permitted = true;
    auto& tables = fx.tables;
    auto walker = vehicle_binding(); // one body as large as a walker, in its own team
    walker.members.front().locomotion.radius = whole(35);
    walker.members.front().hard_x = whole(30); walker.members.front().hard_y = whole(14);
    tables.land.companies.insert(tables.land.companies.begin() + 1, walker);
    UnitState team; team.entity_id = walker_team; team.type_id = vehicle_company; team.owner = 1;
    team.position = {whole(900), whole(300), {}};
    fx.initial.units.push_back(team);
    auto health = tables.durability.profiles.front();
    health.type_id = squad_member; health.max_hull = whole(4);
    tables.durability.profiles.insert(tables.durability.profiles.begin(), health);
    health.type_id = vehicle_member; health.max_hull = whole(900);
    tables.durability.profiles.insert(tables.durability.profiles.end() - 1, health);
    testing::require(fx.host == bunker && fx.enemy == enemy_squad, "the kill fixture keeps its ids");

    const auto kill = [](const TacticalSession& session, const std::uint64_t sequence, Ids units) {
        PlayerCommand order{{session.completed_tick(), 1, sequence}, std::move(units), DamagePayload{whole(1'000'000'000)}};
        order.debug = true;
        return order;
    };
    const auto bodies = [](const TacticalSession& session, const sim::EntityId root) {
        Ids ids;
        for (const auto& member : session.land_movement()->members())
            if (session.land_movement()->squads()[member.squad].object == root) ids.push_back(member.object);
        return ids;
    };
    const auto deaths = [](const TacticalTick& tick) {
        std::vector<std::pair<sim::EntityId, PlayerId>> rows;
        for (const auto& event : tick.snapshot->events())
            if (event.kind == EventKind::unit_destroyed) rows.emplace_back(event.unit, event.player);
        return rows;
    };
    // Kills `named` through the console and `struck` through ordinary damage in a twin, and compares the two worlds.
    const auto dies_as_in_combat = [&](TacticalSession& session, const std::uint64_t sequence, const Ids& named, const Ids& struck,
                                       const char* message) {
        auto twin = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(session),
            checkpoint::tactical_identities(fx.initial.content_identity), factory(tables), serial));
        const auto admitted = session.submit(kill(session, sequence, named));
        expect(admitted.has_value(), message);
        if (!admitted) return false;
        must(twin.session.submit({{session.completed_tick(), 1, sequence}, struck, DamagePayload{whole(1'000'000'000)}}));
        const auto killed = take(session.step(serial));
        const auto lost = take(twin.session.step(serial));
        const auto records = session.debug_use_records(0);
        expect(!deaths(killed).empty() && deaths(killed) == deaths(lost) && session.units() == twin.session.units()
            && take(session.save_land_checkpoint_state()) == take(twin.session.save_land_checkpoint_state())
            && !records.empty() && records.back().verb == "kill" && records.back().accepted && killed.diagnostics.empty(), message);
        roundtrip(session, fx, serial, message);
        return true;
    };

    auto session = take(TacticalSession::create(fx.initial, tables));
    const auto first = bodies(session, 1), second = bodies(session, 2), walkers = bodies(session, walker_team),
        enemies = bodies(session, enemy_squad);
    testing::require(first.size() == 3 && second.size() == 3 && walkers.size() == 1 && enemies.size() == 3,
        "the kill fixture has its bodies");
    // A squad: its root has no hull of its own, and leaves with its last body.
    if (!dies_as_in_combat(session, 1, {1}, first, "RCC-016: a selected squad dies body by body as in combat")) return;
    expect(!live(session, 1) && std::none_of(first.begin(), first.end(), [&](const auto id) { return live(session, id); })
        && live(session, 2), "RCC-016: the squad and its bodies are gone, the next squad stands");
    // One body named by its id, then its squad together with one of its own bodies.
    dies_as_in_combat(session, 2, {second[0]}, {second[0]}, "RCC-016: a single body dies alone");
    expect(live(session, 2) && !live(session, second[0]) && live(session, second[1]), "RCC-016: its squad fights on");
    dies_as_in_combat(session, 3, {2, second[1]}, {second[1], second[2]}, "RCC-016: a body named beside its squad is hit once");
    expect(!live(session, 2) && !live(session, second[2]), "RCC-016: the rest of the squad is gone");
    dies_as_in_combat(session, 4, {walker_team}, walkers, "RCC-016: a walker dies as in combat");
    expect(!live(session, walker_team) && !live(session, walkers.front()), "RCC-016: the walker leaves no team behind");
    dies_as_in_combat(session, 5, {enemy_squad}, enemies, "RCC-016: another player's squad dies too");
    // A building with a squad inside: the occupants get what they get when combat destroys their host.
    must(session.submit({{session.completed_tick(), 1, 6}, {3}, LandGarrisonPayload{bunker, 0}}));
    testing::require(run_until(session, serial, 900, [&] { return !live(session, 3); }) && carried(session, bunker) == 3,
        "a squad stands inside the bunker");
    dies_as_in_combat(session, 7, {bunker}, {bunker}, "RCC-016: a garrisoned building dies as in combat");
    expect(!live(session, bunker), "RCC-016: the building is gone");

    // The recorded orders replay to the same state on any number of workers.
    const auto replay = take(parse_replay(take(write_replay(session.record()))));
    const auto playback = [&](const sim::PartitionExecutor& executor) {
        auto other = take(TacticalSession::from_replay(replay, tables));
        for (std::uint64_t tick = 0; tick < replay.final_tick_count; ++tick) take(other.step(executor));
        expect(other.canonical_state_bytes() == session.canonical_state_bytes(), "RCC-016: recorded kills replay identically");
    };
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        test_support::ReverseOrderExecutor reverse(workers);
        playback(threads);
        playback(reverse);
    }

    // The order itself asks for no sight, like `spawn`; the console offers only what the player can name.
    {
        auto dark = fx;
        dark.tables.fog = take(skirmish::land_fog_rules(fx.field.terrain->width(), fx.field.terrain->height(),
            fx.field.terrain->spacing(), fx.field.terrain->spacing(), whole(6)));
        SensorProfile sensor;
        sensor.type_id = squad_member; sensor.reveal_range = whole(50);
        dark.tables.sensors.push_back(sensor);
        auto game = take(TacticalSession::create(dark.initial, dark.tables));
        const auto hidden = bodies(game, enemy_squad);
        const auto admitted = game.submit(kill(game, 1, {enemy_squad}));
        expect(admitted.has_value(), "RCC-016: an enemy under fog can be killed");
        take(game.step(serial));
        expect(!live(game, enemy_squad) && std::none_of(hidden.begin(), hidden.end(), [&](const auto id) { return live(game, id); }),
            "RCC-016: the fogged enemy squad is gone");
    }
    // `damage off` holds a kill back as it holds every other hit; an id that is not there is refused with a reason.
    {
        auto game = take(TacticalSession::create(fx.initial, tables));
        must(game.submit({{0, 1, 1}, {}, BattleCheatPayload{BattleCheatKind::objects_damaged, 0, 0}, {}, CommandOrigin::ordinary, true}));
        take(game.step(serial));
        must(game.submit(kill(game, 2, {1})));
        take(game.step(serial));
        expect(live(game, 1) && live(game, first.front()), "RCC-016: nothing dies while damage is off");
        must(game.submit(kill(game, 3, {99999})));
        const auto missing = take(game.step(serial));
        const auto records = game.debug_use_records(0);
        expect(missing.diagnostics.size() == 1 && missing.diagnostics.front().code == diagnostic_codes::command_rejected
            && missing.diagnostics.front().message.starts_with(land_console_refusal_prefix(1)) && !records.back().accepted,
            "RCC-016: a kill of an absent unit tells the console why");
    }
    // The same gate as `spawn`: a local battle that permits debug orders, and only the console's own order.
    {
        auto denied = fx.initial;
        denied.debug_permitted = false;
        auto locked = take(TacticalSession::create(denied, tables));
        expect(!locked.submit(kill(locked, 1, {1})), "RCC-016: a land kill needs the battle's permission");
        auto game = take(TacticalSession::create(fx.initial, tables));
        auto forged = kill(game, 1, {1});
        forged.payload = ScriptChangeOwnerPayload{2};
        expect(!game.submit(forged), "RCC-016: the console gives no other object order on land");
        const auto body = encode_command_body(kill(game, 1, {1}), fx.initial);
        expect(body.has_value(), "RCC-016: a local land kill encodes");
        auto lobby = fx.initial;
        lobby.skirmish.emplace();
        lobby.skirmish->slots.resize(2);
        lobby.skirmish->slots[0].player = 1; lobby.skirmish->slots[0].human = true;
        lobby.skirmish->slots[1].player = 2; lobby.skirmish->slots[1].human = true;
        expect(body && !decode_command_body(body.value(), lobby), "RCC-016: a second human closes the land kill");
        lobby.skirmish->slots[1].human = false;
        expect(body && decode_command_body(body.value(), lobby), "RCC-016: one human against an AI may kill");
        auto campaign = fx.initial;
        campaign.campaign.emplace();
        expect(!encode_command_body(kill(game, 1, {1}), campaign), "RCC-016: a campaign's land battle takes no kill");
    }
}

// G-05: both entrances are in range. Simultaneous fades commit in entrant ID order.
void resident_host_contracts() {
    const sim::InlineExecutor serial;
    enum class Case { empty, loaded_member, loaded_root, during_fade, passenger_first, carrier_first };
    for (const auto scenario : {Case::empty, Case::loaded_member, Case::loaded_root, Case::during_fade,
             Case::passenger_first, Case::carrier_first}) {
        auto fx = transport_fixture();
        fx.initial.units.front().position.x = whole(440);
        sim::EntityId passenger = 1, carrier = 2;
        if (scenario == Case::carrier_first) {
            std::swap(passenger, carrier);
            std::swap(fx.initial.units.front(), fx.initial.units.back());
            fx.initial.units.front().entity_id = carrier;
            fx.initial.units.back().entity_id = passenger;
        }
        UnitState bunker;
        bunker.entity_id = fx.host = 3; bunker.type_id = bunker_type; bunker.owner = 1;
        bunker.position = {whole(560), whole(300), {}};
        fx.initial.units.push_back(bunker);
        fx.tables.land.static_objects.push_back(bunker_type);
        LandOccupation body; body.object = fx.host;
        fx.tables.land.occupations.push_back(body);
        CombatProfile unarmed; unarmed.type_id = bunker_type;
        fx.tables.combat.profiles.push_back(unarmed); // Run missing-host cleanup without combat damage.
        auto company = entrant_rule(1);
        if (scenario == Case::loaded_root) {
            company = host_rule(1, 100, 30);
            company.entrant = true; company.value = 1;
        }
        fx.tables.land.garrisons.clear();
        add_garrison_rows(fx.tables, {{squad_company, entrant_rule(1)}, {bunker_type, host_rule(1, 100, 30)},
            {vehicle_company, company}, {vehicle_member, host_rule(1, 100, 30)}});
        auto session = take(TacticalSession::create(fx.initial, fx.tables));
        sim::EntityId member{};
        std::vector<sim::EntityId> riders;
        for (const auto& row : session.land_movement()->members()) {
            if (session.land_movement()->squads()[row.squad].object == carrier) member = row.object;
            else riders.push_back(row.object);
        }
        const auto host = scenario == Case::loaded_root ? carrier : member;
        if (scenario != Case::empty)
            must(session.submit({{0, 1, 1}, {passenger}, LandGarrisonPayload{host, 0}}));
        if (scenario == Case::loaded_member || scenario == Case::loaded_root)
            expect(run_until(session, serial, 10, [&] { return carried(session, host) == 3; }),
                "G-05: the carrier accepts the squad before approaching the bunker");
        if (scenario == Case::during_fade) static_cast<void>(take(session.step(serial)));
        must(session.submit({{session.completed_tick(), 1, 2}, {carrier}, LandGarrisonPayload{fx.host, 0}}));
        if (scenario == Case::during_fade) {
            for (int tick = 0; tick < 2; ++tick) static_cast<void>(take(session.step(serial)));
            expect(carried(session, host) == 3 && live(session, carrier), "G-05: pickup completes during the carrier fade");
            roundtrip(session, fx, serial, "G-05: the fading carrier restores with its new passenger");
        }
        for (int tick = 0; tick < 5; ++tick) static_cast<void>(take(session.step(serial)));
        if (scenario == Case::empty || scenario == Case::carrier_first) {
            expect(!live(session, carrier) && !live(session, member) && carried(session, fx.host) == 1
                && live(session, passenger) && hidden_count(session, riders) == 0,
                "G-05: an empty carrier can enter even with a later pending passenger");
            roundtrip(session, fx, serial, "G-05: the empty carrier inside the bunker restores");
            continue;
        }
        expect(live(session, carrier) && live(session, member) && carried(session, fx.host) == 0
            && !live(session, passenger) && hidden_count(session, riders) == 3 && carried(session, host) == 3,
            "G-05: the loaded carrier stays live with its one squad inside");
        roundtrip(session, fx, serial, "G-05: the rejected carrier and resident restore together");
        must(session.submit({{session.completed_tick(), 1, 3}, {host}, LandUnloadPayload{passenger, false}}));
        expect(run_until(session, serial, 60, [&] { return live(session, passenger); })
            && hidden_count(session, riders) == 0 && carried(session, host) == 0
            && session.land_movement()->squads().size() == 2 && session.land_movement()->members().size() == 4,
            "G-07: a single unload restores the original squad exactly once");
        roundtrip(session, fx, serial, "G-07: the roster restores after the single exit");
    }
}

void member_slope_contracts() {
    const sim::InlineExecutor serial;
    auto fx = transport_fixture();
    auto& company = fx.tables.land.companies.back().company;
    company.members.front().locomotor = "WALK_LOCOMOTOR";
    company.locomotion.resize(1);
    auto& pose = company.locomotion.front();
    LandTerrainInput ramp;
    ramp.width = fx.field.columns; ramp.height = fx.field.rows; ramp.spacing = whole(20);
    ramp.movement_masks = {{"walker", walker}, {"hover", hover}};
    for (std::uint32_t y = 0; y < ramp.height; ++y) {
        for (std::uint32_t x = 0; x < ramp.width; ++x) {
            ramp.heights.push_back(whole(5 * x + y)); ramp.surfaces.push_back(0); ramp.passability.push_back(clear);
        }
    }
    fx.tables.land_terrain = std::make_shared<const LandTerrain>(take(LandTerrain::build(std::move(ramp))));
    const auto check = [&](int length, int width, int raised, int lift, const char* message) {
        pose.overall_length = whole(length); pose.overall_width = whole(width); pose.clearance = whole(raised);
        auto session = take(TacticalSession::create(fx.initial, fx.tables));
        const auto host = transport_host(session).object;
        const auto initial = session.unit_state(host).value();
        const auto ground = fx.tables.land_terrain->height_at(initial.position.x, initial.position.y).value();
        expect((length ? initial.rotation.y < Fixed{} : initial.rotation.y == Fixed{})
            && (width ? initial.rotation.x > Fixed{} : initial.rotation.x == Fixed{})
            && initial.position.z.raw() == ground.raw() + whole(lift).raw(), message);
        static_cast<void>(take(session.step(serial)));
        expect(session.unit_state(host)->rotation == initial.rotation && session.unit_state(host)->position == initial.position,
            "slope does not accumulate at rest");
        roundtrip(session, fx, serial, "the tilted physical pose survives restore");
        if (!raised) return;
        must(session.submit({{session.completed_tick(), 1, 1}, {2}, MovePayload{{whole(900), whole(300), {}}}}));
        expect(run_until(session, serial, 200, [&] { return transport_host(session).hover == whole(raised); }),
            "LR13-26: the first move raises the walker");
        const auto up = session.unit_state(host).value();
        const auto base = fx.tables.land_terrain->height_at(up.position.x, up.position.y).value();
        expect(up.position.z.raw() == base.raw() + whole(raised + lift).raw(), "hover clearance stacks with terrain lift");
    };
    check(40, 20, 0, 2, "tracked tank pitches and rolls");
    check(80, 40, 0, 4, "long wheeled chassis uses its own longitudinal span");
    check(40, 40, 7, 2, "a hovering walker stands on the slope before its first move");
    check(40, 0, 0, 2, "zero-width walker pitches without rolling");
    check(0, 0, 0, 0, "infantry without sampling spans stays upright");
    check(0, 40, 0, 0, "modded width-only body rolls without lift");
}

void member_clearance_contracts() {
    const sim::InlineExecutor serial;
    auto fx = transport_fixture();
    auto& company = fx.tables.land.companies.back().company;
    company.members.front().locomotor = "FLYING_LOCOMOTOR";
    company.locomotion.resize(1);
    company.locomotion.front().clearance = whole(13);
    LandTerrainInput ramp;
    ramp.width = fx.field.columns; ramp.height = fx.field.rows; ramp.spacing = whole(20);
    ramp.movement_masks = {{"walker", walker}, {"hover", hover}};
    for (std::uint32_t y = 0; y < ramp.height; ++y) {
        for (std::uint32_t x = 0; x < ramp.width; ++x) {
            ramp.heights.push_back(whole(x)); ramp.surfaces.push_back(0); ramp.passability.push_back(clear);
        }
    }
    fx.tables.land_terrain = std::make_shared<const LandTerrain>(take(LandTerrain::build(ramp)));
    auto session = take(TacticalSession::create(fx.initial, fx.tables));
    const auto host = transport_host(session).object;
    const auto above = [&](sim::EntityId id, Fixed clearance) {
        const auto position = session.unit_state(id).value().position;
        const auto ground = fx.tables.land_terrain->height_at(position.x, position.y).value();
        return position.z.raw() == ground.raw() + clearance.raw();
    };
    expect(above(host, Fixed{}) && above(2, Fixed{}), "LR6-21: a flyer spawns on the ground");
    const auto initial = session.unit_state(host)->position;
    static_cast<void>(take(session.step(serial)));
    expect(above(host, Fixed{}), "LR6-21: a flyer without an order stays on the ground");
    must(session.submit({{session.completed_tick(), 1, 1}, {2}, MovePayload{{whole(900), whole(300), {}}}}));
    static_cast<void>(take(session.step(serial)));
    static_cast<void>(take(session.step(serial)));
    expect(!above(host, whole(13)) && session.unit_state(host)->position.z > initial.z,
        "LR6-21: the first order starts a gradual climb");
    for (int tick = 0; tick < 100; ++tick) static_cast<void>(take(session.step(serial)));
    const auto airborne = session.unit_state(host)->position;
    expect(airborne.z > fx.tables.land_terrain->height_at(airborne.x, airborne.y).value(),
        "LR6-15: the aircraft climbs above the rising ground");
    roundtrip(session, fx, serial, "the airborne pitch restores without a second height adjustment");
    static_cast<void>(take(session.step(serial)));
    expect(session.unit_state(host)->position.z > airborne.z, "restore continues the climb");

    // With pitch locked at zero, even a large clearance cannot lift the aircraft.
    auto locked_fx = fx;
    locked_fx.tables.land.companies.back().company.locomotion.front().flight_lift = Fixed{};
    auto locked = take(TacticalSession::create(locked_fx.initial, locked_fx.tables));
    const auto locked_id = transport_host(locked).object;
    must(locked.submit({{0, 1, 1}, {2}, MovePayload{{whole(900), whole(300), {}}}}));
    for (int tick = 0; tick < 100; ++tick) static_cast<void>(take(locked.step(serial)));
    const auto unlifted = locked.unit_state(locked_id)->position;
    expect(unlifted.z == fx.tables.land_terrain->height_at(unlifted.x, unlifted.y).value(),
        "LR6-15: explicit zero lift differs from the omitted lift default");

    // LR6-21: without an order a flyer stays put; after a move it keeps flying around its end point.
    // As the stock speeder, a single object without a team; a generic team's members do not loiter.
    auto wing_fx = fx;
    {
        LandMovingMember slowing;
        slowing.profile.maximum_speed = whole(60);
        slowing.profile.deceleration = whole(300);
        const auto step = land_flight_step(slowing, whole(90), {});
        expect(step && step->speed == whole(80)
            && std::abs(step->distance.raw() - Fixed::from_ratio(85, 30).value().raw()) <= 2,
            "MV-13: a lower flight speed uses the braking ramp through the frame");
        const auto partial = land_flight_step(slowing, whole(65), {});
        expect(partial && partial->speed == whole(60)
            && std::abs(partial->distance.raw() - Fixed::from_ratio(245, 120).value().raw()) <= 2,
            "MV-13: braking ends partway through the frame and the rest cruises");
    }
    wing_fx.tables.land.flight_expansion = whole(75);
    auto& craft = wing_fx.tables.land.companies.back().company;
    craft.team_locomotor.clear();
    craft.members.front().create_team = false;
    craft.locomotion.front().loiter_speed = whole(2);
    auto wing_session = take(TacticalSession::create(wing_fx.initial, wing_fx.tables));
    const auto flyer = transport_host(wing_session).object;
    const auto spawned = wing_session.unit_state(flyer)->position;
    for (int tick = 0; tick < 30; ++tick) static_cast<void>(take(wing_session.step(serial)));
    expect(wing_session.unit_state(flyer)->position == spawned, "LR6-21: a flyer without an order does not loiter");
    must(wing_session.submit({{wing_session.completed_tick(), 1, 1}, {2}, MovePayload{{whole(500), whole(300), {}}}}));
    for (int tick = 0; tick < 600; ++tick) static_cast<void>(take(wing_session.step(serial)));
    int recovery_starts = 0;
    bool correct_cues = true;
    int moved = 0;
    bool near = true;
    std::vector<double> radii;
    auto last = wing_session.unit_state(flyer)->position;
    for (int tick = 0; tick < 900; ++tick) {
        const bool needs_leg = transport_host(wing_session).terrain_target == sim::math::Vec2{};
        static_cast<void>(take(wing_session.step(serial)));
        const auto& member = transport_host(wing_session);
        const auto& movement = *wing_session.land_movement();
        const auto index = static_cast<std::size_t>(&member - movement.members().data());
        const auto& cue = movement.member_motion_inputs()[index];
        correct_cues = correct_cues && cue.recovering && cue.recovery_started == needs_leg;
        if (cue.recovery_started) ++recovery_starts;
        const auto now = wing_session.unit_state(flyer)->position;
        const auto rise = now.z.raw() - last.z.raw();
        const auto limit = whole(2).raw(); // At most a 30 degree pitch over a two-unit step.
        expect(rise >= -limit && rise <= limit, "LR6-15: rolling terrain cannot snap the hull to a new clearance");
        const auto base = wing_session.land_movement()->squads()[transport_host(wing_session).squad].position;
        const auto dx = (now.x.raw() - base.x.raw()) / Fixed::scale, dy = (now.y.raw() - base.y.raw()) / Fixed::scale;
        near = near && dx * dx + dy * dy <= 140 * 140;
        radii.push_back(std::hypot(static_cast<double>(dx), static_cast<double>(dy)));
        if (now.x != last.x || now.y != last.y) ++moved;
        last = now;
    }
    expect(correct_cues && recovery_starts >= 3, "SND-46: one fly-by at each recovery waypoint request, even before yaw changes");
    expect(moved == 900 && near, "LR6-21: an arrived flyer keeps moving and stays about its end point");
    std::sort(radii.begin(), radii.end());
    expect(radii[radii.size() / 2] > 30 && radii.back() >= 80,
        "LR6-18: the recovery traverses the expansion radius even with a small turn circle");
    auto wide_fx = wing_fx;
    wide_fx.tables.land.flight_expansion = whole(100);
    auto wide = take(TacticalSession::create(wide_fx.initial, wide_fx.tables));
    const auto slow = transport_host(wide).object;
    must(wide.submit({{0, 1, 1}, {2}, MovePayload{{whole(500), whole(300), {}}}}));
    for (int tick = 0; tick < 60; ++tick) static_cast<void>(take(wide.step(serial)));
    const auto goal = transport_host(wide).terrain_target;
    expect(std::abs(std::hypot(static_cast<double>(goal.x.raw() - whole(500).raw()),
                               static_cast<double>(goal.y.raw() - whole(300).raw())) / Fixed::scale - 110) < .01,
        "LR6-18: an authored expansion changes the recovery destination");
    expect(wide.unit_state(slow)->position != spawned, "the new leg continues in flight");
    const auto under_way = [&](TacticalSession& game) {
        const auto stepped = take(game.step(serial));
        const auto instances = stepped.snapshot->instances();
        const auto found = std::find_if(instances.begin(), instances.end(),
            [&](const auto& row) { return row.entity_id == flyer; });
        return found != instances.end() && found->has_movement_path;
    };
    expect(!under_way(wing_session), "SND-46: a loitering flyer has no movement left");
    must(wing_session.submit({{wing_session.completed_tick(), 1, 4}, {2}, MovePayload{{whole(900), whole(500), {}}}}));
    static_cast<void>(take(wing_session.step(serial)));
    static_cast<void>(take(wing_session.step(serial)));
    expect(under_way(wing_session), "SND-46: a flyer on a move order has movement left");
    for (int tick = 0; tick < 900; ++tick) static_cast<void>(take(wing_session.step(serial)));
    expect(!under_way(wing_session), "SND-46: and none once it has arrived");
    roundtrip(wing_session, wing_fx, serial, "LR6-21: a loitering flyer restores without new saved fields");
    must(wing_session.submit({{wing_session.completed_tick(), 1, 2}, {2}, MovePayload{{whole(900), whole(300), {}}}}));
    for (int tick = 0; tick < 60; ++tick) static_cast<void>(take(wing_session.step(serial)));
    must(wing_session.submit({{wing_session.completed_tick(), 1, 3}, {2}, StopPayload{}}));
    for (int tick = 0; tick < 300; ++tick) static_cast<void>(take(wing_session.step(serial)));
    const auto stopped = wing_session.unit_state(flyer)->position;
    static_cast<void>(take(wing_session.step(serial)));
    expect(wing_session.unit_state(flyer)->position != stopped, "LR6-21: a stopped flyer keeps flying");

    // LR6-18: an attack order takes precedence over the loiter. The flyer runs at its target, carries past it and
    // comes back.
    auto strike_fx = wing_fx;
    auto& fighter = strike_fx.tables.land.companies.back();
    fighter.members.front().locomotion.maximum_speed = whole(234);
    fighter.members.front().locomotion.acceleration = whole(270);
    fighter.members.front().locomotion.turn_rate = Fixed::from_ratio(4, 5).value();
    fighter.company.locomotion.front().clearance = whole(50);
    fighter.company.locomotion.front().flight_lift = whole(2);
    fighter.company.locomotion.front().strafe_distance = whole(300);
    strike_fx.tables.land.companies.back().company.locomotion.front().prepare_strafe_height = whole(150);
    {
        LandMovingMember pilot;
        pilot.profile = fighter.members.front().locomotion;
        const auto below = land_flight_step(pilot, whole(234), whole(39));
        const auto boundary = land_flight_step(pilot, whole(234), whole(40));
        expect(below && below->speed == whole(234) && boundary && boundary->speed == whole(229),
            "LR6-18: the speed search starts at 40 units and brakes at the authored rate");

        // Three independent flyers at 84-unit intervals fly to one point.
        // Their path lengths of 130, 155 and 212 (rounded) require four,
        // three and one speed reductions, respectively.
        auto trio = strike_fx;
        auto& wing = trio.tables.land.companies.back();
        wing.formation_spacing = whole(4);
        wing.members.resize(3, fighter.members.front());
        wing.company.members.resize(3, fighter.company.members.front());
        wing.company.locomotion.resize(3, fighter.company.locomotion.front());
        auto game = take(TacticalSession::create(trio.initial, trio.tables));
        std::vector<sim::EntityId> pilots;
        for (const auto& member : game.land_movement()->members()) {
            if (!member.flying()) continue;
            pilots.push_back(game.land_movement()->squads()[member.squad].object);
        }
        expect(pilots.size() == 3, "LR6-18: the wing expands into three flyers");
        must(game.submit({{0, 1, 1}, pilots, MovePayload{{whole(630), whole(300), {}}}}));
        const auto speeds = [&] {
            std::vector<double> values;
            for (const auto& member : game.land_movement()->members())
                if (member.flying()) values.push_back(static_cast<double>(member.speed.raw()) / Fixed::scale);
            return values;
        };
        for (int tick = 0; tick < 26; ++tick) static_cast<void>(take(game.step(serial)));
        const auto cruise = speeds();
        expect(cruise.size() == 3 && std::abs(cruise[0] - 153.5274) < .001
            && std::abs(cruise[1] - 170.586) < .001 && std::abs(cruise[2] - 210.6) < .001,
            "LR6-18: each short move retains the limit for its own original distance");
        bool braking = false;
        for (int tick = 0; tick < 150; ++tick) {
            static_cast<void>(take(game.step(serial)));
            const auto& lead = transport_host(game);
            if (squad_of(game, 2)->order == LandMoveOrder::reached && lead.speed > whole(60) && lead.speed < whole(150))
                braking = true;
        }
        expect(braking && speeds() == std::vector<double>{60, 60, 60},
            "LR6-18: the wing brakes into recovery and all three continue at loiter speed");
    }
    UnitState enemy; enemy.entity_id = 3; enemy.type_id = squad_company; enemy.owner = 2;
    enemy.position = {whole(700), whole(300), {}};
    strike_fx.initial.units.push_back(enemy);
    // A land attack is accepted only on a living, targetable body.
    DamageRules damage;
    damage.shield_recharge_frames = 30; damage.damage_types = 1; damage.armor_types = 1;
    damage.armor_mods = {whole(1)}; strike_fx.tables.durability.damage = damage;
    DurabilityProfile body_health;
    body_health.type_id = squad_member; body_health.max_hull = whole(40);
    strike_fx.tables.durability.profiles.push_back(body_health);
    CombatProfile body;
    body.type_id = squad_member; body.living_projectile_collision = true;
    body.collision = CollisionBox{{whole(-2), whole(-2), whole(-2)}, {whole(2), whole(2), whole(4)}};
    strike_fx.tables.combat.profiles.push_back(body);
    // The squad anchor remains 200 units away throughout the attack.
    CombatProfile aircraft;
    aircraft.type_id = vehicle_member;
    aircraft.max_attack_distance = whole(100);
    strike_fx.tables.combat.profiles.push_back(aircraft);
    {
        auto scene = strike_fx;
        scene.initial.units.back().position.x = whole(630);
        scene.tables.land.companies.front() = infantry_binding(squad_company, squad_member, "synthetic-company", 1);
        scene.tables.combat.profiles.front().ranged_target_z_adjust = whole(30);
        auto game = take(TacticalSession::create(scene.initial, scene.tables));
        sim::EntityId victim{};
        for (const auto& member : game.land_movement()->members())
            if (game.land_movement()->squads()[member.squad].object == enemy.entity_id) victim = member.object;
        const auto initial_z = game.unit_state(victim).value().position.z;
        must(game.submit({{0, 1, 1}, {2}, AttackPayload{enemy.entity_id, attack_hull}}));
        must(game.submit({{0, 2, 1}, {enemy.entity_id}, MovePayload{{whole(900), whole(300), {}}}}));
        for (int tick = 0; tick < 27; ++tick) {
            if (tick == 12) roundtrip(game, scene, serial, "LR6-18: restore the original approach length during acceleration");
            const auto height = game.unit_state(victim)->position.z;
            static_cast<void>(take(game.step(serial)));
            const auto& plane = transport_host(game);
            expect(plane.strafe_leg == LandStrafeLeg::inbound && plane.strafe_height == height,
                "LR6-18: follow the target up the slope without its ranged adjustment");
        }
        const auto& plane = transport_host(game);
        expect(plane.strafe_height > initial_z
            && std::abs(static_cast<double>(plane.speed.raw()) / Fixed::scale - 153.5274) < .001,
            "LR6-18: a close attack retains the short path limit while the target moves uphill");
    }
    auto strike = take(TacticalSession::create(strike_fx.initial, strike_fx.tables));
    const auto striker = transport_host(strike).object;
    must(strike.submit({{0, 1, 1}, {2}, AttackPayload{enemy.entity_id, attack_hull}}));
    last = strike.unit_state(striker)->position;
    const auto anchored = squad_of(strike, 2)->position;
    int approaches = 0, extensions = 0;
    auto leg = LandStrafeLeg::none;
    for (int tick = 1; tick <= 300; ++tick) {
        static_cast<void>(take(strike.step(serial)));
        const auto& plane = transport_host(strike);
        const auto& movement = *strike.land_movement();
        const auto index = static_cast<std::size_t>(&plane - movement.members().data());
        const auto& cue = movement.member_motion_inputs()[index];
        expect(cue.flight_path_started == (leg != plane.strafe_leg) && !cue.recovery_started,
            "SND-46: exactly one start on approach, straight extension and return, independent of bank");
        leg = plane.strafe_leg;
        if (cue.flight_path_started && leg == LandStrafeLeg::inbound) ++approaches;
        if (cue.flight_path_started && leg == LandStrafeLeg::outbound) ++extensions;
        expect(squad_of(strike, 2)->position == anchored, "LR6-18, LC-29: the attack order does not walk a strafing squad's anchor");
        const auto now = strike.unit_state(striker)->position;
        if (tick <= 27) {
            const auto travel = std::hypot(static_cast<double>(now.x.raw() - last.x.raw()),
                static_cast<double>(now.y.raw() - last.y.raw())) / Fixed::scale;
            // MV-13. Displacement integrates the ramp. Speed at frame end
            // is higher than the frame average up to the cruise node.
            // The 200-unit approach admits two reductions to 189.54.
            const auto stride = std::min(189.54 / 30, 0.3 * (tick - 0.5));
            expect(std::abs(travel - stride) < 0.02, "LR6-18: accelerate from rest to attack speed");
            expect(std::abs(static_cast<double>(plane.speed.raw()) / Fixed::scale - std::min(189.54, 9.0 * tick)) < .001,
                "LR6-18: retain terminal speed across ticks");
        }
        last = now;
    }
    expect(approaches >= 3 && extensions >= 2, "SND-46: repeated passes request both paths");
    int passes = 0, aimed = 0;
    std::vector<double> clearances;
    bool inside = false, stayed = true, climbed = false;
    last = strike.unit_state(striker)->position;
    for (int tick = 0; tick < 900; ++tick) {
        static_cast<void>(take(strike.step(serial)));
        const auto now = strike.unit_state(striker)->position;
        const auto terrain = strike_fx.tables.land_terrain->height_at(now.x, now.y).value();
        climbed = climbed || now.z.raw() - terrain.raw() > whole(100).raw();
        const double dx = static_cast<double>(enemy.position.x.raw() - now.x.raw()) / Fixed::scale;
        const double dy = static_cast<double>(enemy.position.y.raw() - now.y.raw()) / Fixed::scale;
        const double mx = static_cast<double>(now.x.raw() - last.x.raw()) / Fixed::scale;
        const double my = static_cast<double>(now.y.raw() - last.y.raw()) / Fixed::scale;
        const double distance = std::hypot(dx, dy), step = std::hypot(mx, my), along = mx * dx + my * dy;
        if (step > 0 && along >= 0.98 * step * distance) ++aimed;
        if (distance < 50 && !inside) { ++passes; inside = true; }
        else if (distance > 60) inside = false;
        if (distance < 50) clearances.push_back(static_cast<double>(now.z.raw() - terrain.raw()) / Fixed::scale);
        stayed = stayed && distance <= 400;
        last = now;
    }
    expect(passes >= 3 && stayed, "LR6-18: an attacking flyer makes repeated runs over its target");
    expect(climbed, "LR6-18: the outbound leg climbs above ordinary clearance toward the authored preparation height");
    std::sort(clearances.begin(), clearances.end());
    expect(clearances.size() > 20 && clearances[clearances.size() / 2] < 90,
        "LR6-15: repeated passes descend toward hover height within 50 units of the target");
    expect(aimed > 225, "LR6-18: and heads at the target on the way in");
    roundtrip(strike, strike_fx, serial, "LR6-18: a flyer restores the committed attack leg and height");

    // A structure has no movement member. Its soft radius differs from
    // both hard extents, and the ramp separates the two centres in Z.
    {
        auto scene = strike_fx;
        auto& building = scene.initial.units.back();
        building.type_id = bunker_type;
        building.position = {whole(700), whole(450), whole(35)};
        scene.tables.land.static_objects.push_back(bunker_type);
        LandOccupation occupation; occupation.object = building.entity_id;
        scene.tables.land.occupations.push_back(occupation);
        auto health = body_health; health.type_id = bunker_type;
        scene.tables.durability.profiles.push_back(health);
        auto target = body; target.type_id = bunker_type;
        scene.tables.combat.profiles.insert(scene.tables.combat.profiles.begin() + 1, target);
        scene.tables.combat.footprints.push_back({bunker_type, whole(60), whole(40), whole(20), {}, {}});
        auto game = take(TacticalSession::create(scene.initial, scene.tables));
        const auto heading = transport_host(game).facing;
        const auto start = game.unit_state(transport_host(game).object)->position;
        const auto end = game.unit_state(building.entity_id)->position;
        const auto units = [](Fixed value) { return static_cast<double>(value.raw()) / Fixed::scale; };
        const double dx = units(end.x) - units(start.x), dy = units(end.y) - units(start.y);
        const auto factor = 60.0 / std::hypot(dx, dy, units(end.z) - units(start.z));
        must(game.submit({{0, 1, 1}, {2}, AttackPayload{building.entity_id, attack_hull}}));
        for (int tick = 0; tick < 26; ++tick) {
            static_cast<void>(take(game.step(serial)));
            const auto& plane = transport_host(game);
            expect(plane.facing == heading, "MV-13: finish the straight departure before banking");
            expect(std::abs(units(plane.terrain_target.x) - units(end.x) - factor * dx) < 0.001
                && std::abs(units(plane.terrain_target.y) - units(end.y) - factor * dy) < 0.001,
                "LR6-18: commit one soft radius beyond the structure along the original spatial bearing");
        }
    }

    // The target moves by more than a frame of flight. Its motion cannot
    // retract a leg already sent across the ground squad.
    auto moving = take(TacticalSession::create(strike_fx.initial, strike_fx.tables));
    must(moving.submit({{0, 1, 1}, {2}, AttackPayload{enemy.entity_id, attack_hull}}));
    for (int tick = 0; tick < 120 && transport_host(moving).strafe_leg != LandStrafeLeg::outbound; ++tick)
        static_cast<void>(take(moving.step(serial)));
    const auto departure = transport_host(moving).terrain_target;
    const auto departure_height = transport_host(moving).strafe_height;
    const auto prior_target = squad_of(moving, enemy.entity_id)->position;
    must(moving.submit({{moving.completed_tick(), 2, 1}, {enemy.entity_id}, MovePayload{{whole(500), whole(300), {}}}}));
    for (int tick = 0; tick < 22; ++tick) {
        static_cast<void>(take(moving.step(serial)));
        const auto& plane = transport_host(moving);
        expect(plane.strafe_leg == LandStrafeLeg::outbound && plane.terrain_target == departure
            && plane.strafe_height == departure_height,
            "LR6-18: a moving ground squad cannot pull the outbound waypoint back");
    }
    expect(squad_of(moving, enemy.entity_id)->position.x < prior_target.x,
        "LR6-18: the ground squad moved during the extension");
    const auto stop_point = transport_host(moving).position;
    must(moving.submit({{moving.completed_tick(), 1, 2}, {2}, StopPayload{}}));
    static_cast<void>(take(moving.step(serial)));
    expect(transport_host(moving).strafe_leg == LandStrafeLeg::none && squad_of(moving, 2)->position == stop_point
        && transport_host(moving).terrain_target != departure, "LR6-18: Stop centers recovery on the aircraft");

    auto divided = wing_fx;
    auto barrier = ramp;
    for (std::size_t row = 0; row < barrier.height; ++row) barrier.passability[row * barrier.width + 30] = 0;
    divided.tables.land_terrain = std::make_shared<const LandTerrain>(take(LandTerrain::build(barrier)));
    auto crossing = take(TacticalSession::create(divided.initial, divided.tables));
    must(crossing.submit({{0, 1, 1}, {2}, MovePayload{{whole(700), whole(300), {}}}}));
    must(crossing.submit({{10, 1, 2}, {2}, MovePayload{{whole(740), whole(300), {}}}}));
    int starts = 0;
    for (int tick = 0; tick < 240; ++tick) {
        static_cast<void>(take(crossing.step(serial)));
        const auto& movement = *crossing.land_movement();
        const auto index = static_cast<std::size_t>(&transport_host(crossing) - movement.members().data());
        if (movement.member_motion_inputs()[index].flight_path_started) ++starts;
    }
    expect(starts == 2 && squad_of(crossing, 2)->position.x == whole(740),
        "LR6-18, SND-46: the aircraft crosses a closed ground strip and a redirect starts a new path");

    // The same pass with an intersecting roof, a clear parallel roof and
    // an ordinary ground obstacle. Only the first changes altitude.
    const auto overflight = [&](int y, bool tracked) {
        auto scene = strike_fx;
        UnitState roof;
        roof.entity_id = 4; roof.type_id = bunker_type; roof.owner = 1;
        roof.position = {whole(680), whole(y), whole(34)};
        scene.initial.units.push_back(roof);
        scene.tables.land.static_objects.push_back(bunker_type);
        LandOccupation occupation; occupation.object = roof.entity_id;
        scene.tables.land.occupations.push_back(occupation);
        if (tracked) scene.tables.land.flight_obstacles[bunker_type] = {whole(50), whole(45), whole(150)};
        auto game = take(TacticalSession::create(scene.initial, scene.tables));
        const auto id = transport_host(game).object;
        must(game.submit({{0, 1, 1}, {2}, AttackPayload{enemy.entity_id, attack_hull}}));
        for (int tick = 0; tick < 36; ++tick) static_cast<void>(take(game.step(serial)));
        return game.unit_state(id)->position;
    };
    const auto crossed = overflight(300, true), clear_path = overflight(560, true), ground = overflight(300, false);
    expect(crossed.x == ground.x && crossed.y == ground.y && clear_path == ground && crossed.z > ground.z,
        "LR6-16: look ahead over a tracked building without steering around it or climbing for a ground-only body");

    company.members.front().locomotor = "WALK_LOCOMOTOR";
    company.locomotion.front().clearance = whole(27);
    fx.tables.land.garrisons.back().data.hovering = true;
    auto& riders = fx.tables.land.companies.front().company;
    riders.locomotion.resize(riders.members.size());
    for (auto& member : riders.members) member.locomotor = "WALK_LOCOMOTOR";
    session = take(TacticalSession::create(fx.initial, fx.tables));
    const auto carrier = [&] { return transport_host(session); };
    // LR13-26: the rise takes the walker's top speed per frame, on the spot; the walk starts once it is up.
    expect(above(host, Fixed{}), "LR13-26: a hovering walker starts on the ground");
    for (int tick = 0; tick < 10; ++tick) static_cast<void>(take(session.step(serial)));
    expect(above(host, Fixed{}) && carrier().hover == Fixed{}, "LR13-26: and stays there without an order");
    must(session.submit({{session.completed_tick(), 1, 1}, {2}, MovePayload{{whole(560), whole(300), {}}}}));
    const auto parked = session.unit_state(host)->position;
    Fixed step; // rounded as the simulation does
    expect(sim::math::try_multiply(carrier().speed_limit(), Fixed::from_raw(Fixed::scale / logical_frames_per_second), step),
        "the rise per frame fits");
    expect(run_until(session, serial, 60, [&] { return carrier().hover > Fixed{}; }), "LR13-26: the first move raises it");
    bool still = true, even = true;
    int rise = 1;
    for (auto last = carrier().hover; carrier().hover < whole(27) && rise < 2000; ++rise) {
        if (rise == 3) roundtrip(session, fx, serial, "LR13-26: a half-risen walker restores");
        static_cast<void>(take(session.step(serial)));
        const auto now = session.unit_state(host)->position;
        still = still && now.x == parked.x && now.y == parked.y && above(host, carrier().hover);
        const auto gained = carrier().hover.raw() - last.raw();
        even = even && (carrier().hover == whole(27) ? gained <= step.raw() + 1 : std::abs(gained - step.raw()) <= 1);
        last = carrier().hover;
    }
    expect(still, "LR13-26: it rises on the spot");
    expect(even, "LR13-26: it rises by its top speed each frame");
    expect(above(host, whole(27)), "LR13-26: it rises to its hover height");
    expect(run_until(session, serial, 60, [&] { return session.unit_state(host)->position.x != parked.x; }),
        "LR13-26: and walks once it is up");
    must(session.submit({{session.completed_tick(), 1, 2}, {2}, StopPayload{}}));
    for (int tick = 0; tick < 90; ++tick) static_cast<void>(take(session.step(serial)));
    expect(above(host, whole(27)) && carrier().state == LandWalkState::stopped, "LR13-26: it stays up when it stops");

    must(session.submit({{session.completed_tick(), 1, 3}, {1}, LandGarrisonPayload{host, 0}}));
    static_cast<void>(take(session.step(serial)));
    expect(!above(host, whole(27)) && carrier().settling, "LR13-26: a hovering transport comes down for passengers");
    roundtrip(session, fx, serial, "LR13-26: a sinking transport restores");
    expect(run_until(session, serial, 900, [&] { return carried(session, host) == 3; })
        && above(host, Fixed{}), "the host is on the ground through the boarding commit");
    for (int tick = 0; tick < 30; ++tick) static_cast<void>(take(session.step(serial)));
    expect(above(host, Fixed{}) && !live(session, 1), "LR13-26: a loaded transport stays down until it moves");
    must(session.submit({{session.completed_tick(), 1, 4}, {2}, MovePayload{{whole(700), whole(300), {}}}}));
    expect(run_until(session, serial, 200, [&] { return carrier().hover == whole(27); }), "LR13-26: its next move raises it again");
    must(session.submit({{session.completed_tick(), 1, 5}, {host}, LandUnloadPayload{0, true}}));
    expect(run_until(session, serial, 600, [&] { return live(session, 1); }) && above(host, Fixed{}),
        "unload grounds the host before release");
    for (const auto& member : session.land_movement()->members())
        if (member.object != host) expect(above(member.object, Fixed{}), "released members stand on their own terrain");

    // LR13-26, LR8-08: the boarding order lowers the transport once. Sent on while the squad still walks, it rises first.
    session = take(TacticalSession::create(fx.initial, fx.tables));
    must(session.submit({{session.completed_tick(), 1, 1}, {1}, LandGarrisonPayload{host, 0}}));
    for (int tick = 0; tick < 5; ++tick) static_cast<void>(take(session.step(serial)));
    expect(above(host, Fixed{}) && live(session, 1), "a transport on the ground waits there for a squad on its way");
    const auto waiting = session.unit_state(host)->position;
    must(session.submit({{session.completed_tick(), 1, 2}, {2}, MovePayload{{whole(560), whole(300), {}}}}));
    bool drove = false;
    expect(run_until(session, serial, 90, [&] {
        const auto now = session.unit_state(host)->position;
        drove = drove || (carrier().hover < whole(27) && (now.x != waiting.x || now.y != waiting.y));
        return carrier().hover == whole(27);
    }) && live(session, 1), "LR13-26: a move raises the transport while a squad is still on its way");
    expect(!drove, "LR13-26: and it does not drive off on the ground");
    roundtrip(session, fx, serial, "LR13-26: a raised transport with a squad on its way restores");
    expect(run_until(session, serial, 60, [&] { return session.unit_state(host)->position.x != waiting.x; }),
        "LR13-26: it moves once it is up");
    expect(run_until(session, serial, 900, [&] { return carried(session, host) == 3; }) && above(host, whole(27)),
        "LR8-08: the arriving squad does not lower it again");

    // The same for an unload order that cannot be carried out where it was given: from the middle of the map every exit spot
    // lies outside. The passengers wait, the next move raises the transport, and they leave where it can let them out.
    auto far_exit = fx;
    far_exit.tables.land.garrisons.back().data.exit_distance = whole(800);
    session = take(TacticalSession::create(far_exit.initial, far_exit.tables));
    must(session.submit({{session.completed_tick(), 1, 1}, {1}, LandGarrisonPayload{host, 0}}));
    expect(run_until(session, serial, 900, [&] { return carried(session, host) == 3; }), "the squad boards");
    must(session.submit({{session.completed_tick(), 1, 2}, {2}, MovePayload{{whole(640), whole(400), {}}}}));
    expect(run_until(session, serial, 900, [&] {
        return carrier().hover == whole(27) && session.unit_state(host)->position.y > whole(390)
            && carrier().state == LandWalkState::stopped; }), "the loaded transport reaches the middle of the map");
    must(session.submit({{session.completed_tick(), 1, 3}, {host}, LandUnloadPayload{0, true}}));
    for (int tick = 0; tick < 90; ++tick) static_cast<void>(take(session.step(serial)));
    expect(above(host, Fixed{}) && !live(session, 1), "it comes down, and the passengers wait for a legal exit");
    must(session.submit({{session.completed_tick(), 1, 4}, {2}, MovePayload{{whole(100), whole(400), {}}}}));
    expect(run_until(session, serial, 900, [&] { return session.unit_state(host)->position.x < whole(110); })
        && above(host, whole(27)) && !live(session, 1), "LR13-26: waiting passengers do not keep it on the ground");
    must(session.submit({{session.completed_tick(), 1, 5}, {2}, MovePayload{{whole(200), whole(400), {}}}}));
    expect(run_until(session, serial, 900, [&] { return live(session, 1); }) && above(host, whole(27)),
        "LR8-11: they leave a transport that has stopped, also when it stays up");

    // At x=500 the submerged ground is 25. Distinguish a raised base from a final floor.
    ramp.water = LandWaterPlane{whole(60), 1};
    fx.tables.land_terrain = std::make_shared<const LandTerrain>(take(LandTerrain::build(std::move(ramp))));
    const auto submerged = [&](const char* locomotor, bool from_water, Fixed clearance, Fixed expected) {
        company.members.front().locomotor = locomotor;
        company.members.front().movement_class = from_water ? "hover" : "walker";
        company.locomotion.front().clearance = clearance;
        company.locomotion.front().clearance_from_water = from_water;
        auto wet = take(TacticalSession::create(fx.initial, fx.tables));
        const auto id = transport_host(wet).object;
        if (std::string_view(locomotor) == "FLYING_LOCOMOTOR") {
            expect(wet.unit_state(id)->position.z == whole(25), "LR6-21: an unordered flyer rests on the terrain");
            must(wet.submit({{wet.completed_tick(), 1, 1}, {2}, StopPayload{}}));
            expect(run_until(wet, serial, 10, [&] { return wet.unit_state(id)->position.z == expected; }),
                "without forward travel only the water floor raises the flyer");
            if (clearance == whole(39)) {
                must(wet.submit({{wet.completed_tick(), 1, 2}, {2}, MovePayload{{whole(900), whole(300), {}}}}));
                expect(run_until(wet, serial, 100, [&] { return wet.unit_state(id)->position.z > expected; }),
                    "forward travel lets the flyer climb above water toward terrain plus hover");
                static_cast<void>(take(wet.step(serial)));
                expect(wet.unit_state(id)->position.z > expected, "publication preserves the climb above water");
                return;
            }
        } else {
            expect(wet.unit_state(id)->position.z.raw() == expected.raw() - clearance.raw(),
                "LR13-26: an unordered walker stands on the ground or the water its member rule admits");
            if (clearance == Fixed{}) return;
            must(wet.submit({{wet.completed_tick(), 1, 1}, {2}, MovePayload{{whole(900), whole(300), {}}}}));
            const auto origin = wet.unit_state(id)->position;
            expect(run_until(wet, serial, 60, [&] { return transport_host(wet).hover == clearance; })
                && wet.unit_state(id)->position.x == origin.x && wet.unit_state(id)->position.z == expected,
                "clearance stacks on the member's water rule");
            return;
        }
        static_cast<void>(take(wet.step(serial)));
        expect(wet.unit_state(id)->position.z == expected, "publication preserves the water rule");
    };
    submerged("WALK_LOCOMOTOR", true, whole(13), whole(73));
    submerged("WALK_LOCOMOTOR", false, whole(13), whole(38));
    submerged("FLYING_LOCOMOTOR", false, whole(13), whole(60));
    submerged("FLYING_LOCOMOTOR", false, whole(39), whole(60));
    submerged("WALK_LOCOMOTOR", true, Fixed{}, whole(25));

    auto armed = bunker_fixture(1, entrant_rule(1), host_rule(5, 100, 40), true);
    for (auto& unit : armed.initial.units)
        if (unit.entity_id == armed.enemy) unit.position = {whole(500), whole(520), {}};
    auto& wing = armed.tables.land.companies.back().company;
    wing.locomotion.resize(wing.members.size());
    for (auto& member : wing.members) member.locomotor = "FLYING_LOCOMOTOR";
    for (auto& row : wing.locomotion) row.clearance = whole(17);
    armed.tables.combat.profiles.back().weapons.front().muzzles = {{{}, {}, whole(3)}};
    auto encounter = take(TacticalSession::create(armed.initial, armed.tables));
    // Generic teams have no idle speed. Approach from beyond weapon range so
    // the squad gains height before acquiring the bunker.
    must(encounter.submit({{0, 2, 1}, {armed.enemy}, MovePayload{{whole(500), whole(400), {}}}}));
    for (int tick = 0; tick < 400; ++tick) {
        const auto frame = take(encounter.step(serial));
        for (const auto& event : frame.snapshot->combat_events()) {
            if (event.kind != CombatEventKind::weapon_fired || event.target != armed.host) continue;
            const auto shooter = encounter.unit_state(event.shooter).value().position.z;
            if (shooter == Fixed{}) continue;
            // The local muzzle rotates with the pitched hull (at most 30 degrees).
            const auto offset = event.origin.z.raw() - shooter.raw();
            expect(offset > Fixed::from_ratio(5, 2).value().raw() && offset <= whole(3).raw()
                && event.aim.z < event.origin.z,
                "the aircraft fires from its raised muzzle toward the ground host");
            return;
        }
    }
    expect(false, "the airborne squad fires on the bunker");
}

// G-04 / G-07: a walking host stops when something enters, and its occupants wait for it to stand still before they leave.
void transport_contracts() {
    const sim::InlineExecutor serial;
    auto fx = transport_fixture();
    auto session = take(TacticalSession::create(fx.initial, fx.tables));
    const auto host = transport_host(session).object;
    expect(host != 0, "the transport member exists");
    const auto state_of_host = [&]() -> std::optional<LandWalkState> {
        for (const auto& member : session.land_movement()->members()) if (member.object == host) return member.state;
        return std::nullopt;
    };
    must(session.submit({{0, 1, 1}, {2}, MovePayload{{whole(900), whole(300), {}}}}));
    must(session.submit({{10, 1, 2}, {1}, LandGarrisonPayload{host, 0}}));
    expect(run_until(session, serial, 900, [&] { return !live(session, 1); }), "G-05: the squad enters a walking transport");
    expect(carried(session, host) == 3, "WHE-06: the transport carries the squad's members");
    const auto stopped = state_of_host();
    expect(stopped && (*stopped == LandWalkState::stopped || *stopped == LandWalkState::deployed),
        "G-04: the transport stopped for the entrance");
    must(session.submit({{session.completed_tick(), 1, 3}, {2}, MovePayload{{whole(900), whole(300), {}}}}));
    for (int i = 0; i < 12; ++i) static_cast<void>(take(session.step(serial)));
    const auto walking = state_of_host();
    expect(walking && *walking != LandWalkState::stopped, "the transport is walking again");
    must(session.submit({{session.completed_tick(), 1, 4}, {host}, LandUnloadPayload{0, true}}));
    static_cast<void>(take(session.step(serial)));
    const auto braking = state_of_host();
    expect(braking && *braking != LandWalkState::stopped && !live(session, 1),
        "G-07: the occupant waits while the transport is still moving");
    expect(run_until(session, serial, 300, [&] { return live(session, 1); }), "G-07: the occupant leaves once the transport stood still");
    const auto standing = state_of_host();
    expect(standing && (*standing == LandWalkState::stopped || *standing == LandWalkState::deployed),
        "G-07: the occupant leaves only when the transport is stopped or deployed");
}

// LC-38/WLPA-48 (#11103): a parked host whose body is far wider than its entrance radius is still entered. The walk ends
// under that body, so the entrant and its host meet no contact rule while it boards.
void wide_host_contracts() {
    const sim::InlineExecutor serial;
    auto fx = transport_fixture();
    fx.initial.units.front().position.x = whole(685);
    auto& hull = fx.tables.land.companies.back().members.front();
    hull.locomotion.radius = whole(80); hull.hard_x = whole(75); hull.hard_y = whole(25);
    fx.tables.land.garrisons.back().data.radius = whole(30);
    auto session = take(TacticalSession::create(fx.initial, fx.tables));
    const auto host = transport_host(session).object;
    must(session.submit({{0, 1, 1}, {1}, LandGarrisonPayload{host, 0}}));
    expect(run_until(session, serial, 600, [&] { return !live(session, 1); }), "LC-38: the squad enters a wide parked host");
    expect(carried(session, host) == 3, "WHE-06: the wide host carries the squad's members");
}

// LG-BONEPICK (#11103): the entrance is the bone on the entrant's side, not the command's first bone. The exit uses the
// same bone, so it shows which one was taken.
void near_entrance_contracts() {
    const sim::InlineExecutor serial;
    auto rule = host_rule(5, 5, 40);
    for (const auto& [x, y] : {std::pair{38, 0}, std::pair{0, 38}, std::pair{-38, 0}, std::pair{0, -38}}) {
        units::BonePoint bone;
        bone.position.emplace();
        bone.position->x = whole(x); bone.position->y = whole(y);
        rule.bones.push_back(bone);
    }
    rule.scale = whole(1);
    auto fx = bunker_fixture(1, entrant_rule(1), rule, false);
    auto session = take(TacticalSession::create(fx.initial, fx.tables));
    must(session.submit({{0, 1, 1}, {1}, LandGarrisonPayload{fx.host, 0}}));
    expect(run_until(session, serial, 700, [&] { return !live(session, 1); }), "LC-38: a squad from the west enters the bunker");
    must(session.submit({{session.completed_tick(), 1, 2}, {fx.host}, LandUnloadPayload{0, true}}));
    expect(run_until(session, serial, 300, [&] { return live(session, 1); }), "G-07: the squad leaves again");
    const auto squad = squad_of(session, 1);
    expect(squad && squad->position.x < whole(480), "LG-BONEPICK: it went in and out by the western bone");
}

void player_garrison_contracts() {
    const sim::InlineExecutor serial;
    using Ids = std::vector<sim::EntityId>;
    const auto board = OrderKind::land_garrison;
    const auto release = OrderKind::land_unload;
    {
        auto fx = bunker_fixture(2, entrant_rule(2), host_rule(3, 100, 40), false);
        auto session = take(TacticalSession::create(fx.initial, fx.tables));
        const auto before = session.canonical_state_bytes();
        const auto entrants = session.land_garrison_units(1, fx.host, board, Ids{1, 2, fx.host, 0});
        expect(entrants == Ids{1, 2} && session.land_garrison_units(2, fx.host, board, entrants).empty()
            && session.land_garrison_units(1, fx.host, release, Ids{fx.host}).empty()
            && session.land_garrison_units(1, 0, board, entrants).empty()
            && session.land_garrison_units(1, fx.host, OrderKind::move, entrants).empty()
            && before == session.canonical_state_bytes(), "LC-97: a selection read leaves orders and capacity untouched");
        must(session.submit({{0, 1, 1}, entrants, LandGarrisonPayload{fx.host, 0}}));
        run_until(session, serial, 700, [] { return false; });
        const auto hosts = session.land_garrison_units(1, fx.host, release, Ids{fx.host});
        expect(hosts == Ids{fx.host} && carried(session, fx.host) == 3 && hidden_count(session, entrants) == 1
            && session.land_garrison_units(2, fx.host, release, Ids{fx.host}).empty(),
            "LC-98: only the owner can release the one two-slot squad that fit");
        must(session.submit({{session.completed_tick(), 1, 2}, hosts, LandUnloadPayload{0, true}}));
        expect(run_until(session, serial, 30, [&] { return hidden_count(session, entrants) == 0; })
            && session.land_garrison_units(1, fx.host, release, hosts).empty(),
            "LC-98: a bunker becomes empty after releasing its squad");
    }
    for (const bool team_host : {false, true}) {
        auto fx = transport_fixture();
        if (team_host) {
            auto& role = fx.tables.land.companies.back().company.team_garrison;
            role = host_rule(4, 100, 30);
            fx.tables.land.garrisons.clear();
            add_garrison_rows(fx.tables, {{squad_company, entrant_rule(1)}, {vehicle_company, role}});
        }
        auto session = take(TacticalSession::create(fx.initial, fx.tables));
        const auto body = transport_host(session).object;
        const auto host = team_host ? sim::EntityId{2} : body;
        const auto entrants = session.land_garrison_units(1, host, board, Ids{1, 2, body});
        expect(entrants == Ids{1} && session.land_garrison_units(1, team_host ? body : 2, board, entrants).empty(),
            "LC-97: use the authored host and the infantry root");
        must(session.submit({{0, 1, 1}, entrants, LandGarrisonPayload{host, 0}}));
        expect(run_until(session, serial, 900, [&] { return carried(session, host) == 3; }),
            "LC-97: passengers enter the clicked carrier");
        must(session.submit({{session.completed_tick(), 1, 2}, {2}, MovePayload{{whole(900), whole(300), {}}}}));
        expect(run_until(session, serial, 120, [&] {
            const auto& carrier = transport_host(session);
            return carrier.speed == carrier.profile.maximum_speed;
        }), "G-07: the loaded carrier reaches travelling speed");
        const auto moving = transport_host(session).speed;
        const auto hosts = session.land_garrison_units(1, host, release, Ids{2});
        expect(hosts == Ids{host} && moving > Fixed{} && transport_host(session).speed == moving
            && session.land_garrison_units(1, host, release, Ids{body}).empty(),
            "LC-98: the carrier root can request release in motion without stopping it during the read");
        must(session.submit({{session.completed_tick(), 1, 3}, hosts, LandUnloadPayload{0, true}}));
        static_cast<void>(take(session.step(serial)));
        expect(transport_host(session).speed > Fixed{} && transport_host(session).speed < moving
            && !live(session, 1) && session.land_garrison_units(1, host, release, Ids{2}).empty(),
            "G-07: the command stops the carrier and a waiting passenger cannot be ordered out twice");
        roundtrip(session, fx, serial, "G-07: restore a release ordered from a moving selection");
        expect(run_until(session, serial, 300, [&] { return live(session, 1); })
            && transport_host(session).speed == Fixed{} && carried(session, host) == 0,
            "G-07: team and member hosts release their passengers at rest");
    }
}

// LR8-09, LR8-12 (#13416): a player's unload of a whole vehicle is refused while one occupant has no good exit spot. The
// passenger card checks just its own exit. A script order is accepted and the occupant waits.
void whole_unload_contracts() {
    const sim::InlineExecutor serial;
    using Ids = std::vector<sim::EntityId>;
    const auto release = OrderKind::land_unload;
    for (const bool hovering : {false, true}) {
        // One squad boards from the west and one from the east, each by its own bone. A wall covers the eastern exit spot.
        std::vector<std::string> picture(40, std::string(64, '.'));
        for (std::size_t row = 14; row <= 16; ++row) picture[row].replace(28, 2, "##");
        auto fx = transport_fixture();
        fx.field = make_field(picture);
        fx.tables.land_terrain = fx.field.terrain;
        auto& rule = fx.tables.land.garrisons.back().data;
        rule.hovering = hovering;
        for (const auto y : {40, -40}) { // a quarter turn in the plane: west, east
            units::BonePoint bone;
            bone.position.emplace();
            bone.position->x = whole(0); bone.position->y = whole(y);
            rule.bones.push_back(bone);
        }
        auto east = fx.initial.units.front();
        east.entity_id = 3; east.position = {whole(900), whole(300), {}};
        fx.initial.units.push_back(east);
        auto session = take(TacticalSession::create(fx.initial, fx.tables));
        const auto host = transport_host(session).object;
        must(session.submit({{0, 1, 1}, {1, 3}, LandGarrisonPayload{host, 0}}));
        expect(run_until(session, serial, 900, [&] { return carried(session, host) == 6; }), "LC-97: both squads board");
        const auto before = session.canonical_state_bytes();
        expect(!session.land_passenger_exit_open(host, 3), "LC-98: the eastern passenger's exit is blocked");
        expect(session.land_passenger_exit_open(host, 1), "LC-98: the western passenger can still leave");
        expect(!session.land_passenger_exit_open(host, 2), "LC-98: a stale card cannot release a non-passenger");
        expect(session.land_garrison_units(1, host, release, Ids{2}).empty(),
            "LR8-09: one occupant without a good exit refuses the whole unload");
        expect(session.land_garrison_pointer(1, host, Ids{2}) == LandGarrisonPointer::leave,
            "LR8-20: the pointer does not look at the exits");
        expect(before == session.canonical_state_bytes(), "LR8-09: the question changes nothing");
        roundtrip(session, fx, serial, "LR8-09: a loaded transport restores");
        expect(session.land_garrison_units(1, host, release, Ids{2}).empty(), "LR8-09: and still refuses");

        auto card = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(session),
            checkpoint::tactical_identities(fx.initial.content_identity), factory(fx.tables), serial));
        must(card.session.submit({{card.session.completed_tick(), 1, 2}, {host}, LandUnloadPayload{1, false}}));
        expect(run_until(card.session, serial, 60, [&] { return live(card.session, 1); })
            && !live(card.session, 3) && !card.session.land_passenger_exit_open(host, 3),
            "LC-98: the western squad leaves alone while the eastern exit remains blocked");

        must(session.submit({{session.completed_tick(), 1, 2}, {host}, LandUnloadPayload{0, true}}));
        expect(take(session.step(serial)).diagnostics.empty(), "LR8-24: a script order has no test of the exits");
        expect(run_until(session, serial, 60, [&] { return live(session, 1); }) && !live(session, 3),
            "LR8-24: the squad with an open exit leaves and the other one waits");
    }
    // The exit spot lies 80 east of the transport, on open ground behind a wall across the map, with or without a way round.
    for (const bool gap : {false, true}) {
        std::vector<std::string> picture(40, std::string(64, '.'));
        for (std::size_t row = 0; row < (gap ? 30U : 40U); ++row) picture[row][27] = '#';
        auto fx = transport_fixture();
        fx.field = make_field(picture);
        fx.tables.land_terrain = fx.field.terrain;
        fx.tables.land.garrisons.back().data.exit_distance = whole(80);
        // Another vehicle stands on the exit spot: objects do not count.
        auto parked = fx.initial.units.back();
        parked.entity_id = 3; parked.position = {whole(580), whole(300), {}};
        fx.initial.units.push_back(parked);
        auto session = take(TacticalSession::create(fx.initial, fx.tables));
        const auto host = transport_host(session).object;
        must(session.submit({{0, 1, 1}, {1}, LandGarrisonPayload{host, 0}}));
        expect(run_until(session, serial, 900, [&] { return carried(session, host) == 3; }), "LC-97: the squad boards");
        expect(session.land_garrison_units(1, host, release, Ids{2}) == (gap ? Ids{host} : Ids{}),
            gap ? "LR8-12: an exit in the same zone is good, also with a vehicle on it" : "LR8-12: an exit in another zone is not good");
        expect(session.land_passenger_exit_open(host, 1) == gap, "LC-98: a card also requires the host's zone");
    }
}

void transition_transport_contracts() {
    const sim::InlineExecutor serial;
    auto fx = transport_fixture();
    auto& profile = fx.tables.land.companies.back().members.front().locomotion;
    profile.walk_transition = true;
    profile.start_clock = true;
    profile.start_clip_ticks = 2;
    for (const bool explicit_stop : {false, true}) {
        auto session = take(TacticalSession::create(fx.initial, fx.tables));
        const auto carrier = [&]() -> const LandMovingMember& { return transport_host(session); };
        const auto host = carrier().object;
        must(session.submit({{0, 1, 1}, {1}, LandGarrisonPayload{host, 0}}));
        expect(run_until(session, serial, 900, [&] { return carried(session, host) == 3; }),
            "G-05: the transition carrier takes the squad aboard");
        const auto start = carrier().position;
        must(session.submit({{session.completed_tick(), 1, 2}, {2}, MovePayload{{whole(900), whole(300), {}}}}));
        expect(run_until(session, serial, 120, [&] {
            return carrier().position != start && carrier().speed == profile.maximum_speed;
        }), "G-07: the occupied carrier walks up to speed");
        if (explicit_stop) {
            must(session.submit({{session.completed_tick(), 1, 3}, {2}, StopPayload{}}));
            static_cast<void>(take(session.step(serial)));
            expect(carrier().state == LandWalkState::stopping && carrier().speed > Fixed{},
                "G-07: Stop starts braking the occupied carrier");
        }
        must(session.submit({{session.completed_tick(), 1, 4}, {host}, LandUnloadPayload{0, true}}));
        static_cast<void>(take(session.step(serial)));
        expect(carrier().state == LandWalkState::stopping && carrier().speed > Fixed{}
            && carried(session, host) == 3 && !live(session, 1), "G-07: unload waits during braking");
        if (explicit_stop) roundtrip(session, fx, serial, "G-07: a pending unload survives restore during braking");
        expect(run_until(session, serial, 60, [&] { return live(session, 1); })
            && carried(session, host) == 0 && carrier().speed == Fixed{} && carrier().state == LandWalkState::stopping,
            "G-07: the squad exits at rest while the carrier still awaits its stop animation");
    }
}

// Replay the control attack up to its lethal tick. The higher ID gets the exit first
// only if the targeted unload succeeds before the remaining occupant is ejected.
void mixed_release_contract(const Fixture& fx, const TacticalReplay& attack) {
    const sim::InlineExecutor serial;
    auto session = take(TacticalSession::from_replay(attack, fx.tables));
    while (session.completed_tick() + 1 < attack.final_tick_count) take(session.step(serial));
    const bool ready = live(session, fx.host) && carried(session, fx.host) == 6 && !live(session, 1) && !live(session, 2);
    expect(ready, "G-07/G-09: both squads are inside the bunker just before the lethal hit");
    if (!ready) return;

    must(session.submit({{session.completed_tick(), 1, 2}, {fx.host}, LandUnloadPayload{2, false}}));
    const auto before = checkpoint_bytes(session);
    const auto hit = take(session.step(serial));
    expect(hit.diagnostics.empty() && !live(session, fx.host) && live(session, 1) && live(session, 2),
        "G-07/G-09: the targeted unload is accepted and both squads survive the bunker death this tick");
    const auto unloaded = squad_of(session, 2), ejected = squad_of(session, 1);
    expect(unloaded && close(unloaded->position, at(540, 300)), "G-07: the targeted squad keeps the normal exit");
    const auto radius = fx.tables.land.companies.front().members.front().locomotion.radius;
    expect(unloaded && ejected && distance(unloaded->position, ejected->position).raw() >= 2 * radius.raw(),
        "G-09: the ejected squad clears the normal exit by both squad radii");
    const auto next = take(session.step(serial)).state_sha256;

    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        auto loaded = take(checkpoint::load_tactical_checkpoint(before,
            checkpoint::tactical_identities(fx.initial.content_identity), factory(fx.tables), executor));
        expect(take(loaded.session.step(executor)).state_sha256 == hit.state_sha256,
            "G-07/G-09: mixed releases agree on 1/2/4/8 workers");
        if (workers == 1) roundtrip(loaded.session, fx, executor, "G-09: mixed releases restore on the death tick");
        expect(take(loaded.session.step(executor)).state_sha256 == next,
            "G-07/G-09: the tick after mixed releases agrees with uninterrupted play");
    }
}

// G-09, LR8-22: a destroyed structure releases its occupants. One with hovering garrison data has no locomotor, so it does too.
void death_contracts(const bool hovering) {
    const sim::InlineExecutor serial;
    auto fx = bunker_fixture(2, entrant_rule(1), host_rule(5, 100, 40, hovering), true);
    auto session = take(TacticalSession::create(fx.initial, fx.tables));
    must(session.submit({{0, 1, 1}, {1, 2}, LandGarrisonPayload{fx.host, 0}}));
    expect(run_until(session, serial, 900, [&] { return !live(session, 1) && !live(session, 2); }),
        "G-05: both squads enter the bunker before the attack");
    must(session.submit({{session.completed_tick(), 2, 1}, {fx.enemy}, MovePayload{{whole(500), whole(400), {}}}}));
    expect(run_until(session, serial, 1500, [&] { return !live(session, fx.host); }), "the armed enemy destroys the bunker");
    expect(live(session, 1) && live(session, 2) && session.land_movement()->squads().size() == 3,
        "G-09: a destroyed host without a hovering locomotor releases its occupants alive");
    if (!hovering && !live(session, fx.host)) mixed_release_contract(fx, session.record());
    roundtrip(session, fx, serial, "G-09: released occupants restore byte for byte");
}

enum class TransportHeight { grounded, rising, up, sinking };

// LC-100, LR8-22: what counts is whether the transport is off the ground when it dies, not that its type hovers.
void hovering_death_contract(const TransportHeight height) {
    const sim::InlineExecutor serial;
    auto fx = transport_fixture();
    auto& tables = fx.tables;
    auto& carrier_company = tables.land.companies.back().company;
    carrier_company.members.front().locomotor = "WALK_LOCOMOTOR";
    carrier_company.locomotion.resize(1);
    carrier_company.locomotion.front().clearance = whole(27);
    tables.land.garrisons.back().data.hovering = true;
    // A vehicle with its hero inside: the losses of the whole tree have to be booked once.
    auto& riders = tables.land.companies.front();
    riders = infantry_binding(squad_company, squad_member, "synthetic-company", 1);
    auto& hero = riders.company.members.front();
    hero.type = "Synthetic_Officer"; hero.kind = units::LandObjectKind::hero;
    hero.create_team = false; hero.named_hero = true; hero.unique_ground_unit = "Synthetic_Walker";
    const auto vehicle_type = core::object_type_crc(hero.unique_ground_unit);
    const auto hero_type = core::object_type_crc(hero.type);
    riders.members.front().type = vehicle_type;
    DamageRules damage;
    damage.shield_recharge_frames = 30; damage.damage_types = 1; damage.armor_types = 1;
    damage.armor_mods = {whole(1)}; tables.durability.damage = damage;
    DurabilityProfile health;
    health.type_id = vehicle_member; health.max_hull = whole(12); health.allow_diminishing_firepower = false;
    tables.durability.profiles.push_back(health);
    CombatProfile unarmed; unarmed.type_id = vehicle_member;
    tables.combat.profiles.push_back(unarmed);

    auto session = take(TacticalSession::create(fx.initial, tables));
    const auto host = transport_host(session).object;
    const auto rider = [&] {
        for (const auto& member : session.land_movement()->members())
            if (session.land_movement()->squads()[member.squad].object == 1) return member.object;
        throw std::runtime_error("missing passenger");
    }();
    const auto raise = [&](const std::uint64_t sequence, const std::int64_t x) {
        must(session.submit({{session.completed_tick(), 1, sequence}, {2}, MovePayload{{whole(x), whole(300), {}}}}));
    };
    const auto stands_raised = [&] {
        const auto& body = transport_host(session);
        return body.hover == whole(27) && body.state == LandWalkState::stopped;
    };
    // It has flown before the squad boards, so it came down for it.
    raise(1, 560);
    testing::require(run_until(session, serial, 900, [&] { return stands_raised()
        && session.unit_state(host)->position.x > whole(550); }), "the empty transport stops in the air");
    must(session.submit({{session.completed_tick(), 1, 2}, {1}, LandGarrisonPayload{host, 0}}));
    testing::require(run_until(session, serial, 900, [&] { return !live(session, 1); }), "the squad boards the transport");
    testing::require(transport_host(session).hover == Fixed{}, "the loaded transport is on the ground");
    if (height != TransportHeight::grounded) {
        raise(3, 640);
        testing::require(run_until(session, serial, 900, [&] { return height == TransportHeight::rising
            ? transport_host(session).hover > Fixed{}
            : stands_raised() && session.unit_state(host)->position.x > whole(630); }), "the loaded transport is off the ground");
    }
    if (height == TransportHeight::sinking) {
        must(session.submit({{session.completed_tick(), 1, 4}, {host}, LandUnloadPayload{0, true}}));
        testing::require(run_until(session, serial, 5, [&] { return transport_host(session).settling; })
            && !live(session, 1), "the loaded transport comes down");
    }

    const auto saved = checkpoint_bytes(session);
    const PlayerCommand strike{{session.completed_tick(), 2, 1}, {host}, DamagePayload{whole(100)}};
    must(session.submit(strike));
    const auto killed = take(session.step(serial));
    expect(!live(session, host) && !live(session, 2), "LC-100: the transport dies");
    std::uint64_t deaths = 0, heroes_lost = 0, vehicles_lost = 0;
    for (const auto& event : killed.snapshot->events())
        if (event.kind == EventKind::unit_destroyed && (event.unit == 1 || event.unit == rider)) ++deaths;
    for (const auto& loss : killed.snapshot->losses()) {
        if (loss.type == hero_type) heroes_lost += loss.count;
        if (loss.type == vehicle_type) vehicles_lost += loss.count;
    }
    if (height == TransportHeight::grounded) {
        const auto body = session.unit_state(rider);
        expect(live(session, 1) && body && body->contained.size() == 1 && body->contained.front().type_id == hero_type
            && deaths == 0 && heroes_lost == 0 && vehicles_lost == 0,
            "LR8-22: passengers of a hovering transport destroyed on the ground survive");
    } else {
        expect(!live(session, 1) && !live(session, rider) && session.land_movement()->squads().empty()
            && deaths == 2 && heroes_lost == 1 && vehicles_lost == 1,
            "LR8-22: passengers of a transport destroyed off the ground die with it, each booked once");
    }
    roundtrip(session, fx, serial, "LC-100: the death of a hovering transport restores byte for byte");
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        auto loaded = take(checkpoint::load_tactical_checkpoint(saved,
            checkpoint::tactical_identities(fx.initial.content_identity), factory(tables), executor));
        must(loaded.session.submit(strike));
        expect(take(loaded.session.step(executor)).state_sha256 == killed.state_sha256,
            "LC-100: the death of a hovering transport agrees on 1/2/4/8 workers");
    }
}

enum class VehicleExit { unload, eject, destroy, dead_exit };

void unique_vehicle_contract(const VehicleExit exit) {
    const sim::InlineExecutor serial;
    const bool hovering = exit == VehicleExit::destroy; // no locomotor: released like the plain host (LR8-22)
    // Put even the outermost placement ring beyond the map for LG-DEADEXIT.
    const bool dead_exit = exit == VehicleExit::dead_exit;
    auto fx = bunker_fixture(1, entrant_rule(1), host_rule(5, 100, dead_exit ? 5000 : 40, hovering), true);
    auto& binding = fx.tables.land.companies.front();
    binding = infantry_binding(squad_company, squad_member, "synthetic-company", 1);
    auto& hero = binding.company.members.front();
    hero.type = "Synthetic_Officer";
    hero.kind = units::LandObjectKind::hero;
    hero.create_team = false;
    hero.named_hero = true;
    hero.unique_ground_unit = "Synthetic_Walker";
    const auto vehicle_type = core::object_type_crc(hero.unique_ground_unit);
    binding.members.front().type = vehicle_type;
    auto session = take(TacticalSession::create(fx.initial, fx.tables));
    const auto members = session.land_movement()->members();
    const auto hero_vehicle = std::find_if(members.begin(), members.end(),
        [&](const auto& member) { return member.source == hero; });
    if (hero_vehicle == members.end()) throw std::runtime_error("missing unique vehicle");
    const auto vehicle = hero_vehicle->object;
    CarriedObject passenger;
    passenger.entity_id = vehicle + 1;
    passenger.parent = vehicle;
    passenger.type_id = core::object_type_crc(hero.type);
    passenger.named_hero = true;
    const auto off_field = [&] {
        const auto view = session.snapshot()->instances();
        return !live(session, passenger.entity_id) && std::none_of(view.begin(), view.end(), [&](const auto& row) {
            return row.entity_id == passenger.entity_id || row.type_id == passenger.type_id;
        });
    };
    must(session.submit({{0, 1, 1}, {1}, LandGarrisonPayload{fx.host, 0}}));
    expect(run_until(session, serial, 900, [&] { return !live(session, 1); }), "G-05: the unique vehicle boards");
    roundtrip(session, fx, serial, "LC-43a: the hidden vehicle and host restore together");
    const auto boarded = session.snapshot()->instances();
    expect(off_field() && !live(session, vehicle) && std::any_of(boarded.begin(), boarded.end(), [&](const auto& row) {
        if (row.entity_id != fx.host || row.contained.size() != 1) return false;
        const auto& body = row.contained.front();
        return body.entity_id == vehicle && body.type_id == vehicle_type && body.parent == fx.host
            && !body.named_hero && body.members.size() == 1 && body.members.front() == passenger;
    }), "LC-43a: the host carries one vehicle with its original noncombat hero");
    if (exit == VehicleExit::unload) {
        must(session.submit({{session.completed_tick(), 1, 2}, {fx.host}, LandUnloadPayload{0, true}}));
        expect(run_until(session, serial, 30, [&] { return live(session, 1); }) && carried(session, fx.host) == 0,
            "G-07: unloading removes the entire carried tree");
    } else {
        must(session.submit({{session.completed_tick(), 2, 1}, {fx.enemy}, MovePayload{{whole(500), whole(400), {}}}}));
        expect(run_until(session, serial, 1500, [&] { return !live(session, fx.host); }), "G-09: the host dies");
    }
    const auto events = session.snapshot()->events();
    const auto losses = session.snapshot()->losses();
    const auto deaths = std::count_if(events.begin(), events.end(), [&](const Event& event) {
        return event.kind == EventKind::unit_destroyed && event.unit == passenger.entity_id;
    });
    std::uint64_t lost = 0, vehicles_lost = 0;
    for (const auto& loss : losses) {
        if (loss.type == passenger.type_id) {
            lost += loss.count;
            if (dead_exit) expect(loss.owner == 1 && loss.killer == PlayerId{},
                "LG-DEADEXIT: the passenger loss belongs to the occupant owner with no killer");
        }
        if (loss.type == vehicle_type) vehicles_lost += loss.count;
    }
    const auto body = session.unit_state(vehicle);
    if (dead_exit) {
        expect(!body && !live(session, 1) && off_field() && deaths == 1 && lost == 1 && vehicles_lost == 1,
            "G-09: a host death without release accounts for the hero exactly once");
    } else {
        expect(body && body->contained.size() == 1 && body->contained.front() == passenger
            && off_field() && deaths == 0 && lost == 0 && vehicles_lost == 0,
            "G-07/09: the released vehicle keeps its passenger");
    }
    roundtrip(session, fx, serial, "LC-43a: the resolved vehicle and passenger restore byte for byte");
}

void death_during_approach_contract() {
    const sim::InlineExecutor serial;
    auto fx = bunker_fixture(1, entrant_rule(1), host_rule(5, 100, 40), true);
    for (auto& unit : fx.initial.units)
        if (unit.entity_id == fx.enemy) unit.position = {whole(500), whole(400), {}};
    auto session = take(TacticalSession::create(fx.initial, fx.tables));
    must(session.submit({{0, 1, 1}, {1}, LandGarrisonPayload{fx.host, 0}}));
    take(session.step(serial));
    expect(session.unit_state(1).value().order.kind == OrderKind::move, "G-04: the squad is approaching the bunker");
    expect(run_until(session, serial, 900, [&] { return !live(session, fx.host); }), "the bunker falls during approach");
    expect(live(session, 1) && session.unit_state(1).value().order.kind == OrderKind::stop,
        "G-04: the surviving entrant stops on the host death tick");
    roundtrip(session, fx, serial, "G-04: no dead host remains in the death-tick checkpoint");
}

// G-04/G-05: start the passenger one poll later so its walk or fade outlasts the carrier's fade.
void pending_arrival_contract(const bool carrier_first, const bool fading, const bool with_profile) {
    const sim::InlineExecutor serial;
    auto fx = transport_fixture();
    if (fading) fx.initial.units.front().position.x = whole(440);
    if (carrier_first) {
        std::swap(fx.initial.units.front(), fx.initial.units.back());
        fx.initial.units.front().entity_id = 1;
        fx.initial.units.back().entity_id = 2;
    }
    const sim::EntityId carrier = carrier_first ? 1 : 2;
    const sim::EntityId passenger = carrier_first ? 2 : 1;
    UnitState bunker;
    bunker.entity_id = fx.host = 3; bunker.type_id = bunker_type; bunker.owner = 1;
    bunker.position = {whole(560), whole(300), {}};
    fx.initial.units.push_back(bunker);
    fx.tables.land.static_objects.push_back(bunker_type);
    LandOccupation body; body.object = fx.host;
    fx.tables.land.occupations.push_back(body);
    if (with_profile) {
        CombatProfile unarmed; unarmed.type_id = bunker_type;
        fx.tables.combat.profiles.push_back(unarmed);
    }
    fx.tables.land.garrisons.clear();
    add_garrison_rows(fx.tables, {{squad_company, entrant_rule(1)}, {bunker_type, host_rule(1, 100, 30)},
        {vehicle_company, entrant_rule(1)}, {vehicle_member, host_rule(1, 100, 30)}});
    auto session = take(TacticalSession::create(fx.initial, fx.tables));
    sim::EntityId host{};
    std::vector<sim::EntityId> riders;
    for (const auto& member : session.land_movement()->members()) {
        if (session.land_movement()->squads()[member.squad].object == carrier) host = member.object;
        else riders.push_back(member.object);
    }
    must(session.submit({{0, 1, 1}, {carrier}, LandGarrisonPayload{fx.host, 0}}));
    expect(take(session.step(serial)).diagnostics.empty(), "G-05: the bunker accepts the carrier");
    must(session.submit({{1, 1, 2}, {passenger}, LandGarrisonPayload{host, 0}}));
    expect(take(session.step(serial)).diagnostics.empty() && live(session, carrier) && live(session, host)
        && session.unit_state(passenger).value().order.kind == (fading ? OrderKind::stop : OrderKind::move),
        "G-04: the passenger starts its fade or walk while the carrier is still live");
    take(session.step(serial));
    const auto contained = session.unit_state(fx.host).value().contained;
    expect(!live(session, carrier) && !live(session, host) && contained.size() == 1 && contained.front().entity_id == host
        && live(session, passenger) && riders.size() == 3 && hidden_count(session, riders) == 0,
        "G-05: only the empty carrier boards the bunker");
    roundtrip(session, fx, serial, "G-04: the boarding tick restores without an arrival aimed at a hidden host");
    expect(session.unit_state(passenger).value().order.kind == OrderKind::stop,
        "G-04: the passenger stops on the boarding tick");
}

// Determinism: the scripted scenario enters, waits and exits; per-tick digests agree on 1/2/4/8 workers, with a restore at
// every few ticks, and the recorded replay reproduces the final state.
std::vector<std::string> scripted(const std::size_t workers, const bool restore, Bytes* final_state, Bytes* replay_state) {
    platform::ThreadWorkerAdapter executor(workers);
    auto fx = bunker_fixture(3, entrant_rule(1), host_rule(2, 100, 40), false);
    auto session = take(TacticalSession::create(fx.initial, fx.tables));
    must(session.submit({{0, 1, 1}, {1, 2, 3}, LandGarrisonPayload{fx.host, 0}}));
    must(session.submit({{420, 1, 2}, {fx.host}, LandUnloadPayload{0, true}}));
    std::vector<std::string> hashes;
    for (int tick = 0; tick < 560; ++tick) {
        hashes.push_back(take(session.step(executor)).state_sha256);
        if (restore && tick % 9 == 4) roundtrip(session, fx, executor, "scripted garrison checkpoint round trip");
    }
    if (final_state) *final_state = session.canonical_state_bytes();
    if (replay_state) {
        auto replay = take(parse_replay(take(write_replay(session.record()))));
        auto playback = take(TacticalSession::from_replay(replay, fx.tables));
        for (std::uint64_t tick = 0; tick < replay.final_tick_count; ++tick) static_cast<void>(take(playback.step(executor)));
        *replay_state = playback.canonical_state_bytes();
    }
    return hashes;
}
void determinism_contracts() {
    Bytes state, replayed;
    const auto reference = scripted(1, false, &state, &replayed);
    expect(replayed == state, "a recorded garrison and unload replay reproduces the final state");
    expect(scripted(1, true, nullptr, nullptr) == reference, "restoring garrison records mid-flight does not change any digest");
    for (const std::size_t workers : {2U, 4U, 8U})
        expect(scripted(workers, false, nullptr, nullptr) == reference, "garrison digests agree on 1/2/4/8 workers");
}


// ---- PR 2: occupant fire (LC-101..LC-103) -------------------------------------------------------------------------

CombatProfile gun_profile(const TypeId type, const std::int64_t range) {
    CombatProfile gun;
    gun.type_id = type; gun.max_attack_distance = whole(range); gun.living_projectile_collision = true;
    gun.collision = CollisionBox{{whole(-2), whole(-2), whole(-2)}, {whole(2), whole(2), whole(4)}};
    WeaponProfile weapon;
    weapon.range = whole(range); weapon.min_recharge_hundredths = weapon.max_recharge_hundredths = 100;
    weapon.pulse_count = 1;
    ShotProfile shot; shot.damage = whole(4); shot.speed = whole(4); shot.max_travel = whole(500);
    weapon.shot = shot; gun.weapons.push_back(weapon);
    return gun;
}

// The squad members get a gun of range 100 (the type of every garrisoning squad here) and the enemy a hull nothing here can
// empty, so the only way a shot reaches it is an occupant's.
void arm_squad_members(TacticalContent& tables, const std::optional<Fixed>& multiplier, const bool sturdy_bunker) {
    tables.land.garrisoned_range_multiplier = multiplier;
    tables.combat.profiles.insert(tables.combat.profiles.begin(), gun_profile(squad_member, 100));
    tables.combat.footprints.insert(tables.combat.footprints.begin(), {squad_member, whole(2), whole(2), whole(2)});
    for (auto& health : tables.durability.profiles) {
        if (health.type_id == enemy_member) health.max_hull = whole(100000);
        if (health.type_id == bunker_type && sturdy_bunker) health.max_hull = whole(100000);
    }
}

// One squad, a bunker at (500,300) and an enemy squad `gap` south of it that cannot reach the squad's walk-in.
Fixture fire_fixture(const std::int64_t gap, const std::optional<Fixed>& multiplier, const bool sturdy_bunker) {
    auto fx = bunker_fixture(1, entrant_rule(1), host_rule(5, 100, 40), true);
    arm_squad_members(fx.tables, multiplier, sturdy_bunker);
    for (auto& unit : fx.initial.units) if (unit.entity_id == fx.enemy) unit.position = {whole(500), whole(300 + gap), {}};
    return fx;
}

std::vector<sim::EntityId> members_of(const TacticalSession& session, const sim::EntityId squad_id) {
    std::vector<sim::EntityId> ids;
    const auto squads = session.land_movement()->squads();
    for (const auto& member : session.land_movement()->members())
        if (squads[member.squad].object == squad_id) ids.push_back(member.object);
    return ids;
}

struct FireLog {
    std::size_t inside{}, open{}, hits_on_occupants{}, at_host{}, landed{};
};

// Steps `ticks` frames and counts the squad members' shots (while the squad is inside the host or standing in the open), the
// events that name a member as their target, and the events aimed at the host. Per-frame digests go to `digests`.
FireLog observe(TacticalSession& session, const sim::PartitionExecutor& executor, const sim::EntityId host,
    const std::vector<sim::EntityId>& members, const int ticks, std::vector<std::string>* digests = nullptr) {
    FireLog log;
    const auto is_member = [&members](const sim::EntityId id) {
        return std::find(members.begin(), members.end(), id) != members.end(); };
    for (int i = 0; i < ticks; ++i) {
        const auto output = take(session.step(executor));
        if (digests) digests->push_back(output.state_sha256);
        const bool inside = !live(session, 1);
        for (const auto& event : output.snapshot->combat_events()) {
            if (event.kind == CombatEventKind::weapon_fired && is_member(event.shooter)) ++(inside ? log.inside : log.open);
            if (event.kind == CombatEventKind::projectile_hit && is_member(event.shooter)) ++log.landed;
            if (event.target != 0 && is_member(event.target)) ++log.hits_on_occupants;
            if (event.target == host) ++log.at_host;
        }
    }
    return log;
}

// The squad walks into the bunker; returns its members' ids.
std::vector<sim::EntityId> enter_bunker(Fixture& fx, TacticalSession& session, const sim::PartitionExecutor& executor) {
    auto members = members_of(session, 1);
    must(session.submit({{0, 1, 1}, {1}, LandGarrisonPayload{fx.host, 0}}));
    expect(run_until(session, executor, 900, [&] { return !live(session, 1); }), "G-05: the squad walks into the bunker");
    return members;
}

// WLAB-03/09/12: a timed spread applies to the container and the unarmed members it takes aboard.
void passenger_ability_expiry() {
    const sim::InlineExecutor serial;
    auto fx = transport_fixture();
    fx.tables.land.ability_effects = make_land_ability_effects();
    AbilityProfile spread;
    spread.kind = AbilityKind::spread_out;
    spread.expiration_frames = 1000;
    spread.recharge_frames = 300;
    for (const auto type : {squad_company, squad_member}) {
        UnitAbilityProfile profile;
        profile.type_id = type;
        profile.abilities.push_back(spread);
        fx.tables.abilities.profiles.push_back(profile);
    }
    auto session = take(TacticalSession::create(fx.initial, fx.tables));
    const auto host = transport_host(session).object;
    auto holders = members_of(session, 1);
    expect(holders.size() == 3, "the passenger squad has three members");
    holders.push_back(1);
    must(session.submit({{0, 1, 1}, {1}, AbilityPayload{spread.kind, AbilityAction::activate}}));
    take(session.step(serial));
    for (const auto id : holders) {
        const auto state = session.ability_state(id);
        expect(state && state->slots.size() == 1 && state->slots.front().active
            && state->slots.front().expires_tick == spread.expiration_frames,
            "the container and each member start their timers before boarding");
    }
    must(session.submit({{session.completed_tick(), 1, 2}, {1}, LandGarrisonPayload{host, 0}}));
    expect(run_until(session, serial, 900, [&] { return !live(session, 1); }), "passengers board before expiry");
    while (session.completed_tick() <= spread.expiration_frames) take(session.step(serial));
    expect(!live(session, 1), "the passenger squad stays aboard through expiry");
    must(session.submit({{session.completed_tick(), 1, 3}, {host}, LandUnloadPayload{0, true}}));
    expect(run_until(session, serial, 30, [&] { return live(session, 1); }), "passengers unload after expiry");
    for (const auto id : holders) {
        const auto state = session.ability_state(id);
        expect(state && state->slots.size() == 1 && !state->slots.front().active
            && state->slots.front().ready_tick == spread.expiration_frames + spread.recharge_frames,
            "the container and unarmed members recharge from the original deadline");
    }
}

// The company and two unarmed members switch on. Only one member has a damage mode (AB-20).
void unarmed_member_damage() {
    const sim::InlineExecutor serial;
    auto fx = bunker_fixture(1, entrant_rule(1), host_rule(5, 100, 40), false);
    auto& binding = fx.tables.land.companies.front();
    constexpr TypeId third_entry = 13, no_slot = 14;
    binding.members[1].type = third_entry;
    binding.members[2].type = no_slot;
    fx.tables.land.ability_effects = make_land_ability_effects();
    for (const auto type : {squad_company, squad_member, third_entry, no_slot}) {
        if (type != squad_company) {
            DurabilityProfile health;
            health.type_id = type;
            health.max_hull = whole(100);
            fx.tables.durability.profiles.push_back(health);
        }
        if (type == no_slot) continue;
        AbilityProfile spread;
        spread.kind = AbilityKind::spread_out;
        spread.modifiers.take_damage = Fixed::from_ratio(1, 4).value();
        spread.modifiers.cause_damage = whole(2);
        if (type == third_entry) spread.list_entry = 2;
        UnitAbilityProfile holder;
        holder.type_id = type;
        holder.abilities.push_back(spread);
        fx.tables.abilities.profiles.push_back(holder);
    }
    auto session = take(TacticalSession::create(fx.initial, fx.tables));
    const auto members = members_of(session, 1);
    expect(members.size() == 3, "the mixed squad has three members");
    must(session.submit({{0, 1, 1}, {1}, AbilityPayload{AbilityKind::spread_out, AbilityAction::activate}}));
    must(session.submit({{0, 2, 1}, members, DamagePayload{whole(8)}}));
    take(session.step(serial));
    for (const auto id : members) {
        const auto type = session.unit_state(id).value().type_id;
        if (type == third_entry) expect(session.ability_state(id).value().slots.front().active,
            "a third listed ability still switches on");
        expect(session.durability_state(id).value().hull == whole(type == squad_member ? 98 : 92),
            "sourceless damage takes only the member's own active primary or secondary factor");
    }
}

// WLAB-09/13/14/15, LC-101: timed weapon and damage modes end while the shooter is still inside a structure.
void bunker_ability_expiry() {
    passenger_ability_expiry();
    const sim::InlineExecutor serial;
    auto fx = fire_fixture(130, Fixed::from_ratio(3, 2).value(), true);
    fx.tables.land.ability_effects = make_land_ability_effects();
    AbilityProfile stim;
    stim.kind = AbilityKind::stim_pack;
    stim.expiration_frames = 1200;
    stim.recharge_frames = 600;
    stim.modifiers.weapon_delay = Fixed::from_ratio(1, 2).value();
    stim.modifiers.cause_damage = whole(3);
    UnitAbilityProfile profile;
    profile.type_id = squad_member;
    profile.abilities.push_back(stim);
    fx.tables.abilities.profiles.push_back(profile);
    constexpr int interval = 120;
    AbilityProfile spread, sprint;
    spread.kind = AbilityKind::spread_out;
    spread.modifiers.take_damage = Fixed::from_ratio(1, 2).value();
    sprint.kind = AbilityKind::sprint;
    sprint.expiration_frames = interval + 1;
    sprint.modifiers.take_damage = Fixed::from_ratio(3, 4).value();
    for (const auto type : {enemy_company, enemy_member}) {
        UnitAbilityProfile defender;
        defender.type_id = type;
        defender.abilities = {spread, sprint};
        if (type == enemy_company) defender.abilities.front().modifiers.take_damage = Fixed::from_ratio(1, 4).value();
        fx.tables.abilities.profiles.push_back(defender);
    }
    // One extra Q24 unit distinguishes take then cause (round 0.75 to 1, then triple)
    // from cause then take (round 2.25 to 2). All three shooters use this projectile.
    const auto shot = Fixed::from_raw(whole(4).raw() + 1);
    fx.tables.combat.profiles.front().weapons.front().shot->damage = shot;
    auto session = take(TacticalSession::create(fx.initial, fx.tables));
    const auto members = members_of(session, 1);
    must(session.submit({{0, 1, 1}, {1}, AbilityPayload{stim.kind, AbilityAction::activate}}));
    take(session.step(serial));
    expect(members.size() == 3 && std::all_of(members.begin(), members.end(), [&](const auto id) {
        const auto inputs = session.land_ability_inputs(id);
        return inputs && inputs->weapon_delay == stim.modifiers.weapon_delay;
    }), "all three members have the stim weapon delay before boarding");
    must(session.submit({{session.completed_tick(), 1, 2}, {1}, LandGarrisonPayload{fx.host, 0}}));
    expect(run_until(session, serial, 900, [&] { return !live(session, 1); }), "stim squad enters before expiry");
    const auto defenders = members_of(session, fx.enemy);
    const auto hull = [&] {
        std::int64_t total = 0;
        for (const auto id : defenders) total += session.durability_state(id).value().hull.raw();
        return total;
    };
    const auto check_hits = [&](const Fixed per_hit, const char* message) {
        const auto before = hull();
        const auto log = observe(session, serial, fx.host, members, interval);
        expect(log.landed > 0 && before - hull() == static_cast<std::int64_t>(log.landed) * per_hit.raw(), message);
        return log.inside;
    };
    while (session.completed_tick() < stim.expiration_frames - 2 * interval - 1) take(session.step(serial));
    must(session.submit({{session.completed_tick(), 2, 1}, {fx.enemy}, AbilityPayload{sprint.kind, AbilityAction::activate}}));
    take(session.step(serial));
    roundtrip(session, fx, serial, "the bunker and sprinting defenders retain active slots across restore");
    const auto sprinting = check_hits(Fixed::from_raw(whole(9).raw() + 3),
        "each hit applies the sprinting member's take factor before the hidden shooter's cause factor");
    const auto unprotected = check_hits(Fixed::from_raw(3 * shot.raw()),
        "Sprint expires before impact while the shooter retains its cause factor");
    must(session.submit({{session.completed_tick(), 2, 2}, {fx.enemy}, AbilityPayload{spread.kind, AbilityAction::activate}}));
    const auto spreading = check_hits(whole(2),
        "after hidden stim expiry only the member's Spread Out applies, once despite the company slot");
    must(session.submit({{session.completed_tick(), 2, 3}, {fx.enemy}, AbilityPayload{spread.kind, AbilityAction::deactivate}}));
    const auto normal = check_hits(shot, "cancelling Spread Out restores full projectile damage");
    const auto ordinary = spreading + normal;
    expect(sprinting + unprotected > ordinary && ordinary > 0, "stim fire slows while still inside the bunker");
    must(session.submit({{session.completed_tick(), 1, 3}, {fx.host}, LandUnloadPayload{0, true}}));
    expect(run_until(session, serial, 30, [&] { return live(session, 1); }), "stim squad leaves the bunker");
    for (const auto id : members) {
        const auto state = session.ability_state(id);
        expect(state && state->slots.size() == 1 && !state->slots.front().active
            && state->slots.front().ready_tick == stim.expiration_frames + stim.recharge_frames,
            "recharge started at the hidden shooter's original deadline");
    }
}

// LC-101..LC-103 on a bunker: the occupants fire, farther by the data's multiplier, and nothing aims at them.
void bunker_fire_contracts() {
    const sim::InlineExecutor serial;
    const auto one_and_half = Fixed::from_ratio(3, 2).value();
    {
        auto fx = fire_fixture(130, one_and_half, true);
        fx.initial.debug_permitted = true;
        auto session = take(TacticalSession::create(fx.initial, fx.tables));
        const auto members = enter_bunker(fx, session, serial);
        const auto hold = [&](std::uint64_t sequence, std::uint32_t value) {
            PlayerCommand command{{session.completed_tick(), 1, sequence}, {}, BattleCheatPayload{BattleCheatKind::cease_fire, value, 0}};
            command.debug = true;
            must(session.submit(command));
            take(session.step(serial));
        };
        hold(2, 1);
        expect(observe(session, serial, fx.host, members, 300).inside == 0, "ceasefire holds hidden shooters");
        hold(3, 0);
        expect(observe(session, serial, fx.host, members, 300).inside > 0, "released occupants resume fire from the bunker");
    }
    {
        // 130 away: past the squad's own range (100 and the enemy's size), inside 1.5 times it.
        auto fx = fire_fixture(130, one_and_half, true);
        auto session = take(TacticalSession::create(fx.initial, fx.tables));
        const auto members = enter_bunker(fx, session, serial);
        expect(members.size() == 3, "the test squad has three members");
        const auto log = observe(session, serial, fx.host, members, 300);
        expect(log.open == 0, "LC-101: no member is counted as standing in the open while the squad is inside");
        expect(log.inside > 0, "LC-101/LC-102: bunker occupants fire at 1.5 times their range");
        expect(log.hits_on_occupants == 0, "LC-103: an occupant is never a target of a shot or a hit");
        expect(log.at_host > 0, "LC-103: the enemy shoots, at the bunker and not at its occupants");
        roundtrip(session, fx, serial, "LC-101: a bunker with firing occupants restores byte for byte");
    }
    {
        auto fx = fire_fixture(130, std::nullopt, true);
        auto session = take(TacticalSession::create(fx.initial, fx.tables));
        const auto members = enter_bunker(fx, session, serial);
        const auto log = observe(session, serial, fx.host, members, 300);
        expect(log.inside == 0 && log.hits_on_occupants == 0,
            "LC-102: without the constant the same enemy is out of the occupants' range");
    }
    {
        // 80 away is inside the ordinary range: the occupants fire with or without the constant.
        auto fx = fire_fixture(80, std::nullopt, true);
        auto session = take(TacticalSession::create(fx.initial, fx.tables));
        const auto members = enter_bunker(fx, session, serial);
        const auto log = observe(session, serial, fx.host, members, 300);
        expect(log.inside > 0, "LC-101: occupants of a structure keep their weapons at their ordinary range");
    }
}

// LC-101: a transport disables its occupants' weapons, even with an enemy well inside their range.
void transport_fire_contracts() {
    const sim::InlineExecutor serial;
    Fixture fx{make_field(std::vector<std::string>(40, std::string(64, '.'))), {}, {}, 0, 0, 0};
    auto& tables = fx.tables;
    tables.domain = BattleDomain::land; tables.land_terrain = fx.field.terrain; tables.land.clear_bit = clear;
    tables.land.contacts = {4096, 1, Fixed::from_ratio(1, 3).value(), whole(1)};
    tables.land.companies.push_back(infantry_binding(squad_company, squad_member, "synthetic-company", 3));
    tables.land.companies.push_back(vehicle_binding());
    tables.land.companies.push_back(infantry_binding(enemy_company, enemy_member, "synthetic-enemy", 3));
    fx.initial.domain = BattleDomain::land; fx.initial.seed = 49; fx.initial.content_identity[0] = 93;
    fx.initial.players = {{1, 1, 1, player_flag_commandable}, {2, 2, 2, player_flag_commandable}};
    UnitState foot_squad; foot_squad.entity_id = 1; foot_squad.type_id = squad_company; foot_squad.owner = 1;
    foot_squad.position = {whole(100), whole(300), {}};
    UnitState transport; transport.entity_id = 2; transport.type_id = vehicle_company; transport.owner = 1;
    transport.position = {whole(500), whole(300), {}};
    UnitState enemy; enemy.entity_id = 3; enemy.type_id = enemy_company; enemy.owner = 2;
    enemy.position = {whole(500), whole(380), {}};
    fx.initial.units = {foot_squad, transport, enemy};
    add_garrison_rows(tables, {{squad_company, entrant_rule(1)}, {vehicle_member, host_rule(4, 100, 30)}});
    DamageRules damage;
    damage.shield_recharge_frames = 30; damage.damage_types = 1; damage.armor_types = 1;
    damage.armor_mods = {whole(1)}; tables.durability.damage = damage;
    DurabilityProfile enemy_health;
    enemy_health.type_id = enemy_member; enemy_health.max_hull = whole(100000); enemy_health.allow_diminishing_firepower = false;
    tables.durability.profiles.push_back(enemy_health);
    tables.combat.profiles.push_back(gun_profile(squad_member, 100));
    tables.combat.profiles.push_back(gun_profile(enemy_member, 150));
    tables.combat.footprints.push_back({squad_member, whole(2), whole(2), whole(2)});
    tables.combat.footprints.push_back({enemy_member, whole(2), whole(2), whole(2)});
    tables.land.garrisoned_range_multiplier = Fixed::from_ratio(3, 2).value();
    auto session = take(TacticalSession::create(fx.initial, tables));
    sim::EntityId host = 0;
    for (const auto& member : session.land_movement()->members())
        if (session.land_movement()->squads()[member.squad].object == 2) host = member.object;
    expect(host != 0, "the transport member exists");
    const auto members = members_of(session, 1);
    must(session.submit({{0, 1, 1}, {1}, LandGarrisonPayload{host, 0}}));
    expect(run_until(session, serial, 900, [&] { return !live(session, 1); }), "G-05: the squad enters the transport");
    const auto log = observe(session, serial, host, members, 300);
    expect(log.inside == 0 && log.hits_on_occupants == 0,
        "LC-101: a transport disables its occupants' weapons and an occupant is never a target");
}

// LC-101 / G-09: the bunker dies under fire, its occupants are released alive and fire from the open.
void release_fire_contracts() {
    const sim::InlineExecutor serial;
    auto fx = fire_fixture(400, Fixed::from_ratio(3, 2).value(), false);
    auto session = take(TacticalSession::create(fx.initial, fx.tables));
    const auto members = enter_bunker(fx, session, serial);
    must(session.submit({{session.completed_tick(), 2, 1}, {fx.enemy}, MovePayload{{whole(500), whole(380), {}}}}));
    FireLog total;
    for (int block = 0; block < 100 && live(session, fx.host); ++block) {
        const auto part = observe(session, serial, fx.host, members, 30);
        total.inside += part.inside; total.open += part.open; total.hits_on_occupants += part.hits_on_occupants;
    }
    expect(!live(session, fx.host) && live(session, 1), "G-09: the bunker is destroyed and its squad is released");
    expect(total.inside > 0, "LC-101: the occupants fired from inside while the enemy closed in");
    expect(total.hits_on_occupants == 0, "LC-103: the occupants were never hit while inside");
    const auto after = observe(session, serial, fx.host, members, 300);
    expect(after.open > 0, "LC-101: a released occupant fires like any squad in the open");
    expect(after.hits_on_occupants == 0, "the released squad has no hull of its own here, so nothing aims at it");
}

// Occupant fire is part of the digest: it agrees on 1/2/4/8 workers and does not change when the session is restored from a
// checkpoint at every few ticks.
std::vector<std::string> occupant_run(const std::size_t workers, const bool restore) {
    platform::ThreadWorkerAdapter executor(workers);
    auto fx = fire_fixture(130, Fixed::from_ratio(3, 2).value(), true);
    auto session = take(TacticalSession::create(fx.initial, fx.tables));
    must(session.submit({{0, 1, 1}, {1}, LandGarrisonPayload{fx.host, 0}}));
    std::vector<std::string> hashes;
    for (int tick = 0; tick < 700; ++tick) {
        hashes.push_back(take(session.step(executor)).state_sha256);
        if (restore && tick % 11 == 5) roundtrip(session, fx, executor, "occupant fire checkpoint round trip");
    }
    return hashes;
}
void occupant_determinism_contracts() {
    const auto reference = occupant_run(1, false);
    expect(occupant_run(1, true) == reference, "restoring a bunker with firing occupants does not change any digest");
    for (const std::size_t workers : {2U, 4U, 8U})
        expect(occupant_run(workers, false) == reference, "occupant fire digests agree on 1/2/4/8 workers");
}

// Interrupt queue revalidation after the unload commit, while the published live census is still the old one.
class FailProductionCount final : public sim::PartitionExecutor {
public:
    std::size_t worker_count() const noexcept override { return 1; }
    core::Result<void> execute(std::size_t count, const std::function<void(std::size_t)>& partition) const override {
        return sim::InlineExecutor{}.execute(count, partition);
    }
    core::Result<void> execute_phase(std::string_view phase, std::size_t count,
        const std::function<void(std::size_t)>& partition) const override {
        if (phase != "production-counts") return execute(count, partition);
        core::Diagnostic error;
        error.code = "synthetic-census-failure";
        return core::Result<void>::failure(std::move(error));
    }
};

// LR4-05/06, WPR-61..63: the factory has a one-company limit and research requiring that company.
enum class ResidentExit { unload, blocked, released, lost };
void resident_production_contract(const ResidentExit exit) {
    const sim::InlineExecutor serial;
    const bool destroyed = exit == ResidentExit::released || exit == ResidentExit::lost;
    const bool blocked = exit == ResidentExit::blocked;
    // A static bunker releases its residents even with hover data. For LG-DEADEXIT put every exit beyond the map.
    auto fx = bunker_fixture(1, entrant_rule(1), host_rule(5, 100, exit == ResidentExit::lost ? 5000 : 40), destroyed, blocked);
    if (destroyed) arm_squad_members(fx.tables, Fixed::from_ratio(3, 2).value(), false);
    fx.initial.players.push_back({3, 1, 3, player_flag_commandable});
    UnitState producer;
    producer.entity_id = fx.initial.units.back().entity_id + 1;
    producer.owner = 1; producer.type_id = 31; producer.position = {whole(100), whole(600), {}};
    fx.initial.units.push_back(producer);
    fx.tables.land.point_objects = {producer.type_id};
    auto& economy = fx.tables.economy;
    economy.players = {{1, whole(1000), 0}, {2, whole(1000), 0}, {3, whole(1000), 0}};
    BuildOption company;
    company.type = squad_company; company.available = true; company.price = whole(100);
    company.build_frames = company.ai_build_frames = 3600;
    company.requirements.current_player = 1;
    BuildOption research;
    research.type = 32; research.kind = BuildKind::upgrade; research.queue = BuildQueue::upgrades;
    research.available = true; research.price = whole(100);
    research.build_frames = research.ai_build_frames = 3600;
    research.requirements.prerequisites = {squad_company};
    StationMenu menu;
    menu.station = producer.type_id; menu.faction = 1; menu.options = {company, research};
    economy.menus = {menu};
    UpgradeProfile upgrade;
    upgrade.type = research.type;
    // Leave member type 12 unindexed in one case to check the same slot gate as the live census.
    if (!blocked) {
        UpgradeBonus bonus;
        bonus.applicable = {squad_member}; bonus.percentages[1] = Fixed::from_ratio(1, 4).value();
        upgrade.bonuses.push_back(bonus);
    }
    economy.upgrades = {upgrade};
    auto session = take(TacticalSession::create(fx.initial, fx.tables));
    const auto owned = [&] {
        const auto count = session.production_counts(1, squad_company);
        const auto ally = session.production_counts(3, squad_company);
        return count.current_player == 1 && count.owned_player == 1 && !count.queued_player && !count.lifetime_player
            && ally.current_allies == 1 && ally.owned_allies == 1 && !ally.current_player && !ally.owned_player
            && !session.production_counts(2, squad_company).current_allies
            && session.production_counts(1, squad_member).current_player == (blocked ? 0U : 3U)
            && !session.build_allowed(1, producer.entity_id, squad_company)
            && session.build_allowed(1, producer.entity_id, research.type)
            && session.build_allowed(3, producer.entity_id, research.type);
    };
    const auto retained = [&] {
        const auto queues = session.ledgers().front().queues;
        return owned() && queues[0].empty() && queues[1].size() == 1 && queues[1].front().type == research.type;
    };
    expect(owned(), "the live wrapper occupies one slot before boarding");
    must(session.submit({{0, 1, 1}, {producer.entity_id}, BuyPayload{research.type}}));
    must(session.submit({{0, 1, 2}, {1}, LandGarrisonPayload{fx.host, 0}}));
    take(session.step(serial));
    expect(live(session, 1) && retained(), "a walking entrant counts once and the factory starts its research");
    expect(run_until(session, serial, 700, [&] { return !live(session, 1); }) && carried(session, fx.host) == 3,
        "the wrapper and all three members enter the host");
    expect(retained() && session.ownership_census_matches_recount_for_testing(serial) && retained(),
        "resident ownership survives repeated reads and the separate live-only recount");
    roundtrip(session, fx, serial, "resident ownership requires no additional checkpoint fields");
    expect(retained(), "the restored resident counts before any step");
    auto invalid = take(session.save_land_checkpoint_state());
    invalid.push_back(0);
    expect(!session.load_land_checkpoint_state(invalid) && retained(), "a rejected restore leaves resident counts intact");
    const auto tick = session.completed_tick();
    must(session.submit({{tick, 1, 3}, {producer.entity_id}, BuyPayload{squad_company}}));
    const auto refused = take(session.step(serial));
    const auto events = refused.snapshot->events();
    expect(std::find(events.begin(), events.end(), Event{tick, EventKind::order_rejected, 1, 3, producer.entity_id,
        OrderKind::buy, RejectReason::cannot_produce}) != events.end() && retained(),
        "a resident blocks an actual duplicate buy and keeps the dependent queue valid");
    if (!destroyed) {
        must(session.submit({{session.completed_tick(), 1, 4}, {fx.host}, LandUnloadPayload{0, true}}));
        if (!blocked) {
            auto copy = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(session),
                checkpoint::tactical_identities(fx.initial.content_identity), factory(fx.tables), serial));
            const auto failed = copy.session.step(FailProductionCount{});
            expect(!failed && failed.error().code == "synthetic-census-failure"
                && copy.session.production_counts(1, squad_company).current_player == 1,
                "a failed unload tick cannot remove ownership from the published census");
        }
        take(session.step(serial));
        if (blocked) {
            expect(!live(session, 1) && retained(), "waiting for a blocked exit retains ownership");
            roundtrip(session, fx, serial, "a waiting resident and dependent queue restore together");
            expect(retained(), "waiting ownership is available immediately on restore");
            return;
        }
    } else {
        must(session.submit({{session.completed_tick(), 2, 1}, {fx.enemy}, MovePayload{{whole(500), whole(380), {}}}}));
        expect(run_until(session, serial, 1500, [&] { return !live(session, fx.host); }), "the enemy destroys the armed host");
    }
    if (exit != ResidentExit::lost) {
        expect(live(session, 1) && retained() && session.ownership_census_matches_recount_for_testing(serial),
            "a successful exit returns every row to live ownership exactly once");
        take(session.step(serial));
        expect(retained(), "the next queue sweep sees no residual resident contribution");
        return;
    }
    const auto lost = session.production_counts(1, squad_company);
    expect(!live(session, 1) && !lost.current_player && !lost.owned_allies && !lost.lifetime_player
        && !session.production_counts(1, squad_member).current_player && session.ledgers().front().queues[1].empty()
        && session.build_allowed(1, producer.entity_id, squad_company) && !session.build_allowed(1, producer.entity_id, research.type),
        "G-09 loss reopens the slot and cancels research on the destruction tick");
    must(session.submit({{session.completed_tick(), 1, 4}, {producer.entity_id}, BuyPayload{squad_company}}));
    take(session.step(serial));
    const auto queued = session.production_counts(1, squad_company);
    expect(queued.current_player == 1 && queued.queued_player == 1 && !queued.owned_player && !queued.lifetime_player
        && !session.build_allowed(1, producer.entity_id, research.type), "a queued replacement alone cannot enable research");
}

// `lost`: every exit spot lies beyond the map, so the resident dies with its host (LG-DEADEXIT).
void direct_resident_contract(const bool lost) {
    const sim::InlineExecutor serial;
    auto fx = bunker_fixture(2, entrant_rule(1), host_rule(5, 100, lost ? 5000 : 40), true);
    auto& binding = fx.tables.land.companies.front();
    binding = infantry_binding(squad_company, squad_company, "synthetic-direct", 1);
    binding.company.direct_object = true;
    binding.company.members.front().create_team = false;
    auto health = fx.tables.durability.profiles.front();
    health.type_id = squad_company;
    fx.tables.durability.profiles.insert(fx.tables.durability.profiles.begin(), health);
    constexpr TypeId purchase = 71;
    fx.initial.first_free_entity_id = fx.initial.units.back().entity_id + 1;
    fx.initial.units[0].purchase_type = fx.initial.units[1].purchase_type = purchase;
    fx.tables.economy.players = {{1, whole(1000), 0}, {2, whole(1000), 0}};
    BuildOption option;
    option.type = squad_company; option.available = true; option.price = whole(100);
    option.build_frames = option.ai_build_frames = 10;
    option.requirements.current_player = 2;
    StationMenu menu;
    menu.station = bunker_type; menu.faction = 1; menu.options = {option};
    fx.tables.economy.menus = {menu};
    auto session = take(TacticalSession::create(fx.initial, fx.tables));
    const auto owns = [&](std::uint64_t expected) {
        const auto count = session.production_counts(1, purchase);
        return count.current_player == expected && count.owned_player == expected
            && !session.production_counts(1, squad_company).current_player
            && session.ownership_census_matches_recount_for_testing(serial);
    };
    expect(owns(2), "each direct pair uses one slot of the overridden purchase");
    must(session.submit({{0, 1, 1}, {1}, LandGarrisonPayload{fx.host, 0}}));
    expect(run_until(session, serial, 900, [&] { return !live(session, 1); }) && owns(2),
        "one hidden pair and one live pair retain both slots");
    roundtrip(session, fx, serial, "a hidden direct pair restores byte for byte");
    expect(owns(2), "the hidden pair counts immediately on resume");
    must(session.submit({{session.completed_tick(), 2, 1}, {fx.host}, DamagePayload{whole(100)}}));
    if (lost) {
        // A constrained order triggers the census after combat, before producer validation.
        auto copy = take(checkpoint::load_tactical_checkpoint(checkpoint_bytes(session),
            checkpoint::tactical_identities(fx.initial.content_identity), factory(fx.tables), serial));
        must(copy.session.submit({{session.completed_tick(), 1, 2}, {fx.host}, BuyPayload{squad_company}}));
        const auto failed = copy.session.step(FailProductionCount{});
        expect(!failed && failed.error().code == "synthetic-census-failure"
            && copy.session.production_counts(1, purchase).owned_player == 2,
            "an interrupted loss keeps the published correction and resident rows together");
    }
    take(session.step(serial));
    const auto remaining = lost ? 1U : 2U;
    expect(!live(session, fx.host) && live(session, 1) == !lost && live(session, 2) && owns(remaining),
        "G-09 retires only a permanently lost wrapper and preserves a successful release");
    roundtrip(session, fx, serial, "the host loss restores byte for byte");
    expect(owns(remaining), "a lost setup pair cannot be revived by restoring its original binding");
    if (!lost) {
        const auto& movement = *session.land_movement();
        const auto members = movement.members();
        const auto released = std::find_if(members.begin(), members.end(),
            [&](const auto& member) { return movement.squads()[member.squad].object == 1; });
        if (released == members.end()) throw std::runtime_error("missing released direct member");
        must(session.submit({{session.completed_tick(), 2, 2}, {released->object}, DamagePayload{whole(100)}}));
        take(session.step(serial));
        expect(!live(session, 1) && live(session, 2) && owns(1),
            "ordinary death removes the restored wrapper once and leaves the other purchase");
    }
}

// LC-53: one second needs eight four-frame services. The same eighth service must be
// restorable whether it neutralizes the vacant point or leaves its residents inside.
constexpr PlayerId neutral_owner = 3;
Fixture capture_fixture(const bool block_exit = false) {
    auto host = host_rule(1, 100, 40);
    host.structure = true;
    auto fx = bunker_fixture(3, entrant_rule(1), host, false, block_exit);
    fx.initial.players.push_back({neutral_owner, 3, 3, 0});
    fx.initial.units[1].owner = 2;
    fx.initial.free_garrisons = {{1, 60, {squad_company}, {1}}};
    auto& pads = fx.tables.economy.pads;
    pads.neutral = neutral_owner;
    pads.capture = {{bunker_type, whole(150), whole(1), {1, 2}, false}};
    pads.influence = {{squad_member, true, true, true}, {blocker_type, false, true, true}};
    auto& victory = fx.tables.victory;
    victory.condition = VictoryCondition::all_enemy_units_destroyed;
    victory.relevant_types = {squad_company};
    victory.contenders = {1, 2};
    victory.controlled_players = {1, 2};
    victory.installed_players = {1, 2};
    return fx;
}

bool captured(const TacticalSession& session, const sim::EntityId host, const PlayerId from, const PlayerId to) {
    for (const auto& event : session.snapshot()->events())
        if (event.kind == EventKind::pad_captured && event.unit == host)
            return event.sequence == from && event.player == to && session.unit_state(host).value().owner == to;
    return false;
}

void pending_capture_contracts() {
    const sim::InlineExecutor serial;
    for (const bool sticks : {false, true}) {
        auto fx = capture_fixture();
        fx.tables.economy.pads.capture.front().ownership_sticks = sticks;
        auto session = take(TacticalSession::create(fx.initial, fx.tables));
        const auto members = members_of(session, 1);
        must(session.submit({{0, 1, 1}, {1}, LandGarrisonPayload{fx.host, 0}}));
        run_until(session, serial, 31, [] { return false; });
        const auto approaching = session.unit_state(1).value();
        testing::require(approaching.order.kind == OrderKind::move && approaching.position.x < whole(350)
            && session.unit_state(fx.host).value().owner == 1 && !carried(session, fx.host),
            "LC-53: the entrant is still walking outside the empty bunker's capture radius");
        take(session.step(serial));
        if (sticks) {
            testing::require(session.unit_state(fx.host).value().owner == 1
                && session.unit_state(1).value().order.kind == OrderKind::move, "retaining ownership keeps the approach");
        } else {
            testing::require(captured(session, fx.host, 1, neutral_owner) && !carried(session, fx.host)
                && squad_of(session, 1).value().order == LandMoveOrder::dropped
                && session.unit_state(1).value().order.kind == OrderKind::stop && members.size() == 3
                && std::all_of(members.begin(), members.end(), [&](auto id) {
                    return session.unit_state(id).value().order.kind == OrderKind::stop;
                }), "G-04: neutralization stops the pending squad and its members on service eight");
        }
        roundtrip(session, fx, serial, "the approach or cancellation restores on the capture tick");
        const bool boarded = run_until(session, serial, 400, [&] { return !live(session, 1); });
        expect(boarded == sticks && carried(session, fx.host) == (sticks ? 3U : 0U),
            "only the squad approaching the retained bunker eventually boards");
    }

    for (const PlayerId owner : {PlayerId{1}, PlayerId{2}}) {
        auto fx = capture_fixture();
        fx.initial.units.front().position = {whole(440), whole(300), {}};
        auto session = take(TacticalSession::create(fx.initial, fx.tables));
        must(session.submit({{0, 1, 1}, {1}, LandGarrisonPayload{fx.host, 0}}));
        testing::require(take(session.step(serial)).diagnostics.empty()
            && session.unit_state(1).value().order.kind == OrderKind::stop && !carried(session, fx.host),
            "G-05: the nearby entrant has started its fade");
        // Land Change_Owner accepts a static pad root. The moving squad is ineligible.
        must(session.submit({{1, 1, 2}, {1}, ScriptChangeOwnerPayload{2}}));
        must(session.submit({{1, 1, 3}, {fx.host}, ScriptChangeOwnerPayload{owner}}));
        take(session.step(serial));
        testing::require(session.unit_state(fx.host).value().owner == owner && !carried(session, fx.host)
            && session.unit_state(1).value().owner == 1 && session.unit_state(1).value().order.kind == OrderKind::stop,
            "the script can transfer the bunker during the fade and leaves the entrant outside");
        roundtrip(session, fx, serial, "the script tick restores before the fade would finish");
        run_until(session, serial, 4, [] { return false; });
        expect(live(session, 1) == (owner != 1) && carried(session, fx.host) == (owner == 1 ? 3U : 0U),
            "only a same-owner script call preserves the fade through boarding");
    }
}

void resident_capture_contracts() {
    const sim::InlineExecutor serial;
    auto vacant = capture_fixture();
    auto empty = take(TacticalSession::create(vacant.initial, vacant.tables));
    testing::require(run_until(empty, serial, 32, [&] { return captured(empty, vacant.host, 1, neutral_owner); })
        && empty.completed_tick() == 32, "LC-53: without influence a nonsticky point returns to neutral on service eight");
    roundtrip(empty, vacant, serial, "the vacant bunker restores on its neutralization tick");

    for (const bool contested : {false, true}) {
        auto fx = capture_fixture(true);
        fx.initial.units[0].position = {whole(440), whole(300), {}};
        fx.initial.units[1].position = {whole(500), whole(400), {}};
        if (contested) fx.initial.units[2].position = {whole(500), whole(200), {}};
        auto session = take(TacticalSession::create(fx.initial, fx.tables));
        const auto members = members_of(session, 1);
        const auto held = [&](int frames) {
            for (int i = 0; i < frames; ++i) {
                const auto step = take(session.step(serial));
                testing::require(step.diagnostics.empty() && !session.outcome()
                    && session.unit_state(fx.host).value().owner == 1, "the resident's player retains the bunker");
                for (const auto& event : step.snapshot->events())
                    expect(event.kind != EventKind::pad_captured, "no turnover event while the resident holds the point");
            }
        };
        held(6);
        const auto first = session.pads().at(fx.host).progress;
        must(session.submit({{6, 1, 1}, {1}, LandGarrisonPayload{fx.host, 0}}));
        held(2);
        expect(first > Fixed{} && session.pads().at(fx.host).progress > first && live(session, 1)
            && !carried(session, fx.host), "LC-53: the contested point still advances toward neutral during entry fade");
        held(4);
        expect(!live(session, 1) && session.pads().at(fx.host).progress == first,
            "LC-53: boarding drains one step of partial neutralization even against an outside enemy");
        held(20);
        const auto host = session.unit_state(fx.host).value();
        const auto timers = session.snapshot()->garrison_timers();
        expect(session.completed_tick() == empty.completed_tick() && session.pads().at(fx.host).progress == Fixed{}
            && session.pads().at(fx.host).target == 1 && live(session, 2) && !squad_of(session, 1)
            && members.size() == 3 && hidden_count(session, members) == members.size()
            && std::ranges::is_permutation(host.contained, members, {}, &CarriedObject::entity_id),
            "LC-53: both hostile and contested surroundings leave the original squad inside");
        expect(timers.size() == 1 && !timers.front().due_frame, "LC-104: the resident starts no free refill");
        roundtrip(session, fx, serial, "the occupied bunker restores on the vacant world's turnover tick");
        must(session.submit({{session.completed_tick(), 1, 2}, {fx.host}, LandUnloadPayload{0, true}}));
        held(32);
        expect(carried(session, fx.host) == 3 && !live(session, 1),
            "LC-53: a blocked unload leaves the resident in control throughout another transition");
        roundtrip(session, fx, serial, "the waiting resident and contested point restore together");
    }
}

void outside_capture_contracts() {
    const sim::InlineExecutor serial;
    auto fx = capture_fixture();
    fx.initial.units.front().position = {whole(440), whole(300), {}};
    fx.initial.units.back().owner = neutral_owner;
    auto session = take(TacticalSession::create(fx.initial, fx.tables));
    testing::require(run_until(session, serial, 32, [&] { return captured(session, fx.host, neutral_owner, 1); }),
        "LC-53: an outside squad captures an empty bunker");
    must(session.submit({{session.completed_tick(), 1, 1}, {1}, LandGarrisonPayload{fx.host, 0}}));
    run_until(session, serial, 36, [] { return false; });
    testing::require(carried(session, fx.host) == 3 && session.unit_state(fx.host).value().owner == 1,
        "LC-53: the sole squad keeps the nonsticky bunker after leaving the outside query");
    must(session.submit({{session.completed_tick(), 1, 2}, {fx.host}, LandUnloadPayload{0, true}}));
    run_until(session, serial, 36, [] { return false; });
    testing::require(live(session, 1) && !carried(session, fx.host) && session.unit_state(fx.host).value().owner == 1,
        "LC-53: the released squad still holds the empty point from within its radius");
    must(session.submit({{session.completed_tick(), 1, 3}, {1}, MovePayload{{whole(900), whole(300), {}}}}));
    expect(run_until(session, serial, 240, [&] { return captured(session, fx.host, 1, neutral_owner); }),
        "LC-53: withdrawing the released squad leaves no resident or outside influence");

    // Keep the host static in both cases. Neither the entrant nor its faction qualifies outside.
    fx.initial.units.back().owner = 1;
    fx.tables.economy.pads.influence.front().influences = false;
    fx.tables.economy.pads.capture.front().affiliation = {2};
    for (const bool structure : {false, true}) {
        fx.tables.land.garrisons.back().data.structure = structure;
        auto game = take(TacticalSession::create(fx.initial, fx.tables));
        must(game.submit({{0, 1, 1}, {1}, LandGarrisonPayload{fx.host, 0}}));
        run_until(game, serial, 8, [] { return false; });
        const auto& pad = game.pads().at(fx.host);
        expect(carried(game, fx.host) == 3 && (structure ? pad.progress == Fixed{}
            : pad.progress > Fixed{} && pad.target == neutral_owner),
            "LC-53: only the authored structure takes an otherwise ineligible resident's owner");
    }
}

void resident_purchase_identity_contract() {
    const sim::InlineExecutor serial;
    auto fx = transport_fixture();
    constexpr TypeId purchase = 71;
    fx.initial.first_free_entity_id = fx.initial.units.back().entity_id + 1;
    fx.initial.units.front().purchase_type = purchase;
    auto session = take(TacticalSession::create(fx.initial, fx.tables));
    const auto host = transport_host(session).object;
    const auto same_count = [&] {
        return session.production_counts(1, purchase).current_player == 4
            && !session.production_counts(1, squad_company).current_player;
    };
    expect(same_count(), "the wrapper and three members share the setup purchase identity");
    must(session.submit({{0, 1, 1}, {1}, LandGarrisonPayload{host, 0}}));
    expect(run_until(session, serial, 900, [&] { return !live(session, 1); }) && same_count(),
        "transport residence preserves pre-entry multiplicity under the purchase identity");
    roundtrip(session, fx, serial, "a transport restores its residents' purchase identities");
    expect(same_count(), "the restored transport counts each displaced row once");
}

} // namespace

// LC-104 (#5896): the members of a squad inside a garrison host stay registered in the player's free garrison, so garrisoning
// the whole starting force is not a loss and starts no refill timer.
void free_garrison_host_contracts() {
    const sim::InlineExecutor serial;
    auto fx = bunker_fixture(1, entrant_rule(1), host_rule(5, 100, 40), false);
    fx.initial.free_garrisons = {{1, 60, {squad_company}, {1}}};
    fx.initial.debug_permitted = true;
    auto session = take(TacticalSession::create(fx.initial, fx.tables));
    must(session.submit({{0, 1, 1}, {1}, LandGarrisonPayload{fx.host, 0}}));
    bool timer_started = false;
    for (int tick = 0; tick < 700; ++tick) {
        const auto stepped = take(session.step(serial));
        for (const auto& view : stepped.snapshot->garrison_timers()) timer_started = timer_started || view.due_frame.has_value();
    }
    expect(hidden_count(session, {1}) == 1 && carried(session, fx.host) == 3,
        "LC-104: the whole free garrison went inside the host (every member is nested on it)");
    expect(!timer_started, "LC-104: members inside a garrison host stay registered: entering a host is not a loss and starts no timer");
    must(session.submit({{session.completed_tick(), 1, 2}, {}, BattleCheatPayload{BattleCheatKind::end_battle, 2, 0},
        {}, CommandOrigin::ordinary, true}));
    take(session.step(serial));
    roundtrip(session, fx, serial, "endbattle with a full garrison restores byte for byte");
    expect(session.outcome() && session.outcome()->winner == 2 && hidden_count(session, {1}) == 1
            && carried(session, fx.host) == 3, "the losing garrison stays inside its live host through battle end");
}

int main() {
    try {
        capacity_contracts();
        ally_host_contracts();
        free_garrison_host_contracts();
        category_contracts();
        console_garrison_contracts();
        console_kill_contracts();
        hidden_script_switch(false);
        hidden_script_switch(true);
        exit_contracts();
        fade_contracts();
        second_host_contracts();
        unreachable_host_contracts();
        resident_host_contracts();
        member_slope_contracts();
        member_clearance_contracts();
        transport_contracts();
        wide_host_contracts();
        near_entrance_contracts();
        player_garrison_contracts();
        whole_unload_contracts();
        transition_transport_contracts();
        death_contracts(false);
        death_contracts(true);
        for (const auto height : {TransportHeight::grounded, TransportHeight::rising, TransportHeight::up, TransportHeight::sinking})
            hovering_death_contract(height);
        for (const auto exit : {VehicleExit::unload, VehicleExit::eject, VehicleExit::destroy, VehicleExit::dead_exit})
            unique_vehicle_contract(exit);
        death_during_approach_contract();
        for (const bool carrier_first : {false, true})
            for (const bool fading : {false, true})
                for (const bool with_profile : {false, true})
                    pending_arrival_contract(carrier_first, fading, with_profile);
        determinism_contracts();
        bunker_fire_contracts();
        unarmed_member_damage();
        bunker_ability_expiry();
        transport_fire_contracts();
        release_fire_contracts();
        occupant_determinism_contracts();
        for (const auto exit : {ResidentExit::unload, ResidentExit::blocked, ResidentExit::released, ResidentExit::lost})
            resident_production_contract(exit);
        resident_purchase_identity_contract();
        pending_capture_contracts();
        resident_capture_contracts();
        outside_capture_contracts();
        direct_resident_contract(false);
        direct_resident_contract(true);
        return checks.finish();
    } catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
}
