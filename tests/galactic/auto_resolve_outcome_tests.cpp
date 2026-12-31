#include <cstdint>
#include <exception>
#include <ios>
#include <memory>
#include <span>
#include <variant>
#include <vector>
#include <cstddef>
#include <string_view>
#include <string>
#include <optional>
#include <utility>
#include "../support/result.hpp"
#include "galactic_support.hpp"
#include "eawr/campaign/auto_resolve_exchange.hpp"
#include "eawr/campaign/auto_resolve_outcome.hpp"
#include "eawr/campaign/auto_resolve_solver.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/platform/sim_workers.hpp"

#include <stdexcept>
#include <algorithm>
#include <fstream>
#include <iterator>
using eawr::testing::take;

namespace {
using namespace eawr::campaign;
using galactic_test::expect;
namespace gc = eawr::sim::galactic;
namespace cp = eawr::checkpoint;

void check(eawr::core::Result<void> result) { eawr::testing::must(std::move(result)); }
struct Fixture {
    gc::GalacticSetup setup;
    ConflictRecord conflict;
    AutoResolveRoster roster;
    AutoResolveRoundOutcome outcome;
    AutoResolveOutcomeInputs inputs;
};
Fixture fixture() {
    Fixture f; gc::SyntheticGalaxyOptions options; options.planets = 2; options.fleets_per_player = 1; options.members_per_fleet = 2;
    f.setup = gc::synthetic_galaxy(options);
    const auto planet = f.setup.planets.front().id;
    for (auto& fleet : f.setup.fleets) {
        fleet.orbit = planet; f.roster.fleets.push_back({fleet, {}, true, false}); f.roster.orbit_fleets.push_back(fleet.id);
        for (const auto& member : fleet.members) {
            AutoResolveObject object; object.id = member.id; object.owner = fleet.owner;
            object.original_type = "Original" + std::to_string(member.type); object.current_type = "Upgrade";
            object.space_capable = true; f.roster.objects.push_back(object);
            f.conflict.forces.push_back({member.id, member.type, fleet.owner, fleet.id, ForceRole::deployed, false, false});
        }
    }
    f.conflict.id = 900; f.conflict.planet = planet; f.conflict.invader = 2; f.conflict.defender = 1;
    f.roster.planet.id = planet; f.roster.planet.owner = 1; f.inputs.planet_type = "PlanetOriginal";
    f.outcome.winner = 1;
    AutoResolveAllocation loss; loss.id = f.setup.fleets.back().members.front().id; loss.owner = 2;
    loss.killer = f.setup.fleets.front().members.front().id; loss.final_blow_player = 1; loss.killed = true;
    f.outcome.allocations.push_back(loss);
    f.inputs.lethal_closure = [](const auto& request) {
        return eawr::core::Result<std::vector<eawr::sim::EntityId>>::success({request.id});
    };
    f.inputs.post_delivery_record = [](const auto&) {
        return eawr::core::Result<std::vector<AutoResolveRecordEntry>>::success({});
    };
    return f;
}
// WAR-43: only the LOSING planet's destroyed space base clears its space specials; real battles never ask.
void space_structure_clear_rule() {
    AutoResolveOutcomeApplication a; a.invader = 1; a.defender = 2; a.base_changed = true; a.result.winner = 1; a.result.station_level = 0;
    gc::ControlPlanet loser; loser.starbase = {2, 2};
    expect(auto_resolve_clears_space_structures(a, &loser), "WAR-43 the loser's destroyed space base clears the planet's space specials");
    gc::ControlPlanet winner; winner.starbase = {1, 2};
    expect(!auto_resolve_clears_space_structures(a, &winner), "WAR-44 the winner's own base lost to its budget clears nothing");
    auto fought = a; fought.invader = 1; fought.defender = 2;
    expect(auto_resolve_station_killer(fought, &loser) == 1, "WAR-43 the winner destroyed the loser's base");
    expect(auto_resolve_station_killer(fought, &winner) == 2, "WAR-44 the loser destroyed the base the winner's budget could not keep");
    gc::ControlPlanet allied; allied.starbase = {3, 2};
    fought.result.winner = 2;
    expect(auto_resolve_station_killer(fought, &allied) == 1, "WAR-44 a third player's base with the winning defender falls to the invader");
    fought.result.winner = 1;
    expect(auto_resolve_station_killer(fought, &allied) == 1, "WAR-43 a third player's base with the losing defender falls to the winner");
    fought.result.station_level = 1;
    expect(!auto_resolve_station_killer(fought, &winner) && !auto_resolve_station_killer(fought, &loser), "a lowered base has no killer");
    // WGM-202: a third party's station (player 3) fights for the defender (player 2), so the defender's result decides.
    gc::ControlPlanet third; third.starbase = {3, 2};
    expect(auto_resolve_clears_space_structures(a, &third), "WAR-43 a third party's station lost with the defender clears the space specials");
    auto held = a; held.result.winner = 2;
    expect(!auto_resolve_clears_space_structures(held, &third), "WAR-44 a third party's station lost to the winning defender's budget clears nothing");
    auto lowered = a; lowered.result.station_level = 1;
    expect(!auto_resolve_clears_space_structures(lowered, &loser), "a lowered (not destroyed) base clears nothing");
    auto unchanged = a; unchanged.base_changed = false;
    expect(!auto_resolve_clears_space_structures(unchanged, &loser), "no base change, no clearing");
    auto land = a; land.land = true;
    expect(!auto_resolve_clears_space_structures(land, &loser), "land auto-resolve keeps its own cleanup path");
    gc::ControlPlanet none;
    expect(!auto_resolve_clears_space_structures(a, &none) && !auto_resolve_clears_space_structures(a, nullptr),
        "a planet without a base has no base to destroy");
}
// WAR-43a (#8509): the structures WAR-43 clears are the results screen's losses; nothing else lists them.
void structure_loss_rule() {
    using gc::ProductionDomain; using gc::ProductionKind;
    AutoResolveOutcomeApplication a; a.invader = 1; a.defender = 2; a.base_changed = true; a.result.winner = 1; a.result.station_level = 0;
    gc::ControlPlanet loser; loser.starbase = {2, 2};
    const auto object = [](eawr::sim::EntityId id, gc::TypeId type, gc::PlayerId owner, ProductionDomain domain, ProductionKind kind) {
        gc::ProductionObject row; row.id = id; row.type = type; row.owner = owner; row.domain = domain; row.kind = kind; return row;
    };
    // The planet's objects in order: two yards of one type, a defence platform, then rows that are no space structure.
    const std::vector<gc::ProductionObject> objects{
        object(10, 7, 2, ProductionDomain::space, ProductionKind::structure), object(11, 8, 2, ProductionDomain::space, ProductionKind::structure),
        object(12, 7, 2, ProductionDomain::space, ProductionKind::structure), object(13, 9, 2, ProductionDomain::ground, ProductionKind::structure),
        object(14, 9, 2, ProductionDomain::space, ProductionKind::unit), object(15, 9, 0, ProductionDomain::space, ProductionKind::structure)};
    std::size_t lookups = 0;
    const auto names = [&lookups](gc::TypeId type) -> std::optional<std::string> {
        ++lookups;
        if (type == 7) return "Shipyard_A";
        if (type == 8) return "Shipyard_B";
        return std::nullopt; // type 9 has no binding
    };
    const std::vector<AutoResolveRecordEntry> yards{{"Shipyard_A", 2}, {"Shipyard_B", 2}, {"Shipyard_A", 2}};
    const std::vector<gc::ProductionObject> only_space(objects.begin(), objects.begin() + 3);
    expect(take(auto_resolve_structure_losses(a, &loser, only_space, names)) == yards,
        "WAR-43a every cleared space structure is a loss, in the planet's structure order, duplicates kept");
    // The live fill: the planet's real row mix; non-structures, ground structures and ownerless rows are skipped without a name lookup.
    lookups = 0;
    expect(take(auto_resolve_structure_losses(a, &loser, std::span(objects).first(4), names)) == yards && lookups == 3,
        "WAR-43a ground structures are not space losses and are never looked up");
    lookups = 0;
    expect(take(auto_resolve_structure_losses(a, &loser, objects, names)) == yards && lookups == 3,
        "WAR-43a space units and ownerless rows are skipped unread as well");
    gc::ControlPlanet winner; winner.starbase = {1, 2};
    auto land = a; land.land = true;
    auto lowered = a; lowered.result.station_level = 1;
    lookups = 0;
    // Nothing cleared: the objects are never read, so an unbound structure type (type 9 here) cannot fail the outcome.
    const std::vector<gc::ProductionObject> unbound{object(20, 9, 2, ProductionDomain::space, ProductionKind::structure)};
    struct NoClear { const char* label; const AutoResolveOutcomeApplication* outcome; const gc::ControlPlanet* presence; };
    const NoClear no_clear[] = {{"the winner's own base", &a, &winner}, {"a land outcome", &land, &loser},
        {"a lowered base", &lowered, &loser}, {"no presence", &a, nullptr}};
    for (const auto& row : no_clear) {
        const auto result = auto_resolve_structure_losses(*row.outcome, row.presence, unbound, names);
        expect(result && result.value().empty(), std::string("WAR-43a no losses and no failure for ") + row.label + " with an unbound structure type");
    }
    expect(lookups == 0, "WAR-43a a no-clear outcome never reads a structure type");
    expect(!auto_resolve_structure_losses(a, &loser, unbound, names),
        "WAR-43a a cleared structure whose type has no name fails the outcome");
    expect(take(auto_resolve_structure_losses(a, &loser, {}, names)).empty(), "a destroyed base without structures adds no loss");
}
void planning_and_encoding() {
    auto f = fixture(); auto a = take(plan_auto_resolve_outcome(f.conflict, f.roster, f.outcome, f.inputs));
    expect(a.destroyed == std::vector<eawr::sim::EntityId>{f.outcome.allocations.front().id}
        && a.record.size() == 1 && a.record.front().original_type == f.roster.objects[2].original_type,
        "WAR-54 records original victim type and owner rather than current upgrade");
    const auto bytes = take(encode_auto_resolve_outcome(a));
    auto modern = a;
    auto& record = modern.solver_record.emplace();
    record.verdict = 2; record.losses = {0, 2}; record.scale_shift = 5;
    record.starting_strength = {eawr::sim::math::Fixed::from_raw(101), eawr::sim::math::Fixed::from_raw(79)};
    record.share = {eawr::sim::math::Fixed::from_raw(11), eawr::sim::math::Fixed::from_raw(23)};
    record.units.push_back({a.destroyed.front(), eawr::sim::math::Fixed::from_raw(55)});
    record.scale_shift = 64;
    expect(!encode_auto_resolve_outcome(modern), "a shift outside the strength word is refused");
    record.scale_shift = 5;
    const auto extended = take(encode_auto_resolve_outcome(modern));
    expect(take(decode_auto_resolve_outcome(extended)) == modern, "solver record survives the battle boundary");
    for (std::size_t n = bytes.size() + 1; n < extended.size(); ++n)
        expect(!decode_auto_resolve_outcome(std::span(extended).first(n)), "truncated solver record refused");
    expect(take(decode_auto_resolve_outcome(bytes)) == a, "outcome payload round trip retains all application facts");
    for (std::size_t i = 0; i < bytes.size(); ++i)
        expect(!decode_auto_resolve_outcome(std::span(bytes).first(i)), "every truncated outcome is refused");
    auto trailing = bytes; trailing.push_back(0); expect(!decode_auto_resolve_outcome(trailing), "trailing outcome bytes refused");
    {
        // WAR-43a: the structure losses are an optional tail: absent, the bytes stay exactly those of the outcome alone.
        auto cleared = a; cleared.structure_losses = {{"Shipyard_A", 2}, {"Shipyard_B", 2}};
        const auto tail = take(encode_auto_resolve_outcome(cleared));
        expect(tail.size() > bytes.size() && std::equal(bytes.begin(), bytes.end(), tail.begin()),
            "WAR-43a structure losses only append a tail to the unchanged outcome bytes");
        expect(take(decode_auto_resolve_outcome(tail)) == cleared, "WAR-43a structure losses round trip");
        for (std::size_t i = bytes.size() + 1; i < tail.size(); ++i)
            expect(!decode_auto_resolve_outcome(std::span(tail).first(i)), "every truncated structure-loss tail is refused");
        auto empty_tail = bytes; for (int i = 0; i < 4; ++i) empty_tail.push_back(0);
        expect(!decode_auto_resolve_outcome(empty_tail), "an empty structure-loss tail is never written, so it is refused");
        auto land = cleared; land.land = true;
        expect(!encode_auto_resolve_outcome(land), "land outcomes carry no space structure losses");
        auto unnamed = cleared; unnamed.structure_losses.front().original_type.clear();
        expect(!encode_auto_resolve_outcome(unnamed), "a structure loss needs its original type");
    }
    auto immune = f;
    immune.inputs.lethal_closure = [](const auto&) { return eawr::core::Result<std::vector<eawr::sim::EntityId>>::success({}); };
    const auto survived = take(plan_auto_resolve_outcome(immune.conflict, immune.roster, immune.outcome, immune.inputs));
    expect(survived.destroyed.empty() && survived.deaths.size() == 1 && survived.record == a.record
        && std::all_of(survived.result.forces.begin(), survived.result.forces.end(), [](const auto& row) {
            return row.disposition == ForceDisposition::survived;
        }), "WAR-85..88 preserves immunity survivors and pre-damage history without inferring casualty success");
    auto immune_game = take(GameSession::create(f.setup));
    check(immune_game.stage_auto_resolve_outcome(survived));
    eawr::platform::ThreadWorkerAdapter immune_workers(1);
    const auto immune_tick = take(immune_game.step(immune_workers));
    expect(immune_tick.galaxy->fleets().back().members.size() == 2 && immune_game.auto_resolve_history().size() == 1,
        "ordinary damage survivor remains in the galaxy while its pre-damage battle record is retained");
    immune.inputs.lethal_closure = {};
    expect(!plan_auto_resolve_outcome(immune.conflict, immune.roster, immune.outcome, immune.inputs),
        "ordinary unit selections also require an explicit post-delivery casualty view");
    f.outcome.allocations.front().owner = 1;
    expect(!plan_auto_resolve_outcome(f.conflict, f.roster, f.outcome, f.inputs), "wrong casualty owner refused");
    f = fixture(); f.outcome.retreating_player = 2;
    a = take(plan_auto_resolve_outcome(f.conflict, f.roster, f.outcome, f.inputs));
    expect(a.result.retreat_player == 2U && a.retreat_fleets == std::vector<gc::FleetId>{f.setup.fleets.back().id}
        && a.result.forces.back().disposition == ForceDisposition::retreated, "WAR-49 retains survivor retreat and source fleet order");
    auto game = take(GameSession::create(f.setup)); check(game.stage_auto_resolve_outcome(a));
    eawr::platform::ThreadWorkerAdapter workers(1);
    expect(!game.step(workers), "retreat result cannot silently teleport or disappear without the WGM adapter");
    expect(!game.checkpoint_recording(), "failed outcome service seals the session and refuses saving");
    game = take(GameSession::create(f.setup));
    std::vector<gc::FleetId> retreated;
    AutoResolveOutcomeServices services;
    services.retreat = [&](auto&, const auto& request) { retreated = request.retreat_fleets; return eawr::core::Result<void>::success(); };
    game.set_auto_resolve_outcome_services(services); check(game.stage_auto_resolve_outcome(a));
    const auto returned = take(game.step(workers));
    expect(retreated == a.retreat_fleets && returned.result->retreat_player == 2U,
        "WAR-49 survivor retreat is delivered once to the ordinary-movement return service");
    f = fixture(); f.conflict.station_level = 3; f.roster.planet.base_type = "Base3";
    f.outcome.winner = 2; f.outcome.allocations = {};
    AutoResolveAllocation base; base.id = f.conflict.planet; base.base_changed = true; base.base_destroyed = true;
    f.outcome.allocations.push_back(base);
    f.inputs.base_level = [](const auto type) { return eawr::core::Result<std::uint32_t>::success(type.empty() ? 0U : 1U); };
    a = take(plan_auto_resolve_outcome(f.conflict, f.roster, f.outcome, f.inputs));
    expect(a.base_changed && a.result.station_level == 0 && a.record.front().original_type == "Base3",
        "WAR-43 losing base retains an explicit level-zero clear and original-base death record");
    game = take(GameSession::create(f.setup)); check(game.stage_auto_resolve_outcome(a));
    expect(!game.step(workers), "base clear cannot silently bypass the control return adapter at level zero");
}
// #9636: a force that left the galaxy after admission is reported despawned: no casualty, no removal, no final blow.
void vanished_force_is_despawned() {
    auto f = fixture();
    const auto gone = f.roster.fleets.front().fleet.members.back().id;
    std::erase_if(f.roster.objects, [&](const auto& row) { return row.id == gone; });
    std::erase_if(f.roster.fleets.front().fleet.members, [&](const auto& member) { return member.id == gone; });
    const auto a = take(plan_auto_resolve_outcome(f.conflict, f.roster, f.outcome, f.inputs));
    const auto row = std::find_if(a.result.forces.begin(), a.result.forces.end(), [&](const auto& force) { return force.id == gone; });
    expect(row != a.result.forces.end() && row->disposition == ForceDisposition::despawned
        && !row->final_blow_player && !row->hero_defeated, "a vanished force is despawned, not destroyed");
    expect(a.result.forces.size() == f.conflict.forces.size() && a.destroyed == std::vector<eawr::sim::EntityId>{f.outcome.allocations.front().id}
        && std::none_of(a.deaths.begin(), a.deaths.end(), [&](const auto& death) { return death.id == gone; }),
        "the vanished force keeps its result row and adds no casualty");
    expect(take(decode_auto_resolve_outcome(take(encode_auto_resolve_outcome(a)))) == a, "a despawned row round trips");
}
void container_record_and_land() {
    auto f = fixture(); auto& transport = f.roster.objects[2]; transport.kind = AutoResolveObjectKind::transport;
    transport.contents = {f.roster.objects[3].id};
    f.inputs.lethal_closure = {};
    expect(!plan_auto_resolve_outcome(f.conflict, f.roster, f.outcome, f.inputs), "WAR-U04 container mortality needs explicit lethal closure");
    const auto child = f.roster.objects[3].id;
    f.inputs.lethal_closure = [child](const auto& request) { return eawr::core::Result<std::vector<eawr::sim::EntityId>>::success({request.id, child}); };
    auto a = take(plan_auto_resolve_outcome(f.conflict, f.roster, f.outcome, f.inputs));
    expect(a.destroyed.size() == 2 && a.record.size() == 1 && a.record[0].original_type == f.roster.objects[3].original_type,
        "WAR-54 transport death records its contents while lethal closure supplies removed identities");
    bool delivered{};
    f.conflict.layer = BattleLayer::land;
    f.inputs.lethal_closure = [&](const auto& request) {
        delivered = true;
        return eawr::core::Result<std::vector<eawr::sim::EntityId>>::success({request.id});
    };
    f.inputs.post_delivery_record = [&](const auto&) {
        expect(delivered, "WAR-88 attrition record reads contents only after damage delivery");
        return eawr::core::Result<std::vector<AutoResolveRecordEntry>>::success({{"PostDamageOriginal", 2}});
    };
    a = take(plan_auto_resolve_outcome(f.conflict, f.roster, f.outcome, f.inputs));
    expect(a.record.size() == 1 && a.record.front().original_type == "PostDamageOriginal",
        "WAR-88 attrition container history uses the explicit live post-delivery contents");
    f = fixture(); f.conflict.layer = BattleLayer::land; f.outcome = {}; f.outcome.winner = 2;
    f.roster.objects[0].kind = AutoResolveObjectKind::transport; f.roster.planet.landed = {f.roster.objects[0].id};
    f.roster.objects[2].kind = AutoResolveObjectKind::transport; f.roster.objects[3].kind = AutoResolveObjectKind::transport;
    f.roster.invader_entries = {f.roster.objects[2].id, f.roster.objects[3].id};
    a = take(plan_auto_resolve_outcome(f.conflict, f.roster, f.outcome, f.inputs));
    expect(a.land_invaders == std::vector<eawr::sim::EntityId>{f.roster.objects[2].id}
        && a.destroyed == f.roster.planet.landed && a.fix_land_structures && a.result.station_level == 0,
        "WAR-56 land victory clears hostile surface presence and admits the first ordinary invader");
    f.inputs.raid_destination_entries = f.roster.invader_entries;
    a = take(plan_auto_resolve_outcome(f.conflict, f.roster, f.outcome, f.inputs));
    expect(a.land_invaders == f.roster.invader_entries, "WAR-56 raid destination keeps invasion-list landing order");
}
// #14131: a raid the modern rules lose. One company falls on the ground. The other has no usable profile and never came down.
void lost_modern_raid() {
    auto f = fixture();
    f.conflict.layer = BattleLayer::land;
    f.conflict.raid = true;
    AutoResolveProfiles profiles;
    profiles.land = true;
    profiles.types.resize(2);
    for (std::size_t i = 0; i < 2; ++i) {
        profiles.types[i].hull = eawr::sim::math::Fixed::from_integer(i ? 1000 : 10).value();
        profiles.types[i].weapons.emplace_back().dps = profiles.types[i].hull;
    }
    AutoResolveBattleContext battle;
    battle.land = true;
    battle.defender = 1;
    battle.tables.profiles = &profiles;
    battle.sides[0].owner = f.conflict.invader;
    battle.sides[1].owner = f.conflict.defender;
    std::vector<eawr::sim::EntityId> raiders;
    for (auto& object : f.roster.objects) {
        object.kind = AutoResolveObjectKind::transport;
        const bool invader = object.owner == f.conflict.invader;
        auto& side = battle.sides[invader ? 0 : 1];
        side.capacity.reset();
        auto& row = side.roster.emplace_back();
        row.unit.id = object.id;
        row.unit.type = object.original_type;
        row.can_leave = false;
        row.waiting = true;
        if (!invader) row.profile = 1;
        else if (raiders.empty()) row.profile = 0;
        if (invader) raiders.push_back(object.id);
    }
    const auto solved = modern_exchange(battle);
    expect(solved.record && solved.step.state.outcome && solved.step.state.outcome->winner == f.conflict.defender && raiders.size() == 2,
        "the raid is lost");
    if (!solved.record || raiders.size() != 2) return;
    f.outcome = *solved.step.state.outcome;
    const auto a = take(plan_auto_resolve_outcome(f.conflict, f.roster, f.outcome, f.inputs));
    expect(a.destroyed == std::vector<eawr::sim::EntityId>{raiders[0]} && a.result.retreat_player == f.conflict.invader
        && a.retreat_fleets.size() == 1, "the raiders left in orbit go home with their fleet");
}
// WAR-60/127, WGCH-166/168: every combination of the facts, against the rule written as its two paying cases.
void strategic_bounty_rule() {
    using Type = gc::corruption_fixture::Type;
    for (int bits = 0; bits < 16; ++bits) for (int kind = 0; kind <= static_cast<int>(Type::bonded_citizens); ++kind) {
        const StrategicBountyFacts facts{(bits & 1) != 0, (bits & 2) != 0, (bits & 4) != 0, (bits & 8) != 0, static_cast<Type>(kind)};
        const bool corrupt_killer = facts.killer_benefits && facts.corruption == Type::racketeering;
        const bool nalhutta = !facts.killer_benefits && facts.victim_benefits && facts.killer_owns_nalhutta;
        expect(strategic_bounty_pays(facts) == (facts.hostile && (corrupt_killer || nalhutta)), "WAR-127 bounty branches");
    }
    expect(strategic_bounty_pays({true, true, false, false, Type::racketeering}),
        "WGCH-166 a corruption faction is paid for a kill in a racketeering system");
    expect(!strategic_bounty_pays({true, true, true, true, Type::piracy}),
        "WAR-127 a corruption faction never falls through to the Nal Hutta branch");
    expect(!strategic_bounty_pays({false, true, true, true, Type::racketeering}), "WAR-60 the victim's owner and allies are never paid");
}
// WAR-127, WGEP-16, WGA-168: the value is rounded to whole credits, then an AI killer's difficulty multiplier applies.
void strategic_bounty_payment() {
    using eawr::sim::math::Fixed;
    const auto whole = [](std::int64_t value) { return Fixed::from_integer(value).value(); };
    const auto tenths = [](std::int64_t value) { return Fixed::from_ratio(value, 10).value(); };
    gc::SyntheticGalaxyOptions options; options.players = 3; options.planets = 3; options.fleets_per_player = 1; options.members_per_fleet = 1;
    auto config = gc::synthetic_galaxy(options); config.rules.fiscal_cycle_frames = 1000;
    config.player_economy.emplace(); config.fiscal.emplace(); config.fiscal->credit_cap_per_planet = whole(10000);
    for (const auto& planet : config.planets) config.fiscal->planets.push_back({planet.id, {}});
    const std::vector<Fixed> multipliers{whole(1), Fixed::from_ratio(1, 2).value(), Fixed::from_ratio(6, 5).value()}; // human, Easy, Hard
    for (std::size_t i = 0; i < config.players.size(); ++i) {
        const auto player = config.players[i].player_id;
        config.player_economy->players.push_back({player, whole(100), whole(10000), 0, 5});
        config.fiscal->players.push_back({player, true, multipliers.at(i)});
    }
    for (std::size_t i = 0; i < config.players.size(); ++i) {
        auto world = take(gc::GalacticSession::create(config)); const auto killer = config.players[i].player_id;
        const auto gained = [&](Fixed value) {
            const auto credits = [&] { return world.snapshot()->player_economy()->players.at(i).credits.raw(); };
            const auto before = credits(); check(pay_strategic_bounty(world, killer, value)); return Fixed::from_raw(credits() - before);
        };
        const auto scaled = [&](std::int64_t credits) { return eawr::sim::math::multiply(whole(credits), multipliers[i]).value(); };
        expect(gained(whole(50)) == scaled(50), "WGA-168 a bounty takes the killer's own credit multiplier");
        expect(gained(tenths(74)) == scaled(7) && gained(tenths(75)) == scaled(8), "WAR-127 the value is rounded before the multiplier");
        expect(gained(tenths(4)) == Fixed{} && gained(Fixed{}) == Fixed{}, "WAR-127 a value that rounds to zero pays nothing");
    }
}
// WAR-60/87: the bounty service sees the application once, after lethal delivery and before the ownership return.
void bounty_service_order() {
    const auto f = fixture(); const auto a = take(plan_auto_resolve_outcome(f.conflict, f.roster, f.outcome, f.inputs));
    std::vector<std::string> order; std::vector<AutoResolveDeath> seen;
    AutoResolveOutcomeServices services;
    services.war_u04_lethal_effects = [&](auto&, auto) { order.push_back("damage"); return eawr::core::Result<void>::success(); };
    services.bounty = [&](auto&, const auto& application) { order.push_back("bounty"); seen = application.deaths; return eawr::core::Result<void>::success(); };
    auto game = take(GameSession::create(f.setup)); game.set_auto_resolve_outcome_services(services);
    check(game.stage_auto_resolve_outcome(a));
    eawr::platform::ThreadWorkerAdapter workers(1); (void)take(game.step(workers));
    expect(order == std::vector<std::string>{"damage", "bounty"} && seen == a.deaths,
        "WAR-60 the bounty service runs once after lethal delivery with the ordered death list");
}
// WAR-43a (#8509): a non-empty structure_losses list is journalled as an optional tail and survives the replay and
// checkpoint paths; the same outcome without it keeps the bytes (and so the journal) it always had.
void structure_losses_replay() {
    const auto f = fixture(); auto plain = take(plan_auto_resolve_outcome(f.conflict, f.roster, f.outcome, f.inputs));
    auto cleared = plain; cleared.structure_losses = {{"Shipyard_A", 2}, {"Shipyard_B", 2}};
    const auto plain_bytes = take(encode_auto_resolve_outcome(plain)); const auto cleared_bytes = take(encode_auto_resolve_outcome(cleared));
    expect(cleared_bytes.size() > plain_bytes.size() && std::equal(plain_bytes.begin(), plain_bytes.end(), cleared_bytes.begin()),
        "WAR-43a the journalled payload only gains the tail");
    std::vector<std::string> hashes; std::optional<gc::GalacticReplay> corpus;
    for (const std::size_t count : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter workers(count);
        auto game = take(GameSession::create(f.setup));
        if (count != 1) game.scramble_storage_for_testing();
        AutoResolveOutcomeServices services;
        services.war_u04_lethal_effects = [](auto&, auto) { return eawr::core::Result<void>::success(); };
        game.set_auto_resolve_outcome_services(services);
        check(game.stage_auto_resolve_outcome(cleared));
        const auto tick = take(game.step(workers));
        expect(game.auto_resolve_history().size() == 1 && game.auto_resolve_history().front() == cleared
            && game.auto_resolve_history().front().structure_losses == cleared.structure_losses,
            "WAR-43a the applied outcome keeps its structure losses");
        const auto replay = take(gc::parse_replay(take(gc::write_replay(game.record()))));
        expect(replay.setup.outcomes.size() == 1 && replay.setup.outcomes.front().payload == cleared_bytes
            && take(decode_auto_resolve_outcome(replay.setup.outcomes.front().payload)).structure_losses == cleared.structure_losses,
            "WAR-43a the recorded replay input carries the structure-loss tail");
        auto replayed = take(GameSession::from_replay(replay)); replayed.set_auto_resolve_outcome_services(services);
        const auto replay_tick = take(replayed.step(workers));
        expect(replay_tick.state_sha256 == tick.state_sha256 && replayed.auto_resolve_history().size() == 1
            && replayed.auto_resolve_history().front().structure_losses == cleared.structure_losses,
            "WAR-43a the replay reaches the same hash and the same structure losses");
        cp::Identities identities; identities.content = f.setup.content_identity; identities.campaign = f.setup.campaign_identity;
        const auto checkpoint = take(cp::save_game_checkpoint(game, identities));
        cp::GameLoadOptions options; options.auto_resolve_outcomes = services;
        auto restored = take(cp::load_game_checkpoint(checkpoint, identities, options, workers));
        expect(restored.session.state_sha256() == game.state_sha256(), "WAR-43a a checkpoint after the tail restores the same state");
        if (count == 1) { hashes.push_back(tick.state_sha256); corpus = replay; }
        else expect(hashes.front() == tick.state_sha256 && *corpus == replay, "WAR-43a structure-loss outcome equals on 1/2/4/8 workers");
    }
}
// GOL-17: automatic battles begin and end on the same session tick, even without an AI listener.
void expect_battle_frames(const GameSession& game, const ConflictRecord& conflict, std::uint64_t tick) {
    const auto frames = *game.galaxy().snapshot()->event_frames();
    const bool land = conflict.layer == BattleLayer::land;
    expect(frames.planets.size() == 1 && frames.planets.front().planet == conflict.planet
        && (land ? frames.planets.front().ground_conflict_end : frames.planets.front().space_conflict_end) == tick
        && !(land ? frames.planets.front().space_conflict_end : frames.planets.front().ground_conflict_end),
        "the planet records the auto-resolved battle on its layer");
    gc::PlayerConflictFrames defender{}, attacker{};
    defender.player = conflict.defender;
    attacker.player = conflict.invader;
    (land ? defender.ground_defender : defender.space_defender) = tick;
    (land ? attacker.ground_attacker : attacker.space_attacker) = tick;
    expect(frames.players == std::vector<gc::PlayerConflictFrames>{defender, attacker},
        "the defending and attacking players record the auto-resolve tick");
}
namespace ai = eawr::script::foc::galactic_ai;
struct EmptyAiState final : ai::StateContributor {
    eawr::core::Result<ai::NativeState> capture() const override { return eawr::core::Result<ai::NativeState>::success({}); }
    eawr::core::Result<void> restore(const ai::NativeState&) override { return eawr::core::Result<void>::success(); }
    eawr::core::Result<std::string> state_hash() const override { return ai::native_state_hash({}); }
};
void admitted_battle_frames(bool with_ai) {
    auto f = fixture();
    f.conflict.tactical.first_free_entity_id = f.conflict.id + 1;
    f.conflict.tactical.content_identity = f.setup.content_identity;
    auto game = take(GameSession::create(f.setup));
    eawr::platform::ThreadWorkerAdapter workers(1);
    gc::SetAutoResolve change;
    change.selection.difficulty_modifiers = false;
    check(game.submit({{0, {1}, 1}, gc::SetAutoResolve{}}));
    check(game.submit({{0, {1}, 2}, change}));
    expect(take(game.step(workers)).diagnostics.empty(), "solo player changes the next battle's rule");
    const auto replay = take(gc::parse_replay(take(gc::write_replay(game.record()))));
    auto played = take(GameSession::from_replay(replay));
    expect(replay.commands.size() == 2 && std::holds_alternative<gc::SetAutoResolve>(replay.commands.back().payload)
        && take(played.step(workers)).diagnostics.empty() && played.state_sha256() == game.state_sha256(), "opcode 23 replays both changes in sequence");
    auto restored = take(GameSession::create(f.setup));
    check(restored.load_checkpoint_state(take(game.save_checkpoint_state())));
    expect(restored.state_sha256() == game.state_sha256(), "the recorded change survives reload");
    game = std::move(restored);
    unsigned notices = 0;
    GalacticAiServices listener{std::make_shared<EmptyAiState>(), [&](const GalacticAiBattleNotice& notice) {
        ++notices;
        expect(notice.kind == GalacticAiBattleKind::returned && notice.auto_resolve
            && notice.conflict == f.conflict && notice.result && notice.result->winner == f.outcome.winner,
            "the AI receives the full admitted conflict and automatic result");
        return eawr::core::Result<void>::success();
    }};
    if (with_ai) check(game.set_galactic_ai_services(listener));
    game.set_conflict_service([](const auto&, const auto&, auto) {
        return eawr::core::Result<std::optional<RecordedAdmission>>::success({});
    }, [](const auto&) {
        return eawr::core::Result<eawr::sim::tactical::TacticalContent>::success({});
    }, {}, ScriptRequirement::none);
    bool queued_seen = false;
    game.set_auto_resolver([&](const auto& record, const auto&, const auto&, const auto& arbitration) {
        if (record.id != f.conflict.id) {
            queued_seen = true;
            expect(arbitration.solver_rule == change.selection, "the second admitted battle keeps its rule");
            return eawr::core::Result<std::optional<AutoResolveOutcomeApplication>>::success({});
        }
        expect(arbitration.solver_rule == change.selection, "the admitted battle sees the restored selection");
        return eawr::core::Result<std::optional<AutoResolveOutcomeApplication>>::success(
            take(plan_auto_resolve_outcome(record, f.roster, f.outcome, f.inputs)));
    });
    check(game.queue_conflict(f.conflict, {ConflictRoute::instant_auto}));
    if (!with_ai) {
        auto queued = f.conflict;
        ++queued.id;
        queued.tactical.first_free_entity_id = queued.id + 1;
        check(game.queue_conflict(queued, {ConflictRoute::instant_auto}));
    }
    (void)take(game.step(workers));
    check(game.submit({{game.completed_tick(), {1}, 3}, gc::SetAutoResolve{}}));
    const auto returned = take(game.step(workers));
    expect(returned.result && returned.result->conflict == f.conflict.id, "the admitted battle auto-resolves");
    expect_battle_frames(game, f.conflict, returned.completed_tick - 1);
    if (!with_ai) {
        for (int tick = 0; tick < 4 && !queued_seen; ++tick) (void)take(game.step(workers));
        expect(queued_seen, "the queued conflict reaches the resolver");
    }
    if (with_ai) {
        expect(notices == 1, "the admitted auto-resolve notifies the AI once");
        auto staged = take(GameSession::create(f.setup));
        check(staged.set_galactic_ai_services(listener));
        check(staged.stage_auto_resolve_outcome(take(plan_auto_resolve_outcome(f.conflict, f.roster, f.outcome, f.inputs))));
        const auto missing = staged.step(workers);
        expect(!missing && missing.error().message == "native AI auto-resolve return needs its admitted conflict context"
            && notices == 1, "an AI listener still requires an admission");
    }
}
void session_replay_checkpoint(const std::string& corpus_path) {
    const auto f = fixture(); const auto application = take(plan_auto_resolve_outcome(f.conflict, f.roster, f.outcome, f.inputs));
    std::ifstream input(corpus_path, std::ios::binary);
    const std::vector<std::uint8_t> corpus_bytes{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    const auto recorded_corpus = take(gc::parse_replay(corpus_bytes));
    expect(recorded_corpus.setup.outcomes.front().payload == take(encode_auto_resolve_outcome(application)),
        "tracked outcome corpus carries the reviewed application payload");
    std::vector<std::string> hashes; std::optional<gc::GalacticReplay> corpus;
    for (const std::size_t count : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter workers(count);
        auto game = take(GameSession::create(f.setup));
        if (count != 1) game.scramble_storage_for_testing();
        std::vector<AutoResolveDeath> delivered;
        AutoResolveOutcomeServices services;
        services.war_u04_lethal_effects = [&](auto&, auto deaths) { delivered.assign(deaths.begin(), deaths.end()); return eawr::core::Result<void>::success(); };
        game.set_auto_resolve_outcome_services(services);
        const auto untouched = game.galaxy().state_sha256();
        check(game.stage_auto_resolve_outcome(application));
        expect(untouched == game.galaxy().state_sha256(), "future outcome input does not change the current galaxy hash");
        expect(!game.stage_auto_resolve_outcome(application), "same conflict result cannot be scheduled twice");
        auto tick = take(game.step(workers));
        expect_battle_frames(game, f.conflict, 0);
        expect(tick.state_hash.get() == game.state_sha256() && tick.state_sha256 == tick.state_hash.get(),
            "outcome return publishes the committed state hash rather than the pre-application step hash");
        expect(game.galaxy().cached_state_hash().get() == game.galaxy().state_sha256(),
            "outcome return publishes the committed galaxy cache after application");
        expect(tick.result == application.result && delivered == application.deaths
            && tick.galaxy->fleets().back().members.size() == 1 && tick.galaxy->planets()[0].owner == f.setup.planets[0].owner,
            "WAR-45/62 return removes actual fleet losses without assigning political ownership");
        expect(tick.galaxy->events().size() == 3 && tick.galaxy->events()[0].kind == gc::GalacticEventKind::auto_resolve_won,
            "WAR-59 return publishes winner/loser/completion events");
        const auto loser = application.result.winner == application.invader ? application.defender : application.invader;
        expect(tick.story_notices.size() == 2 && tick.story_notices[0].player == application.result.winner
            && tick.story_notices[1].player == loser && loser != application.result.winner,
            "WAR-59 typed story winner and loser producers retain recipient order");
        const auto& won = std::get<gc::story::BattleNotice>(tick.story_notices[0].payload);
        const auto& lost = std::get<gc::story::BattleNotice>(tick.story_notices[1].payload);
        expect(won.kind == gc::story::Battle::won && lost.kind == gc::story::Battle::lost
            && won.object == application.planet && won.base == gc::story::BaseKind::space,
            "battle story retains the actual planet identity and layer");
        expect(tick.observer_story_notices(application.result.winner).size() == 1
            && tick.observer_story_notices(0).empty(), "battle notice publication filters to its player");
        expect(game.auto_resolve_history().size() == 1, "WAR-54 runtime ring receives the successful result once");
        const auto replay = take(gc::parse_replay(take(gc::write_replay(game.record()))));
        auto replayed = take(GameSession::from_replay(recorded_corpus)); replayed.set_auto_resolve_outcome_services(services);
        const auto replay_tick = take(replayed.step(workers));
        expect(replay_tick.state_sha256 == tick.state_sha256 && replay_tick.galaxy->canonical_bytes() == tick.galaxy->canonical_bytes(),
            "tag 11 outcome corpus replays full hash and snapshot facts");
        cp::Identities identities; identities.content = f.setup.content_identity; identities.campaign = f.setup.campaign_identity;
        // The unextended writer is main's v92 layout. No rule change, profile or modern outcome is present.
        const auto checkpoint = take(cp::save_game_checkpoint(game, identities));
        const auto header = take(cp::inspect_game_setup(take(cp::parse_checkpoint(checkpoint))));
        expect(header.auto_resolve_selection == gc::AutoResolveSelection{}, "unextended whole save uses original");
        cp::GameLoadOptions options; options.auto_resolve_outcomes = services;
        auto restored = take(cp::load_game_checkpoint(checkpoint, identities, options, workers));
        expect_battle_frames(restored.session, f.conflict, 0);
        expect(restored.session.state_sha256() == game.state_sha256() && restored.session.auto_resolve_history().empty(),
            "checkpoint restores applied section 12 while WAR-63 drops the runtime record ring");
        for (std::size_t i = 0; i < 3; ++i) {
            const auto continued = take(game.step(workers)); const auto resumed = take(restored.session.step(workers));
            expect(continued.state_sha256 == resumed.state_sha256, "checkpoint continuation retains ordered results");
            if (count == 1) hashes.push_back(continued.state_sha256); else expect(hashes[i] == continued.state_sha256, "outcome fixture equals on 1/2/4/8 workers");
        }
        if (count == 1) corpus = replay; else expect(*corpus == replay, "outcome corpus input is independent of worker count");
    }
}
// #14109: a networked campaign whose first battle left no solver record (a land battle, a fallback). A game loaded from a save made
// after it writes, once the next battle is over, the same save as the game that went on.
void ring_position_survives_a_networked_save() {
    for (const auto solver : {gc::AutoResolveSolverId::original, gc::AutoResolveSolverId::modern}) {
        const auto f = fixture(); auto a = take(plan_auto_resolve_outcome(f.conflict, f.roster, f.outcome, f.inputs));
        a.destroyed.clear(); a.deaths.clear(); a.record.clear(); for (auto& force : a.result.forces) force.disposition = ForceDisposition::survived;
        auto setup = f.setup; setup.networked_transport = true; setup.auto_resolve_selection.solver = solver;
        eawr::platform::ThreadWorkerAdapter workers(1);
        auto game = take(GameSession::create(setup));
        check(game.stage_auto_resolve_outcome(a)); (void)take(game.step(workers));
        const auto ids = cp::game_identities(setup);
        auto loaded = take(cp::load_game_checkpoint(take(cp::save_game_checkpoint(game, ids)), ids, {}, workers)).session;
        // A load starts a new history window at the save; the peers that stay do the same when they capture it.
        game.schedule_history_rebase(take(game.history_frontier()));
        a.result.conflict = 901;
        if (solver == gc::AutoResolveSolverId::modern) a.solver_record.emplace().scale_shift = 4;
        for (auto* one : {&game, &loaded}) { check(one->stage_auto_resolve_outcome(a)); (void)take(one->step(workers)); }
        expect(game.state_sha256() == loaded.state_sha256(), "the loaded game plays the next battle alike");
        expect(take(cp::save_game_checkpoint(game, ids)) == take(cp::save_game_checkpoint(loaded, ids)),
            solver == gc::AutoResolveSolverId::modern ? "modern: both write the same save after it" : "original: both write the same save after it");
    }
}
void surface_retreat_before_cleanup() {
    const auto f = [](std::int64_t value) { return eawr::sim::math::Fixed::from_integer(value).value(); };
    gc::GalacticSetup setup;
    setup.players = {{1, 1, 0}, {2, 2, 0}, {3, 3, 0}};
    setup.seats = {{{1}, 2, gc::SeatKind::human, 0, true, 2}, {{2}, 1, gc::SeatKind::ai, 1, true, 0}};
    setup.planets = {{1, {}, 1}, {2, {f(12), {}, {}}, 1}};
    setup.routes = {{4, 1, 2, f(2)}}; setup.rules.maximum_fleet_movement_distance = f(12);
    gc::Fleet invader; invader.id = 10; invader.owner = 2; invader.orbit = 1; invader.members = {{20, 2}};
    setup.fleets = {invader};
    setup.fleet_control.emplace(); setup.fleet_control->types = {{2, true, true, false}};
    setup.movement.emplace(); auto& movement = *setup.movement; movement.mode_modifier = f(1);
    movement.types = {{2, f(2), f(50), 0, true, false, false, false}};
    movement.players = {{1, f(1), f(1), false}, {2, f(1), f(1), false}, {3, f(1), f(1), false}};
    movement.planets = {{1, f(1), false}, {2, f(1), false}};
    for (const auto& player : setup.players) for (const auto& planet : setup.planets)
        movement.access.push_back({player.player_id, planet.id, true, false});
    setup.control.emplace(); auto& control = *setup.control; control.change_seconds = f(7); control.max_ground_forces = 10;
    control.players = {{1, false, true, 1}, {2, false, true, 2}, {3, true, false, 3}};
    for (const auto& a : control.players) for (const auto& b : control.players)
        control.relations.push_back({a.player, b.player, a.player == b.player});
    control.types = {{2, 0, false, true}};
    for (const auto& planet : setup.planets) {
        gc::ControlPlanet row; row.planet = planet.id; row.type = 100 + planet.id; row.surface_accessible = true;
        control.planets.push_back(row);
    }
    control.planets[0].landed = {{30, 2, 1}, {31, 2, 1}};
    control.planets[1].ground_base = {1, 1}; control.routes = {{4, f(1)}};
    ConflictRecord conflict; conflict.id = 90; conflict.planet = 1; conflict.layer = BattleLayer::land;
    conflict.invader = 2; conflict.defender = 1; conflict.forces = {{20, 2, 2, 10}, {30, 2, 1, 1}, {31, 2, 1, 1}};
    AutoResolveRoster roster; roster.planet.id = 1; roster.planet.owner = 1; roster.planet.landed = {30, 31};
    roster.invader_entries = {20}; roster.orbit_fleets = {10}; roster.fleets.push_back({setup.fleets[0], {}, true, false});
    for (const auto& force : conflict.forces) {
        AutoResolveObject object; object.id = force.id; object.owner = force.owner;
        object.original_type = "ModTransport"; object.current_type = "ModTransport";
        object.kind = AutoResolveObjectKind::transport; object.land_capable = true; roster.objects.push_back(object);
    }
    for (const unsigned killed : {0U, 1U, 2U}) {
        AutoResolveRoundOutcome outcome; outcome.winner = 2; outcome.retreating_player = 1;
        for (unsigned i = 0; i < killed; ++i) {
            AutoResolveAllocation loss; loss.id = 31 - i; loss.owner = 1; loss.killer = 20; loss.final_blow_player = 2; loss.killed = true;
            outcome.allocations.push_back(loss);
        }
        AutoResolveOutcomeInputs inputs; inputs.planet_type = "ModWorld";
        std::size_t lethal_requests = 0;
        inputs.lethal_closure = [&](const auto& loss) { ++lethal_requests; return eawr::core::Result<std::vector<eawr::sim::EntityId>>::success({loss.id}); };
        inputs.post_delivery_record = [](const auto&) { return eawr::core::Result<std::vector<AutoResolveRecordEntry>>::success({}); };
        const auto application = take(plan_auto_resolve_outcome(conflict, roster, outcome, inputs));
        expect(lethal_requests == killed && application.deaths.size() == killed && application.destroyed.size() == killed
            && application.land_invaders == std::vector<eawr::sim::EntityId>{20},
            "WGM-186 planner retains solver casualties and requests no additional residual lethal damage for retreat survivors");
        expect(application.result.forces[1].disposition == (killed == 2 ? ForceDisposition::destroyed : ForceDisposition::retreated),
            "only a solver-surviving surface force receives retreat disposition");
        std::vector<std::string> reference;
        for (const auto count : {1U, 2U, 4U, 8U}) {
            eawr::platform::ThreadWorkerAdapter workers(count);
            auto game = take(GameSession::create(setup)); std::vector<std::string> order;
            AutoResolveOutcomeServices services;
            services.war_u04_lethal_effects = [&](auto&, auto) { order.push_back("damage"); return eawr::core::Result<void>::success(); };
            services.retreat = [&](auto& galaxy, const auto& a) {
                order.push_back("retreat"); const auto next_id = galaxy.next_entity_id();
                auto departed = galaxy.apply_retreat_return(*a.result.retreat_player, a.planet, 2, true, a.retreat_fleets, a.destroyed);
                if (!departed) return departed;
                if (killed == 2) expect(galaxy.next_entity_id() == next_id, "dead-only surface group does not allocate a retreat fleet");
                std::size_t living = 0;
                for (const auto& fleet : galaxy.snapshot()->fleets()) if (fleet.owner == 1) for (const auto& member : fleet.members) {
                    ++living;
                    expect(!std::binary_search(a.destroyed.begin(), a.destroyed.end(), member.id), "no solver-confirmed dead actor enters the retreat fleet");
                }
                expect(living == 2 - killed, "surface retreat packs only confirmed survivors");
                return eawr::core::Result<void>::success();
            };
            services.control = [&](auto& galaxy, const auto& a) {
                order.push_back("control");
                for (const auto& force : galaxy.snapshot()->control()->planets[0].landed)
                    expect(std::binary_search(a.destroyed.begin(), a.destroyed.end(), force.id), "only confirmed casualties remain before residual cleanup");
                gc::ControlBattleReturn returned; returned.planet = a.planet; returned.invader = a.invader; returned.defender = a.defender;
                returned.winner = a.result.winner; returned.land = true; returned.destroyed = a.destroyed;
                returned.surviving_invaders = {{20, 2, 2}}; return galaxy.apply_control_battle(returned);
            };
            services.effects = [&](auto&, const auto&) { order.push_back("effects"); return eawr::core::Result<void>::success(); };
            game.set_auto_resolve_outcome_services(services); check(game.stage_auto_resolve_outcome(application));
            const auto tick = take(game.step(workers));
            expect_battle_frames(game, conflict, 0);
            expect(order == std::vector<std::string>{"damage", "retreat", "control", "effects"}, "land callback order follows WGM-186");
            expect(tick.galaxy->control()->planets[0].landed == std::vector<gc::SurfaceForce>{{20, 2, 2}},
                "only winning transports land after survivor retreat and casualty cleanup");
            const auto identities = cp::game_identities(setup); cp::GameLoadOptions options; options.auto_resolve_outcomes = services;
            auto restored = take(cp::load_game_checkpoint(take(cp::save_game_checkpoint(game, identities)), identities, options, workers));
            expect_battle_frames(restored.session, conflict, 0);
            const auto next = take(game.step(workers)); const auto resumed = take(restored.session.step(workers));
            expect(next.state_sha256 == resumed.state_sha256, "fresh restore retains retreat identity and return ordering");
            const std::vector<std::string> hashes{tick.state_sha256, next.state_sha256};
            if (reference.empty()) reference = hashes; else expect(reference == hashes, "surface retreat is equal on 1/2/4/8 workers");
        }
    }
}
void ring_and_failed_callback() {
    const auto f = fixture(); auto a = take(plan_auto_resolve_outcome(f.conflict, f.roster, f.outcome, f.inputs));
    a.destroyed.clear(); a.deaths.clear(); a.record.clear(); for (auto& force : a.result.forces) force.disposition = ForceDisposition::survived;
    auto game = take(GameSession::create(f.setup)); eawr::platform::ThreadWorkerAdapter workers(1);
    a.solver_record.emplace().scale_shift = 4;
    for (std::uint64_t i = 0; i < 10; ++i) { a.result.conflict = 900 + i; check(game.stage_auto_resolve_outcome(a)); (void)take(game.step(workers)); }
    const auto records = game.auto_resolve_history(); expect(records.size() == 8 && records.front().result.conflict == 902
        && records.back().result.conflict == 909, "WAR-54 eight-entry ring advances and retains chronological death records");
    const auto ids = cp::game_identities(f.setup);
    const auto saved = take(cp::save_game_checkpoint(game, ids));
    auto loaded = take(cp::load_game_checkpoint(saved, ids, {}, workers)).session;
    auto replayed = take(cp::replay_game_checkpoint_for_testing(saved, ids, {}, workers)).session;
    expect(replayed.auto_resolve_history() == records, "reconstruction retains the modern ring");
    auto again = take(cp::load_game_checkpoint(take(cp::save_game_checkpoint(loaded, ids)), ids, {}, workers)).session;
    expect(again.auto_resolve_history() == records, "a second save retains the restored ring");
    expect(loaded.auto_resolve_history() == records && loaded.latest_auto_resolve_outcome()
        && *loaded.latest_auto_resolve_outcome() == records.back(), "modern history survives a checkpoint");
    auto failed = take(GameSession::create(f.setup)); AutoResolveOutcomeServices services;
    services.war_u04_lethal_effects = [](auto&, auto) { eawr::core::Diagnostic error; error.code = "test-lethal"; error.message = "injected lethal failure"; return eawr::core::Result<void>::failure(std::move(error)); };
    failed.set_auto_resolve_outcome_services(services); a = take(plan_auto_resolve_outcome(f.conflict, f.roster, f.outcome, f.inputs));
    check(failed.stage_auto_resolve_outcome(a)); expect(!failed.step(workers) && failed.auto_resolve_history().empty(), "failed lethal delivery never records a successful battle");
}
}
int case_galactic_auto_resolve_outcome_tests(int argc, char** argv) {
    try {
        if (argc == 3 && std::string_view(argv[1]) == "--generate") {
            const auto f = fixture();
            const auto application = take(plan_auto_resolve_outcome(f.conflict, f.roster, f.outcome, f.inputs));
            auto game = take(GameSession::create(f.setup));
            check(game.stage_auto_resolve_outcome(application));
            const eawr::sim::InlineExecutor executor;
            for (unsigned tick = 0; tick < 4; ++tick) (void)take(game.step(executor));
            const auto bytes = take(gc::write_replay(game.record()));
            std::ofstream file(argv[2], std::ios::binary);
            file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            if (!file) throw std::runtime_error("could not write outcome corpus");
            return 0;
        }
        if (argc != 2) throw std::runtime_error("expected outcome corpus path");
        space_structure_clear_rule(); structure_loss_rule(); planning_and_encoding(); vanished_force_is_despawned(); structure_losses_replay(); container_record_and_land(); lost_modern_raid(); strategic_bounty_rule(); strategic_bounty_payment(); bounty_service_order();
        admitted_battle_frames(false); admitted_battle_frames(true); session_replay_checkpoint(argv[1]); ring_and_failed_callback(); ring_position_survives_a_networked_save(); surface_retreat_before_cleanup();
    }
    catch (const std::exception& error) { expect(false, error.what()); }
    return galactic_test::failures ? 1 : 0;
}
