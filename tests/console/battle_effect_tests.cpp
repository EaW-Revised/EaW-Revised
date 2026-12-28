// DC-6 (#8373): what the phase 1 battle commands do to a battle with content: `money` credits a ledger, `spawn` creates
// units, `kill` destroys one (damage) or removes it (-silent), `reveal` is accepted, and a creation the factory cannot make is
// a rejection that never ends the battle.
#include "../replay/ability_fixtures.hpp"
#include "eawr/presentation/console/battle.hpp"

#include <algorithm>
#include <array>
#include <functional>
#include <map>

namespace ability_tests { eawr::testing::Checker local_checker; }

namespace {

using namespace ability_tests;
namespace console = eawr::presentation::console;

struct Counter final : console::SequenceSource {
    std::uint64_t next(const tactical::PlayerId issuer) override { return sequences[issuer]++; }
    std::map<tactical::PlayerId, std::uint64_t> sequences;
};

// A squadron of 70 craft: over the 64 objects one creation may hold. And an upgrade object the factory refuses (a level-up).
constexpr tactical::TypeId big_craft = 40, big_squadron = 41, pair_squadron = 42, upgrade_type = 50;

tactical::MotionTable content_motion() {
    auto table = motion();
    tactical::CraftProfile craft;
    craft.type_id = big_craft;
    craft.max_speed = units(1);
    craft.rate_of_turn = units(1);
    craft.thrust = units(1);
    table.squadrons.craft.push_back(craft);
    tactical::SquadronProfile squadron;
    squadron.type_id = big_squadron;
    squadron.members.assign(70, big_craft);
    squadron.offsets.assign(70, math::Vec3{});
    squadron.max_squad_size = 10;
    table.squadrons.squadrons.push_back(squadron);
    tactical::SquadronProfile pair;
    pair.type_id = pair_squadron;
    pair.members.assign(2, big_craft);
    pair.offsets.assign(2, math::Vec3{});
    pair.max_squad_size = 2;
    table.squadrons.squadrons.push_back(pair);
    return table;
}

tactical::EconomyRules economy_rules(const bool both_ledgers) {
    tactical::EconomyRules economy;
    tactical::UpgradeProfile upgrade;
    upgrade.type = upgrade_type;
    upgrade.level_up = true;
    economy.upgrades.push_back(upgrade);
    economy.players = {{1, {}, 0, true}};
    if (both_ledgers) economy.players.push_back({2, {}, 0, true});
    economy.footprints = {tactical::FootprintProfile{corvette_type, std::nullopt, Fixed{}},
        tactical::FootprintProfile{big_squadron, std::nullopt, Fixed{}}};
    return economy;
}

struct Battle {
    tactical::TacticalSession session;
    Counter counter;
    std::vector<tactical::Event> events;
    std::vector<eawr::sim::EntityId> selection{2};

