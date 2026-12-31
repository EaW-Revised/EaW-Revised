// #6993: on a stock land start the pre-built Light Factory sells companies (LR4-05/06). The map, the factions, the structure, its menu, the
// company prices and the build times are all read from the installed data. The test buys the AT-ST company from the factory and checks
// the credits, the queue entry, the finished company in the reinforcement pool at the build time (the documented delivery, LC-42..51:
// the player calls it in; where retail delivers it is unverified), the prerequisite gate of the tech-two company and the
// research queues. The company gives the same state on 1 and 4 workers. The AI buyer runs to the pool on each difficulty
// and through search and unload on Normal, on 1/2/4/8 workers and reversed partitions.
#include "eawr/checkpoint/tactical.hpp"
#include "eawr/skirmish/land_content.hpp"
#include "eawr/skirmish/land_start.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/core/text.hpp"
#include "../../src/sim/tactical/checkpoint_access_internal.hpp"
#include "eawr/platform/live_session.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/presentation/live/land_console.hpp"
#include "eawr/presentation/ui/command_sink.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/script/numeric/q24_boundary.hpp"
#include "eawr/sim/tactical/land_movement.hpp"
#include "eawr/sim/tactical/land_placement.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "eawr/sim/tactical/space.hpp"
#include "eawr/scene/scene.hpp"
#include "../support/check.hpp"
#include "../support/env.hpp"
#include "../support/reverse_partition_executor.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <utility>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace {
using namespace eawr;
using namespace sim::tactical;

testing::Checker checks;
void expect(const bool ok, const std::string& message) { checks.check(ok, message.c_str(), std::cerr); }
template<class T> T take(core::Result<T> value) {
    if (!value) throw std::runtime_error(value.error().code + ": " + value.error().message);
    return std::move(value).value();
}
void must(core::Result<void> value) { if (!value) throw std::runtime_error(value.error().code + ": " + value.error().message); }

sim::math::Fixed whole(const std::int64_t value) { return sim::math::Fixed::from_ratio(value, 1).value(); }

struct Prepared {
    skirmish::Fixture fixture;
    units::UnitTables tables;
    skirmish::LandStartInputs inputs;
    skirmish::LandStart land;
};

const PlayerEconomy* ledger_of(const TacticalSession& session, const PlayerId player) {
    for (const auto& row : session.ledgers()) if (row.player == player) return &row;
    return nullptr;
}

sim::math::Fixed idle_credits_after_one_tick(const skirmish::LandStart& land, const PlayerId buyer) {
    auto idle = take(TacticalSession::create(land.start.setup, land.content));
    take(idle.step(sim::InlineExecutor{}));
    const auto* account = ledger_of(idle, buyer);
    if (!account) throw std::runtime_error("missing idle AI account");
    return account->credits;
}

// #3209, WLAI-21..23: drive the AI player's ordinary purchase and search commands at the session boundary.
// The issuer knows its own producer. Only the land chooser supplies a drop position.
using States = std::vector<std::vector<std::uint8_t>>;
States ai_purchase(const skirmish::LandStart& land, const sim::EntityId factory, const TypeId company,
    const AiLevel level, const std::uint32_t frames, const sim::math::Fixed idle_credits,
    const sim::PartitionExecutor& executor) {
    constexpr PlayerId buyer = 1;
    const auto* player = land.content.economy.player(buyer);
    auto world = take(TacticalSession::create(land.start.setup, land.content));
    const auto producer = world.unit_state(factory);
    if (!player || !player->ai || !producer || producer->owner != buyer || !world.build_allowed(buyer, factory, company))
        throw std::runtime_error("AI buyer needs its owned, eligible factory");
    const auto* menu = land.content.economy.menu(producer->type_id, skirmish::faction_id("Empire"));
    const auto* offer = menu ? menu->find(company) : nullptr;
    if (!offer || !offer->available || offer->kind != BuildKind::unit || offer->price.raw() <= 0)
        throw std::runtime_error("AI factory needs a priced company on its menu");
    const auto ledger = [&]() -> const PlayerEconomy& {
        const auto* row = ledger_of(world, buyer);
        if (!row) throw std::runtime_error("missing AI account");
        return *row;
    };
    States states;
    {
        must(world.submit({{0, buyer, 1}, {factory}, BuyPayload{company}}));
        take(world.step(executor));
        const auto& queue = ledger().queues[0];
        if (idle_credits.raw() - ledger().credits.raw() != offer->price.raw()
            || queue.size() != 1 || queue.front().station != factory || queue.front().type != company
            || queue.front().paid != offer->price || queue.front().frames != frames
            || queue.front().complete_frame != frames || !ledger().pool.empty())
            throw std::runtime_error(std::string(to_string(level)) + " AI buy did not debit and queue for "
                + std::to_string(frames) + " frames at its producer");
    }
    states.push_back(world.canonical_state_bytes());
    // The order was submitted at tick zero. PU-18 services the deadline tick itself.
    while (ledger().pool.empty() && world.completed_tick() <= frames) take(world.step(executor));
    if (!ledger().queues[0].empty() || ledger().pool.size() != 1 || ledger().pool.front() != company
        || ledger().pool_addition_frame != frames)
        throw std::runtime_error(std::string(to_string(level)) + " AI build did not deliver one company at tick "
            + std::to_string(frames));
    states.push_back(world.canonical_state_bytes());
    if (level != AiLevel::normal) return states;

    std::set<sim::EntityId> before;
    for (const auto& member : world.land_movement()->members()) before.insert(member.object);
    const auto target = producer->position;
    must(world.submit_reinforcement_search({{world.completed_tick(), buyer, 2}, {}, ReinforcePayload{company, target}}, {7, 0}));
    take(world.step(executor));
    const auto result = world.reinforcement_search_result(buyer, 7);
    const auto flights = world.land_landings();
    if (!result || !result->valid || !result->candidates || flights.size() != 1 || !ledger().pool.empty())
        throw std::runtime_error("AI search failed to commit a landing from the purchased reserve");
    const auto& flight = flights.front();
    const auto commands = world.executed_commands();
    const auto* recorded = commands.empty() ? nullptr : std::get_if<ReinforcePayload>(&commands.back().payload);
    expect(recorded && recorded->type == company && recorded->position == result->position,
        "the recorded reinforcement uses the AI chooser's legal position");
    expect(flight.owner == buyer && flight.company == company && flight.position == result->position
            && (flight.position.x != target.x || flight.position.y != target.y),
        "the AI company is in flight at the chooser's position away from the requested factory");
    // Check the ring against live ownership after the search. Allow for fixed-point trig rounding.
    bool on_ring = false;
    for (const auto& unit : world.units()) {
        if (unit.owner != buyer) continue;
        const auto* point = land.content.land.reinforcement.point(unit.type_id);
        if (!point || point->enabling_radius.raw() <= 0) continue;
        const auto dx = static_cast<double>(flight.position.x.raw() - unit.position.x.raw());
        const auto dy = static_cast<double>(flight.position.y.raw() - unit.position.y.raw());
        const auto radius = static_cast<double>(point->enabling_radius.raw()) / 2.0;
        if (std::abs(std::hypot(dx, dy) - radius) <= static_cast<double>(sim::math::Fixed::scale) / 50.0) on_ring = true;
    }
    expect(on_ring, "WLAI-23: the AI lands at half the radius of a friendly reinforcement point");
    states.push_back(world.canonical_state_bytes());

    // Use the fixture's call-down timeout. Deployment can span several steps and takeoff can outlast the unload.
    std::size_t unloads = 0;
    for (int tick = 0; tick < 900 && !world.land_landings().empty(); ++tick) {
        const auto step = take(world.step(executor));
        for (const auto& event : step.snapshot->events()) {
            if (event.kind != EventKind::reinforcement_unloaded || event.player != buyer) continue;
            ++unloads;
            expect(event.sequence == flight.sequence && world.unit_state(event.unit).has_value(),
                "LC-51: the unload identifies this landing and a live object");
        }
    }
    std::multiset<TypeId> expected, landed;
    for (const auto& binding : land.content.land.companies)
        if (binding.type == company) for (const auto& member : binding.members) expected.insert(member.type);
    for (const auto& member : world.land_movement()->members()) {
        if (before.contains(member.object)) continue;
        const auto unit = world.unit_state(member.object);
        if (unit && unit->owner == buyer) landed.insert(unit->type_id);
    }
    expect(unloads == 1 && world.land_landings().empty() && ledger().pool.empty() && !expected.empty() && landed == expected,
        "one AI landing unloads the purchased company's members once, with no pending landing or refund");
    states.push_back(world.canonical_state_bytes());
    return states;
}

