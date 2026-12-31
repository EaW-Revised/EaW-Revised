#include "galactic_support.hpp"
#include "eawr/campaign/forecast_observation.hpp"
#include "eawr/sim/galactic/fleet_intelligence.hpp"
#include "eawr/platform/sim_workers.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <stdexcept>
#include <array>

namespace gc = eawr::sim::galactic;
using galactic_test::expect;
using Fixed = eawr::sim::math::Fixed;

namespace {
Fixed damage(std::int64_t value) { return Fixed::from_raw(value * Fixed::scale); }
gc::ObserverSetup observer() {
    gc::ObserverSetup o;
    o.human_observers = {1}; o.solo_reference_human = 1;
    o.players = {{1, false, false, 0, 0, {3}}, {2, true, false, 0, 0, {}}, {3, true, false, 0, 0, {1}}};
    o.types = {{100, false, false, false}, {200, false, true, false},
        {300, true, false, false}, {400, false, false, true}};
    o.planets = {{10,2,2,2,2}};
    o.planets.front().current_owner = o.planets.front().current_controller = 2;
    return o;
}
std::vector<gc::FleetDisplayType> traits() {
    return {{100, false, false, false, true, damage(10), -1},
        {200, true, true, true, false, damage(20), 1},
        {300, false, false, false, false, damage(10), 2},
        {400, false, false, false, false, damage(1), 3}};
}
gc::GalacticSnapshot snapshot(gc::PlanetKnowledge knowledge, bool discovered = true,
    gc::FleetId enemy = 2, gc::PlayerId allegiance = 2,
    std::shared_ptr<const std::vector<gc::CensusObject>> actors = {}, std::vector<gc::Fleet> fleets = {},
    std::optional<gc::FleetControlSetup> fleet_control = {}, std::shared_ptr<const gc::MovementSetup> movement = {},
    std::vector<gc::ObserverLandedTransport> landed = {}) {
    auto rows = std::make_shared<std::vector<gc::ObservedPlanet>>();
    gc::ObservedPlanet row; row.player = 1; row.planet = 10; row.discovered = discovered; row.knowledge = knowledge;
    rows->push_back(row);
    row.player = 2; row.discovered = true; row.knowledge.fleet_contents = true; rows->push_back(row);
    auto current = observer(); current.planets.front().allegiance = allegiance; current.planets.front().landed_transports = std::move(landed);
    return gc::GalacticSnapshot(0, {}, {{1,1,0}, {2,2,0}, {3,3,0}}, {{10,{},2}}, {},
        fleets.empty() ? std::vector<gc::Fleet>{{1,1,10,{{11,100}}}, {enemy,2,10,{{21,100},{22,200},{23,100},{24,400}}},
         {3,2,10,{{31,300}}}, {4,3,10,{{41,200}}}} : std::move(fleets), {}, {}, std::move(fleet_control), std::move(movement), {}, {}, {}, {}, {}, {}, {},
        std::move(current), {}, {}, {}, rows, {}, {}, {}, {}, {}, {}, 0, {}, std::move(actors));
}
gc::FleetIntelligence project(const gc::GalacticSnapshot& s, gc::PlayerId local,
    std::span<const gc::FleetDisplayType> display, std::size_t capacity,
    std::span<const std::pair<eawr::sim::EntityId, std::int64_t>> indices = {}) {
    const std::array<gc::FleetDisplayVisibility,1> sight{{{10,true}}};
    return gc::observed_fleets(s, local, display, capacity, sight, {}, indices);
}
void masking() {
    gc::PlanetKnowledge k; k.fleet_presence = true;
    const auto s = snapshot(k); const auto bytes = s.canonical_bytes();
    const auto presence = project(s, 1, traits(), 8);
    expect(presence.presence.size() == 3 && presence.cards.size() == 2, "presence-only enemy has no detailed card; allies bypass knowledge");
    expect(presence.cards[1].groups[0].type == 200, "allied hero is revealed");
    expect(presence.cards[1].groups[0].stealth && !presence.cards[0].groups[0].stealth,
        "GHUD-S102: only the unit that skips space combat carries the stealth mark");
    expect(project(s, 2, traits(), 8).cards.empty(), "foreign player cannot request local projection");
    expect(project(snapshot(k, false), 1, traits(), 8).presence.size() == 3,
        "WGUI-06 visibility admission is independent of the permanent discovery flag");
    k.fleet_count = true;
    // A reinforcement of type 100 shares the orbit and type with 21. It is
    // absent from the ticket, as are the hero and superweapon in this fixture.
    const auto frozen = std::make_shared<const gc::GalacticSnapshot>(snapshot(k));
    const eawr::campaign::ForecastObservation before(frozen, 10, 1, 2, {21});
    const auto anonymous = before.observe(traits());
    expect(anonymous.size() == 1 && anonymous.front().groups.size() == 1 &&
        anonymous.front().groups.front().count == 1 && !anonymous.front().groups.front().type,
        "forecast filters to the solved combatants before anonymizing the group");
    auto known = k;
    known.fleet_contents = true;
    const auto next = std::make_shared<const gc::GalacticSnapshot>(snapshot(known));
    const eawr::campaign::ForecastObservation after(next, 10, 1, 2, {21, 23});
    const auto disclosed = after.observe(traits());
    expect(disclosed.size() == 1 && disclosed.front().groups.size() == 1 &&
        disclosed.front().groups.front().count == 2 && disclosed.front().groups.front().type == 100 &&
        before.observe(traits()) == anonymous,
        "a new ticket admits the arrival without changing the prior count or revealing its type");
    const auto clear = after.forecast_opposition(traits());
    const eawr::campaign::ForecastObservation stealth(next, 10, 1, 2, {21, 23, 31});
    const auto partial = stealth.forecast_opposition(traits());
    expect(!clear.incomplete && partial.incomplete && partial.cards == clear.cards,
        "an omitted all-stealth fleet changes disclosure without adding a cell or a count");
    const eawr::campaign::ForecastObservation base(next, 10, 1, 2, {21, 23}, 900);
    const auto unseen = base.forecast_opposition(traits());
    expect(unseen.incomplete && !unseen.station && unseen.cards == clear.cards,
        "a hidden station also prevents exact disclosure");
    known.space_level = true;
    const eawr::campaign::ForecastObservation visible_base(
        std::make_shared<const gc::GalacticSnapshot>(snapshot(known)), 10, 1, 2, {21, 23}, 900);
    const auto seen = visible_base.forecast_opposition(traits());
    expect(!seen.incomplete && seen.station == 900 && seen.cards == clear.cards,
        "a discovered station with known space level is separate from fleet groups");
    const auto counted = project(snapshot(k), 1, traits(), 8);
    expect(counted.cards.size() == 3 && counted.cards[1].count == 4, "enemy count available, all-stealth enemy omitted");
    expect(!counted.cards[1].fleet && !counted.cards[1].orbit_slot,
        "enemy fleet-count knowledge publishes neither fleet ID nor orbit slot");
    const auto& groups = counted.cards[1].groups;
    expect(groups[0].count == 2 && !groups[0].type && !groups[0].representative && !groups[0].transport, "count-only group contains no secret identity or transport metadata");
    expect(groups[1].count == 1 && !groups[1].type && !groups[1].representative, "without contents knowledge the stealth named hero is a blank cell on a discovered planet");
    expect(!groups[1].stealth, "GHUD-S102: a hidden group discloses no stealth mark");
    expect(groups[2].type == 400 && groups[2].superweapon, "superweapon forces its detailed icon");
    k.fleet_contents = true;
    const auto full = project(snapshot(k), 1, traits(), 8);
    expect(full.cards[1].groups[0].type == 100 && full.cards[1].groups[0].gui_slot == 0, "full contents reveals ordinary transport and remaps -1 slot to zero");
    expect(full.cards[1].fleet == 2 && full.cards[1].orbit_slot == 0,
        "contents knowledge admits fleet identity and slot");
    expect(full.cards[1].groups[1].type == 200 && full.cards[1].groups[1].stealth,
        "#10578: known contents list the stealth named hero of a mixed fleet, with its mark");
    k.fleet_contents = false; k.major_stealth = k.minor_stealth = k.force_sensitive = true;
    const auto detection = project(snapshot(k), 1, traits(), 8);
    expect(!detection.cards[1].groups[1].type && !detection.cards[1].groups[1].stealth,
        "#10578: hero detection does not name a list cell without contents knowledge");
    k.fleet_contents = true;
    expect(!project(snapshot(k), 1, {}, 8).cards[1].groups[0].type, "missing hero metadata cannot classify enemy as ordinary");
    expect(s.canonical_bytes() == bytes, "projection does not mutate snapshot or canonical bytes");
}
void overview_image_masking() {
    gc::PlanetKnowledge knowledge; knowledge.fleet_presence = knowledge.fleet_count = true;
    const auto source = snapshot(knowledge);
    const auto bytes = source.canonical_bytes();
    const auto hash = source.sha256();
    const std::array<gc::FleetDisplayVisibility, 1> sight{{{10, true}}};
    const auto health = [](gc::TypeId type) -> std::optional<std::uint32_t> {
        if (type == 100) return 10;
        if (type == 200) return 50;
        if (type == 400) return 1;
        return std::nullopt;
    };
    const auto image = gc::observed_fleets(source, 1, traits(), 8, sight, health);
    const auto& enemy = image.cards[1];
    expect(enemy.overview_type == 200, "count-only overview selects the best ship separately from hidden contents");
    expect(!enemy.fleet && !enemy.orbit_slot && !enemy.groups[1].type && !enemy.groups[1].representative,
        "overview image grants no contents or entity/fleet identity");
    expect(gc::observed_fleets(source, 1, traits(), 0, sight, health).cards[1].overview_type == 200,
        "overview image is independent of contents-list capacity");
    knowledge.fleet_count = false;
    const auto unknown = gc::observed_fleets(snapshot(knowledge), 1, traits(), 8, sight, health);
    expect(std::none_of(unknown.cards.begin(), unknown.cards.end(), [](const auto& card) { return card.owner == 2; }),
        "presence-only enemy never gets an overview image");
    expect(source.canonical_bytes() == bytes && source.sha256() == hash,
        "overview projection changes no canonical bytes or state hash");
}
// #6745: the hero-first marker counts a named hero carried inside another ship, ranks foreign fleets the same way and
// never counts a carried generic hero (the original's helper asks each ship whether it holds a NAMED hero).
void overview_hero() {
    gc::PlanetKnowledge k; k.fleet_presence = k.fleet_count = true;
    const std::array<gc::FleetDisplayVisibility, 1> sight{{{10, true}}};
    // Rank 5 for the named hero 200, rank 1 for the generic hero 300 (traits(): 300 is not a named hero).
    const auto rank = [](gc::TypeId type) -> std::optional<std::int64_t> {
        if (type == 200) return 5;
        if (type == 300) return 1;
        return std::nullopt;
    };
    const auto health = [](gc::TypeId type) -> std::optional<std::uint32_t> {
        if (type == 100) return 10;
        return std::nullopt;
    };
    const auto run = [&](std::vector<gc::Fleet> fleets, std::vector<gc::MovementContents> contents, bool with_rank) {
        auto movement = std::make_shared<gc::MovementSetup>();
        movement->contents = std::move(contents);
        const auto source = snapshot(k, true, 2, 2, {}, std::move(fleets), {}, movement);
        return gc::observed_fleets(source, 1, traits(), 8, sight, health, {}, with_rank ? std::function(rank)
            : std::function<std::optional<std::int64_t>(gc::TypeId)>{});
    };
    const auto enemy = [](const gc::FleetIntelligence& result) -> const gc::ObservedFleet* {
        for (const auto& card : result.cards) if (card.owner == 2) return &card;
        return nullptr;
    };
    const std::vector<gc::Fleet> plain{{1, 1, 10, {{11, 100}}}, {2, 2, 10, {{21, 100}, {22, 100}}}};
    // A named hero carried in a ship of the foreign fleet wins its overview image.
    const auto carried = run(plain, {{22, {{50, 200}}}}, true);
    expect(enemy(carried) && enemy(carried)->overview_hero_type == 200, "a carried named hero is the foreign fleet's hero image");
    expect(enemy(carried)->overview_type == 100, "the health-ranked overview image is unchanged beside it");
    // A carried generic hero is not counted, even with the lower rank.
    const auto generic = run(plain, {{22, {{51, 300}}}}, true);
    expect(enemy(generic) && !enemy(generic)->overview_hero_type, "a carried generic hero never wins the hero image");
    // The same generic hero flying on its own is counted, and the lowest rank wins against the carried named hero.
    const std::vector<gc::Fleet> own{{1, 1, 10, {{11, 100}}}, {2, 2, 10, {{21, 100}, {22, 100}, {23, 300}}}};
    const auto lowest = run(own, {{22, {{50, 200}}}}, true);
    expect(enemy(lowest) && enemy(lowest)->overview_hero_type == 300, "the lowest category ranking wins among direct and carried heroes");
    // Equal ranks keep the first member (strict less-than).
    const auto equal_rank = [&](gc::TypeId) { return std::optional<std::int64_t>{1}; };
    const std::vector<gc::Fleet> twin{{1, 1, 10, {{11, 100}}}, {2, 2, 10, {{21, 200}, {22, 300}, {23, 100}}}};
    auto movement = std::make_shared<gc::MovementSetup>();
    const auto tie = gc::observed_fleets(snapshot(k, true, 2, 2, {}, twin, {}, movement), 1, traits(), 8, sight, health, {},
        [&](gc::TypeId type) { return type == 200 || type == 300 ? equal_rank(type) : std::nullopt; });
    expect(enemy(tie) && enemy(tie)->overview_hero_type == 200, "a tie keeps the first hero");
    // Without a rank function nothing is published.
    const auto none = run(plain, {{22, {{50, 200}}}}, false);
    expect(enemy(none) && !enemy(none)->overview_hero_type, "no hero rank supplied: no hero image published");
    // A named hero flying on its own is the hero image (foreign card).
    const std::vector<gc::Fleet> solo{{1, 1, 10, {{11, 100}}}, {2, 2, 10, {{21, 100}, {22, 200}}}};
    const auto flying = run(solo, {}, true);
    expect(enemy(flying) && enemy(flying)->overview_hero_type == 200, "a named hero flying alone is the hero image");
    // The same two rules hold on the local player's own card.
    const auto own_card = [](const gc::FleetIntelligence& result) -> const gc::ObservedFleet* {
        for (const auto& card : result.cards) if (card.owner == 1) return &card;
        return nullptr;
    };
    const std::vector<gc::Fleet> mine_solo{{1, 1, 10, {{11, 100}, {12, 200}}}, {2, 2, 10, {{21, 100}}}};
    const auto mine_flying = run(mine_solo, {}, true);
    expect(own_card(mine_flying) && own_card(mine_flying)->overview_hero_type == 200, "own fleet: a named hero flying alone is the hero image");
    const std::vector<gc::Fleet> mine_carried{{1, 1, 10, {{11, 100}, {12, 100}}}, {2, 2, 10, {{21, 100}}}};
    const auto mine_carrying = run(mine_carried, {{12, {{52, 200}}}}, true);
    expect(own_card(mine_carrying) && own_card(mine_carrying)->overview_hero_type == 200, "own fleet: a carried named hero is the hero image");
    const auto mine_generic = run(mine_carried, {{12, {{53, 300}}}}, true);
    expect(own_card(mine_generic) && !own_card(mine_generic)->overview_hero_type, "own fleet: a carried generic hero never counts");
    // A named-hero ship counts as itself; what it carries is not examined (a carried generic hero ranks lower here).
    const auto carrier_hero = run(solo, {{22, {{54, 300}}}}, true);
    expect(enemy(carrier_hero) && enemy(carrier_hero)->overview_hero_type == 200, "a named hero carrying a generic hero counts as itself");
}
// #4375 / WGSI-1..4: which named heroes the planet's overview icons see.
void planet_heroes() {
    const std::array<gc::FleetDisplayVisibility, 1> sight{{{10, true}}};
    const auto heroes = [&](const gc::PlanetKnowledge& k, std::vector<gc::Fleet> fleets, std::vector<gc::MovementContents> contents = {},
                            std::vector<gc::ObserverLandedTransport> landed = {},
                            std::shared_ptr<const std::vector<gc::CensusObject>> actors = {}) {
        auto movement = std::make_shared<gc::MovementSetup>();
        movement->contents = std::move(contents);
        return gc::observed_planet_heroes(snapshot(k, true, 2, 2, std::move(actors), std::move(fleets), {}, movement, std::move(landed)),
            1, traits(), sight);
    };
    gc::PlanetKnowledge k; k.fleet_presence = k.fleet_count = k.fleet_contents = true;
    // An allied hero carried inside one of the local player's ships sets the ally flag and its owner.
    const auto mine = heroes(k, {{1, 1, 10, {{11, 100}}}, {2, 2, 10, {{21, 100}}}}, {{11, {{50, 200}}}});
    expect(mine.size() == 1 && mine[0].ally && !mine[0].foreign && mine[0].owners == std::vector<gc::PlayerId>{1},
        "an allied carried named hero sets the ally flag and its owner");
    // The hover tooltip lists the hero itself (WGSI-8/9, legacy #7177).
    expect(mine[0].heroes == std::vector<gc::ObservedPlanetHero>{{1, 200, true, true}}, "the tooltip lists the allied carried hero, marked as one that skips space combat (GHUD-S102)");
    // A ship's contents come from the actor rows when the movement owner has no row for it, and its row overrides them.
    auto inside = std::make_shared<std::vector<gc::CensusObject>>();
    gc::CensusObject carried; carried.id = 50; carried.container = 11; carried.original_type = 200; carried.current_type = 200;
    carried.combat_role = gc::ActorCombatRole::ordinary; inside->push_back(carried);
    const std::vector<gc::Fleet> carrier{{1, 1, 10, {{11, 100}}}, {2, 2, 10, {{21, 100}}}};
    const auto from_records = heroes(k, carrier, {}, {}, inside);
    expect(from_records.size() == 1 && from_records[0].ally && from_records[0].heroes.size() == 1 && from_records[0].heroes[0].type == 200,
        "a hero inside a ship is found through the actor rows");
    expect(heroes(k, carrier, {{11, {}}}, {}, inside).empty(), "the movement owner's empty row means the ship carries nothing");
    // A stealth hero of a foreign fleet is hidden without major-stealth knowledge, and sets nothing.
    const std::vector<gc::Fleet> foreign{{1, 1, 10, {{11, 100}}}, {2, 2, 10, {{21, 100}, {22, 200}}}};
    expect(heroes(k, foreign).empty(), "a stealth foreign hero without major-stealth knowledge sets nothing");
    k.major_stealth = true;
    const auto seen = heroes(k, foreign);
    expect(seen.size() == 1 && !seen[0].ally && seen[0].foreign && seen[0].owners == std::vector<gc::PlayerId>{2},
        "a visible foreign named hero sets the foreign flag and its owner");
    expect(seen[0].heroes == std::vector<gc::ObservedPlanetHero>{{2, 200, false, true}}, "the tooltip lists the visible foreign hero with its stealth mark (GHUD-S102)");
    // A generic hero never counts.
    expect(heroes(k, {{1, 1, 10, {{11, 100}}}, {2, 2, 10, {{21, 300}}}}).empty(), "a generic hero sets nothing");
    // No knowledge of the foreign fleet's contents: the hero stays unseen.
    gc::PlanetKnowledge blind; blind.fleet_presence = true;
    expect(heroes(blind, foreign).empty(), "an unknown foreign hero sets nothing");
    // Landed forces: the owner is set whatever the hero's own visibility, but only under ground knowledge.
    auto records = std::make_shared<std::vector<gc::CensusObject>>();
    gc::CensusObject company; company.id = 61; company.original_type = 200; company.current_type = 200;
    company.combat_role = gc::ActorCombatRole::ordinary; records->push_back(company);
    const std::vector<gc::ObserverLandedTransport> landed{{61, 2, false, false}};
    gc::PlanetKnowledge ground; ground.ground_contents = true;
    const auto quirk = heroes(ground, {{1, 1, 10, {{11, 100}}}}, {}, landed, records);
    expect(quirk.size() == 1 && !quirk[0].ally && !quirk[0].foreign && quirk[0].owners == std::vector<gc::PlayerId>{2},
        "a landed stealth hero marks its owner under ground contents but is not itself seen");
    expect(quirk[0].heroes.empty(), "a landed hero that only marks its owner is not listed in the tooltip");
    gc::PlanetKnowledge none;
    expect(heroes(none, {{1, 1, 10, {{11, 100}}}}, {}, landed, records).empty(), "no ground knowledge: landed heroes are not scanned");
    ground.major_stealth = true;
    const auto landed_seen = heroes(ground, {{1, 1, 10, {{11, 100}}}}, {}, landed, records);
    expect(landed_seen.size() == 1 && landed_seen[0].foreign, "major-stealth knowledge admits the landed foreign hero");
    expect(landed_seen[0].heroes == std::vector<gc::ObservedPlanetHero>{{2, 200, false, false}},
        "the admitted landed hero is listed, unmarked while its live actor does not skip combat (GHUD-S102)");
    (*records)[0].abilities.present = true; (*records)[0].abilities.combat_skip = true;
    const auto landed_stealth = heroes(ground, {{1, 1, 10, {{11, 100}}}}, {}, landed, records);
    expect(landed_stealth.size() == 1 && landed_stealth[0].heroes == std::vector<gc::ObservedPlanetHero>{{2, 200, false, true}},
        "a landed hero whose live actor skips combat carries the stealth mark (GHUD-S102)");
    (*records)[0].abilities.combat_skip = false;
    // Two heroes on one planet are both listed, in the order found (orbiting fleets before landed forces).
    const auto both = heroes(ground, {{1, 1, 10, {{11, 100}}}}, {{11, {{50, 200}}}}, landed, records);
    expect(both.size() == 1 && both[0].heroes.size() == 2 && both[0].heroes[0] == gc::ObservedPlanetHero{1, 200, true, false}
        && both[0].heroes[1] == gc::ObservedPlanetHero{2, 200, false, false}, "an orbiting allied and a landed foreign hero are both listed");
}
void live_actor_masking() {
    gc::PlanetKnowledge k; k.fleet_presence = k.fleet_count = k.fleet_contents = true;
    auto records = std::make_shared<std::vector<gc::CensusObject>>();
    for (const auto id : {11U, 21U, 22U, 23U, 24U, 31U, 41U}) {
        gc::CensusObject row; row.id = id; row.combat_role = gc::ActorCombatRole::ordinary;
        row.abilities = {true, true, true, {}}; row.garrison = false; records->push_back(row);
    }
    k.major_stealth = true;
    auto hidden = project(snapshot(k, true, 2, 2, records), 1, traits(), 8);
    expect(hidden.cards.size() == 2 && hidden.presence.size() == 2,
        "live all-stealth enemy remains hidden despite major hero intelligence; allies remain visible");
    expect(std::all_of(hidden.cards.begin(), hidden.cards.end(), [](const auto& card) { return card.all_stealth; }),
        "WGUI-92: every published card of an all-stealth fleet carries the stealth overlay flag");
    (*records)[1].abilities.combat_skip = false; k.major_stealth = false;
    const auto mixed = project(snapshot(k, true, 2, 2, records), 1, traits(), 8);
    expect(mixed.cards.size() == 3 && mixed.cards[1].groups[1].type == 200 && mixed.cards[1].groups[1].stealth,
        "#10578: one live ordinary member admits a mixed fleet, whose live stealth hero is listed with its mark");
    expect(std::any_of(mixed.cards.begin(), mixed.cards.end(), [](const auto& card) { return !card.all_stealth; }),
        "WGUI-92: a fleet with one non-stealth member shows no stealth overlay");
    (*records)[2].abilities.combat_skip = false;
    const auto ordinary = project(snapshot(k, true, 2, 2, records), 1, traits(), 8);
    expect(ordinary.cards[1].groups[1].type == 200,
        "removed live hero stealth overrides static type initial traits for HUD detail admission");
    (*records)[1].combat_role = gc::ActorCombatRole::unavailable;
    expect(project(snapshot(k, true, 2, 2, records), 1, traits(), 8).cards.size() == 2,
        "missing live owner fails closed without type fallback");
}
void strongest_and_capacity() {
    gc::PlanetKnowledge k; k.fleet_presence = k.fleet_count = k.strongest_ship = true;
    auto display = traits(); display[1].damage = damage(10);
    const auto projected = project(snapshot(k), 1, display, 8);
    expect(projected.cards[1].groups[0].strongest && projected.cards[1].groups[0].type == 100, "strict greater-than keeps first tied representative");
    display[1].damage.reset();
    expect(!project(snapshot(k), 1, display, 8).cards[1].groups[0].strongest, "incomplete current-Damage provider cannot claim strongest ship");
    const auto hero_strongest = project(snapshot(k), 1, traits(), 8);
    expect(hero_strongest.cards[1].groups[1].type == 200 && hero_strongest.cards[1].groups[1].strongest,
        "#10578: the identified strongest ship keeps its picture when it is a stealth hero");
    const auto limited = project(snapshot(k), 1, traits(), 1);
    expect(limited.cards[1].groups.size() == 1 && limited.cards[1].groups[0].count == 1, "new-type limit stops before later duplicate");
    expect(project(snapshot(k), 1, display, 0).cards[1].groups.empty(), "zero capacity has no groups");
    expect(projected.fleets_examined == 4 && projected.observation_rows == 2 && projected.members_examined == 7, "one observation scan and bounded member pass, no fleets x planets work");
}
// WGUI-73 / GHUD-S104: the strongest ship is picked once per planet, and every other type the observer may
// only count keeps an anonymous number that is equal for equal types.
void unknown_units() {
    gc::PlanetKnowledge k; k.fleet_presence = k.fleet_count = k.strongest_ship = true;
    const auto fleets = [] {
        return std::vector<gc::Fleet>{
            {1, 1, 10, {{11, 100}}},
            {2, 2, 10, {{21, 100}, {22, 300}, {23, 300}}},
            {3, 2, 10, {{31, 300}, {32, 100}}},
            {4, 2, 10, {{41, 200}}},
            {5, 2, 10, {{51, 200}, {52, 100}}}};
    };
    auto observed = observer(); // type 200 is an ordinary ship here, so fleet 4 is no all-stealth fleet
    observed.types[1].stealth_hero = false; observed.types[2].stealth_object = false;
    auto rows = std::make_shared<std::vector<gc::ObservedPlanet>>();
    gc::ObservedPlanet row; row.player = 1; row.planet = 10; row.discovered = true; row.knowledge = k; rows->push_back(row);
    const auto make = [&] {
        return gc::GalacticSnapshot(0, {}, {{1,1,0}, {2,2,0}, {3,3,0}}, {{10,{},2}}, {}, fleets(), {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {},
            observed, {}, {}, {}, rows);
    };
    const std::array<gc::FleetDisplayVisibility, 1> sight{{{10, true}}};
    std::vector<gc::TypeId> asked;
    const gc::UnknownUnitLookup look = [&](const gc::TypeId type) {
        asked.push_back(type);
        gc::UnknownUnitLook result; result.wide = type == 300; result.population = type == 300 ? 3 : 1;
        return result;
    };
    const auto s = make();
    const auto bytes = s.canonical_bytes();
    const auto view = gc::observed_fleets(s, 1, traits(), 8, sight, {}, {}, {}, {}, look);
    expect(view.cards.size() == 5, "one card per foreign fleet");
    if (view.cards.size() != 5) return;
    // Type 200 has the greatest damage: named in both fleets that hold it and nowhere else.
    for (std::size_t card = 1; card < 5; ++card) for (const auto& group : view.cards[card].groups) {
        expect(!group.type || *group.type == 200, "only the one strongest type is named at the planet");
        expect(group.type.has_value() == group.strongest && group.type.has_value() != group.unknown.has_value(),
            "a group is either the strongest or an unknown unit");
        if (group.unknown) expect(!group.representative && !group.fleet && !group.stealth && !group.transport && !group.gui_index,
            "an unknown unit carries no identity");
    }
    expect(view.cards[3].groups[0].type == 200 && view.cards[4].groups[0].type == 200, "each fleet with the strongest type shows it");
    const auto& first = view.cards[1].groups; const auto& second = view.cards[2].groups; const auto& last = view.cards[4].groups;
    expect(first[0].unknown == 0U && first[1].unknown == 1U && first[1].count == 2, "unknown types are numbered in the order they are met");
    expect(second[0].unknown == 1U && second[1].unknown == 0U && last[1].unknown == 0U, "equal types share a number across fleets");
    expect(first[1].look.wide && !first[0].look.wide && second[0].look.population == 3, "each unknown unit carries its type's look");
    expect(std::find(asked.begin(), asked.end(), gc::TypeId{200}) == asked.end(), "a named type is never asked for an unknown look");
    expect(!view.cards[0].groups[0].unknown, "a local group is never unknown");
    expect(s.canonical_bytes() == bytes, "the projection changes no canonical bytes");
    // A type that ranks as zero (no authored Damage) loses and does not hide the strongest ship of the other fleets.
    auto unranked = traits(); unranked[0].damage = damage(0);
    const auto zero = gc::observed_fleets(s, 1, unranked, 8, sight);
    expect(zero.cards[3].groups[0].type == 200 && !zero.cards[1].groups[0].type, "a zero rank never blocks the strongest ship");
    // Without the strongest permission nothing is named; with contents knowledge nothing is unknown.
    rows->front().knowledge.strongest_ship = false;
    const auto counted = gc::observed_fleets(make(), 1, traits(), 8, sight);
    expect(counted.cards[3].groups[0].unknown == 2U && !counted.cards[3].groups[0].type, "count-only knowledge names no type");
    expect(counted.cards[3].groups[0].look == gc::UnknownUnitLook{}, "no supplied look: an ordinary one-cell unit");
    rows->front().knowledge.fleet_contents = true;
    for (const auto& card : gc::observed_fleets(make(), 1, traits(), 8, sight).cards) for (const auto& group : card.groups)
        expect(group.type && !group.unknown, "known contents leave no unknown unit");
}
// WGUI-73 / GHUD-S104: two foreign owners at one planet share one strongest ship; each planet has its own.
void strongest_ship_per_planet() {
    auto observed = observer(); // every type is an ordinary ship and owner 3 is no ally here
    observed.types[1].stealth_hero = false; observed.types[2].stealth_object = false;
    observed.types[3].superweapon = false; // a superweapon is always named
    for (auto& player : observed.players) player.allies.clear();
    observed.planets.push_back(observed.planets.front()); observed.planets.back().planet = 20;
    gc::PlanetKnowledge k; k.fleet_presence = k.fleet_count = k.strongest_ship = true;
    const auto named = [&](std::vector<gc::Fleet> fleets, const std::vector<gc::FleetDisplayType>& display) {
        auto rows = std::make_shared<std::vector<gc::ObservedPlanet>>();
        for (const gc::PlanetId planet : {10U, 20U}) {
            gc::ObservedPlanet row; row.player = 1; row.planet = planet; row.discovered = true; row.knowledge = k;
            rows->push_back(row);
        }
        const gc::GalacticSnapshot s(0, {}, {{1,1,0}, {2,2,0}, {3,3,0}}, {{10,{},2}, {20,{},2}}, {}, std::move(fleets),
            {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, observed, {}, {}, {}, rows);
        const std::array<gc::FleetDisplayVisibility, 2> sight{{{10, true}, {20, true}}};
        std::vector<std::vector<gc::TypeId>> cards;
        for (const auto& card : gc::observed_fleets(s, 1, display, 8, sight).cards) {
            cards.emplace_back();
            for (const auto& group : card.groups) if (group.type) cards.back().push_back(*group.type);
        }
        return cards;
    };
    using Named = std::vector<std::vector<gc::TypeId>>;
    // Owner 3 has the greater ship at planet 10, so owner 2's own best (300) stays unknown there. At planet 20 it is named.
    expect(named({{2,2,10,{{21,300},{22,400}}}, {3,3,10,{{31,200},{32,400}}}, {4,2,20,{{41,300},{42,400}}}}, traits())
        == Named{{}, {200}, {300}}, "one strongest ship per planet, whoever owns it");
    expect(named({{2,2,10,{{21,200}}}, {3,3,10,{{31,400},{32,200}}}}, traits()) == Named{{200}, {200}},
        "both owners show the strongest type when both hold it: the original counts them in one cell");
    // A strictly greater value is needed to take over, so the first listed fleet keeps a tie, not the lowest owner.
    expect(named({{2,3,10,{{21,300}}}, {3,2,10,{{31,100}}}}, traits()) == Named{{300}, {}}, "a tie between owners keeps the first");
    auto unranked = traits(); for (auto& type : unranked) type.damage = damage(0);
    expect(named({{2,2,10,{{21,100}}}, {3,3,10,{{31,300}}}}, unranked) == Named{{100}, {}}, "all-zero ranks still name one");
}
// Fleet 1 combines admitted nonlocal fleets before masking. Stack cards keep their own permissions.
void foreign_fleet_panel() {
    auto setup = observer();
    setup.human_observers = {1, 3};
    setup.solo_reference_human = 0;
    setup.players.back().ai = false;
    for (auto& type : setup.types) type = {type.type, false, false, false};
    gc::PlanetKnowledge k;
    k.fleet_presence = k.fleet_count = k.strongest_ship = true;
    const auto view = [&](std::vector<gc::Fleet> fleets, std::size_t capacity) {
        auto rows = std::make_shared<std::vector<gc::ObservedPlanet>>();
        gc::ObservedPlanet row; row.player = 1; row.planet = 10; row.discovered = true; row.knowledge = k;
        rows->push_back(row);
        row.player = 3; row.knowledge.fleet_contents = true; rows->push_back(row);
        const gc::GalacticSnapshot s(0, {}, {{1,1,0}, {2,2,0}, {3,3,0}}, {{10,{},2}}, {}, std::move(fleets),
            {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, setup, {}, {}, {}, rows);
        const auto bytes = s.canonical_bytes();
        auto result = project(s, 1, traits(), capacity);
        expect(s.canonical_bytes() == bytes, "panel projection leaves the snapshot unchanged");
        return result;
    };
    const gc::Fleet local{1,1,10,{{11,200}}};
    const gc::Fleet enemy{2,2,10,{{21,100},{22,400}}};
    const gc::Fleet ally{3,3,10,{{31,200},{32,100}}};
    const auto mixed = view({local, enemy, ally}, 3);
    const auto& panel = mixed.foreign_panels.at(0);
    expect(panel.count == 4 && panel.groups.size() == 3 && panel.groups[0].count == 2,
        "Fleet 1 excludes local ships and counts a type shared by an ally and enemy once");
    expect(panel.groups[0].type == 100 && panel.groups[1].type == 400 && panel.groups[2].type == 200
        && panel.groups[2].strongest, "known ally reveals the box and competes for strongest without planet contents");
    expect(!panel.fleet && !panel.orbit_slot && !panel.groups[1].representative && !panel.groups[1].fleet,
        "panel disclosure grants no object or fleet identity");
    expect(!mixed.cards.at(1).fleet && mixed.cards[1].groups[0].strongest && mixed.cards[1].groups[1].unknown,
        "stack and map readers still see a count-only enemy with its original strongest ship");
    k.strongest_ship = false;
    const auto counts = view({enemy, ally}, 3);
    expect(counts.foreign_panels.at(0).groups.at(1).type == 400 && !counts.cards[0].groups[1].type,
        "one known fleet reveals the panel even without strongest permission");
    k.fleet_contents = true;
    expect(view({enemy, ally}, 3).foreign_panels.at(0).groups.at(2).type == 200,
        "planet contents also show the allied fleet");
    k.fleet_contents = false;
    k.strongest_ship = true;
    setup.players.front().allies.clear();
    const auto limited = view({local, enemy, ally}, 2);
    const auto& cells = limited.foreign_panels.at(0).groups;
    expect(cells.size() == 2 && cells[0].type == 100 && cells[0].strongest && cells[0].count == 1
        && cells[1].unknown && !cells[1].type, "overflow stops before the stronger third type and a later duplicate");
    expect(!limited.cards[1].groups[0].type && limited.cards[2].groups[0].type == 200,
        "the cell limit changes only the panel winner");
    const auto tied = view({{2,3,10,{{21,300}}}, {3,2,10,{{31,100}}}}, 2);
    const auto& tie = tied.foreign_panels.at(0).groups;
    expect(tie.at(0).type == 300 && tie[0].strongest && tie.at(1).unknown,
        "no shared alliance: another human's contents do not leak and the first listed equal rank wins");
    expect(view({local}, 2).foreign_panels.empty(), "local fleets alone create no foreign panel");
}
// WGEP-40/WGEP-66, GQP-11: orbit units become fleets of their own at slot 0, so
// one local slot holds several fleets; the panel shows them as one card.
void slot_merge() {
    gc::PlanetKnowledge k; k.fleet_presence = k.fleet_count = k.fleet_contents = true;
    const auto fleets = [] {
        return std::vector<gc::Fleet>{
            {1,1,10,{{11,100},{12,100}}, 0},
            {2,2,10,{{21,100},{22,100}}, 0},
            {3,3,10,{{31,200}}, 0},
            {5,1,10,{{51,100},{52,300}}, 0},
            {6,1,10,{{61,100}}, 1}};
    };
    const auto merged = project(snapshot(k, true, 2, 2, {}, fleets()), 1, traits(), 8);
    expect(merged.cards.size() == 4, "two local fleets of one slot publish one card; other slots and owners stay apart");
    const auto& local = merged.cards[0];
    expect(local.local && local.fleet == 1 && local.orbit_slot == 0 && local.count == 4,
        "slot card carries the first fleet's identity and the total count");
    expect(local.groups.size() == 2 && local.groups[0].type == 100 && local.groups[0].count == 3
        && local.groups[0].fleet == 1 && local.groups[0].representative == 11,
        "same-type members of both fleets share one group owned by the first fleet");
    expect(local.groups[1].type == 300 && local.groups[1].count == 1 && local.groups[1].fleet == 5
        && local.groups[1].representative == 52 && local.groups[1].gui_slot == 2,
        "a type only the second fleet holds binds that fleet");
    expect(gc::holds_fleet(local, 1) && gc::holds_fleet(local, 5) && !gc::holds_fleet(local, 6) && !gc::holds_fleet(local, 0),
        "a slot card holds the first fleet and every group's fleet");
    expect(!merged.cards[1].local && merged.cards[1].fleet == 2 && merged.cards[1].count == 2
        && merged.cards[1].groups.size() == 1 && merged.cards[1].groups[0].fleet == 2,
        "enemy card in the same slot stays its own fleet");
    expect(!merged.cards[2].local && merged.cards[2].fleet == 3, "allied card is not merged into the local slot card");
    expect(merged.cards[3].local && merged.cards[3].fleet == 6 && merged.cards[3].orbit_slot == 1 && merged.cards[3].count == 1,
        "another local slot keeps its own card");
    expect(merged.fleets_examined == 5 && merged.members_examined == 8, "merge adds no fleet or member passes");
    const auto limited = project(snapshot(k, true, 2, 2, {}, fleets()), 1, traits(), 1);
    expect(limited.cards[0].groups.size() == 1 && limited.cards[0].groups[0].count == 3 && limited.cards[0].count == 4,
        "WGUI-72 new-type limit applies across the merged scan");
    k.fleet_contents = false;
    const auto counted = project(snapshot(k, true, 2, 2, {}, fleets()), 1, traits(), 8);
    expect(counted.cards[0].groups[1].fleet == 5 && !counted.cards[1].fleet && !counted.cards[1].groups[0].fleet,
        "count-only enemy publishes no fleet identity while local groups keep theirs");
    // A count-only enemy superweapon group names no fleet either (review-2959).
    const auto superweapon = project(snapshot(k), 1, traits(), 8);
    expect(superweapon.cards[1].groups.size() == 3 && superweapon.cards[1].groups[2].representative == 24
        && !superweapon.cards[1].groups[2].fleet, "count-only superweapon group publishes no fleet id");
}
// WGUI-72 (#3079): a company in orbit is its transport member (live type 100);
// the card groups and shows it by the actor's original type, the company.
void company_true_type() {
    gc::PlanetKnowledge k; k.fleet_presence = k.fleet_count = k.fleet_contents = true;
    auto records = std::make_shared<std::vector<gc::CensusObject>>();
    for (const auto& [id, original] : std::array<std::pair<eawr::sim::EntityId, gc::TypeId>, 5>{
             {{11, 500}, {12, 500}, {13, 0}, {21, 500}, {22, 500}}}) {
        gc::CensusObject row; row.id = id; row.original_type = original; row.current_type = 100;
        row.owner = id > 20 ? 2 : 1;
        // A live nonstealth enemy, so its fleet is admitted by count knowledge.
        if (id > 20) { row.combat_role = gc::ActorCombatRole::ordinary; row.abilities = {true, false, false, {}}; }
        records->push_back(row);
    }
    const auto fleets = [] {
        return std::vector<gc::Fleet>{{1,1,10,{{11,100},{12,100},{13,100}}, 0}, {2,2,10,{{21,100},{22,100}}, 0}};
    };
    const auto projected = project(snapshot(k, true, 2, 2, records, fleets()), 1, traits(), 8);
    expect(projected.cards.size() == 2 && projected.cards[0].count == 3, "one local card with every member counted");
    const auto& groups = projected.cards[0].groups;
    expect(groups.size() == 2 && groups[0].type == 500 && groups[0].count == 2 && groups[0].representative == 11,
        "transports of one company type group as that company");
    expect(groups[1].type == 100 && groups[1].count == 1 && groups[1].representative == 13,
        "a member without an original type keeps its live type");
    expect(projected.cards[1].groups.size() == 1 && projected.cards[1].groups[0].type == 500,
        "an enemy company with contents knowledge shows as the company");
    k.fleet_contents = false;
    const auto counted = project(snapshot(k, true, 2, 2, records, fleets()), 1, traits(), 8);
    expect(counted.cards.size() == 2 && counted.cards[1].count == 2 && counted.cards[1].groups.size() == 1
        && counted.cards[1].groups[0].count == 2 && !counted.cards[1].groups[0].type
        && !counted.cards[1].groups[0].representative,
        "count-only enemy knowledge never reveals the company type");
}
void worker_parity() {
    std::optional<gc::FleetIntelligence> baseline; std::string hash;
    for (const auto workers : {1U,2U,4U,8U}) {
        gc::GalacticSetup s;
        s.players = {{1,1,0}, {2,2,0}, {3,3,0}};
        s.seats = {{{1},1,gc::SeatKind::human,0,true,1}};
        s.planets = {{10,{},2}}; s.fleets = {{20,2,10,{{21,100},{22,200}}},
            {30,1,10,{{31,100}}}, {35,1,10,{{36,100},{37,300}}}};
        s.observer = observer();
        for (const auto& player : s.players) s.observer->records.push_back({player.player_id,10,true});
        s.observer->players[0].default_intelligence = gc::bit(gc::Intelligence::fleet_count);
        // Already-discovered checkpoint rows retain their published mask until
        // an explicit observer refresh; a default policy alone is not knowledge.
        s.observer->records[0].mask = gc::bit(gc::Intelligence::fleet_count);
        auto created = gc::GalacticSession::create(s);
        if (!created) throw std::runtime_error(created.error().message);
        auto session = std::move(created).value();
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        const auto stepped = session.step(executor);
        if (!stepped) throw std::runtime_error(stepped.error().message);
        const auto state_hash = session.snapshot()->sha256();
        const std::array<gc::FleetDisplayVisibility, 1> sight{{{10, true}}};
        const auto projection = gc::observed_fleets(*session.snapshot(), 1, traits(), 8, sight,
            [](gc::TypeId type) -> std::optional<std::uint32_t> { return static_cast<std::uint32_t>(type); });
        expect(session.snapshot()->sha256() == state_hash, "overview projection preserves the authoritative hash");
        const auto enemy = std::find_if(projection.cards.begin(), projection.cards.end(),
            [](const auto& card) { return card.owner == 2; });
        expect(enemy != projection.cards.end() && enemy->overview_type == 200,
            "best enemy image exists with every worker count");
        const auto local = std::count_if(projection.cards.begin(), projection.cards.end(),
            [](const auto& card) { return card.local; });
        const auto merged = std::find_if(projection.cards.begin(), projection.cards.end(),
            [](const auto& card) { return card.local; });
        const bool one_card = local == 1 && merged->fleet == 30 && merged->orbit_slot == 0 && merged->count == 3
            && merged->groups.size() == 2 && merged->groups[0].count == 2 && merged->groups[1].fleet == 35;
        if (!one_card) {
            for (const auto& card : projection.cards) {
                std::cerr << "card fleet=" << (card.fleet ? static_cast<long long>(*card.fleet) : -1)
                    << " local=" << card.local << " slot=" << (card.orbit_slot ? int(*card.orbit_slot) : -1)
                    << " count=" << card.count << " groups=" << card.groups.size() << '\n';
            }
        }
        expect(one_card, "local fleets of one slot publish one merged card");
        if (!baseline) { baseline = projection; hash = session.snapshot()->sha256(); }
        expect(*baseline == projection && hash == session.snapshot()->sha256(), "1/2/4/8 workers preserve projection and snapshot hash");
    }
}
// Legacy #7805: the advisor's battle result line asks the planet's current visibility, not for a surviving fleet, so a
// planet the observer sees with presence knowledge is listed even when no fleet orbits it (a land battle's aftermath).
void presence_planets_without_fleets() {
    gc::PlanetKnowledge k; k.fleet_presence = true;
    const auto none = std::vector<gc::Fleet>{{9,2,99,{{91,100}}}}; // the only fleet orbits another planet
    const std::array<gc::FleetDisplayVisibility,1> seen{{{10,true}}}, hidden{{{10,false}}};
    const auto empty = gc::observed_fleets(snapshot(k, true, 2, 2, {}, none), 1, traits(), 8, seen);
    expect(empty.presence.empty() && empty.presence_planets == std::vector<gc::PlanetId>{10},
        "a seen planet with presence knowledge and no fleet is a presence planet");
    expect(gc::observed_fleets(snapshot(k, true, 2, 2, {}, none), 1, traits(), 8, hidden).presence_planets.empty(),
        "a planet without current sight is never a presence planet");
    expect(gc::observed_fleets(snapshot(gc::PlanetKnowledge{}, true, 2, 2, {}, none), 1, traits(), 8, seen).presence_planets.empty(),
        "a seen planet without presence knowledge is not a presence planet");
}
void delayed_sight() {
    gc::PlanetKnowledge k; k.fleet_presence = k.fleet_count = k.fleet_contents = true;
    const std::array<gc::FleetDisplayVisibility,1> seen{{{10,true}}}, hidden{{{10,false}}};
    const auto e = snapshot(k, true, 2);
    expect(gc::observed_fleets(e, 1, traits(), 8, seen).cards.size() == 3,
        "enemy E is admitted only with explicit current sight");
    const auto f = snapshot(k, true, 5);
    const auto delayed = gc::observed_fleets(f, 1, traits(), 8, hidden);
    expect(delayed.cards.empty() && delayed.presence.empty(),
        "E leaves and F arrives during delayed reveal: permanent discovery/retained knowledge exposes no new fleet");
    expect(gc::observed_fleets(f, 1, traits(), 8).cards.empty(),
        "absent current-sight provider fails closed independently of allegiance/discovery");
    expect(gc::observed_fleets(snapshot(k, true, 5, 1), 1, traits(), 8).presence.empty(),
        "a currently allied planet with no sight-provider value still exposes no markers");
    const std::array<gc::FleetDisplayVisibility,1> missing{{{10,std::nullopt}}};
    expect(gc::observed_fleets(f, 1, traits(), 8, missing).presence.empty(),
        "an unavailable predicate result exposes no marker even with retained knowledge");
    expect(gc::observed_fleets(f, 1, traits(), 8, seen).cards[1].fleet == 5,
        "F appears after the current-sight owner admits it");
}
}
void gui_index_projection() {
    std::vector<std::pair<eawr::sim::EntityId, std::int64_t>> indices{{11, 4}, {21, 7}};
    gc::PlanetKnowledge k; k.fleet_count = true;
    const std::vector<gc::Fleet> fleets{{1, 1, 10, {{11, 100}, {12, 100}, {13, 100}}},
        {2, 2, 10, {{21, 100}, {22, 100}}}};
    const auto original = snapshot(k, true, 2, 2, {}, fleets);
    const auto canonical = original.canonical_bytes();
    const auto view = project(original, 1, traits(), 8, indices);
    expect(view.cards[0].groups.size() == 1 && view.cards[0].groups[0].count == 3
        && view.cards[0].groups[0].gui_index == 4, "one positioned member places the whole stack");
    expect(view.cards[1].groups.size() == 1 && view.cards[1].groups[0].count == 2
        && !view.cards[1].groups[0].gui_index && !view.cards[1].groups[0].representative,
        "enemy count-only grouping does not reveal saved GUI indices");
    indices = {{11, 4}, {12, 4}, {13, 4}};
    const auto stack = project(original, 1, traits(), 8, indices);
    expect(stack.cards[0].groups.size() == 1 && stack.cards[0].groups[0].count == 3
        && stack.cards[0].groups[0].gui_index == 4, "Ctrl-positioned type stack keeps one shared cell");
    expect(original.canonical_bytes() == canonical, "local per-object order changes no simulation bytes");

    // GHUD-S105: a merge retains old per-member cell hints from both fleets.
    // A later hint can place an unpositioned representative, including at cell zero.
    indices = {{12, 4}, {13, 7}, {14, 0}, {15, 4}};
    const auto merged = snapshot(k, true, 2, 2, {},
        {{1, 1, 10, {{11, 100}, {14, 200}, {12, 100}, {13, 100}, {15, 200}}, 0},
         {2, 1, 10, {{16, 100}}, 1}});
    const auto bytes = merged.canonical_bytes();
    const auto cards = project(merged, 1, traits(), 2, indices).cards;
    expect(cards.size() == 2 && cards[0].count == 5 && cards[0].groups.size() == 2,
        "stale grid positions do not use up the two available type slots");
    const auto& groups = cards[0].groups;
    expect(groups[0].type == 100 && groups[0].count == 3 && groups[0].gui_index == 4
        && groups[0].representative == 11 && groups[1].type == 200 && groups[1].count == 2
        && groups[1].gui_index == 0, "one plus two and one plus one form two ordinary stacks");
    expect(cards[1].groups.size() == 1 && cards[1].groups[0].count == 1 && !cards[1].groups[0].gui_index,
        "matching ships in another orbit slot stay independent");
    expect(merged.canonical_bytes() == bytes, "stacking leaves the merged fleet unchanged");
}
// Duplicate lookup rows keep the first one, as the map-based tables did.
void duplicate_rows_keep_first() {
    gc::PlanetKnowledge k; k.fleet_presence = k.fleet_count = k.fleet_contents = true;
    const auto s = snapshot(k);
    const std::array<gc::FleetDisplayVisibility, 2> sight{{{10, true}, {10, false}}};
    const std::array<gc::FleetDisplayVisibility, 2> hidden{{{10, false}, {10, true}}};
    expect(!gc::observed_fleets(s, 1, traits(), 8, sight).cards.empty(), "first visibility row for a planet wins (visible)");
    expect(gc::observed_fleets(s, 1, traits(), 8, hidden).cards.empty(), "first visibility row for a planet wins (hidden)");
    auto twice = traits(); twice.push_back({100, true, true, true, true, damage(99), 5});
    const std::array<gc::FleetDisplayVisibility, 1> seen{{{10, true}}};
    expect(gc::observed_fleets(s, 1, twice, 8, seen) == gc::observed_fleets(s, 1, traits(), 8, seen),
        "first trait row for a type wins");
}
// Synthetic mod-scale publication (250 planets, 12 factions): prints a digest of the projection and the median
// call time so BASE and HEAD can be compared. The timing is informational and never asserted.
void scale_digest() {
    constexpr gc::PlanetId planets = 250; constexpr gc::PlayerId factions = 12;
    auto setup = observer();
    setup.players.clear(); setup.planets.clear();
    for (gc::PlayerId p = 1; p <= factions; ++p) setup.players.push_back({p, p != 1, false, 0, 0, p % 3 == 1 ? std::vector<gc::PlayerId>{1, 4} : std::vector<gc::PlayerId>{}});
    std::sort(setup.players.begin(), setup.players.end(), [](const auto& a, const auto& b) { return a.player < b.player; });
    std::vector<gc::Planet> planet_rows;
    auto observed = std::make_shared<std::vector<gc::ObservedPlanet>>();
    std::vector<gc::Fleet> fleets;
    std::vector<gc::FleetDisplayVisibility> sight;
    eawr::sim::EntityId entity = 1000; gc::FleetId fleet = 1;
    for (gc::PlanetId id = 10; id < 10 + planets; ++id) {
        planet_rows.push_back({id, {}, static_cast<gc::PlayerId>(1 + id % factions)});
        setup.planets.push_back({id, 2, 2, 2, 2});
        for (gc::PlayerId p = 1; p <= factions; ++p) {
            gc::ObservedPlanet row; row.player = p; row.planet = id; row.discovered = true;
            row.knowledge.fleet_presence = row.knowledge.fleet_count = true; row.knowledge.fleet_contents = id % 2 == 0;
            observed->push_back(row);
        }
        sight.push_back({id, id % 7 != 0});
        for (unsigned f = 0; f < 3; ++f) {
            gc::Fleet value{fleet++, static_cast<gc::PlayerId>(1 + (id + f) % factions), id, {}};
            value.orbit_slot = static_cast<std::uint8_t>(f % 2);
            for (unsigned m = 0; m < 6; ++m) value.members.push_back({entity++, static_cast<gc::TypeId>(100 * (1 + (id + m + f) % 4))});
            fleets.push_back(std::move(value));
        }
    }
    std::vector<gc::GalacticPlayer> player_rows;
    for (gc::PlayerId p = 1; p <= factions; ++p) player_rows.push_back({p, p, 0});
    const gc::GalacticSnapshot source(0, {}, std::move(player_rows), std::move(planet_rows), {}, std::move(fleets),
        {}, {}, std::nullopt, {}, {}, {}, {}, {}, {}, {}, {}, std::move(setup), {}, {}, {}, observed, {}, {}, {}, {}, {}, {}, 0, {}, {});
    const auto run = [&] { return gc::observed_fleets(source, 1, traits(), 35, sight); };
    const auto result = run();
    std::uint64_t digest = 1469598103934665603ULL;
    const auto mix = [&](std::uint64_t v) { digest = (digest ^ v) * 1099511628211ULL; };
    for (const auto& p : result.presence) { mix(p.planet); mix(p.owner); }
    for (const auto& c : result.cards) {
        mix(c.planet); mix(c.owner); mix(c.count); mix(c.local); mix(c.fleet.value_or(0)); mix(c.orbit_slot.value_or(9));
        mix(c.overview_type.value_or(0));
        for (const auto& g : c.groups) { mix(g.count); mix(g.gui_slot); mix(g.type.value_or(0)); mix(g.representative.value_or(0)); mix(g.fleet.value_or(0)); mix(g.transport); mix(g.strongest); mix(g.superweapon); }
    }
    mix(result.observation_rows); mix(result.fleets_examined); mix(result.members_examined);
    std::vector<double> times;
    for (int i = 0; i < 40; ++i) {
        const auto begin = std::chrono::steady_clock::now();
        const auto again = run();
        times.push_back(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - begin).count());
        if (again.cards.size() != result.cards.size()) throw std::runtime_error("projection changed between calls");
    }
    std::sort(times.begin(), times.end());
    std::cout << "OBSERVED-FLEETS cards=" << result.cards.size() << " presence=" << result.presence.size()
        << " digest=" << digest << " median_us=" << times[times.size() / 2] << std::endl;
    expect(!result.cards.empty(), "the scale projection publishes cards");
}
// #10304: the hover card of a fleet in transit follows the observer's own knowledge: own and allied fleets only.
void transit_card() {
    gc::PlanetKnowledge k; k.fleet_presence = k.fleet_count = k.fleet_contents = true;
    const auto moving = [](gc::FleetId id, gc::PlayerId owner, std::vector<gc::FleetMember> members) {
        gc::Fleet fleet{id, owner, 0, std::move(members), 0};
        fleet.motion.transit = gc::FleetTransit{};
        return fleet;
    };
    const auto make = [&](std::vector<gc::Fleet> fleets) { return snapshot(k, true, 2, 2, {}, std::move(fleets)); };
    const auto s = make({moving(1, 1, {{11, 100}, {12, 100}, {13, 300}}), moving(2, 2, {{21, 100}}), moving(3, 3, {{31, 100}}),
        {4, 1, 10, {{41, 100}}, 0}, moving(5, 1, {})});
    const auto bytes = s.canonical_bytes();
    const auto own = gc::observed_transit_fleet(s, 1, 1);
    expect(own && own->local && own->owner == 1 && own->fleet == 1 && own->count == 3 && !own->orbit_slot && own->planet == 0,
        "own transit fleet gives a card with its count and no planet or slot");
    expect(own->groups.size() == 2 && own->groups[0].type == 100 && own->groups[0].count == 2 && own->groups[0].fleet == 1
        && own->groups[1].type == 300 && own->groups[1].count == 1, "members group by type in member order");
    const auto ally = gc::observed_transit_fleet(s, 1, 3);
    expect(ally && !ally->local && ally->owner == 3 && ally->groups.size() == 1 && ally->groups[0].type == 100,
        "an allied transit fleet gives a card the observer does not own");
    expect(!gc::observed_transit_fleet(s, 1, 2), "a hostile transit fleet is never named, whatever the planet knowledge");
    expect(!gc::observed_transit_fleet(s, 1, 4), "a fleet in orbit is not a transit card");
    expect(!gc::observed_transit_fleet(s, 1, 5), "an empty fleet gives no card");
    expect(!gc::observed_transit_fleet(s, 1, 99) && !gc::observed_transit_fleet(s, 1, 0), "an unknown fleet gives no card");
    expect(!gc::observed_transit_fleet(s, 2, 1), "a foreign player cannot request the local card");
    expect(s.canonical_bytes() == bytes, "the card does not mutate the snapshot");
}
// #14131: the card of a ground battle knows what the planet view knows, and names nobody else.
void ground_forecast() {
    const auto publish = [](gc::PlanetKnowledge knowledge, bool discovered = true) {
        auto rows = std::make_shared<std::vector<gc::ObservedPlanet>>();
        gc::ObservedPlanet row;
        row.player = 1;
        row.planet = 10;
        row.discovered = discovered;
        row.knowledge = knowledge;
        rows->push_back(row);
        auto current = observer();
        current.planets.front().allegiance = 2;
        current.planets.front().landed_transports = {{51, 2, false, false}, {52, 2, false, false}, {53, 2, false, false}, {61, 1, false, false}};
        gc::PoliticalControlSetup control;
        gc::ControlPlanet ground;
        ground.planet = 10;
        ground.surface_accessible = true;
        ground.landed = {{51, 100, 2}, {52, 200, 2}, {53, 100, 2}, {61, 100, 1}};
        control.planets = {ground};
        gc::ProductionSetup production;
        gc::PlanetProduction built;
        built.planet = 10;
        for (const eawr::sim::EntityId id : {71U, 72U, 73U}) {
            gc::ProductionObject object;
            object.id = id;
            object.type = 700;
            object.owner = id == 73 ? 1 : 2;
            object.domain = gc::ProductionDomain::ground;
            object.kind = gc::ProductionKind::structure;
            built.objects.push_back(object);
        }
        production.planets = {built};
        return std::make_shared<const gc::GalacticSnapshot>(0, gc::GalacticClock{},
            std::vector<gc::GalacticPlayer>{{1,1,0}, {2,2,0}, {3,3,0}}, std::vector<gc::Planet>{{10,{},2}},
            std::vector<gc::Route>{}, std::vector<gc::Fleet>{}, std::vector<gc::GalacticEvent>{}, std::nullopt, std::nullopt,
            nullptr, std::nullopt, std::vector<gc::Seat>{}, std::nullopt, std::move(production), std::move(control),
            std::vector<gc::PoliticalControlEffect>{}, std::vector<gc::PopulationTotal>{}, std::move(current), std::nullopt, std::nullopt,
            std::vector<gc::ObservedProductionOffer>{}, rows);
    };
    const eawr::campaign::ForecastGroundForces solved{{51, 52, 53}, {71, 72}, false};
    const auto card = [&](const std::shared_ptr<const gc::GalacticSnapshot>& s, eawr::campaign::ForecastGroundForces forces) {
        return eawr::campaign::ForecastObservation(s, 10, 1, 2, std::move(forces)).forecast_opposition(traits());
    };
    gc::PlanetKnowledge k;
    k.ground_level = true;
    const auto blind = card(publish(k), solved);
    expect(blind.cards.empty() && blind.buildings.empty() && blind.incomplete, "a base level alone shows no company and no building");
    k.ground_count = true;
    const auto counted = card(publish(k), solved);
    expect(counted.incomplete && counted.buildings.empty() && counted.cards.size() == 1 && counted.cards[0].count == 3
        && counted.cards[0].groups.size() == 2 && counted.cards[0].groups[0].count == 2 && counted.cards[0].groups[1].count == 1
        && std::none_of(counted.cards[0].groups.begin(), counted.cards[0].groups.end(), [](const auto& group) {
            return group.type || group.representative || !group.unknown; }), "a known number gives unknown companies, one cell per type");
    k.ground_contents = true;
    const auto typed = card(publish(k), solved);
    expect(typed.incomplete && typed.cards.size() == 1 && typed.cards[0].groups.size() == 2 && typed.cards[0].groups[0].type == 100
        && typed.cards[0].groups[1].type == 200, "known contents name the garrison, and unseen buildings keep the card uncertain");
    k.structures = true;
    const auto full = card(publish(k), solved);
    expect(!full.incomplete && full.buildings.size() == 1 && full.buildings[0] == std::pair<gc::TypeId, std::size_t>{700, 2}
        && full.cards == typed.cards, "with the buildings nothing is left open");
    auto hidden = solved;
    hidden.unseen = true;
    const auto natives = card(publish(k), hidden);
    expect(natives.incomplete && natives.cards == full.cards && natives.buildings == full.buildings,
        "a turret or a native unit nobody told about makes the card uncertain and shows in no cell");
    // A barracks alone: whoever knows the buildings but not the troops cannot tell that nobody else is there.
    auto buildings = k;
    buildings.ground_contents = buildings.ground_count = false;
    const eawr::campaign::ForecastGroundForces barracks{{}, {71, 72}, false};
    const auto unsure = card(publish(buildings), barracks);
    expect(unsure.incomplete && unsure.cards.empty() && unsure.buildings.size() == 1, "known buildings without word of the troops stay uncertain");
    buildings.ground_count = true;
    expect(card(publish(buildings), barracks).incomplete, "a number of troops alone does not complete the card");
    expect(!card(publish(k), barracks).incomplete, "known troops do, also when there are none");
    expect(card(publish(k), {{51}, {}, false}).cards[0].count == 1, "only who was solved is counted");
    expect(card(publish(k, false), solved).cards.empty() && card(publish(k, false), solved).incomplete, "an undiscovered planet shows nothing");
    // The player defends here: no map shows who has landed.
    const auto defended = eawr::campaign::ForecastObservation(publish(k), 10, 1, 3, eawr::campaign::ForecastGroundForces{{61}, {}, false})
        .forecast_opposition(traits());
    expect(defended.cards.empty() && defended.incomplete, "a landed invader stays unknown");
}
int case_galactic_fleet_intelligence_tests() {
    try { masking(); ground_forecast(); overview_image_masking(); overview_hero(); planet_heroes(); live_actor_masking(); strongest_and_capacity(); unknown_units(); strongest_ship_per_planet(); foreign_fleet_panel(); slot_merge(); company_true_type(); worker_parity(); delayed_sight(); presence_planets_without_fleets(); gui_index_projection(); duplicate_rows_keep_first(); scale_digest(); transit_card(); }
    catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
    return galactic_test::failures ? 1 : 0;
}