    console::BattleFacts facts() {
        console::BattleFacts value;
        value.me = 1;
        value.players = {{1, "FACTION_A", true}, {2, "FACTION_B", true}};
        value.types = {{corvette_type, "CORVETTE", true}, {plain_type, "PLAIN", true}, {big_squadron, "BIGSQUAD", true},
            {upgrade_type, "UPGRADE", true}, {pair_squadron, "PAIRSQUAD", true}, {big_craft, "CRAFT", true}};
        for (const auto& unit : session.units()) value.units.push_back({unit.entity_id, "SHIP"});
        value.selection = selection;
        value.cursor = at(500, 500);
        value.tick = session.completed_tick();
        value.permitted = true;
        value.sequences = &counter;
        return value;
    }
    // Runs one console line, submits what it queued and steps one tick; the events of that tick are kept.
    console::BattleResult run(const std::string& line) {
        auto result = console::execute_battle_line(line, facts());
        for (const auto& command : result.commands) expect(static_cast<bool>(session.submit(command)), "a console command submits: " + line);
        auto stepped = session.step(eawr::sim::InlineExecutor{});
        expect(static_cast<bool>(stepped), "the battle keeps stepping after: " + line);
        if (stepped) for (const auto& event : stepped.value().snapshot->events()) events.push_back(event);
        return result;
    }
    [[nodiscard]] Fixed credits(const tactical::PlayerId player) const {
        for (const auto& ledger : session.ledgers()) if (ledger.player == player) return ledger.credits;
        return Fixed{};
    }
    [[nodiscard]] bool has(const eawr::sim::EntityId id) const {
        const auto units = session.units();
        return std::any_of(units.begin(), units.end(), [id](const auto& unit) { return unit.entity_id == id; });
    }
    [[nodiscard]] std::size_t count_rejected(const tactical::RejectReason reason) const {
        return static_cast<std::size_t>(std::count_if(events.begin(), events.end(), [reason](const auto& event) {
            return event.kind == tactical::EventKind::order_rejected && event.reason == reason;
        }));
    }
};

std::optional<Battle> battle(const bool both_ledgers, const std::function<void(tactical::TacticalSetup&)>& extend = {}) {
    auto world = setup();
    world.debug_permitted = true;
    if (extend) extend(world);
    auto created = tactical::TacticalSession::create(world, {}, durability(), content_motion(), std::nullopt, {}, {}, {}, economy_rules(both_ledgers));
    expect(static_cast<bool>(created), "the content battle creates: " + (created ? std::string() : created.error().message));
    if (!created) return std::nullopt;
    return Battle{std::move(created).value(), {}, {}};
}

void test_effects() {
    auto fixture = battle(true);
    if (!fixture) return;
    auto& game = *fixture;
    const auto before = game.credits(1);
    game.run("money 5000");
    expect(game.credits(1).raw() == before.raw() + units(5000).raw(), "money credits the issuer's ledger by the amount");
    const auto other = game.credits(2);
    game.run("money 700 FACTION_B");
    expect(game.credits(2).raw() == other.raw() + units(700).raw() && game.credits(1).raw() == before.raw() + units(5000).raw(),
        "money to another faction credits that faction only");
    // A negative amount takes credits away from the named player only, and a balance never goes below zero.
    game.run("money -200 FACTION_B");
    expect(game.credits(2).raw() == other.raw() + units(500).raw() && game.credits(1).raw() == before.raw() + units(5000).raw(),
        "a negative money for another faction debits that faction only");
    game.run("money -1000000 FACTION_B");
    expect(game.credits(2).raw() == 0 && game.credits(1).raw() == before.raw() + units(5000).raw(), "a debit stops at an empty ledger");
    game.run("money -300 me");
    expect(game.credits(1).raw() == before.raw() + units(4700).raw(), "a negative money for yourself debits your own ledger");

    const auto ships = game.session.units().size();
    game.run("spawn CORVETTE 3 me 900 900");
    expect(game.session.units().size() == ships + 3, "spawn creates the requested number of units");
    const auto made = game.session.script_references();
    expect(made.size() == 3, "each created unit carries its own script reference");
    for (const auto& [reference, id] : made) {
        const auto state = game.session.unit_state(id);
        expect(state && state->type_id == corvette_type && state->owner == 1, "a created unit has the named type and owner");
        static_cast<void>(reference);
    }
    game.run("spawn CORVETTE 1 FACTION_B cursor");
    expect(game.session.units().size() == ships + 4, "spawn at the cursor for another faction");
    const auto newest = game.session.script_references().back();
    const auto enemy = game.session.unit_state(newest.second);
    expect(enemy && enemy->owner == 2, "the created unit belongs to the named faction");

    expect(game.has(3), "the enemy ship stands before kill");
    game.run("kill 3");
    expect(!game.has(3), "kill destroys an enemy unit with damage far beyond its hull");
    expect(game.has(1) && game.has(2), "kill touches only the named unit");
    game.run("kill 2 -silent");
    expect(!game.has(2), "kill -silent removes the unit");
    game.run("reveal");
    game.run("reveal FACTION_B");
    expect(game.count_rejected(tactical::RejectReason::no_economy) == 0, "reveal and the earlier commands were not rejected");
    const auto use = game.session.debug_use();
    expect(use.count == 13 && use.last_opcode == 21, "every executed console command (the spawn of three is three) is counted as a cheat");
}

// Owner 12-02: `kill` must act on every selected unit, not the first (the live battle: select several, kill, count).
void test_kill_takes_every_selected_unit() {
    for (const bool silent : {false, true}) {
        auto fixture = battle(true);
        if (!fixture) return;
        auto& game = *fixture;
        game.run("spawn CORVETTE 5 me 900 900");
        std::vector<eawr::sim::EntityId> made;
        for (const auto& reference : game.session.script_references()) made.push_back(reference.second);
        expect(made.size() == 5, "five units are made for the selection");
        game.selection = made;
        game.run(silent ? "kill -silent" : "kill");
        std::size_t left = 0;
        for (const auto id : made) left += game.has(id) ? 1U : 0U;
        expect(left == 0, std::string(silent ? "kill -silent" : "kill") + " takes every selected unit: " + std::to_string(left) + " of 5 left");
    }
}

void test_creation_that_cannot_be_made() {
    // A type the factory has no footprint for: the console offers it (the host filter is not trusted), the battle rejects it.
    auto fixture = battle(true);
    if (!fixture) return;
    auto& game = *fixture;
    const auto ships = game.session.units().size();
    const auto before = game.session.completed_tick();
    game.run("spawn PLAIN");
    expect(game.session.units().size() == ships && game.count_rejected(tactical::RejectReason::cannot_produce) == 1,
        "a creation of an object the factory cannot make is rejected and creates nothing");
    expect(game.session.completed_tick() == before + 1, "the battle stepped on");
    game.run("spawn CORVETTE 2 me 1 1");
    expect(game.session.units().size() == ships + 2, "and the next creation still works");

    // A squadron over the 64 objects a creation may hold, and an upgrade the factory refuses: rejections, and the battle goes on.
    const auto rejected = game.count_rejected(tactical::RejectReason::cannot_produce);
    game.run("spawn BIGSQUAD");
    expect(game.session.units().size() == ships + 2 && game.count_rejected(tactical::RejectReason::cannot_produce) == rejected + 1,
        "a creation over the reference block is rejected before anything is staged");
    game.run("spawn UPGRADE");
    expect(game.session.units().size() == ships + 2 && game.count_rejected(tactical::RejectReason::cannot_produce) == rejected + 2,
        "an upgrade object the factory refuses is rejected");
    game.run("spawn CORVETTE 1 me 2 2");
    expect(game.session.units().size() == ships + 3, "and the next creation still works");

    // DC-7 #8374: the cheat announcement follows the execution's own result. The refused and accepted spawns above are records
    // with their result kept when each tick committed, so asking long after (many ticks later) still sees the refused ones as
    // refused (nothing is read back from a tick's events).
    const auto flags = [&] {
        std::string out;
        for (const auto& record : game.session.debug_use_records(0)) out += record.accepted ? 'A' : 'R';
        return out;
    }();
    expect(!flags.empty() && flags.front() == 'R' && flags.back() == 'A'
        && static_cast<std::size_t>(std::count(flags.begin(), flags.end(), 'R')) == game.count_rejected(tactical::RejectReason::cannot_produce),
        "the records say which spawns the execution refused (one R per rejection event): " + flags);
    for (int tick = 0; tick < 80; ++tick) expect(static_cast<bool>(game.session.step(eawr::sim::InlineExecutor{})), "the battle steps on while presentation is away");
    const auto later = [&] {
        std::string out;
        for (const auto& record : game.session.debug_use_records(0)) out += record.accepted ? 'A' : 'R';
        return out;
    }();
    expect(later == flags, "the refused commands stay refused after their snapshots are gone: " + later);

    // A debug creation needs its owner to be a player of the battle, not a credit ledger (a campaign battle keeps none): a faction
    // without a ledger can own one.
    auto lone = battle(false);
    if (!lone) return;
    const auto lone_ships = lone->session.units().size();
    lone->run("spawn CORVETTE 1 FACTION_B 5 5");
    expect(lone->session.units().size() == lone_ships + 1 && lone->count_rejected(tactical::RejectReason::cannot_produce) == 0,
        "a creation for a faction with no ledger is made");
    lone->run("spawn CORVETTE 1 me 5 5");
    expect(lone->session.units().size() == lone_ships + 2, "the battle goes on");
    // Credits for a faction without a ledger are a rejection, not an error either.
    lone->run("money 100 FACTION_B");
    expect(lone->count_rejected(tactical::RejectReason::no_economy) == 1, "money for a faction with no ledger is rejected");
}


// Retail batch B, the verbs that decide or remove: the session picks the targets itself (in ascending unit id), so a `remove` or
// a `victory` never depends on what the console's player can see.
void test_remove_victory_endbattle() {
    {
        auto fixture = battle(true);
        if (!fixture) return;
        auto& game = *fixture;
        game.run("spawn CORVETTE 1 FACTION_B 900 900");
        const auto spawned = game.session.script_references().back().second;
        game.run("remove CORVETTE");
        expect(!game.has(1) && game.has(spawned) && game.has(2) && game.has(3), "remove takes the first object of the type, one per command, any owner");
        game.run("remove CORVETTE");
        expect(!game.has(spawned) && game.has(2) && game.has(3), "the next remove takes the next one, whoever owns it");
        const auto ships = game.session.units().size();
        game.run("remove CORVETTE");
        expect(game.session.units().size() == ships && game.count_rejected(tactical::RejectReason::unit_not_live) == 0,
            "remove of a type nothing is left of changes nothing");
        game.run("remove PLAIN");
        expect(!game.has(3) && game.has(2), "an enemy object is removed the same way");
        expect(!game.session.outcome(), "removing objects decides no battle");
        expect(game.session.debug_use().count == 5 && game.session.debug_use().last_opcode == 57, "every console command (the spawn and four removes) is counted as a cheat, the last one opcode 57");
    }
    {
        auto fixture = battle(true);
        if (!fixture) return;
        auto& game = *fixture;
        game.run("victory FACTION_A");
        const auto& outcome = game.session.outcome();
        expect(outcome && outcome->winner == 1 && outcome->decided_tick == outcome->end_tick, "victory decides the battle for the faction at once");
        expect(!game.has(3) && game.has(1) && game.has(2), "victory removes every object hostile to the faction and keeps its own");
        game.run("victory FACTION_B");
        expect(game.session.outcome() && game.session.outcome()->winner == 1, "a battle that has ended keeps its result");
    }
    {
        auto fixture = battle(true);
        if (!fixture) return;
        auto& game = *fixture;
        game.run("endbattle FACTION_B");
        const auto& outcome = game.session.outcome();
        expect(outcome && outcome->winner == 2 && outcome->end_tick == outcome->decided_tick, "endbattle decides the battle at once");
        expect(game.has(1) && game.has(2) && game.has(3), "endbattle removes nothing");
    }
}

// The units a removal takes with it: a squadron container with its craft, a carrier with its passengers, the last craft of a squadron
// with its container; the first object of the ORIGINAL type, a deployed variant included; `victory` clears all of it.
void test_remove_squadrons_carriers_variants() {
    const auto units_of = [](Battle& game, const tactical::PlayerId owner) {
        std::size_t count = 0;
        for (const auto& unit : game.session.units()) count += unit.owner == owner ? 1U : 0U;
        return count;
    };
    const auto squadron_setup = [](tactical::TacticalSetup& world) {
        world.units.push_back({20, pair_squadron, 2, at(3000, 3000), math::identity_quat(), {}});
        world.units.push_back({21, big_craft, 2, at(3000, 3000), math::identity_quat(), {}});
        world.units.push_back({22, big_craft, 2, at(3010, 3000), math::identity_quat(), {}});
        world.squadrons = {{20, {21, 22}}};
    };
    {
        auto fixture = battle(true, squadron_setup);
        if (!fixture) return;
        auto& game = *fixture;
        game.run("remove PAIRSQUAD");
        expect(!game.has(20) && !game.has(21) && !game.has(22) && game.has(3) && game.has(1) && game.has(2),
            "removing a squadron takes the container and every craft with it, and nothing else");
        expect(game.session.squadrons().empty(), "the squadron is gone from the battle");
        expect(game.session.completed_tick() > 0 && !game.session.outcome(), "the battle goes on, undecided");
    }
    {
        auto fixture = battle(true, squadron_setup);
        if (!fixture) return;
        auto& game = *fixture;
        game.run("remove CRAFT");
        expect(!game.has(21) && game.has(22) && game.has(20), "removing a craft takes that craft only");
        game.run("remove CRAFT");
        expect(!game.has(22) && !game.has(20) && game.session.squadrons().empty(), "the last craft of a squadron takes its container with it");
        expect(game.session.debug_use().count == 2, "each removal is one console command");
    }
    {
        auto fixture = battle(true, [](tactical::TacticalSetup& world) {
            world.first_free_entity_id = 1000; // a carried identity must lie below the first free one
            auto& carrier = world.units.back();
            tactical::CarriedObject passenger;
            passenger.entity_id = 31;
            passenger.type_id = corvette_type;
            expect(tactical::contain_object(carrier, passenger, false), "the carrier takes its passenger");
        });
        if (!fixture) return;
        auto& game = *fixture;
        game.run("remove PLAIN");
        expect(!game.has(3), "a loaded carrier is removed (with its passengers), not passed over");
        expect(game.has(1) && game.has(2), "and nothing else");
    }
    {
        auto fixture = battle(true, [&](tactical::TacticalSetup& world) {
            squadron_setup(world);
            world.first_free_entity_id = 1000;
            auto& carrier = world.units[2];
            tactical::CarriedObject passenger;
            passenger.entity_id = 31;
            passenger.type_id = corvette_type;
            expect(tactical::contain_object(carrier, passenger, false), "the enemy carrier takes its passenger");
        });
        if (!fixture) return;
        auto& game = *fixture;
        game.run("victory FACTION_A");
        expect(units_of(game, 2) == 0 && units_of(game, 1) == 2, "victory removes every enemy: squadron container and craft, loaded carrier");
        expect(game.session.outcome() && game.session.outcome()->winner == 1, "and decides the battle for the faction");
    }
    {
        // A variant: its current type is another one, its original (purchase) type the one `remove` names.
        auto fixture = battle(true, [](tactical::TacticalSetup& world) {
            world.first_free_entity_id = 1000; // a purchase identity is only valid in a setup that counts identities
            world.units.push_back({40, plain_type, 2, at(3000, 3000), math::identity_quat(), {}});
            world.units.back().purchase_type = big_craft;
        });
        if (!fixture) return;
        auto& game = *fixture;
        game.run("remove PLAIN");
        expect(!game.has(3) && game.has(40), "remove names the original type, not the current one: a plain object goes, the variant stays");
        game.run("remove CRAFT");
        expect(!game.has(40), "and the variant goes with its original type's name");
    }
}

// Both switches flip INSIDE the session, in command order: two presses before the next tick are the original state again, and a
// switch the console left on or off is never read back from a snapshot.
void test_switches_flip_in_the_session() {
    auto fixture = battle(true);
    if (!fixture) return;
    auto& game = *fixture;
    const auto press = [&](const std::string& line) {
        auto result = console::execute_battle_line(line, game.facts());
        for (const auto& command : result.commands) expect(static_cast<bool>(game.session.submit(command)), "a press submits: " + line);
        return result;
    };
    press("damage");
    press("damage");
    press("ceasefire");
    press("ceasefire");
    press("ceasefire");
    expect(static_cast<bool>(game.session.step(eawr::sim::InlineExecutor{})), "the two presses step");
    expect(!game.session.debug_use().objects_off && game.session.debug_use().cease_fire,
        "two damage presses in one tick are back to damage on; three ceasefire presses are on");
    game.run("damage");
    expect(game.session.debug_use().objects_off, "a press with no word flips damage off");
    game.run("kill 3");
    expect(game.has(3), "with damage off even a scripted lethal hit (Take_Damage) takes nothing");
    game.run("damage");
    expect(!game.session.debug_use().objects_off, "the next press flips it back on");
    game.run("kill 3");
    expect(!game.has(3), "and the same hit then destroys");
}

// The two battle-wide switches against a real firefight: CeaseFire holds every weapon (and releasing it lets them fire again),
// ObjectsDamaged off lets the shots fly and leaves the target's hull alone; every outcome agrees at 1/2/4/8 workers.
void test_switches_in_combat() {
    struct Result { std::vector<std::string> hashes; unsigned shots_before{}, shots_after{}; Fixed hull{}; bool off{}, held{}; };
    const auto fire = [](const unsigned scenario, const unsigned workers) {
        Result result;
        auto health = durability();
        for (auto& row : health.profiles) { row.max_shields = {}; row.shield_refresh = {}; row.hardpoints.clear(); }
        tactical::CombatProfile shooter;
        shooter.type_id = corvette_type; shooter.max_attack_distance = units(1200);
        tactical::WeaponProfile weapon;
        weapon.range = units(700); weapon.pulse_count = 1; weapon.hardpoint = 0;
        weapon.cone_width = units(175); weapon.cone_height = units(160);
        weapon.opportunity_when_idle = true; weapon.opportunity_when_targeting = true;
        weapon.shot = tactical::ShotProfile{units(10), 0, units(25), units(1500), true, true, {}};
        shooter.weapons = {weapon};
        tactical::CombatProfile target;
        target.type_id = frigate_type;
        target.collision = tactical::CollisionBox{at(-10, -10, -10), at(10, 10, 10)};
        tactical::CombatTable combat; combat.profiles = {shooter, target};
        auto initial = setup();
        initial.debug_permitted = true;
        initial.units = {{1, corvette_type, 1, at(0, 0), math::identity_quat(), {}},
            {2, frigate_type, 2, at(500, 0), math::identity_quat(), {}}};
        const std::vector<tactical::SensorProfile> sensors{{corvette_type, units(1500)}, {frigate_type, units(1500)}};
        auto created = tactical::TacticalSession::create(initial, sensors, health, {}, std::nullopt, combat);
        expect(static_cast<bool>(created), "battle switches: fixture creates");
        if (!created) return result;
        auto world = std::move(created).value();
        const auto cheat = [](const std::uint64_t tick, const std::uint64_t sequence, const tactical::BattleCheatKind kind, const std::uint32_t value) {
            tactical::PlayerCommand command{{tick, 1, sequence}, {}, tactical::BattleCheatPayload{kind, value, 0}};
            command.debug = true;
            return command;
        };
        expect(static_cast<bool>(world.submit(command(0, 1, 0, 1, tactical::AttackPayload{2}))), "battle switches: attack order submits");
        // 0: plain firefight. 1: cease-fire from the start. 2: cease-fire, released at tick 30. 3: damage off from the start.
        if (scenario == 1 || scenario == 2) expect(static_cast<bool>(world.submit(cheat(0, 1, tactical::BattleCheatKind::cease_fire, 1))), "cease-fire submits");
        if (scenario == 2) expect(static_cast<bool>(world.submit(cheat(30, 2, tactical::BattleCheatKind::cease_fire, 0))), "cease-fire release submits");
        if (scenario == 3) expect(static_cast<bool>(world.submit(cheat(0, 1, tactical::BattleCheatKind::objects_damaged, 0))), "damage off submits");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        for (unsigned frame = 0; frame < 90; ++frame) {
            const auto step = world.step(executor);
            expect(static_cast<bool>(step), "battle switches: step succeeds");
            if (!step) break;
            result.hashes.push_back(step.value().state_sha256);
            for (const auto& event : step.value().snapshot->combat_events())
                if (event.kind == tactical::CombatEventKind::weapon_fired) ++(frame < 30 ? result.shots_before : result.shots_after);
        }
        if (const auto state = world.durability_state(2)) result.hull = state->hull;
        result.off = world.debug_use().objects_off;
        result.held = world.debug_use().cease_fire;
        return result;
    };
    std::array<Fixed, 4> hulls{};
    for (const unsigned scenario : {0U, 1U, 2U, 3U}) {
        std::vector<std::string> reference;
        for (const unsigned workers : {1U, 2U, 4U, 8U}) {
            const auto result = fire(scenario, workers);
            const auto shots = result.shots_before + result.shots_after;
            if (scenario == 0) { expect(shots > 0 && !result.off && !result.held, "battle switches: an untouched firefight fires"); hulls[0] = result.hull; }
            if (scenario == 1) expect(shots == 0 && result.held, "CeaseFire holds every weapon");
            if (scenario == 2) expect(result.shots_before == 0 && result.shots_after > 0 && !result.held, "releasing CeaseFire lets the weapons fire again");
            if (scenario == 3) {
                expect(shots > 0 && result.off, "ObjectsDamaged off still lets the shots fly");
                expect(result.hull.raw() == hulls[3].raw() || workers == 1, "damage off leaves the same hull at every worker count");
                hulls[3] = result.hull;
            }
            if (reference.empty()) reference = result.hashes;
            else expect(reference == result.hashes, "battle switches: hashes agree at 1/2/4/8 workers");
        }
    }
    expect(hulls[0].raw() < hulls[3].raw(), "ObjectsDamaged off leaves the target's hull whole where a plain firefight wears it down");
}

// A malformed battle console command never reaches a session: a plain command without the debug wrapper, one that carries
// units, an unknown kind, a toggle that is no 0 or 1 and a winner who is no playing faction are all refused; the replay keeps
// a valid one byte for byte.
void test_battle_cheat_shape_and_replay() {
    auto fixture = battle(true);
    if (!fixture) return;
    auto& game = *fixture;
    const auto make = [](const std::uint64_t sequence, tactical::BattleCheatPayload payload, const bool debug, std::vector<eawr::sim::EntityId> units = {}) {
        tactical::PlayerCommand command{{0, 1, sequence}, std::move(units), payload};
        command.debug = debug;
        return command;
    };
    using Kind = tactical::BattleCheatKind;
    expect(!game.session.submit(make(1, {Kind::cease_fire, 1, 0}, false)), "a battle console command needs the debug wrapper");
    expect(!game.session.submit(make(2, {Kind::cease_fire, 1, 0}, true, {1})), "a battle console command lists no unit");
    expect(!game.session.submit(make(3, {Kind::cease_fire, 3, 0}, true)), "a toggle is 0, 1 or 2 (flip)");
    expect(!game.session.submit(make(4, {static_cast<Kind>(9), 0, 0}, true)), "an unknown kind is refused");
    expect(!game.session.submit(make(5, {Kind::victory, 9, 0}, true)), "a winner must be a playing faction");
    expect(!game.session.submit(make(6, {Kind::remove_type, 0, 0}, true)), "remove names a type");
    expect(!game.session.submit(make(7, {Kind::remove_type, 1, corvette_type}, true)), "remove carries no value");
    expect(static_cast<bool>(game.session.submit(make(8, {Kind::remove_type, 0, corvette_type}, true))), "a valid remove submits");
    expect(static_cast<bool>(game.session.submit(make(9, {Kind::victory, 2, 0}, true))), "a valid victory submits");
    auto stepped = game.session.step(eawr::sim::InlineExecutor{});
    expect(static_cast<bool>(stepped), "the battle steps with them");
    const auto bytes = tactical::write_replay(game.session.record());
    expect(static_cast<bool>(bytes), "the replay with opcode 57 writes");
    if (!bytes) return;
    const auto parsed = tactical::parse_replay(bytes.value());
    expect(static_cast<bool>(parsed), "and parses");
    if (!parsed) return;
    const auto& commands = parsed.value().commands;
    expect(commands.size() == 2 && commands[0].debug && commands[1].debug
        && std::holds_alternative<tactical::BattleCheatPayload>(commands[0].payload)
        && std::get<tactical::BattleCheatPayload>(commands[0].payload) == tactical::BattleCheatPayload{Kind::remove_type, 0, corvette_type}
        && std::get<tactical::BattleCheatPayload>(commands[1].payload) == tactical::BattleCheatPayload{Kind::victory, 2, 0},
        "opcode 57 round-trips through the replay writer and parser");
}

// #9058: with host cheats on, two players can spawn at the same tick and the same sequence, because sequences count per player.
// Both creations have to be made, on any number of workers, and the journal has to play back the same.
void test_two_players_spawn_at_the_same_sequence() {
    std::vector<std::string> reference;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto fixture = battle(true);
        if (!fixture) return;
        auto& game = *fixture;
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto ships = game.session.units().size();
        std::vector<std::uint64_t> identities;
        for (const tactical::PlayerId player : {1U, 2U}) {
            auto facts = game.facts();
            facts.me = player;
            facts.multiplayer = true;
            facts.local_permitted = true;
            const auto result = console::execute_battle_line("spawn CORVETTE 2 me 900 900", facts);
            expect(result.commands.size() == 2 && result.commands.front().key.sequence == 0, "both players spawn from sequence 0");
            for (const auto& command : result.commands) {
                expect(static_cast<bool>(game.session.submit(command)), "a player's spawn submits");
                identities.push_back(std::get<tactical::ScriptCreateObjectPayload>(command.payload).identity);
            }
        }
        expect(std::all_of(identities.begin(), identities.end(), [](const auto id) { return console::is_console_spawn_identity(id); }),
            "every player's reference is marked as the console's");
        const auto play = [&](tactical::TacticalSession& session) {
            std::vector<std::string> hashes;
            for (int tick = 0; tick < 3; ++tick) {
                auto stepped = session.step(executor);
                if (!stepped) { hashes.push_back("error:" + stepped.error().message); break; }
                hashes.push_back(stepped.value().state_sha256);
            }
            return hashes;
        };
        const auto hashes = play(game.session);
        const auto units = game.session.units();
        expect(units.size() == ships + 4 && std::count_if(units.begin(), units.end(), [](const auto& unit) { return unit.owner == 2; }) == 3,
            "both players' spawns are made: " + std::to_string(units.size() - ships) + " of 4");
        if (reference.empty()) reference = hashes;
        expect(hashes == reference, "every worker count gives the same battle");
        const auto bytes = tactical::write_replay(game.session.record());
        const auto parsed = bytes ? tactical::parse_replay(bytes.value()) : tactical::parse_replay({});
        expect(static_cast<bool>(parsed), "the recording parses");
        if (!parsed) return;
        auto replayed = tactical::TacticalSession::from_replay(parsed.value(), {}, durability(), content_motion(), std::nullopt, {}, {}, {},
            economy_rules(true));
        expect(replayed && play(replayed.value()) == hashes, "live == replay");
    }