// LR4-02..06: stock research reaches the same command, queue, checkpoint and
// prerequisite consumers as a company, but completes as a held object.
void stock_research(const Prepared& prepared, const auto& drop_points) {
    auto fixture = prepared.fixture;
    fixture.match->credits = whole(15000); // Fund the extra tier-three hero purchase after research.
    fixture.match->allow_heroes = true;
    fixture.match->free_starting_units = true;
    fixture.match->start_tech = 1;
    fixture.match->max_tech = 3;
    const auto gates = take(skirmish::authored_land_content_inputs(prepared.tables));
    auto land = take(skirmish::build_land_start(fixture, prepared.inputs, gates));
    land.start.setup.queue_identities = true; // PU-17: cancel by stable entry ID across the checkpoint.
    const auto& rules = land.content.economy;
    const auto& setup = land.start.setup;
    const auto producer = [&](PlayerId player, const char* name) {
        for (const auto& unit : setup.units)
            if (unit.owner == player && unit.type_id == skirmish::type_id(name)) return unit.entity_id;
        throw std::runtime_error(std::string("missing prebuilt producer ") + name);
    };
    const auto center = producer(1, "Imperial_Command_Center");
    const auto factory = producer(1, "E_Ground_Light_Vehicle_Factory");
    const auto rebel_factory = producer(2, "R_Ground_Light_Vehicle_Factory");
    const auto imperial_barracks = producer(1, "E_Ground_Barracks");
    const auto barracks = producer(2, "R_Ground_Barracks");
    const auto two = skirmish::type_id("EC_Level_Two_Tech_Upgrade");
    const auto three = skirmish::type_id("EC_Level_Three_Tech_Upgrade");
    const auto armor = skirmish::type_id("RL_Combat_Armor_L1_Upgrade");
    const auto redirect = skirmish::type_id("EL_Light_Reflective_Armor_L1_Upgrade");
    const auto redirect_two = skirmish::type_id("EL_Light_Reflective_Armor_L2_Upgrade");
    const auto reactors = skirmish::type_id("EL_Enhanced_Reactors_L1_Upgrade");
    const auto reactors_two = skirmish::type_id("EL_Enhanced_Reactors_L2_Upgrade");
    const auto mobility = skirmish::type_id("EL_Increased_Mobility_Upgrade");
    const auto light = skirmish::type_id("RL_Light_Armor_L1_Upgrade");
    const auto light_two = skirmish::type_id("RL_Light_Armor_L2_Upgrade");
    const auto repulsors = skirmish::type_id("RL_Enhanced_Repulsors_L1_Upgrade");
    const auto targets = [&](TypeId upgrade, TypeId type, std::size_t slot, int percent) {
        const auto* row = rules.upgrade(upgrade);
        if (!row || row->bonuses.size() != 1) return false;
        const auto& bonus = row->bonuses.front();
        return bonus.stacking_category == 3 && bonus.percentages[slot] == sim::math::Fixed::from_ratio(percent, 100).value()
            && std::binary_search(bonus.applicable.begin(), bonus.applicable.end(), type);
    };
    const auto walker = skirmish::type_id("AT_ST_Walker");
    const auto tank = skirmish::type_id("T2B_Tank");
    std::uint64_t categories = 0;
    for (const auto* name : {"Infantry", "LandHero", "Vehicle", "Air", "Structure"}) {
        const auto& values = prepared.inputs.pad_tables.categories;
        const auto row = std::find_if(values.begin(), values.end(), [&](const auto& value) {
            return core::iequals(value.name, name);
        });
        expect(row != values.end() && row->value, std::string("loaded attacker category ") + name);
        if (row != values.end()) categories |= row->value;
    }
    const auto member_of = [&](const char* company, TypeId type) {
        return std::any_of(land.content.land.companies.begin(), land.content.land.companies.end(), [&](const auto& binding) {
            return binding.type == skirmish::type_id(company) && std::any_of(binding.members.begin(), binding.members.end(),
                [&](const auto& member) { return member.type == type; });
        });
    };
    const auto heavy_body = skirmish::type_id("M1_Repulsor_Tank");
    expect(member_of("Imperial_Heavy_Scout_Squad", walker) && member_of("Imperial_Armor_Group", heavy_body)
        && member_of("Rebel_Light_Tank_Brigade", tank), "both vehicle classes and the attacker have actual company bindings");
    const auto heavy_one = skirmish::type_id("EL_Heavy_Reflective_Armor_L1_Upgrade");
    const auto heavy_two = skirmish::type_id("EL_Heavy_Reflective_Armor_L2_Upgrade");
    const auto block = [&](TypeId card, TypeId body, TypeId previous, std::set<TypeId> requirements, int price, unsigned seconds) {
        const auto* station = rules.menu(skirmish::type_id(body == walker
            ? "E_Ground_Light_Vehicle_Factory" : "E_Ground_Heavy_Vehicle_Factory"), skirmish::faction_id("Empire"));
        const auto* item = station ? station->find(card) : nullptr;
        const auto* upgrade = rules.upgrade(card);
        const auto* handlers = land.content.abilities.find(body);
        if (!item || !item->available || !item->disabled_reason.empty() || item->queue != BuildQueue::upgrades
            || item->price != whole(price) || item->build_frames != seconds * 30 || item->requirements.current_allies != 1U
            || std::set<TypeId>(item->requirements.prerequisites.begin(), item->requirements.prerequisites.end()) != requirements
            || !upgrade || upgrade->removes_previous != previous || upgrade->ability_enables.size() != 1
            || !handlers || handlers->special.size() != 2) return false;
        const auto& rule = upgrade->ability_enables.front();
        const auto& handler = handlers->special[previous ? 1 : 0];
        return rule.all_allies && std::binary_search(rule.applicable.begin(), rule.applicable.end(), body)
            && core::iequals(rule.ability_name, handler.name) && handler.filter.applicable_categories == categories
            && handler.initially_enabled == false && handler.kind == SpecialAbilityKind::redirect_blaster;
    };
    expect(block(redirect, walker, 0, {}, 575, 14) && block(redirect_two, walker, redirect, {two, redirect}, 850, 22)
        && block(heavy_one, heavy_body, 0, {two}, 550, 20)
        && block(heavy_two, heavy_body, heavy_one, {three, heavy_one}, 825, 28),
        "stock vehicle blocks retain exact member, handler, queue, price, tech, tier and replacement bindings");
    // The three sealed structure cards join only where the map places the Outfitter that sells them.
    const bool outfitter = rules.menu(skirmish::type_id("Secondary_Mercenary_Outfitter"), skirmish::faction_id("Empire")) != nullptr;
    expect(std::count_if(rules.upgrades.begin(), rules.upgrades.end(), [](const auto& row) {
        return !row.ability_enables.empty();
    }) == (outfitter ? 7 : 4), "only the vehicle blocks and a placed Outfitter's building blocks are admitted");
    expect(targets(reactors, walker, 5, 15) && targets(reactors_two, walker, 5, 30)
        && rules.upgrade(reactors_two)->removes_previous == reactors,
        "both reactor tiers bind the deployable walker and the second replaces the first");
    expect(targets(repulsors, tank, 5, 15) && targets(light, tank, 4, 25),
        "the Rebel light factory upgrades resolve speed and defense on a T2-B");
    // Both combined rows have a single named recipient. An optional company
    // can be refused, or bind without its shot. Neither earns a partial sale.
    const auto combined = [&](const char* station, const char* faction, const char* name, const char* recipient) {
        const auto id = skirmish::type_id(name);
        const auto type = skirmish::type_id(recipient);
        const auto* menu = rules.menu(skirmish::type_id(station), skirmish::faction_id(faction));
        const auto* option = menu ? menu->find(id) : nullptr;
        const auto* profile = rules.upgrade(id);
        const auto* health = land.content.durability.find(type);
        const auto* gun = land.content.combat.find(type);
        bool moving = false;
        for (const auto& company : land.content.land.companies) for (const auto& member : company.members)
            if (member.type == type && member.locomotion.maximum_speed.raw() > 0) moving = true;
        const bool armed = gun && std::any_of(gun->weapons.begin(), gun->weapons.end(), [](const auto& weapon) {
            return weapon.shot && weapon.shot->damage.raw() > 0 && weapon.range.raw() > 0;
        });
        const bool eligible = moving && health && health->max_hull.raw() > 0 && armed;
        expect(option && option->available == eligible && option->disabled_reason.empty() == eligible
            && profile && profile->bonuses.size() == 1
            && (eligible ? targets(id, type, 1, 25) && targets(id, type, 5, 25)
                         : profile->bonuses.front().applicable.empty()), name);
    };
    combined("E_Ground_Heavy_Vehicle_Factory", "Empire", "EL_Improved_ATAT_Reactors_L2_Upgrade", "AT_AT_Walker");
    combined("U_Ground_Barracks", "Underworld", "UL_Rancor_Stimulant_L2_Upgrade", "Night_Sister");
    const auto* rebel_menu = rules.menu(skirmish::type_id("R_Ground_Light_Vehicle_Factory"), skirmish::faction_id("Rebel"));
    const auto* offer = rebel_menu ? rebel_menu->find(light) : nullptr;
    expect(offer && offer->kind == BuildKind::upgrade && offer->available && offer->queue == BuildQueue::upgrades
        && offer->price == whole(550) && offer->build_frames == 15 * 30 && offer->requirements.current_allies == 1U
        && offer->requirements.prerequisites.empty(), "Light Armor L1 is a 550-credit Tech 1 purchase");
    const auto* tech = rules.menu(skirmish::type_id("Imperial_Command_Center"), skirmish::faction_id("Empire"));
    const auto veers = skirmish::type_id("General_Veers_Team");
    const auto body = skirmish::type_id("Veers_AT_AT_Walker");
    const auto* hero = tech ? tech->find(veers) : nullptr;
    expect(hero && hero->available && hero->kind == BuildKind::unit && hero->queue == BuildQueue::units
        && hero->price == whole(4000) && hero->build_frames == 900 && hero->requirements.current_player == 1U
        && hero->requirements.prerequisites == std::vector<TypeId>{three},
        "LC-43: Imperial_Command_Center offers General_Veers_Team on its own tier-three terms");
    const auto* weapon = land.content.combat.find(body);
    const auto* abilities = land.content.abilities.find(body);
    const auto* vehicle = prepared.inputs.pad_tables.find("Veers_AT_AT_Walker");
    expect(vehicle && !vehicle->model_path.empty() && vehicle->hull == whole(2000)
        && vehicle->weapon && vehicle->weapon->projectile == "Proj_Ground_Laser_Cannon_Red"
        && std::any_of(vehicle->abilities.begin(), vehicle->abilities.end(), [](const auto& ability) {
            return ability.type == "MAXIMUM_FIREPOWER" && ability.expiration_seconds == whole(1)
                && ability.recharge_seconds == whole(70);
        }), "the loader reads the walker's own model, weapon and firepower timings");
    expect(land.content.durability.find(body) && weapon && !weapon->weapons.empty()
        && abilities && ability_slot(*abilities, AbilityKind::deploy_troopers)
        && std::any_of(land.content.sensors.begin(), land.content.sensors.end(),
            [&](const auto& sensor) { return sensor.type_id == body && sensor.reveals && sensor.reveal_range == whole(500); }),
        "the offered Veers walker brings its own hull, weapon, ability row and reveal sensor");
    const auto* first = tech ? tech->find(two) : nullptr;
    const auto* next = tech ? tech->find(three) : nullptr;
    expect(first && first->kind == BuildKind::upgrade && first->queue == BuildQueue::units && first->available
        && first->price == whole(2500) && first->build_frames == 60 * 30 && first->requirements.current_allies == 1U
        && first->requirements.prerequisites.empty() && rules.upgrade(two) && rules.upgrade(two)->increments_tech
        && rules.upgrade(two)->loss_lowers_tech,
        "the command center sells tech two on the units queue with a one-per-alliance limit");
    expect(next && next->available && next->price == whole(4000) && next->build_frames == 85 * 30
        && next->requirements.prerequisites == std::vector<TypeId>{two}
        && rules.upgrade(three) && rules.upgrade(three)->increments_tech && rules.upgrade(three)->loss_lowers_tech
        && !rules.upgrade(three)->removes_previous,
        "tech three requires and retains the tech two object");
    const auto* defense = rules.upgrade(armor);
    expect(defense && defense->bonuses.size() == 1 && defense->bonuses.front().stacking_category == 3
        && defense->bonuses.front().percentages[4] == sim::math::Fixed::from_ratio(1, 2).value()
        && std::any_of(defense->bonuses.front().applicable.begin(), defense->bonuses.front().applicable.end(),
            [](TypeId id) { return id == skirmish::type_id("Rebel_Trooper") || id == skirmish::type_id("Squad_Rebel_Trooper"); }),
        "Rebel combat armor resolves defense on an actual trooper type");
    if (!first || !first->available || !next || !next->available || !defense) return;
    const sim::InlineExecutor serial;
    auto world = take(TacticalSession::create(setup, land.content));
    auto idle = take(TacticalSession::create(setup, land.content));
    expect(!world.build_allowed(1, center, veers), "Veers cannot be bought before research");
    const auto ledger = [&](PlayerId player) -> const PlayerEconomy& {
        const auto* row = ledger_of(world, player);
        if (!row) throw std::runtime_error("missing research ledger");
        return *row;
    };
    const auto held = [&](PlayerId player, sim::EntityId station, TypeId type) -> sim::EntityId {
        const auto& entries = ledger(player).completed;
        for (const auto& entry : entries) if (entry.type == type && entry.station == station) return entry.object;
        return 0;
    };
    const auto restored = [&] {
        const auto ids = checkpoint::tactical_identities(setup.content_identity);
        const auto saved = take(checkpoint::save_tactical_checkpoint(world, world.pending_commands(),
            checkpoint::default_seats(setup), ids));
        auto loaded = take(checkpoint::load_tactical_checkpoint(saved, ids,
            [&](const TacticalReplay& replay) { return TacticalSession::from_replay(replay, land.content); }, serial));
        expect(loaded.work.resimulated_ticks == 0 && loaded.session.canonical_state_bytes() == world.canonical_state_bytes(),
            "research restores at the save marker without resimulation");
        return std::move(loaded.session);
    };
    const auto restore = [&] { world = restored(); };
    expect(world.build_allowed(1, center, two) && !world.build_allowed(1, center, three)
        && !world.build_allowed(2, center, two) && !world.build_allowed(1, factory, two)
        && world.build_allowed(1, factory, redirect) && !world.build_allowed(1, factory, redirect_two)
        && !world.build_allowed(2, factory, redirect) && world.build_allowed(2, barracks, armor),
        "the owner's actual producer, prerequisites and effect support govern admission");
    must(world.submit({{0, 1, 1}, {factory}, BuyPayload{redirect_two}}));
    must(world.submit({{0, 1, 2}, {center}, BuyPayload{three}}));
    must(world.submit({{0, 1, 3}, {center}, BuyPayload{two}}));
    must(world.submit({{0, 2, 1}, {barracks}, BuyPayload{armor}}));
    take(world.step(serial)); take(idle.step(serial));
    expect(ledger(1).queues[0].size() == 1 && ledger(1).queues[0].front().type == two
        && ledger(1).queues[0].front().station == center && ledger(1).queues[0].front().paid == whole(2500)
        && ledger(1).queues[1].empty() && ledger_of(idle, 1)->credits.raw() - ledger(1).credits.raw() == whole(2500).raw()
        && !world.build_allowed(1, center, two) && !world.build_allowed(1, center, three),
        "only a valid project debits, a queued tier counts for limits but never as a held prerequisite");
    expect(ledger(2).queues[1].size() == 1 && ledger(2).queues[1].front().type == armor
        && ledger(2).queues[1].front().frames == 12 * 30 && ledger(2).queues[1].front().paid == whole(700),
        "combat armor uses its own authored queue and price");
    if (ledger(1).queues[0].empty()) return;
    const auto entry = ledger(1).queues[0].front().entry_id;
    expect(entry != 0, "paid research has a queue identity");
    if (entry == 0) return;
    restore();
    expect(ledger(1).queues[0].size() == 1 && ledger(1).queues[0].front().entry_id == entry,
        "the checkpoint preserves the paid research queue identity");
    must(world.submit({{1, 1, 4}, {}, CancelPayload{0, 0, entry}}));
    take(world.step(serial)); take(idle.step(serial));
    expect(ledger(1).queues[0].empty() && ledger(1).credits == ledger_of(idle, 1)->credits
        && ledger(1).completed.empty() && world.build_allowed(1, center, two),
        "cancelling the restored queue entry returns its price and releases its limit");
    must(world.submit({{2, 1, 5}, {center}, BuyPayload{two}}));
    const auto advance = [&](std::uint64_t frame) {
        while (world.completed_tick() < frame) take(world.step(serial));
    };
    advance(12 * 30 + 1);
    expect(ledger(2).completed.size() == 1 && ledger(2).completed.front().type == armor
        && ledger(2).completed.front().station == barracks && ledger(2).completed.front().object != 0
        && ledger(2).pool.empty() && ledger(1).tech_level == 1, "armor completes at its holder independently of technology");
    restore();
    // Both light factories have their own upgrades queue. Compare the debits
    // against the same idle ticks, including the earlier tech and armor buys.
    const auto purchase = world.completed_tick();
    expect(world.build_allowed(1, factory, reactors) && !world.build_allowed(1, factory, reactors_two)
        && world.build_allowed(2, rebel_factory, light) && world.build_allowed(2, rebel_factory, repulsors)
        && !world.build_allowed(2, rebel_factory, light_two), "only the first supported tiers can be bought at tech one");
    must(world.submit({{purchase, 1, 6}, {factory}, BuyPayload{reactors}}));
    must(world.submit({{purchase, 2, 2}, {rebel_factory}, BuyPayload{light}}));
    take(world.step(serial));
    while (idle.completed_tick() < world.completed_tick()) take(idle.step(serial));
    expect(ledger(1).queues[1].size() == 1 && ledger(1).queues[1].front().type == reactors
        && ledger(1).queues[1].front().paid == whole(400) && !world.build_allowed(1, factory, reactors)
        && ledger_of(idle, 1)->credits.raw() - ledger(1).credits.raw() == whole(2500 + 400).raw(),
        "reactors pay once and reserve their limit");
    expect(ledger(2).queues[1].size() == 1 && ledger(2).queues[1].front().type == light
        && ledger(2).queues[1].front().paid == whole(550) && !world.build_allowed(2, rebel_factory, light)
        && ledger_of(idle, 2)->credits.raw() - ledger(2).credits.raw() == whole(700 + 550).raw(),
        "Light Armor debits 550 on acceptance and reserves its limit");
    restore();
    advance(purchase + 15 * 30 + 1);
    while (idle.completed_tick() < world.completed_tick()) take(idle.step(serial));
    expect(held(1, factory, reactors) && !world.build_allowed(1, factory, reactors_two)
        && held(2, rebel_factory, light) && ledger(2).tech_level == 1 && ledger(2).queues[1].empty()
        && !world.build_allowed(2, rebel_factory, light) && !world.build_allowed(2, rebel_factory, light_two)
        && world.build_allowed(2, rebel_factory, repulsors)
        && ledger_of(idle, 2)->credits.raw() - ledger(2).credits.raw() == whole(700 + 550).raw(),
        "holding Light Armor costs nothing further, leaves Repulsors open and does not unlock L2");
    const auto training = world.completed_tick();
    must(world.submit({{training, 1, 7}, {imperial_barracks}, BuyPayload{mobility}}));
    advance(training + 12 * 30 + 1);
    restore();
    const auto squad = skirmish::type_id("Imperial_Stormtrooper_Squad");
    const auto& companies = land.content.land.companies;
    const auto stormtroopers = std::find_if(companies.begin(), companies.end(), [&](const auto& binding) {
        return binding.type == squad && core::iequals(binding.company.team_type, "Stormtrooper_Team");
    });
    expect(held(1, imperial_barracks, mobility) && targets(mobility, squad, 5, 30)
        && stormtroopers != companies.end(), "Increased Mobility resolves the named team to its formation root");
    std::size_t trained = 0;
    for (const auto& member : world.land_movement()->members()) {
        const auto& parent = world.land_movement()->squads()[member.squad];
        const auto root = world.unit_state(parent.object);
        if (!root || root->owner != 1 || root->type_id != squad) continue;
        const auto unit = world.unit_state(member.object);
        const auto factor = sim::math::Fixed::from_ratio(13, 10).value();
        expect(unit && targets(mobility, unit->type_id, 5, 30) && parent.has_formation && !parent.generic_team
            && parent.speed_limit() == take(sim::math::multiply(parent.maximum_speed, factor))
            && member.speed_limit() == take(sim::math::multiply(member.profile.maximum_speed, factor)),
            "restored stormtroopers and their formation each apply 30 percent to their own base once");
        ++trained;
    }
    expect(trained > 0, "the stock start fields stormtroopers for the mobility check");
    advance(2 + first->build_frames);
    expect(!world.build_allowed(1, center, three), "the prerequisite is still absent on the last unfinished frame");
    take(world.step(serial));
    restore();
    expect(ledger(1).tech_level == 2 && ledger(1).completed.size() == 3 && held(1, center, two)
        && world.build_allowed(1, factory, reactors_two)
        && world.build_allowed(1, center, three) && !world.build_allowed(1, center, two),
        "restored tech two actually unlocks tech three");
    const auto buy_frame = world.completed_tick();
    must(world.submit({{buy_frame, 1, 8}, {center}, BuyPayload{three}}));
    must(world.submit({{buy_frame, 1, 9}, {factory}, BuyPayload{reactors_two}}));
    advance(buy_frame + 20 * 30 + 1);
    restore();
    expect(held(1, factory, reactors_two) && !held(1, factory, reactors) && held(1, imperial_barracks, mobility)
        && ledger(1).completed.size() == 3, "the restored L2 reactor replaces L1 and keeps unrelated research");
    advance(buy_frame + next->build_frames + 1);
    // Exercise both armour purchases on a separate timeline. Keep the
    // restored tech-three queue, credits and order IDs for further purchases.
    auto tech_three = restored();
    const auto plate_frame = world.completed_tick();
    expect(!world.build_allowed(1, factory, redirect_two), "tech alone does not grant the earlier vehicle block");
    must(world.submit({{plate_frame, 1, 10}, {factory}, BuyPayload{redirect}}));
    take(world.step(serial));
    expect(ledger(1).queues[1].size() == 1 && ledger(1).queues[1].front().paid == whole(575)
        && !world.build_allowed(1, factory, redirect) && !world.build_allowed(1, factory, redirect_two),
        "the first vehicle block debits once and a queued level is no prerequisite");
    advance(plate_frame + 14 * 30 + 1);
    restore();
    expect(held(1, factory, redirect) && world.build_allowed(1, factory, redirect_two),
        "restored L1 at the factory and held tech permit L2");
    const auto second_frame = world.completed_tick();
    must(world.submit({{second_frame, 1, 11}, {factory}, BuyPayload{redirect_two}}));
    advance(second_frame + 22 * 30 + 1);
    restore();
    expect(!held(1, factory, redirect) && held(1, factory, redirect_two) && held(1, factory, reactors_two)
        && !world.build_allowed(1, factory, redirect),
        "WPR-22 replaces the earlier block without disturbing the reactor");
    const auto rebuy = world.completed_tick();
    must(world.submit({{rebuy, 1, 12}, {factory}, BuyPayload{redirect}}));
    const auto refused = take(world.step(serial));
    expect(ledger(1).queues[1].empty() && held(1, factory, redirect_two) && !held(1, factory, redirect)
        && std::any_of(refused.snapshot->events().begin(), refused.snapshot->events().end(),
            [](const auto& event) { return event.kind == EventKind::order_rejected; }),
        "a direct rebuy cannot stack the retired L1 under L2");

    world = std::move(tech_three);
    expect(ledger(1).tech_level == 3 && ledger(2).tech_level == 1 && ledger(1).pool.empty()
        && ledger(1).completed.size() == 4 && held(1, center, two) && held(1, center, three)
        && held(1, center, two) != held(1, center, three) && !world.build_allowed(1, center, three),
        "tech three retains the two separately identified objects without affecting the opponent");

    expect(world.build_allowed(1, center, veers) && !world.build_allowed(1, factory, veers),
        "the held third tier opens Veers at the command center");
    const auto ordered = world.completed_tick();
    must(world.submit({{ordered, 1, 10}, {center}, BuyPayload{veers}}));
    advance(ordered + 900);
    const auto& queue = ledger(1).queues[0];
    expect(queue.size() == 1 && queue.front().station == center && queue.front().type == veers
        && queue.front().paid == whole(4000) && ledger(1).pool.empty() && !world.build_allowed(1, center, veers),
        "the hero occupies its limit on the last unfinished frame");
    take(world.step(serial));
    restore();
    expect(ledger(1).pool == std::vector<TypeId>{veers} && !world.build_allowed(1, center, veers),
        "the restored pool holds the purchased hero company exactly once");
    const auto good = drop_points([&](const sim::math::Vec3& candidate) {
        return take(world.reinforcement_point(1, veers, candidate));
    }).first;
    expect(good.has_value(), "the walker has an admitted landing footprint");
    if (!good) return;
    must(world.submit({{world.completed_tick(), 1, 11}, {}, ReinforcePayload{veers, *good}}));
    take(world.step(serial));
    expect(world.land_landings().size() == 1 && world.land_landings().front().company == veers
        && ledger(1).pool.empty() && !world.build_allowed(1, center, veers), "Veers is in flight as a limited company");
    for (int tick = 0; tick < 900 && !world.land_landings().empty(); ++tick) take(world.step(serial));
    restore();
    std::size_t walkers = 0;
    for (const auto& member : world.land_movement()->members()) {
        const auto unit = world.unit_state(member.object);
        if (!unit || unit->type_id != body) continue;
        const auto root = world.unit_state(world.land_movement()->squads()[member.squad].object);
        expect(unit->owner == 1 && root && root->type_id == veers && member.source.type == "General_Veers"
            && member.source.named_hero && member.source.unique_ground_unit == "Veers_AT_AT_Walker"
            && unit->contained.size() == 1 && unit->contained.front().type_id == skirmish::type_id("General_Veers")
            && unit->contained.front().parent == member.object && unit->contained.front().named_hero
            && !unit->contained.front().combat_preserved && unit->contained.front().limbo
            && member.source.movement_class == "LargeWalker" && member.source.locomotor == "WALK_LOCOMOTOR"
            && member.profile.collision_class == units::LandCollisionGroup::giant_vehicle,
            "General Veers retains his identity on the deployed walker under his purchased command root");
        ++walkers;
    }
    expect(walkers == 1 && world.land_landings().empty() && ledger(1).pool.empty()
        && !world.build_allowed(1, center, veers), "one deployed walker retains the company's hero limit");
    fixture.match->allow_heroes = false;
    const auto disabled = take(skirmish::build_land_start(fixture, prepared.inputs, gates));
    const auto* menu = disabled.content.economy.menu(skirmish::type_id("Imperial_Command_Center"), skirmish::faction_id("Empire"));
    expect(menu && !menu->find(veers), "heroes-off still removes the command center's Veers option");
}

