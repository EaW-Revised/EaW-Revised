// WGT-103..107, WLEN-49/50 (legacy #3231): indigenous spawners and hostile creatures on a plain field.
#include "eawr/checkpoint/tactical.hpp"
#include "eawr/platform/live_session.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "land_test_support.hpp"
#include "../support/check.hpp"
#include "../support/reverse_partition_executor.hpp"

#include <algorithm>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace eawr;
using namespace sim::tactical;
using namespace land_test;
using Bytes = std::vector<std::uint8_t>;
using Spawner = LandSessionContent::IndigenousSpawner;

testing::Checker checks;
void expect(bool ok, const std::string& message) { checks.check(ok, message.c_str(), std::cerr); }
template <class T> T take(core::Result<T> result) {
    if (!result) throw std::runtime_error(result.error().message);
    return std::move(result).value();
}
void must(core::Result<void> result) { if (!result) throw std::runtime_error(result.error().message); }

constexpr TypeId gunner_company = 11, gunner = 12, creature_company = 21, creature = 22, civilian_company = 31, civilian = 32;
constexpr TypeId spawner_type = 40, beast_company = 51, beast = 52;
constexpr PlayerId player = 1, wild = 3, townsfolk = 4;
constexpr FactionId neutral_faction = 4;

void add_body(TacticalContent& content, const TypeId company_type, const TypeId body, const bool direct) {
    DurabilityProfile health;
    health.type_id = body; health.max_hull = whole(12); health.armor_type = 0; health.allow_diminishing_firepower = false;
    content.durability.profiles.push_back(health);
    CombatProfile gun;
    gun.type_id = body; gun.category_bits = 1; gun.max_attack_distance = whole(150); gun.living_projectile_collision = true;
    gun.collision = CollisionBox{{whole(-2), whole(-2), whole(-2)}, {whole(2), whole(2), whole(4)}};
    WeaponProfile weapon;
    weapon.range = whole(150); weapon.min_recharge_hundredths = weapon.max_recharge_hundredths = 100;
    weapon.pulse_count = 1; weapon.pulse_delay_frames = 8;
    ShotProfile shot;
    shot.damage = whole(2); shot.damage_type = 0; shot.speed = whole(4); shot.max_travel = whole(500);
    weapon.shot = shot; gun.weapons.push_back(weapon);
    content.combat.profiles.push_back(gun);
    content.combat.footprints.push_back({body, whole(2), whole(2), whole(2)});
    LandCompanyBinding company;
    company.type = company_type; company.company.id = "synthetic-" + std::to_string(body);
    company.company.direct_object = direct;
    company.company.team_max_speed = whole(40); company.effective_team_max_speed = whole(40);
    company.company.team_collision_class = units::LandCollisionGroup::infantry;
    company.company.max_squad_size = 1;
    company.formation_spacing = Fixed::from_ratio(1, 5).value();
    units::LandCompanyMember member;
    member.type = "synthetic-" + std::to_string(body) + "-member"; member.kind = units::LandObjectKind::infantry;
    member.create_team = !direct; member.movement_class = "walker"; member.max_speed = whole(40); member.locomotor = "synthetic-walking";
    company.company.members.push_back(member);
    company.members.push_back({body, {whole(40), whole(120), whole(150), whole(2), whole(1), false,
        units::LandCollisionGroup::infantry}, 0, {}, {}, {}});
    content.land.companies.push_back(std::move(company));
}

Spawner row(const std::int64_t quantity, const bool packs, const Fixed chance) {
    Spawner result;
    result.type = spawner_type; result.units = {creature_company}; result.quantity = quantity; result.delay_frames = 60;
    result.radius = whole(40); result.chance = chance; result.leash = whole(150); result.packs = packs;
    return result;
}