    // Two controllers of one shared side have the same player number: their seats tell them apart.
    auto fixture = battle(true);
    if (!fixture) return;
    const auto identity = [&](const std::uint32_t seat, const bool multiplayer) {
        Counter counter;
        auto facts = fixture->facts();
        facts.sequences = &counter;
        facts.seat = seat;
        facts.multiplayer = multiplayer;
        facts.local_permitted = true;
        const auto result = console::execute_battle_line("spawn CORVETTE 1 me 900 900", facts);
        return result.commands.size() == 1 ? std::get<tactical::ScriptCreateObjectPayload>(result.commands.front().payload).identity : 0U;
    };
    expect(identity(3, true) != identity(4, true) && identity(3, true) != 0, "two seats of one side have separate references");
    expect(identity(0, false) == tactical::console_spawn_reference(0), "a battle with one console keeps its references");
}

} // namespace

int main() {
    test_effects();
    test_creation_that_cannot_be_made();
    test_kill_takes_every_selected_unit();
    test_remove_victory_endbattle();
    test_remove_squadrons_carriers_variants();
    test_switches_flip_in_the_session();
    test_switches_in_combat();
    test_battle_cheat_shape_and_replay();
    test_two_players_spawn_at_the_same_sequence();
    return ability_tests::local_checker.finish();
}