// LC-43: the test's own oriented box, in floating point, apart from the session's fixed-point one.
struct PlainBox { double x{}, y{}, cosine{1}, sine{}, half_x{}, half_y{}; };
double plain(const sim::math::Fixed value) { return static_cast<double>(value.raw()) / static_cast<double>(sim::math::Fixed::scale); }
// How deep two boxes meet along their shallowest axis; negative when they lie apart.
double box_depth(const PlainBox& a, const PlainBox& b) {
    double depth = 1e18;
    for (const auto& [x, y] : {std::pair{a.cosine, a.sine}, std::pair{-a.sine, a.cosine}, std::pair{b.cosine, b.sine}, std::pair{-b.sine, b.cosine}}) {
        double reach = -std::abs((b.x - a.x) * x + (b.y - a.y) * y);
        for (const auto* box : {&a, &b})
            reach += box->half_x * std::abs(box->cosine * x + box->sine * y) + box->half_y * std::abs(box->cosine * y - box->sine * x);
        depth = std::min(depth, reach);
    }
    return depth;
}

// #10879, LC-42..44: the Rebel artillery company (two MPTLs, two spotters), bought and dropped on stock ground. A player drops it
// anywhere inside an allied point's ring unless a slot lies in fog, meets the hard box of a unit or object, lies in an enemy's
// prevention radius or leaves the map. Tight ground around a launcher is no reason to refuse. The map's neutral points start as the
// Rebel player's, as after a capture. Returns whether the map had tight spots.
bool stock_artillery_drop(const Prepared& prepared) {
    constexpr PlayerId rebel = 2;
    auto fixture = prepared.fixture;
    fixture.match->credits = whole(15000);
    fixture.match->free_starting_units = true;
    fixture.match->start_tech = 1;
    fixture.match->max_tech = 3;
    const auto gates = take(skirmish::authored_land_content_inputs(prepared.tables));
    auto land = take(skirmish::build_land_start(fixture, prepared.inputs, gates));
    const auto& rules = land.content.land.reinforcement;
    for (auto& unit : land.start.setup.units)
        if (unit.owner == land.content.economy.pads.neutral && rules.point(unit.type_id)) unit.owner = rebel;
    const auto producer = [&](const char* name) {
        for (const auto& unit : land.start.setup.units)
            if (unit.owner == rebel && unit.type_id == skirmish::type_id(name)) return unit.entity_id;
        throw std::runtime_error(std::string("missing prebuilt producer ") + name);
    };
    const auto artillery = skirmish::type_id("Rebel_Artillery_Brigade");
    const auto& companies = land.content.land.companies;
    const auto binding = std::find_if(companies.begin(), companies.end(), [&](const auto& row) { return row.type == artillery; });
    if (binding == companies.end()) throw std::runtime_error("the stock artillery company is not bound");
    std::multiset<TypeId> expected;
    for (const auto& member : binding->members) expected.insert(member.type);
    expect(expected == std::multiset<TypeId>{skirmish::type_id("MPTL"), skirmish::type_id("MPTL"), skirmish::type_id("MPTL_Spotter"),
        skirmish::type_id("MPTL_Spotter")}, "the stock artillery company holds two launchers and two spotters");

    // The player's own route: technology two, then the company at the heavy factory.
    const sim::InlineExecutor serial;
    auto world = take(TacticalSession::create(land.start.setup, land.content));
    const auto center = producer("Rebel_Command_Center"), factory = producer("R_Ground_Heavy_Vehicle_Factory");
    must(world.submit({{0, rebel, 1}, {center}, BuyPayload{skirmish::type_id("RC_Level_Two_Tech_Upgrade")}}));
    while (!world.build_allowed(rebel, factory, artillery) && world.completed_tick() < 3000) take(world.step(serial));
    must(world.submit({{world.completed_tick(), rebel, 2}, {factory}, BuyPayload{artillery}}));
    const auto deadline = world.completed_tick() + 1200;
    while (ledger_of(world, rebel)->pool.empty() && world.completed_tick() < deadline) take(world.step(serial));
    expect(ledger_of(world, rebel)->pool == std::vector<TypeId>{artillery}, "the bought artillery company waits in the pool");
    if (ledger_of(world, rebel)->pool.empty()) return false;

    const auto yaw = land.content.economy.player(rebel)->reinforcement_yaw;
    const auto& grid = *world.land_occupancy();
    const auto& terrain = grid.terrain();
    const auto members = world.land_movement()->members();
    const auto units = world.units();
    const auto& players = land.start.setup.players;
    const auto seat = static_cast<std::size_t>(std::find_if(players.begin(), players.end(),
        [&](const auto& row) { return row.player_id == rebel; }) - players.begin());
    // The test this replaced: a clear square around each member as wide as a padded move destination, and clear circles.
    const auto roomy = [&](const std::vector<LandSpawnSlot>& slots) {
        for (std::size_t i = 0; i < slots.size(); ++i) {
            LandPlacementQuery query;
            query.mask = terrain.movement_mask(binding->company.members[i].movement_class).value();
            query.from = query.desired = slots[i].position; query.radius = binding->members[i].locomotion.radius;
            const auto square = land_footprint(sim::math::Fixed::from_raw(query.radius.raw()
                + land_placement_padding(query.radius, binding->formation_spacing).raw()), terrain.spacing());
            const auto column = land_cell_of(query.desired.x, terrain.spacing(), terrain.width());
            const auto row = land_cell_of(query.desired.y, terrain.spacing(), terrain.height());
            if (!column || !row || static_cast<std::int64_t>(*column) + square.low < 0 || static_cast<std::int64_t>(*row) + square.low < 0
                || static_cast<std::int64_t>(*column) + square.high >= terrain.width() || static_cast<std::int64_t>(*row) + square.high >= terrain.height()
                || !grid.admits_footprint(*column + square.low, *row + square.low, *column + square.high, *row + square.high, query.mask)) return false;
            if (land_find_open_position(grid, query).status != LandPlacementStatus::exact) return false;
            for (const auto& member : members)
                if (std::hypot(plain(member.position.x) - plain(query.desired.x), plain(member.position.y) - plain(query.desired.y))
                    < plain(member.profile.radius) + plain(query.radius)) return false;
        }
        return true;
    };
    // Why the original refuses the drop: a reason, "" for none, or "edge" for boxes that touch within a hundredth.
    const auto refusal = [&](const sim::math::Vec3& site, const std::vector<LandSpawnSlot>& slots) -> std::string {
        bool edge = false;
        const auto pitch = plain(terrain.spacing());
        for (std::size_t i = 0; i < slots.size(); ++i) {
            const auto& at = slots[i].position;
            const auto column = land_cell_of(at.x, terrain.spacing(), terrain.width()), row = land_cell_of(at.y, terrain.spacing(), terrain.height());
            if (!column || !row || !terrain.playable_centre(at.x, at.y).value_or(true)) return "off the map";
            const sim::math::Vec3 ground{at.x, at.y, terrain.height_at(at.x, at.y).value_or(sim::math::Fixed{})};
            if (world.fog_cells() && !world.fog_cells()->revealed(seat, ground)) return "fog";
            for (const auto& unit : units) {
                const auto* prevention = rules.prevention(unit.type_id);
                if (prevention && prevention->radius.raw() > 0 && unit.owner != rebel
                    && strictly_within_range(unit.position, ground, prevention->radius, RangeMetric::planar)) return "enemy prevention";
            }
            const auto& body = binding->members[i];
            const bool complete = body.hard_x.raw() > 0 && body.hard_y.raw() > 0;
            PlainBox box{plain(at.x), plain(at.y), 1, 0, plain(complete ? body.hard_x : body.locomotion.radius),
                plain(complete ? body.hard_y : body.locomotion.radius)};
            const auto dx = box.x - plain(site.x), dy = box.y - plain(site.y), length = std::hypot(dx, dy);
            if (length > 0) { box.cosine = dx / length; box.sine = dy / length; }
            for (const auto& member : members) {
                const bool sized = member.hard_x.raw() > 0 && member.hard_y.raw() > 0;
                const auto turn = plain(member.hull_facing()) * 6.283185307179586;
                const auto depth = box_depth(box, {plain(member.position.x), plain(member.position.y), std::cos(turn), std::sin(turn),
                    plain(sized ? member.hard_x : member.profile.radius), plain(sized ? member.hard_y : member.profile.radius)});
                if (depth > 0.01) return "unit";
                edge |= depth > -0.01;
            }
            const auto mask = terrain.movement_mask(binding->company.members[i].movement_class).value();
            for (const auto& object : grid.occupations())
                for (const auto& [bits, cells] : {std::pair{object.primary_passability, &object.primary_cells},
                         std::pair{object.secondary_passability, &object.secondary_cells}}) {
                    if ((bits & mask) == bits) continue;
                    for (const auto cell : *cells) {
                        const auto x = plain(land_cell_centre(cell % terrain.width(), terrain.spacing()));
                        const auto y = plain(land_cell_centre(cell / terrain.width(), terrain.spacing()));
                        if (std::abs(x - box.x) + std::abs(y - box.y) > 2 * (box.half_x + box.half_y + pitch)) continue;
                        const auto depth = box_depth(box, {x, y, 1, 0, pitch / 2, pitch / 2});
                        if (depth > 0.01) return "object";
                        edge |= depth > -0.01;
                    }
                }
        }
        return edge ? "edge" : "";
    };
    std::vector<sim::math::Vec3> open, tight;
    std::map<std::string, std::size_t> refused;
    std::size_t rings = 0, covered = 0, unexplained = 0, wrongly = 0;
    for (const auto& unit : units) {
        const auto* point = rules.point(unit.type_id);
        if (unit.owner != rebel || !point || point->enabling_radius.raw() <= 0) continue;
        ++rings;
        const auto reach = point->enabling_radius.raw() / sim::math::Fixed::scale;
        for (auto dy = -reach; dy <= reach; dy += 25) for (auto dx = -reach; dx <= reach; dx += 25) {
            const sim::math::Vec3 site{sim::math::Fixed::from_raw(unit.position.x.raw() + whole(dx).raw()),
                sim::math::Fixed::from_raw(unit.position.y.raw() + whole(dy).raw()), {}};
            const auto slots = take(land_company_placement_slots(*binding, {site.x, site.y}, yaw));
            if (!std::all_of(slots.begin(), slots.end(), [&](const auto& slot) {
                return within_range(unit.position, {slot.position.x, slot.position.y, {}}, point->enabling_radius, RangeMetric::planar);
            })) continue;
            ++covered;
            const auto why = refusal(site, slots);
            if (take(world.reinforcement_point(rebel, artillery, site))) {
                (roomy(slots) ? open : tight).push_back(site);
                wrongly += !why.empty() && why != "edge";
            } else {
                ++refused[why.empty() ? "no reason" : why];
                unexplained += why.empty();
            }
        }
    }
    std::cout << "artillery drop spots: " << rings << " rings, " << covered << " inside a ring, " << open.size() << " on open ground, "
        << tight.size() << " only on tight ground; refused";
    for (const auto& [why, count] : refused) std::cout << ", " << why << ' ' << count;
    std::cout << "; wrongly accepted " << wrongly << '\n';
    expect(!open.empty(), "the artillery company may be dropped on open ground inside the ring");
    expect(unexplained == 0, "every refused artillery drop has one of the original's reasons");
    expect(wrongly == 0, "no artillery drop is accepted that the original refuses");

    // Land the same purchase on spots spread over both lists. Each must deliver the whole company on ground it can stand on.
    const auto ids = checkpoint::tactical_identities(land.start.setup.content_identity);
    const auto saved = take(checkpoint::save_tactical_checkpoint(world, world.pending_commands(),
        checkpoint::default_seats(land.start.setup), ids));
    std::set<sim::EntityId> before;
    for (const auto& member : world.land_movement()->members()) before.insert(member.object);
    std::vector<sim::math::Vec3> sites;
    for (const auto* list : {&open, &tight})
        for (std::size_t k = 0; k < 4 && k < list->size(); ++k) sites.push_back((*list)[k * list->size() / std::min<std::size_t>(4, list->size())]);
    for (const auto& site : sites) {
        auto game = take(checkpoint::load_tactical_checkpoint(saved, ids,
            [&](const TacticalReplay& replay) { return TacticalSession::from_replay(replay, land.content); }, serial)).session;
        must(game.submit({{game.completed_tick(), rebel, 3}, {}, ReinforcePayload{artillery, site}}));
        take(game.step(serial));
        const auto name = std::to_string(site.x.raw() / sim::math::Fixed::scale) + "," + std::to_string(site.y.raw() / sim::math::Fixed::scale);
        expect(game.land_landings().size() == 1 && ledger_of(game, rebel)->pool.empty(), "the order lands the artillery company at " + name);
        // Taken as each member appears: what happens to it on the ground afterwards is not the drop's.
        std::size_t unloads = 0;
        std::multiset<TypeId> landed;
        auto seen = before;
        for (int tick = 0; tick < 900 && !game.land_landings().empty(); ++tick) {
            const auto step = take(game.step(serial));
            for (const auto& event : step.snapshot->events()) unloads += event.kind == EventKind::reinforcement_unloaded && event.player == rebel;
            for (const auto& member : game.land_movement()->members()) {
                if (!seen.insert(member.object).second) continue;
                const auto unit = game.unit_state(member.object);
                if (!unit || unit->owner != rebel) continue;
                landed.insert(unit->type_id);
                const auto column = land_cell_of(member.position.x, terrain.spacing(), terrain.width());
                const auto row = land_cell_of(member.position.y, terrain.spacing(), terrain.height());
                expect(column && row && grid.admits(*column, *row, member.mask), "each landed artillery member stands on passable ground at " + name);
            }
        }
        expect(unloads == 1 && landed == expected && ledger_of(game, rebel)->pool.empty(),
            "both launchers and both spotters land at " + name);
    }
    return !tight.empty();
}