TacticalContent content(const std::optional<Spawner>& spawner) {
    TacticalContent result;
    result.domain = BattleDomain::land;
    result.land_terrain = make_field(std::vector<std::string>(64, std::string(64, '.'))).terrain;
    result.land.clear_bit = clear;
    result.land.contacts = {4096, 1, Fixed::from_ratio(1, 3).value(), whole(1)};
    DamageRules rules;
    rules.shield_recharge_frames = 30; rules.damage_types = 1; rules.armor_types = 1; rules.armor_mods = {whole(1)};
    result.durability.damage = rules;
    add_body(result, gunner_company, gunner, false);
    add_body(result, creature_company, creature, true);
    add_body(result, civilian_company, civilian, false);
    add_body(result, beast_company, beast, true);
    result.combat.pad_neutral_factions = {neutral_faction};
    if (spawner) {
        DurabilityProfile health;
        health.type_id = spawner_type; health.max_hull = whole(12); health.armor_type = 0; health.allow_diminishing_firepower = false;
        result.durability.profiles.push_back(health);
        result.land.point_objects = {spawner_type};
        result.land.indigenous_spawners = {*spawner};
    }
    return result;
}

TacticalSetup setup(const std::vector<sim::math::Vec2>& spawners, const bool fighters = false) {
    TacticalSetup result;
    result.domain = BattleDomain::land;
    result.seed = 3231;
    result.content_identity[0] = 31;
    result.players = {{player, 1, 1, player_flag_commandable}, {wild, 3, 3, 0}, {townsfolk, 4, neutral_faction, 0}};
    sim::EntityId next = 1;
    UnitState own; own.entity_id = next++; own.type_id = gunner_company; own.owner = player;
    own.position = fighters ? sim::math::Vec3{whole(300), whole(300), {}} : sim::math::Vec3{whole(1200), whole(1200), {}};
    result.units.push_back(own);
    if (fighters) {
        UnitState beast; beast.entity_id = next++; beast.type_id = creature_company; beast.owner = wild;
        beast.position = {whole(380), whole(300), {}};
        UnitState passer; passer.entity_id = next++; passer.type_id = civilian_company; passer.owner = townsfolk;
        passer.position = {whole(300), whole(380), {}};
        result.units.push_back(beast);
        result.units.push_back(passer);
    }
    for (const auto& at : spawners) {
        UnitState house; house.entity_id = next++; house.type_id = spawner_type; house.owner = wild;
        house.position = {at.x, at.y, {}};
        result.units.push_back(house);
    }
    return result;
}

std::vector<UnitState> creatures(const TacticalSession& session) {
    std::vector<UnitState> result;
    for (const auto& unit : session.units()) if (unit.type_id == creature) result.push_back(unit);
    return result;
}

std::vector<std::string> run(TacticalSession& session, const sim::PartitionExecutor& executor, const unsigned frames) {
    std::vector<std::string> hashes;
    for (unsigned i = 0; i < frames; ++i) hashes.push_back(take(session.step(executor)).state_sha256);
    return hashes;
}

std::uint64_t sequence = 1;
void kill(TacticalSession& session, const sim::EntityId unit) {
    must(session.submit({{session.completed_tick(), player, sequence++}, {unit}, DamagePayload{whole(100)}}));
}

// WLEN-50: a spawner is visited every 30 frames, the first time 0 to 29 frames after its creation.
constexpr unsigned visit_interval = 30;

// Steps through the first visit, so that the next one is the last of the following visit_interval frames.
void run_first_visit(TacticalSession& session, const sim::PartitionExecutor& executor) {
    for (unsigned i = 0; i < visit_interval && creatures(session).empty(); ++i) run(session, executor, 1);
}

// After whole visit intervals: the dead stay away and `left` creatures remain in every frame before the next visit, and that
// visit's own frame fills the spawner up to `full`. A replacement can come in the frame after a death, so the dead are told by
// their ids and not by the count alone.
void expect_refill(TacticalSession& session, const sim::PartitionExecutor& executor, const std::vector<sim::EntityId>& dead,
    const std::size_t left, const std::size_t full, const std::string& label) {
    for (unsigned frame = 1; frame <= visit_interval; ++frame) {
        run(session, executor, 1);
        const auto now = creatures(session);
        const auto at_frame = ", frame " + std::to_string(frame) + " after the death";
        expect(std::none_of(now.begin(), now.end(), [&](const UnitState& unit) {
            return std::find(dead.begin(), dead.end(), unit.entity_id) != dead.end();
        }), label + ": the killed leave the battle" + at_frame);
        const auto wanted = frame < visit_interval ? left : full;
        expect(now.size() == wanted, label + ": " + std::to_string(wanted) + " creatures expected, "
            + std::to_string(now.size()) + " found" + at_frame);
    }
}

