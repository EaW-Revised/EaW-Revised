// DC-6 (#8373): what the phase 1 battle commands do to a battle with content: `money` credits a ledger, `spawn` creates
// units, `kill` destroys one (damage) or removes it (-silent), `reveal` is accepted, and a creation the factory cannot make is
// a rejection that never ends the battle.
#include "../replay/ability_fixtures.hpp"
#include "eawr/presentation/console/battle.hpp"

#include <algorithm>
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
constexpr tactical::TypeId big_craft = 40, big_squadron = 41, upgrade_type = 50;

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

    console::BattleFacts facts() {
        console::BattleFacts value;
        value.me = 1;
        value.players = {{1, "FACTION_A", true}, {2, "FACTION_B", true}};
        value.types = {{corvette_type, "CORVETTE", true}, {plain_type, "PLAIN", true}, {big_squadron, "BIGSQUAD", true},
            {upgrade_type, "UPGRADE", true}};
        for (const auto& unit : session.units()) value.units.push_back({unit.entity_id, "SHIP"});
        value.selection = {2};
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

std::optional<Battle> battle(const bool both_ledgers) {
    auto world = setup();
    world.debug_permitted = true;
    auto created = tactical::TacticalSession::create(world, {}, durability(), content_motion(), std::nullopt, {}, {}, {}, economy_rules(both_ledgers));
    expect(static_cast<bool>(created), "the content battle creates");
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
    expect(use.count == 10 && use.last_opcode == 21, "every executed console command (the spawn of three is three) is counted as a cheat");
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

    // A faction without a ledger cannot own a creation.
    auto lone = battle(false);
    if (!lone) return;
    const auto lone_ships = lone->session.units().size();
    lone->run("spawn CORVETTE 1 FACTION_B 5 5");
    expect(lone->session.units().size() == lone_ships && lone->count_rejected(tactical::RejectReason::cannot_produce) == 1,
        "a creation for a faction with no ledger is rejected");
    lone->run("spawn CORVETTE 1 me 5 5");
    expect(lone->session.units().size() == lone_ships + 1, "the battle goes on");
    // Credits for a faction without a ledger are a rejection, not an error either.
    lone->run("money 100 FACTION_B");
    expect(lone->count_rejected(tactical::RejectReason::no_economy) == 1, "money for a faction with no ledger is rejected");
}

} // namespace

int main() {
    test_effects();
    test_creation_that_cannot_be_made();
    return ability_tests::local_checker.finish();
}