int installed(const bool artillery_only) {
    const auto root = testing::environment("EAWR_EAW_GAME_ROOT");
    if (!root || root->empty()) { std::cout << "SKIPPED: no game data\n"; return 77; }
    std::vector<vfs::MountSpec> mounts;
    for (const auto* folder : {"corruption", "GameData"})
        mounts.push_back(take(vfs::resolve_manifest_mount(folder, std::filesystem::path(*root) / folder / "Data")).mount);
    const auto filesystem = take(vfs::Vfs::mount(mounts));
    const auto loaded = take(data::load_catalog(filesystem, data::Profile::foc));
    const auto maps = take(skirmish::land_setup_maps(filesystem, loaded.catalog));
    std::vector<std::string> lobby;
    for (const auto& entry : skirmish::setup_factions(loaded.catalog)) lobby.push_back(entry.name);
    const auto has = [&](const std::string_view name) {
        return std::any_of(lobby.begin(), lobby.end(), [&](const auto& row) { return core::iequals(row, name); });
    };
    expect(has("Empire") && has("Rebel"), "the catalog has the Empire and Rebel lobby factions");
    if (!has("Empire") || !has("Rebel")) return checks.finish();
    scene::VfsAssetCache cache(filesystem);

    const auto prepare = [&](const std::string& map_path, const std::optional<sim::math::Fixed> credits = std::nullopt)
        -> std::unique_ptr<Prepared> {
        auto prepared = std::make_unique<Prepared>();
        auto& fixture = prepared->fixture;
        fixture.map = map_path; fixture.seed = 6993;
        fixture.slots = {{1, "Empire", 0, true, {}}, {2, "Rebel", 1, true, {}}};
        units::UnitTables empty;
        const auto discovered = take(skirmish::read_land_start_inputs(fixture, filesystem, loaded.catalog, empty));
        fixture.map_sha256 = discovered.common.map_sha256;
        fixture.match = discovered.common.match_defaults;
        fixture.match->pre_built_base = true;
        if (credits) fixture.match->credits = *credits;
        units::LoadInput load;
        load.domain = BattleDomain::land; load.catalog = &loaded.catalog;
        load.filesystem = &filesystem; const auto access = cache.access(); load.model = access.model;
        std::set<std::string> requested;
        for (const auto& slot : fixture.slots) {
            const auto faction = std::find_if(discovered.factions.begin(), discovered.factions.end(),
                [&](const auto& row) { return row.faction == slot.faction; });
            if (faction != discovered.factions.end()) requested.insert(faction->forces.begin(), faction->forces.end());
        }
        if (requested.empty()) return nullptr;
        load.types.assign(requested.begin(), requested.end());
        prepared->tables = take(units::load_unit_tables(load));
        for (const auto& company : prepared->tables.land_companies)
            for (const auto& member : company.members) requested.insert(member.type);
        load.types.assign(requested.begin(), requested.end());
        prepared->tables = take(units::load_unit_tables(load));
        prepared->inputs = take(skirmish::read_land_start_inputs(fixture, filesystem, loaded.catalog, prepared->tables));
        const auto gates = take(skirmish::authored_land_content_inputs(prepared->tables));
        prepared->land = take(skirmish::build_land_start(fixture, prepared->inputs, gates));
        return prepared;
    };

    // The first stock two-player land map that names Naboo, else the first one that starts.
    const auto naboo = [](const std::string& path) { return core::to_lower(path).find("naboo") != std::string::npos; };
    std::vector<const skirmish::SetupMap*> candidates;
    for (const auto& map : maps) {
        if (!map.unavailable.empty() || map.metadata.capacity != 2U || map.teams.size() < 2) continue;
        candidates.push_back(&map);
    }
    std::stable_partition(candidates.begin(), candidates.end(), [&](const auto* map) { return naboo(map->path); });
    if (artillery_only) {
        // Naboo first. A map whose rings hold open ground only says nothing about tight spots, so look at up to six maps.
        bool tight = false;
        std::size_t looked = 0;
        for (const auto* map : candidates) {
            if (tight || looked == 6) break;
            const auto attempt = prepare(map->path);
            if (!attempt) continue;
            const auto starts = [&](const std::string_view name) {
                return std::any_of(attempt->land.start.units.begin(), attempt->land.start.units.end(),
                    [&](const auto& unit) { return unit.state.owner == 2 && core::iequals(unit.type, name); });
            };
            if (!starts("Rebel_Command_Center") || !starts("R_Ground_Heavy_Vehicle_Factory")) continue;
            ++looked;
            std::cout << "artillery map " << map->path << '\n';
            tight = stock_artillery_drop(*attempt);
        }
        expect(looked > 0, "a stock two-player land map starts the Rebels with a command center and a heavy factory");
        expect(tight, "a stock map accepts the artillery company on tight ground");
        return checks.finish();
    }
    std::unique_ptr<Prepared> prepared;
    const skirmish::SetupMap* chosen = nullptr;
    sim::EntityId factory = 0;
    const TypeId at_st = skirmish::type_id("Imperial_Heavy_Scout_Squad");
    const TypeId level_two_company = skirmish::type_id("Empire_MDU_Company");
    for (const auto* map : candidates) {
        auto attempt = prepare(map->path);
        if (!attempt) continue;
        // Player 1's pre-built Light Factory: the owned structure whose menu sells the AT-ST company.
        for (const auto& unit : attempt->land.start.units) {
            if (unit.state.owner != 1 || !core::iequals(unit.type, "E_Ground_Light_Vehicle_Factory")) continue;
            const auto* menu = attempt->land.content.economy.menu(unit.state.type_id, skirmish::faction_id("Empire"));
            if (menu != nullptr && menu->find(at_st) != nullptr) { factory = unit.state.entity_id; break; }
        }
        if (factory == 0) continue;
        prepared = std::move(attempt); chosen = map; break;
    }
    expect(prepared != nullptr && factory != 0, "a stock two-player land map starts the Empire with a Light Factory that sells the AT-ST company");
    if (!prepared || factory == 0) return checks.finish();
    std::cout << "map " << chosen->path << ", factory entity " << factory << '\n';
    for (const auto& note : prepared->land.notes)
        if (note.find("not offered") != std::string::npos) std::cout << "land note: " << note << '\n';

    const auto& economy = prepared->land.content.economy;
    const auto* menu = economy.menu(prepared->land.start.units[factory - 1].state.type_id, skirmish::faction_id("Empire"));
    expect(menu != nullptr && menu->station_producer, "LR4-01: the factory has a producer menu for its owner's faction");
    if (!menu) return checks.finish();
    std::size_t sold = 0, upgrades = 0;
    for (const auto& option : menu->options) {
        if (option.kind == BuildKind::unit) { if (option.available) ++sold; }
        else if (option.kind == BuildKind::upgrade) {
            ++upgrades;
            const bool first = option.type == skirmish::type_id("EL_Enhanced_Reactors_L1_Upgrade");
            if (first || option.type == skirmish::type_id("EL_Enhanced_Reactors_L2_Upgrade")) {
                expect(option.available && option.disabled_reason.empty() && option.queue == BuildQueue::upgrades
                    && option.price == whole(first ? 400 : 825) && option.build_frames == (first ? 15U : 20U) * 30,
                    "both reactor tiers are supported with their authored price and duration");
            } else {
                const bool lower = option.type == skirmish::type_id("EL_Light_Reflective_Armor_L1_Upgrade");
                expect((lower || option.type == skirmish::type_id("EL_Light_Reflective_Armor_L2_Upgrade"))
                    && option.available && option.disabled_reason.empty() && option.queue == BuildQueue::upgrades
                    && option.price == whole(lower ? 575 : 850) && option.build_frames == (lower ? 14U : 22U) * 30,
                    "both light vehicle blocks bind to the scout company with their authored costs");
            }
        }
    }
    std::cout << "factory menu: " << menu->options.size() << " entries, " << sold << " companies on sale, " << upgrades << " upgrades listed\n";
    expect(sold >= 1, "the factory sells at least one company");
    expect(upgrades == 4, "both levels each of redirect and speed are listed at the light factory");

    const auto* option = menu->find(at_st);
    expect(option != nullptr && option->kind == BuildKind::unit && option->available && option->queue == BuildQueue::units
            && option->price == whole(900) && option->build_frames == 25 * 30 && option->requirements.prerequisites.empty(),
        "LR4-05/06: the AT-ST company is a 900 credit unit entry of 25 seconds with no prerequisite (tech 1)");
    if (!option) return checks.finish();

    const sim::InlineExecutor serial;
    auto session = take(TacticalSession::create(prepared->land.start.setup, prepared->land.content));
    expect(session.build_allowed(1, factory, at_st), "the owner may buy the AT-ST company at the start");
    expect(!session.build_allowed(2, factory, at_st), "the other player may not buy from the owner's factory");
    // A company that names a prerequisite upgrade the player does not hold is not on sale at the start.
    const auto* gated = menu->find(level_two_company);
    expect(gated != nullptr && !gated->requirements.prerequisites.empty() && !session.build_allowed(1, factory, level_two_company),
        "the tech-two company is on the menu behind its prerequisite upgrade, which the start does not hold");

    // The structures pay income, so the credits are read against a control session that never buys: the difference is the price.
    auto control = take(TacticalSession::create(prepared->land.start.setup, prepared->land.content));
    expect(ledger_of(session, 1) != nullptr && ledger_of(control, 1) != nullptr, "player 1 has an economy account");
    if (!ledger_of(session, 1) || !ledger_of(control, 1)) return checks.finish();
    const auto spent = [&] {
        const auto* bought = ledger_of(session, 1);
        const auto* idle = ledger_of(control, 1);
        return bought && idle ? sim::math::Fixed::from_raw(idle->credits.raw() - bought->credits.raw()) : sim::math::Fixed{};
    };
    must(session.submit({{0, 1, 1}, {factory}, BuyPayload{at_st}}));
    take(session.step(serial));
    take(control.step(serial));
    const auto after = ledger_of(session, 1);
    expect(after != nullptr && spent() == whole(900), "LR4-03: the credits drop by 900 when the buy is accepted");
    expect(after != nullptr && after->queues[0].size() == 1 && after->queues[0].front().type == at_st
            && after->queues[0].front().station == factory && after->queues[0].front().frames == 25 * 30 && after->pool.empty(),
        "the company is queued at its factory for the build time and is not in the pool yet");
    std::uint64_t arrived = 0;
    for (std::uint64_t tick = 1; tick < 25 * 30 + 30; ++tick) {
        take(session.step(serial));
        take(control.step(serial));
        const auto* account = ledger_of(session, 1);
        if (account && !account->pool.empty()) { arrived = tick + 1; break; }
    }
    const auto* done = ledger_of(session, 1);
    std::cout << "AT-ST company in the pool after " << arrived << " frames\n";
    expect(arrived >= 25 * 30 && arrived <= 25 * 30 + 5 && done != nullptr && done->pool.size() == 1 && done->pool.front() == at_st
            && done->queues[0].empty(),
        "LR4-05: the finished company joins the reinforcement pool at the build time (the player calls it in)");
    expect(spent() == whole(900), "finishing the build takes no further credits");
    const auto serial_state = session.canonical_state_bytes();

    // #7190: where a player may drop the company: the half-radius ring of the owner's allied reinforcement points, the first
    // point `admits` accepts, and one point far outside every radius.
    const auto drop_points = [&](const auto& admits) {
        const auto& rules = prepared->land.content.land.reinforcement;
        const auto scale = static_cast<double>(sim::math::Fixed::scale);
        const auto at_point = [&](const double x, const double y) {
            return sim::math::Vec3{sim::math::Fixed::from_raw(static_cast<std::int64_t>(x * scale)),
                sim::math::Fixed::from_raw(static_cast<std::int64_t>(y * scale)), sim::math::Fixed{}};
        };
        std::pair<std::optional<sim::math::Vec3>, std::optional<sim::math::Vec3>> found;
        for (const auto& unit : prepared->land.start.units) {
            const auto* point = rules.point(unit.state.type_id);
            if (unit.state.owner != 1 || point == nullptr || point->enabling_radius.raw() <= 0) continue;
            const double px = static_cast<double>(unit.state.position.x.raw()) / scale;
            const double py = static_cast<double>(unit.state.position.y.raw()) / scale;
            const double radius = static_cast<double>(point->enabling_radius.raw()) / scale;
            if (!found.second) found.second = at_point(px + radius * 40.0, py + radius * 40.0);
            for (int step = 0; step < 8 && !found.first; ++step) {
                const double angle = 3.14159265358979 * 2.0 * step / 8.0;
                const auto candidate = at_point(px + radius * 0.5 * std::cos(angle), py + radius * 0.5 * std::sin(angle));
                if (admits(candidate)) found.first = candidate;
            }
        }
        return found;
    };
    stock_research(*prepared, drop_points);

    // One local human, the same mounted map and the same paid closure.
    // Require a previously filtered named hero and an actual creation at an admitted point.
    {
        auto local = prepared->fixture;
        local.slots.back().human = false;
        units::LoadInput load;
        load.domain = BattleDomain::land;
        load.catalog = &loaded.catalog;
        load.filesystem = &filesystem;
        load.model = cache.access().model;
        const auto gates = take(skirmish::authored_land_content_inputs(prepared->tables));
        units::UnitTables extra;
        skirmish::LandDeployedSellers console_sellers;
        auto expanded = take(skirmish::build_land_console_start(local, prepared->inputs, gates, load, extra, console_sellers));
        skirmish::LandDeployedSellers ordinary_sellers;
        const auto ordinary = take(skirmish::build_land_start(local, prepared->inputs, gates, load, ordinary_sellers));
        auto models = prepared->tables;
        skirmish::merge_land_pad_types(models, prepared->inputs.pad_tables);
        skirmish::merge_land_console_types(models, extra);
        // WPR-51, WHE-11/13/14/53: a held bonus reaches every allied unit of its category, also one created later, whatever
        // created it. So recharge research may gain types only the console places; nothing else in the list may change.
        std::set<TypeId> console_types;
        for (const auto& row : extra.land_companies) {
            console_types.insert(skirmish::type_id(row.id));
            for (const auto& member : row.members) {
                console_types.insert(skirmish::type_id(member.type));
                console_types.insert(skirmish::type_id(member.body_type()));
            }
        }
        auto console_upgrades = expanded.content.economy.upgrades;
        const auto& ordinary_upgrades = ordinary.content.economy.upgrades;
        std::size_t console_recipients = 0;
        for (std::size_t i = 0; i < console_upgrades.size() && i < ordinary_upgrades.size(); ++i)
            for (std::size_t slot = 0; slot < console_upgrades[i].bonuses.size() && slot < ordinary_upgrades[i].bonuses.size(); ++slot) {
                if (!console_upgrades[i].bonuses[slot].ability_recharge.raw()) continue;
                const auto& known = ordinary_upgrades[i].bonuses[slot].applicable;
                console_recipients += std::erase_if(console_upgrades[i].bonuses[slot].applicable, [&](const TypeId type) {
                    return console_types.contains(type) && !std::binary_search(known.begin(), known.end(), type);
                });
            }
        expect(console_recipients > 0, "recharge research also reaches matching types only the console can place");
        expect(expanded.content.economy.menus == ordinary.content.economy.menus
            && console_upgrades == ordinary_upgrades
            && expanded.start.setup.units == ordinary.start.setup.units
            && expanded.start.setup.content_identity != ordinary.start.setup.content_identity,
            "additional mounted content has its own identity without new purchases or start objects");
        // An ordinary checkpoint still recovers against its original bindings.
        {
            const auto& setup = ordinary.start.setup;
            auto prior = take(TacticalSession::create(setup, ordinary.content));
            take(prior.step(serial));
            const auto ids = checkpoint::tactical_identities(setup.content_identity);
            const auto saved = take(checkpoint::save_tactical_checkpoint(prior, prior.pending_commands(),
                checkpoint::default_seats(setup), ids));
            auto recovered = take(checkpoint::load_tactical_checkpoint(saved, ids,
                [&](const TacticalReplay& replay) { return TacticalSession::from_replay(replay, ordinary.content); }, serial));
            expect(recovered.work.resimulated_ticks == 0 && recovered.session.canonical_state_bytes() == prior.canonical_state_bytes(),
                "ordinary content still restores directly after mounting console companies");
        }
        expanded.start.setup.debug_permitted = true;
        const auto& companies = expanded.content.land.companies;
        std::set<TypeId> member_types;
        for (const auto& company : models.land_companies)
            for (const auto& member : company.members) member_types.insert(skirmish::type_id(member.body_type()));
        const auto text_database = take(data::ui::load_language_text_database(filesystem, "ENGLISH"));
        data::ui::TextLookup lookup(text_database);
        std::map<std::string, std::string, std::less<>> labels;
        for (const auto& binding : companies) {
            const auto& id = binding.company.id;
            auto label = presentation::live::console_type_label(loaded.catalog, lookup, id);
            if (!label.empty()) labels.emplace(id, std::move(label));
        }
        namespace console = presentation::console;
        struct Sequences final : console::SequenceSource {
            presentation::ui::CommandScheduler scheduler{1, 2}; // the paid order below takes sequence 1
            std::uint64_t next(PlayerId) override { return scheduler.reserve_sequence(); }
        };
        console::BattleFacts facts;
        facts.space = false;
        facts.me = 1;
        facts.players = {{1, local.slots.front().faction, true}, {2, local.slots.back().faction, true}};
        facts.types = presentation::live::land_console_types(expanded.content.land, expanded.content.economy,
            models, member_types, labels, std::cerr);
        {
            std::set<TypeId> slots;
            const auto& pad_rules = expanded.content.economy;
            for (const auto& child : pad_rules.pads.construction) {
                slots.insert(child.type);
                slots.insert(child.constructed);
            }
            for (const auto& row : expanded.content.land.console_structures) slots.insert(row.type);
            auto structures = facts;
            structures.types.clear();
            structures.permitted = local_land_console_permitted(expanded.start.setup, structures.me);
            Sequences site_sequences;
            structures.sequences = &site_sequences;
            presentation::live::append_land_console_structures(structures.types, expanded.start.setup, expanded.content,
                models, slots, labels, std::cerr);
            const auto choices = console::BattleNames(structures).names(console::ArgumentType::type);
            expect(!choices.empty(), "the mounted fixed pads offer drawable completed structures");
            for (const auto& choice : choices) {
                expect(choice.id == skirmish::type_id(choice.name) && !pad_rules.pads.child(choice.id)
                    && (land_console_freestanding(expanded.content.land, pad_rules, expanded.content.durability,
                            expanded.content.abilities, choice.id)
                        || std::any_of(pad_rules.pads.construction.begin(), pad_rules.pads.construction.end(),
                            [&](const auto& child) { return child.constructed == choice.id; })),
                    "the console uses the effective construction result, never the unfinished offer");
            }
            // WRB-02: a building's disabled block needs no service, so the console still offers it.
            expect(std::any_of(choices.begin(), choices.end(), [&](const auto& choice) {
                const auto* carrier = expanded.content.abilities.find(choice.id);
                return carrier && std::any_of(carrier->special.begin(), carrier->special.end(),
                    [](const auto& handler) { return handler.kind == SpecialAbilityKind::redirect_blaster; });
            }), "a building with a passive block stays a console choice");
            facts.types.insert(facts.types.end(), structures.types.begin(), structures.types.end());
            structures.types = facts.types;
            std::set<TypeId> ids;
            for (const auto& entry : facts.types)
                expect(ids.insert(entry.id).second, "the viewer catalog resolves each typed id to one result");
            bool created = false;
            auto sites = take(TacticalSession::create(expanded.start.setup, expanded.content));
            for (const auto& pad : expanded.start.setup.units) {
                if (pad.owner != 1 || !sites.pads().contains(pad.entity_id) || sites.pads().at(pad.entity_id).constructed) continue;
                const auto faction = skirmish::faction_id(local.slots.front().faction);
                const auto choice = std::find_if(choices.begin(), choices.end(), [&](const auto& candidate) {
                    return land_console_structure(expanded.content.land, pad_rules, expanded.content.durability,
                        expanded.content.abilities, pad.type_id, faction, candidate.id) != nullptr;
                });
                if (choice == choices.end() || !take(sites.pad_build_allowed(1, pad.entity_id))) continue;
                structures.cursor = pad.position;
                auto result = console::execute_battle_line("su " + std::string(choice->name), structures);
                if (result.refused || result.commands.size() != 1) throw std::runtime_error("expected a typed pad result");
                auto build = take(TacticalSession::create(expanded.start.setup, expanded.content));
                const auto cursor = build.next_entity_id();
                must(build.submit(result.commands.front()));
                take(build.step(serial));
                const auto child = build.unit_state(cursor);
                if (!child) continue; // paid proximity alone does not establish a clear footprint
                expect(child->type_id == choice->id && child->owner == 1 && !child->purchase_token
                    && build.pads().at(pad.entity_id).constructed == cursor && !build.pad_sale_allowed(1, cursor)
                    && build.next_entity_id() == cursor + 1, "the typed completed name produces one linked physical child");
                created = true;
                break;
            }
            expect(created, "an owned empty stock pad accepts a typed result at a legal point");
            // #10887: a paid site is a dynamic child too. Only console creations get a free-standing body.
            bool paid = false;
            for (const auto& pad : expanded.start.setup.units) {
                if (paid || pad.owner != 1 || !sites.pads().contains(pad.entity_id) || sites.pads().at(pad.entity_id).constructed)
                    continue;
                const auto* pad_menu = pad_rules.menu(pad.type_id, skirmish::faction_id(local.slots.front().faction));
                if (!pad_menu) continue;
                for (const auto& pad_option : pad_menu->options) {
                    auto probe = take(TacticalSession::create(expanded.start.setup, expanded.content));
                    must(probe.submit({{0, 1, 1}, {pad.entity_id}, PadBuildPayload{pad_option.type}}));
                    take(probe.step(serial));
                    const auto started = probe.pads().at(pad.entity_id).under_construction;
                    if (!started) continue;
                    // Give the site's type a console footprint, whatever the mounted data authors for it.
                    auto content = expanded.content;
                    auto& footprints = content.land.console_structures;
                    const auto type = probe.unit_state(started)->type_id;
                    const auto at = std::lower_bound(footprints.begin(), footprints.end(), type,
                        [](const auto& row, TypeId key) { return row.type < key; });
                    if (at == footprints.end() || at->type != type)
                        footprints.insert(at, {type, sim::math::Fixed::from_raw(10 * sim::math::Fixed::scale),
                            sim::math::Fixed::from_raw(10 * sim::math::Fixed::scale), units::LandCollisionGroup::high_obstacle});
                    auto game = take(TacticalSession::create(expanded.start.setup, content));
                    must(game.submit({{0, 1, 1}, {pad.entity_id}, PadBuildPayload{pad_option.type}}));
                    take(game.step(serial));
                    take(game.step(serial));
                    const auto site = game.pads().at(pad.entity_id).under_construction;
                    if (!site) continue;
                    const auto bodies = checkpoint_detail::Access::state_for_testing(game).land->movement.pads();
                    expect(std::none_of(bodies.begin(), bodies.end(), [&](const auto& body) { return body.object == site; }),
                        "a paid construction site gets no second collision body");
                    paid = true;
                    break;
                }
            }
            expect(paid, "a paid construction site was started");
        }
        const auto names = console::BattleNames(facts).names(console::ArgumentType::type);
        // #10887: buildings that pay their owner are offered with their income.
        for (const std::string_view name : {"Imperial_Command_Center", "Rebel_Command_Center"}) {
            expect(std::any_of(names.begin(), names.end(), [&](const auto& entry) { return entry.name == name; }),
                "the console offers " + std::string(name));
            expect(expanded.content.economy.earner_stream(skirmish::type_id(name)) != nullptr,
                std::string(name) + " has its income");
        }
        // #10887: the original also places a single body and a structure on open ground.
        // The last one heals allies around it.
        for (const auto& name : {"AT_ST_Walker", "Han_Solo", "E_Ground_Barracks", "Empire_Buildable_Bacta_Tank"}) {
            const auto type = skirmish::type_id(name);
            const bool listed = std::any_of(names.begin(), names.end(), [&](const auto& entry) { return entry.name == name; });
            expect(listed, std::string("the console offers ") + name);
            if (!listed) {
                // Which admission input refused it.
                const auto& content = expanded.content;
                const auto* point = content.economy.pads.point(type);
                const auto* health = content.durability.find(type);
                const auto* actions = content.abilities.find(type);
                std::cerr << name << ": footprint=" << std::any_of(content.land.console_structures.begin(),
                    content.land.console_structures.end(), [&](const auto& row) { return row.type == type; })
                    << " hull=" << (health ? health->max_hull.raw() : -1) << " point=" << (point != nullptr)
                    << " build_pad=" << (point && point->build_pad)
                    << " actions=" << (actions != nullptr) << " capacity=" << content.land.reinforcement.capacity(type)
                    << " replacement=" << (content.economy.pads.replacement(type) != nullptr) << '\n';
                for (const auto& company : extra.land_companies)
                    if (!company.members.empty() && company.members.front().type == name)
                        std::cerr << name << ": decoded company " << company.id << '\n';
                for (const auto& row : expanded.notes)
                    if (row.find(name) != std::string::npos) std::cerr << row << '\n';
            }
            Sequences sequences;
            auto request = facts;
            request.sequences = &sequences;
            request.permitted = local_land_console_permitted(expanded.start.setup, request.me);
            const auto place = [&](const auto& candidate) {
                request.cursor = candidate;
                auto typed = console::execute_battle_line("su " + std::string(name), request);
                if (typed.refused || typed.commands.size() != 1) return std::optional<TacticalSession>{};
                auto game = take(TacticalSession::create(expanded.start.setup, expanded.content));
                const auto first = game.next_entity_id();
                must(game.submit(typed.commands.front()));
                take(game.step(serial));
                if (!game.unit_state(first)) return std::optional<TacticalSession>{};
                return std::optional<TacticalSession>{std::move(game)};
            };
            const auto site = drop_points([&](const auto& candidate) { return place(candidate).has_value(); }).first;
            expect(site.has_value(), std::string("an open point admits ") + name);
            if (!site) continue;
            auto game = std::move(*place(*site));
            take(game.step(serial));
            const auto ids = checkpoint::tactical_identities(expanded.start.setup.content_identity);
            const auto saved = take(checkpoint::save_tactical_checkpoint(game, game.pending_commands(),
                checkpoint::default_seats(expanded.start.setup), ids));
            auto recovered = take(checkpoint::load_tactical_checkpoint(saved, ids,
                [&](const TacticalReplay& replay) { return TacticalSession::from_replay(replay, expanded.content); }, serial));
            expect(recovered.session.canonical_state_bytes() == game.canonical_state_bytes(),
                std::string("direct restore keeps ") + name);
            const auto replay = take(parse_replay(take(write_replay(game.record()))));
            auto replayed = take(TacticalSession::from_replay(replay, expanded.content));
            for (std::uint64_t tick = 0; tick < replay.final_tick_count; ++tick) take(replayed.step(serial));
            expect(replayed.canonical_state_bytes() == game.canonical_state_bytes(), std::string("replay keeps ") + name);
            if (std::string_view(name) != "E_Ground_Barracks") continue;
            // The same point and one inside the placed footprint are occupied now.
            for (const auto offset : {0, 20}) {
                auto again = *site;
                again.x = sim::math::Fixed::from_raw(again.x.raw() + offset * sim::math::Fixed::scale);
                request.cursor = again;
                auto typed = console::execute_battle_line("su " + std::string(name), request);
                if (typed.refused || typed.commands.size() != 1) throw std::runtime_error("expected a typed structure order");
                auto order = typed.commands.front();
                order.key.tick = game.completed_tick();
                const auto next = game.next_entity_id();
                must(game.submit(order));
                take(game.step(serial));
                expect(!game.unit_state(next), "a structure is refused on an occupied point");
            }
        }
        // #10887: the owner's case. With no reinforcement point anywhere the drop is refused, and a typed company still
        // lands on open ground, as the original's spawnunit has no zone.
        for (const std::string_view name : {"Destroyer_Droid_Company", "DarkTrooper_P1_Company"}) {
            const auto type = skirmish::type_id(name);
            Sequences sequences;
            auto request = facts;
            request.sequences = &sequences;
            request.permitted = local_land_console_permitted(expanded.start.setup, request.me);
            auto unzoned = expanded.content;
            expect(unzoned.land.reinforcement.use_points, "the stock skirmish requires reinforcement points");
            unzoned.land.reinforcement.points.clear();
            auto probe = take(TacticalSession::create(expanded.start.setup, unzoned));
            const auto site = drop_points([&](const auto& candidate) {
                if (take(probe.reinforcement_point(1, type, candidate))) return false;
                request.cursor = candidate;
                const auto typed = console::execute_battle_line("su " + std::string(name), request);
                if (typed.refused || typed.commands.size() != 1) return false;
                auto game = take(TacticalSession::create(expanded.start.setup, unzoned));
                const auto first = game.next_entity_id();
                must(game.submit(typed.commands.front()));
                take(game.step(serial));
                return game.unit_state(first).has_value();
            }).first;
            expect(site.has_value(), std::string("su places ") + std::string(name) + " outside every reinforcement zone");
        }
        expect(std::any_of(names.begin(), names.end(), [&](const auto& name) {
            const auto label = labels.find(name.name);
            return label != labels.end() && name.display == label->second && name.display != name.name;
        }), "completion shows the mounted company text alongside its id");
        const auto matches = console::complete("Darth_Team_Land", names);
        expect(std::any_of(matches.begin(), matches.end(), [](const auto& match) {
            return match.name == "Darth_Team_Land_MP" && match.id == skirmish::type_id(match.name);
        }), "completion offers the mounted hero by its company name");
        const auto veers = skirmish::type_id("General_Veers_Team");
        expect(std::any_of(names.begin(), names.end(), [&](const auto& name) {
            return name.name == "General_Veers_Team" && name.id == veers;
        }), "completion offers the mounted company under its wrapper identity");
        expect(std::any_of(extra.land_companies.begin(), extra.land_companies.end(), [&](const auto& company) {
            return std::any_of(names.begin(), names.end(), [&](const auto& name) { return name.name == company.id; });
        }), "the viewer offers a drawable company beyond the ordinary roster");
        const auto offered = [&](const LandCompanyBinding& row) {
            return land_console_company(expanded.content.land, row, expanded.content.economy);
        };
        expect(std::any_of(companies.begin(), companies.end(), [&](const auto& row) {
            return offered(row) && std::all_of(row.company.members.begin(), row.company.members.end(), [&](const auto& member) {
                const auto* model = models.find(member.body_type());
                return model && !model->model_path.empty();
            }) && std::any_of(extra.land_companies.begin(), extra.land_companies.end(),
                [&](const auto& decoded) { return decoded.id == row.company.id; });
        }), "at least one eligible company comes from beyond the start and pad menus");
        for (const auto& name : {"Darth_Team_Land_MP", "Field_Com_Empire_Team", "Empire_MDU_Company"})
            expect(std::any_of(companies.begin(), companies.end(), [&](const auto& row) {
                return row.type == skirmish::type_id(name) && offered(row);
            }), "the named hero, field command and tier-two mobile defense companies are offered");
        std::set<TypeId> spawned;
        for (const auto& row : companies) {
            if ((row.type != skirmish::type_id("Darth_Team_Land_MP") && row.type != veers) || !offered(row)
                || std::none_of(row.company.members.begin(), row.company.members.end(),
                    [](const auto& member) { return member.named_hero; })) continue;
            auto game = take(TacticalSession::create(expanded.start.setup, expanded.content));
            const auto site = drop_points([&](const auto& candidate) {
                return take(game.reinforcement_point(1, row.type, candidate));
            }).first;
            if (!site) continue;
            auto missing_slot = member_types;
            missing_slot.erase(row.members.front().type);
            std::ostringstream notes;
            const auto incomplete = presentation::live::land_console_types(expanded.content.land, expanded.content.economy,
                models, missing_slot, labels, notes);
            expect(std::none_of(incomplete.begin(), incomplete.end(), [&](const auto& type) { return type.id == row.type; })
                && notes.str().find(row.company.id) != std::string::npos, "a missing member slot excludes and identifies the company");
            const auto first = game.next_entity_id();
            must(game.submit({{0, 1, 1}, {factory}, BuyPayload{at_st}}));
            Sequences sequences;
            auto request = facts;
            request.sequences = &sequences;
            request.cursor = *site;
            const auto line = "su " + row.company.id;
            expect(console::execute_battle_line(line, request).refused, "typed hero creation needs permission");
            request.permitted = local_land_console_permitted(expanded.start.setup, request.me);
            expect(console::execute_battle_line(line + " 2", request).refused
                && console::execute_battle_line("victory", request).refused, "the count and land command gates stay in force");
            auto typed = console::execute_battle_line(line, request);
            if (typed.refused || typed.commands.size() != 1) throw std::runtime_error("expected one typed land hero order");
            must(sequences.scheduler.issue_debug(std::move(typed.commands)));
            auto orders = sequences.scheduler.take(0);
            if (orders.size() != 1 || orders.front().key.sequence != 2) throw std::runtime_error("unexpected hero sequence");
            must(game.submit(orders.front()));
            take(game.step(serial));
            const auto* account = ledger_of(game, 1);
            const auto hero_root = game.unit_state(first);
            expect(hero_root && hero_root->type_id == row.type && hero_root->owner == 1 && game.unit_state(first + 1)
                && game.unit_state(first + 1)->type_id == row.members.front().type
                && game.debug_use_records(0).size() == 1 && game.debug_use_records(0).front().accepted
                && !game.production_counts(1, row.type).current_player && account && account->queues[0].size() == 1
                && account->queues[0].front().type == at_st && account->pool.empty()
                && !game.build_allowed(1, factory, level_two_company),
                "a named hero spawns without buying it, dropping the AT-ST order or unlocking research");
            if (row.type == veers) {
                const auto walker = game.unit_state(first + 1);
                expect(walker && walker->type_id == skirmish::type_id("Veers_AT_AT_Walker")
                    && walker->contained.size() == 1 && walker->contained.front().type_id == skirmish::type_id("General_Veers")
                    && walker->contained.front().entity_id == first + 2 && walker->contained.front().parent == first + 1
                    && !walker->contained.front().combat_preserved && !game.unit_state(first + 2),
                    "the console uses the walker model and keeps the officer aboard");
            }
            const auto ids = checkpoint::tactical_identities(expanded.start.setup.content_identity);
            const auto saved = take(checkpoint::save_tactical_checkpoint(game, game.pending_commands(),
                checkpoint::default_seats(expanded.start.setup), ids));
            auto recovered = take(checkpoint::load_tactical_checkpoint(saved, ids,
                [&](const TacticalReplay& replay) { return TacticalSession::from_replay(replay, expanded.content); }, serial));
            expect(recovered.work.resimulated_ticks == 0 && recovered.session.canonical_state_bytes() == game.canonical_state_bytes()
                && !recovered.session.production_counts(1, row.type).current_player, "installed hero and purchase restore directly");
            auto replayed = take(TacticalSession::from_replay(take(parse_replay(take(write_replay(game.record())))), expanded.content));
            take(replayed.step(serial));
            expect(replayed.canonical_state_bytes() == game.canonical_state_bytes(), "installed hero and purchase replay");
            std::cout << "Land console hero " << row.company.id << '\n';
            spawned.insert(row.type);
        }
        expect(spawned.contains(skirmish::type_id("Darth_Team_Land_MP")), "a previously refused mounted named hero has a legal placement");
        expect(spawned.contains(veers), "the mounted walker has a legal typed placement");
    }

    // #7118: the bought company is called down (Reinforce from the pool) and then counts against the population. LC-107 ASSUMPTION,
    // unobserved in retail (#7048): the factory-bought company counts like any called-down company once it lands; the free start
    // forces count for nothing (LC-50, 0/9), so the count before the call-down is 0 and the count after is the company's value.
    {
        std::uint32_t company_population = 0;
        for (const auto& binding : prepared->land.content.land.companies)
            if (binding.type == at_st) company_population = binding.company.population_value.value_or(0);
        std::cout << "AT-ST company population value " << company_population << '\n';
        expect(company_population > 0, "the AT-ST company authors a population value to count");
        const auto owner_view = [](const TacticalSnapshot& snapshot) -> const EconomyView* {
            for (const auto& row : snapshot.economy()) if (row.player == 1) return &row;
            return nullptr;
        };
        const auto idle_step = take(session.step(serial));
        const auto* waiting = owner_view(*idle_step.snapshot);
        expect(waiting != nullptr && waiting->population == 0 && waiting->pool.size() == 1,
            "LC-107: a finished company waiting in the pool is not counted against the population");
        // #7190: the player's call-down. The drop preview and the drop check ask the session where the company may land
        // (reinforcement_point: the land rules, read-only), then the player's Reinforce command carries the click. The point
        // is found the way a player would, inside an allied reinforcement point's enabling radius; a point out of every
        // radius is refused by the query and, as a command, by the simulation with its own reason.
        const auto [good, far_away] = drop_points([&](const sim::math::Vec3& candidate) {
            const auto verdict = session.reinforcement_point(1, at_st, candidate);
            return verdict && verdict.value();
        });
        expect(good.has_value(), "#7190: the query admits the bought company inside an allied reinforcement point's radius");
        expect(far_away.has_value(), "the owner starts with an allied reinforcement point");
        if (good && far_away) {
            const auto before = session.canonical_state_bytes();
            const auto inside = session.reinforcement_point(1, at_st, *good);
            const auto outside = session.reinforcement_point(1, at_st, *far_away);
            const auto wrong_company = session.reinforcement_point(1, 1, *good);
            expect(inside && inside.value(), "#7190: the same point is admitted again (the query keeps nothing)");
            expect(outside && !outside.value(), "#7190: a point out of every allied reinforcement radius is refused by the query");
            expect(wrong_company && !wrong_company.value(), "#7190: a type that is no land company is refused by the query");
            expect(session.canonical_state_bytes() == before, "#7190: the query writes nothing to the session state");
            const auto call_tick = session.completed_tick() + 2;
            std::cout << "population cap " << (waiting != nullptr ? waiting->population_cap : 0U) << ", call-down tick " << call_tick << '\n';
            // The refused click first (the pool entry stays), then the click inside the radius.
            must(session.submit({{call_tick, 1, 99}, {}, ReinforcePayload{at_st, *far_away}}));
            must(session.submit({{call_tick + 1, 1, 100}, {}, ReinforcePayload{at_st, *good}}));
        }
        bool unloaded = false, refused_far = false, accepted_good = false;
        RejectReason far_reason = RejectReason::none;
        std::uint32_t landed_population = 0;
        for (std::uint64_t step = 0; step < 900 && !unloaded; ++step) {
            const auto stepped = take(session.step(serial));
            for (const auto& event : stepped.snapshot->events()) {
                if (event.sequence == 99 && event.kind == EventKind::order_rejected) { refused_far = true; far_reason = event.reason; }
                if (event.sequence == 100 && event.kind == EventKind::order_accepted) accepted_good = true;
                if (event.sequence == 100 && event.kind == EventKind::order_rejected)
                    std::cout << "call-down rejected, reason " << static_cast<int>(event.reason) << " at tick " << event.tick << '\n';
                if (event.kind == EventKind::reinforcement_unloaded) unloaded = true;
            }
            if (!unloaded) continue;
            const auto* view = owner_view(*stepped.snapshot);
            if (view != nullptr) landed_population = view->population;
        }
        std::cout << "call-down: accepted " << accepted_good << ", unloaded " << unloaded
            << ", landings in flight " << session.land_landings().size() << ", tick " << session.completed_tick() << '\n';
        expect(refused_far && far_reason == RejectReason::invalid_position,
            "#7190: a drop out of every radius is rejected with the simulation's invalid_position reason");
        expect(accepted_good, "LC-107: the player's drop inside the radius is accepted and the bought company is called down from the pool");
        expect(unloaded, "the called-down company unloads its members");
        const auto* after_landing = ledger_of(session, 1);
        expect(after_landing != nullptr && after_landing->pool.empty(), "the called-down company leaves the pool");
        expect(landed_population > 0 && landed_population <= company_population,
            "LC-107 (assumed, retail unobserved #7048): the called-down bought company counts against the population");
        std::cout << "population after the call-down " << landed_population << " of " << company_population << '\n';
    }

    // #7190: the same player path through the live adapter the viewer drives (LiveSession): the buy, the pool entry, the drop
    // preview and drop check (reinforcement_point), the Reinforce command and the landed company in the published snapshot.
    {
        platform::LiveSession::Options options;
        options.workers = 2;
        options.pacing = platform::LiveSession::Pacing::driven;
        auto live = take(platform::LiveSession::start(prepared->land.start.setup, prepared->land.content, options));
        must(live->submit({1, {factory}, BuyPayload{at_st}, std::nullopt}));
        const std::uint64_t built = arrived + 5;
        live->advance_to(built);
        expect(live->wait_for(built, std::chrono::seconds(120)), "live land session reaches the end of the company's build");
        const auto owner_row = [](const TacticalSnapshot& snapshot) -> const EconomyView* {
            for (const auto& row : snapshot.economy()) if (row.player == 1) return &row;
            return nullptr;
        };
        const auto frame = live->frame();
        const auto* pooled = frame.latest ? owner_row(*frame.latest) : nullptr;
        expect(pooled != nullptr && pooled->pool.size() == 1 && pooled->pool.front() == at_st,
            "#7190: the bought company is in the pool the reinforcement pane lists");
        const auto instances_before = frame.latest ? frame.latest->instances().size() : 0U;
        // #7251: the roster the view binds its drawn ships and squads from, before the company lands.
        const auto roster_before = live->land_roster();
        const auto [live_good, live_far] = drop_points([&](const sim::math::Vec3& candidate) {
            for (int attempt = 0; attempt < 50; ++attempt) {
                if (const auto verdict = live->reinforcement_point(1, at_st, candidate)) return *verdict;
            }
            return false;
        });
        expect(live_good.has_value() && live_far.has_value(), "#7190: the live drop check admits a point inside an allied reinforcement radius");
        if (live_good && live_far) {
            const auto outside = live->reinforcement_point(1, at_st, *live_far);
            expect(outside.has_value() && !*outside, "#7190: the live drop check refuses a point out of every radius");
            must(live->submit({1, {}, ReinforcePayload{at_st, *live_good}, std::nullopt}));
            const std::uint64_t landed = built + 900;
            live->advance_to(landed);
            expect(live->wait_for(landed, std::chrono::seconds(120)), "live land session runs through the company's landing");
            const auto after_frame = live->frame();
            const auto* after_row = after_frame.latest ? owner_row(*after_frame.latest) : nullptr;
            expect(after_row != nullptr && after_row->pool.empty(), "#7190: the dropped company leaves the pool");
            expect(after_frame.latest && after_frame.latest->instances().size() > instances_before,
                "#7190: the dropped company's members stand in the published snapshot");
            expect(after_row != nullptr && after_row->population > 0, "#7190: the landed company counts against the population");
            // #7251: the viewer draws and groups what the live adapter's roster and motion frame name. A company that lands after
            // tick zero must be in both, each member with its squad root, or the view never gives it a ship.
            const auto roster_after = live->land_roster();
            const auto motion = live->land_motion();
            std::set<sim::EntityId> known;
            for (const auto& [member, squad_root] : roster_before) known.insert(member);
            std::size_t landed_members = 0, with_squad = 0;
            for (const auto& [member, squad_root] : roster_after) {
                if (known.contains(member)) continue;
                ++landed_members;
                if (squad_root != 0 && squad_root != member) ++with_squad;
            }
            std::cout << "land roster " << roster_before.size() << " -> " << roster_after.size() << ", landed members " << landed_members
                << ", with a squad root " << with_squad << '\n';
            expect(landed_members > 0, "#7251: the landed company's members join the live adapter's land roster");
            expect(with_squad == landed_members, "#7251: every landed member names its squad root");
            std::size_t moving_landed = 0;
            if (motion) for (const auto& row : motion->members) if (!known.contains(row.entity) && row.squad_object != 0) ++moving_landed;
            expect(moving_landed == landed_members, "#7251: the motion frame carries each landed member with its squad root");
        }
        live->stop();
        expect(!live->failure(), "the live land session raised no failure");
    }

    // #7190: at the cap. The same company, the same open point, but a land cap one below the company's population: the query
    // refuses (no room), keeps nothing, and the Reinforce command at that point is rejected with the simulation's no-room reason.
    {
        std::uint32_t company_population = 0;
        for (const auto& binding : prepared->land.content.land.companies)
            if (binding.type == at_st) company_population = binding.company.population_value.value_or(0);
        // A point the uncapped rules admit, found on the control session (it never bought, so nothing stands near the points).
        const auto open = drop_points([&](const sim::math::Vec3& candidate) {
            const auto verdict = control.reinforcement_point(1, at_st, candidate);
            return verdict && verdict.value();
        }).first;
        expect(open.has_value() && company_population > 0, "#7190: an open point exists for the at-cap case");
        if (open && company_population > 0) {
            auto capped_content = prepared->land.content;
            for (auto& row : capped_content.land.reinforcement.caps) row.value = static_cast<std::int64_t>(company_population) - 1;
            auto capped = take(TacticalSession::create(prepared->land.start.setup, capped_content));
            must(capped.submit({{0, 1, 1}, {factory}, BuyPayload{at_st}}));
            for (std::uint64_t tick = 0; tick < arrived; ++tick) take(capped.step(serial));
            const auto* capped_ledger = ledger_of(capped, 1);
            expect(capped_ledger != nullptr && capped_ledger->pool.size() == 1, "the capped session has the bought company in its pool");
            const auto before = capped.canonical_state_bytes();
            const auto refused = capped.reinforcement_point(1, at_st, *open);
            expect(refused && !refused.value(), "#7190: the query refuses a company that does not fit under the cap");
            expect(capped.canonical_state_bytes() == before, "#7190: the refused query wrote nothing either");
            const auto call_tick = capped.completed_tick() + 2;
            must(capped.submit({{call_tick, 1, 101}, {}, ReinforcePayload{at_st, *open}}));
            bool no_room = false;
            RejectReason reason = RejectReason::none;
            for (int step = 0; step < 10; ++step) {
                const auto stepped = take(capped.step(serial));
                for (const auto& event : stepped.snapshot->events())
                    if (event.sequence == 101 && event.kind == EventKind::order_rejected) { no_room = true; reason = event.reason; }
            }
            expect(no_room && reason == RejectReason::no_population_room,
                "#7190: the Reinforce at that point is rejected with the simulation's no_population_room reason");
            const auto* kept = ledger_of(capped, 1);
            expect(kept != nullptr && kept->pool.size() == 1, "the rejected drop leaves the company in the pool");
        }
    }

    // The same buy on 4 workers is the same state.
    platform::ThreadWorkerAdapter threads(4);
    auto parallel = take(TacticalSession::create(prepared->land.start.setup, prepared->land.content));
    must(parallel.submit({{0, 1, 1}, {factory}, BuyPayload{at_st}}));
    for (std::uint64_t tick = 0; tick < arrived; ++tick) take(parallel.step(threads));
    expect(parallel.canonical_state_bytes() == serial_state, "the factory buy gives the same state on 1 and 4 workers");

    // #3207 WLAI-55/56: check the stock land records independently of the queue's scaling helper.
    // Reuse the mounted inputs and the human menu's unscaled duration. Only the buyer's slot changes.
    auto fixture = prepared->fixture;
    fixture.slots.front().human = false;
    const auto& table = prepared->inputs.common.difficulty;
    if (!table) throw std::runtime_error("missing stock difficulty table");
    const auto gates = take(skirmish::authored_land_content_inputs(prepared->tables));
    struct StockLevel { AiLevel level; std::uint32_t tenths; };
    constexpr StockLevel levels[] = {{AiLevel::easy, 15}, {AiLevel::normal, 10}, {AiLevel::hard, 9}};
    for (const auto& [level, tenths] : levels) {
        fixture.slots.front().difficulty = level;
        const auto ai = take(skirmish::build_land_start(fixture, prepared->inputs, gates));
        const auto owner = std::find_if(ai.start.players.begin(), ai.start.players.end(),
            [](const auto& row) { return row.player.player_id == 1; });
        if (owner == ai.start.players.end()) throw std::runtime_error("missing AI buyer slot");
        const auto& slot = *owner;
        const auto selected = table->resolve(slot.ai_player_type, level);
        const auto* buyer = ai.content.economy.player(1);
        const std::string name(to_string(level));
        // A missing entry also resolves to neutral. Require all three authored rows, including Normal.
        const auto entries = table->level_entries(slot.ai_player_type);
        expect(slot.difficulty == level && std::all_of(entries.begin(), entries.end(), [](const auto& entry) { return !entry.empty(); })
                && buyer && buyer->ai && buyer->credit_multiplier == take(script::numeric::to_fixed(selected.credit))
                && buyer->ai_build_time_multiplier == take(script::numeric::to_fixed(selected.land_build_time))
                && buyer->ai_build_time_multiplier == take(sim::math::Fixed::from_ratio(tenths, 10)),
            name + " selects its stock credit and land build-time multipliers");
        const auto frames = (option->build_frames * tenths + 5U) / 10U;
        // Compare every purchase with one idle tick at this difficulty to account for structure income.
        const auto idle_credits = idle_credits_after_one_tick(ai, 1);
        States baseline;
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            const platform::ThreadWorkerAdapter forward(workers);
            const auto run = ai_purchase(ai, factory, at_st, level, frames, idle_credits, forward);
            if (workers == 1) baseline = run;
            const test_support::ReverseOrderExecutor reverse(workers);
            const auto reversed = ai_purchase(ai, factory, at_st, level, frames, idle_credits, reverse);
            expect(run == baseline && reversed == baseline,
                name + " AI purchase agrees with one worker in both orders at " + std::to_string(workers) + " workers");
        }
    }

    // Too few credits: the buy is refused, nothing is debited and nothing is queued or pooled.
    const auto poor = prepare(chosen->path, whole(899));
    expect(poor != nullptr && poor->land.start.units.size() >= factory
            && core::iequals(poor->land.start.units[factory - 1].type, "E_Ground_Light_Vehicle_Factory"),
        "the same map starts again with 899 credits and the same factory entity");
    if (poor && poor->land.start.units.size() >= factory) {
        auto broke = take(TacticalSession::create(poor->land.start.setup, poor->land.content));
        auto idle = take(TacticalSession::create(poor->land.start.setup, poor->land.content));
        must(broke.submit({{0, 1, 1}, {factory}, BuyPayload{at_st}}));
        bool refused = false;
        for (int tick = 0; tick < 40; ++tick) {
            const auto stepped = take(broke.step(serial));
            take(idle.step(serial));
            for (const auto& event : stepped.snapshot->events())
                if (event.kind == EventKind::order_rejected && event.reason == RejectReason::insufficient_credits) refused = true;
        }
        const auto* kept = ledger_of(broke, 1);
        const auto* untouched = ledger_of(idle, 1);
        expect(refused, "a buy with too few credits is refused for the credits");
        expect(kept != nullptr && untouched != nullptr && kept->credits == untouched->credits,
            "the refused buy takes no credits");
        expect(kept != nullptr && kept->queues[0].empty() && kept->queues[1].empty() && kept->pool.empty(),
            "the refused buy leaves no queue entry and no pool entry");
    }
    return checks.finish();
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--installed") return installed(false);
        if (argc == 2 && std::string_view(argv[1]) == "--artillery") return installed(true);
        std::cout << "SKIPPED: the stock land factory buy test needs --installed\n";
        return 77;
    } catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
}