Fixed planar(const sim::math::Vec3& a, const sim::math::Vec3& b) { return distance({a.x, a.y}, {b.x, b.y}); }

// WGT-105 individual mode: the missing number is created on a due visit; a full spawner creates nothing; a loss is replaced
// at the next visit once the delay since the last creation has passed. Each individual has the spawner's owner and stands near it.
void individuals() {
    const platform::ThreadWorkerAdapter serial(1);
    const auto rules = content(row(3, false, whole(1)));
    const auto start = setup({at(300, 300)});
    auto session = take(TacticalSession::create(start, rules));
    run_first_visit(session, serial);
    auto made = creatures(session);
    const auto house = start.units.back().position;
    expect(made.size() == 3, "WGT-105: the first due visit creates the quantity");
    if (made.size() != 3) return;
    expect(std::all_of(made.begin(), made.end(), [&](const UnitState& unit) {
        return unit.owner == wild && planar(unit.position, house) <= whole(90);
    }), "WGT-104: each individual takes the spawner's owner and stands in its radius square");
    run(session, serial, 4 * visit_interval);
    expect(creatures(session).size() == 3, "WGT-105: a full spawner creates no more");
    kill(session, made.front().entity_id);
    expect_refill(session, serial, {made.front().entity_id}, 2, 3, "WGT-105: the next due visit replaces the loss");
}

// WGT-105/106 pack mode: the pack stands around its first member; one survivor blocks a new pack, all dead admits one.
void packs() {
    const platform::ThreadWorkerAdapter serial(1);
    const auto rules = content(row(4, true, whole(1)));
    auto session = take(TacticalSession::create(setup({at(300, 300)}), rules));
    run_first_visit(session, serial);
    auto made = creatures(session);
    expect(made.size() == 4, "WGT-106: a pack has the quantity of members");
    if (made.size() != 4) return;
    expect(std::all_of(made.begin() + 1, made.end(), [&](const UnitState& unit) {
        return planar(unit.position, made.front().position) <= whole(100);
    }), "WGT-106: the members stand around the first one");
    for (std::size_t i = 0; i + 1 < made.size(); ++i) kill(session, made[i].entity_id);
    run(session, serial, 5 * visit_interval);
    expect(creatures(session).size() == 1, "WGT-105: one survivor blocks a new pack");
    std::vector<sim::EntityId> dead;
    for (const auto& unit : made) dead.push_back(unit.entity_id);
    kill(session, made.back().entity_id);
    expect_refill(session, serial, dead, 0, 4, "WGT-105: with none left the next due visit makes a new pack");
}

// WGT-107: the share is drawn over the spawners of the type; above one it is a percentage, a negative chance enables none.
void shares() {
    const platform::ThreadWorkerAdapter serial(1);
    const std::vector<sim::math::Vec2> houses{at(300, 300), at(600, 300), at(300, 600), at(600, 600)};
    const auto count = [&](const Fixed chance) {
        auto session = take(TacticalSession::create(setup(houses), content(row(1, false, chance))));
        run(session, serial, 35);
        return creatures(session).size();
    };
    expect(count(whole(1)) == 4, "WGT-107: chance 1 enables every spawner");
    expect(count(Fixed::from_ratio(1, 2).value()) == 2, "WGT-107: chance 0.5 enables half of them");
    expect(count(Fixed::from_ratio(3, 4).value()) == 3, "WGT-107: chance 0.75 enables three");
    expect(count(whole(50)) == 2, "WGT-107: chance 50 reads as 50 percent");
    expect(count(whole(0)) == 0, "WGT-107: chance 0 enables none");
    expect(count(whole(-1)) == 0, "WGT-107: a negative chance enables none");
}

// A destroyed spawner stops replenishing.
void destroyed() {
    const platform::ThreadWorkerAdapter serial(1);
    const auto start = setup({at(300, 300)});
    auto session = take(TacticalSession::create(start, content(row(2, false, whole(1)))));
    run(session, serial, 35);
    const auto made = creatures(session);
    expect(made.size() == 2, "two individuals before the spawner falls");
    for (const auto& unit : made) kill(session, unit.entity_id);
    kill(session, start.units.back().entity_id);
    run(session, serial, 150);
    expect(creatures(session).empty() && !session.unit_state(start.units.back().entity_id), "WGT-104: a destroyed spawner creates nothing");
}

// WLEN-46/47: a spawned individual wanders around its spawner. Each walk heads into the disc of its allowed distance, or to a point
// 50 to 400 units away along that direction; a type that can stop starts fewer walks.
void wander_home() {
    const platform::ThreadWorkerAdapter serial(1);
    const auto start = setup({at(600, 600)});
    const auto house = start.units.back().position;
    const auto walks = [&](const bool can_stop) {
        auto rules = content(row(1, false, whole(1)));
        rules.land.wanderers = {{creature, {can_stop}}};
        auto session = take(TacticalSession::create(start, rules));
        std::size_t count = 0;
        bool inside = true;
        std::uint64_t issued = 0;
        std::optional<sim::math::Vec3> before;
        for (int frame = 0; frame < 900; ++frame) {
            run(session, serial, 1);
            const auto made = creatures(session);
            if (made.size() != 1) continue;
            const auto& unit = made.front();
            if (unit.order.kind == OrderKind::move && unit.order.issued_tick != issued && before) {
                ++count;
                issued = unit.order.issued_tick;
                const auto away = planar(unit.order.destination, *before);
                inside = inside && (planar(unit.order.destination, house) <= whole(150) || (away >= whole(49) && away <= whole(401)));
            }
            before = unit.position;
        }
        expect(inside, "WLEN-47: each walk heads into the spawner's disc or 50 to 400 units along that direction");
        return count;
    };
    const auto restless = walks(false), calm = walks(true);
    expect(restless >= 3, "WLEN-46: an idle individual that cannot stop walks again and again");
    expect(calm < restless, "WLEN-46/52: a type that can stop starts fewer walks");
}

// WLEN-48: a death explosion with the EXPLOSION behaviour sends a unit with the indigenous behaviour within 500 units to the point
// 550 units from it along the line through the unit; a civilian without the behaviour stays.
void explosion_flight() {
    const platform::ThreadWorkerAdapter serial(1);
    auto rules = content(std::nullopt);
    rules.land.wanderers = {{beast, {true}}};
    rules.land.death_blasts = {{creature, {1, {0}}}};
    auto start = setup({});
    auto next = start.units.back().entity_id + 1;
    const auto place = [&](const TypeId type, const sim::math::Vec2 spot) {
        UnitState unit; unit.entity_id = next++; unit.type_id = type; unit.owner = townsfolk; unit.position = {spot.x, spot.y, {}};
        start.units.push_back(unit);
    };
    place(creature_company, at(400, 400));
    place(beast_company, at(600, 500));
    place(civilian_company, at(400, 300));
    auto session = take(TacticalSession::create(start, rules));
    run(session, serial, 40);
    const auto find = [&](const TypeId type) {
        for (const auto& unit : session.units()) if (unit.type_id == type) return unit;
        throw std::runtime_error("a unit of the scene is missing");
    };
    const auto exploder = find(creature);
    const auto quiet = find(civilian).order;
    kill(session, exploder.entity_id);
    run(session, serial, 2);
    const auto fled = find(beast).order;
    const auto from = planar(fled.destination, exploder.position);
    expect(fled.kind == OrderKind::move && from >= whole(549) && from <= whole(551),
        "WLEN-48: the unit flees to 550 units from the explosion");
    const auto stayed = find(civilian).order;
    expect(stayed.kind == quiet.kind && stayed.issued_tick == quiet.issued_tick, "WLEN-48/49: a civilian without the behaviour stays");
}

// The spawner and wandering services are deterministic across worker counts and order, restore from a checkpoint and replay.
void determinism() {
    auto rules = content(row(3, true, Fixed::from_ratio(1, 2).value()));
    rules.land.wanderers = {{creature, {true}}};
    const auto start = setup({at(300, 300), at(700, 300), at(300, 700)});
    const auto play = [&](const sim::PartitionExecutor& executor, const bool resume) {
        sequence = 1;
        auto session = take(TacticalSession::create(start, rules));
        auto hashes = run(session, executor, 40);
        const auto made = creatures(session);
        if (!made.empty()) kill(session, made.front().entity_id);
        if (resume) {
            const auto saved = take(checkpoint::save_tactical_checkpoint(session, session.pending_commands(),
                checkpoint::default_seats(session.record().setup), checkpoint::tactical_identities(start.content_identity)));
            auto loaded = take(checkpoint::load_tactical_checkpoint(saved, checkpoint::tactical_identities(start.content_identity),
                [&rules](const TacticalReplay& replay) { return TacticalSession::from_replay(replay, rules); }, executor));
            expect(loaded.work.resimulated_ticks == 0, "the spawner state restores without resimulation");
            session = std::move(loaded.session);
        }
        for (int round = 0; round < 3; ++round) {
            const auto more = run(session, executor, 60);
            hashes.insert(hashes.end(), more.begin(), more.end());
            for (const auto& unit : creatures(session)) kill(session, unit.entity_id);
        }
        const auto more = run(session, executor, 120);
        hashes.insert(hashes.end(), more.begin(), more.end());
        return std::pair{hashes, std::move(session)};
    };
    const platform::ThreadWorkerAdapter serial(1);
    auto [base, session] = play(serial, false);
    expect(!creatures(session).empty(), "the deterministic run creates individuals");
    for (const unsigned workers : {2U, 4U, 8U}) {
        const platform::ThreadWorkerAdapter threads(workers);
        expect(play(threads, false).first == base, "the spawner service matches across worker counts");
    }
    const test_support::ReverseOrderExecutor reverse(4);
    expect(play(reverse, false).first == base, "the spawner service ignores partition order");
    expect(play(serial, true).first == base, "a restored spawner continues identically");
    const auto bytes = take(write_replay(session.record()));
    const auto replay = take(parse_replay(bytes));
    expect(take(platform::headless_tick_hashes(replay, rules)) == base, "the replay reproduces every hash");
}

// WLEN-49: a creature of the hostile team fights the player's unit unordered; the neutral civilian is attacked by neither.
void hostile_creature() {
    const platform::ThreadWorkerAdapter serial(1);
    auto session = take(TacticalSession::create(setup({}, true), content(std::nullopt)));
    run(session, serial, 240);
    const auto body = [&](const TypeId type) -> std::optional<DurabilityState> {
        for (const auto& unit : session.units()) if (unit.type_id == type) return session.durability_state(unit.entity_id);
        return std::nullopt;
    };
    const auto own = body(gunner), beast = body(creature), passer = body(civilian);
    expect(!own || own->hull < whole(12), "WLEN-49: the hostile creature attacks the player's unit");
    expect(!beast || beast->hull < whole(12), "WLEN-49: the player's unit answers the creature");
    expect(passer && passer->hull == whole(12), "WLEN-49: nobody attacks the neutral civilian");
}

} // namespace

int main() {
    try {
        individuals();
        packs();
        shares();
        destroyed();
        wander_home();
        explosion_flight();
        determinism();
        hostile_creature();
    } catch (const std::exception& error) {
        std::cerr << "land indigenous tests: " << error.what() << '\n';
        return 1;
    }
    return checks.finish();
}
