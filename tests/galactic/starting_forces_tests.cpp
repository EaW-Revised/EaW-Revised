#include "galactic_support.hpp"
#include "eawr/campaign/conflict_policy.hpp"
#include "eawr/campaign/starting_forces.hpp"
#include "eawr/campaign/story_rewards_live.hpp"
#include "eawr/campaign/tactical_return_live.hpp"
#include "eawr/sim/galactic/production.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "../../src/sim/galactic/encoding.hpp"
#include "../../src/sim/galactic/native_actor_change_checkpoint.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include <algorithm>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <limits>
#include <set>
#include <cstdlib>
#include <tuple>

namespace {
namespace cp = eawr::campaign;
namespace gc = eawr::sim::galactic;
using galactic_test::expect;
using Fixed = eawr::sim::math::Fixed;
Fixed f(std::int64_t n) { return Fixed::from_integer(n).value(); }
void native_actor_change_rollback() {
    using Change = gc::GalacticSession::NativeActorChange;
    using Checkpoint = gc::session_detail::NativeActorChangeCheckpoint;
    const Checkpoint::Changes prior{{Change::Kind::changed, 41, 0, false, {}, true, {}, {}},
        {Change::Kind::created, 42, 17, {}, false, {}, {}, {}}, {Change::Kind::lost, 43, 0, true, true, false, {}, {}}};
    const auto equal = [](const auto& left, const auto& right) {
        return std::equal(left.begin(), left.end(), right.begin(), right.end(), [](const auto& a, const auto& b) {
            return std::tie(a.kind, a.actor, a.source, a.dead, a.deleting, a.death_clone)
                == std::tie(b.kind, b.actor, b.source, b.dead, b.deleting, b.death_clone);
        });
    };
    for (const bool prepared : {false, true}) {
        auto pending = prior;
        const Checkpoint checkpoint(pending, prepared);
        pending.erase(pending.begin() + 1); // coalescing can erase inside the saved frontier
        const auto erased = pending;
        checkpoint.restore();
        expect(equal(pending, prepared ? prior : erased), "prepared rollback restores erased entries and every prior field in order");
        pending.assign({{Change::Kind::created, 99, 0, {}, {}, {}, {}, {}}});
        pending.insert(pending.end(), prior.begin(), prior.end());
        const auto appended = pending;
        checkpoint.restore();
        expect(equal(pending, prepared ? prior : appended), "prepared rollback removes duplicate births after in-place replacement");
    }
    Checkpoint::Changes empty;
    const Checkpoint checkpoint(empty, true);
    empty.push_back(prior.front()); checkpoint.restore();
    expect(empty.empty(), "prepared rollback retains an empty notification frontier");
}
struct Fixture {
    cp::StartingForceInputs inputs;
    cp::CampaignPlacementContext context;
    gc::GalacticSetup galaxy;
    Fixture() {
        const auto add = [&](gc::TypeId id, const char* name, const char* behavior) {
            eawr::units::GalacticType type; type.name = name; type.behavior = {behavior};
            inputs.types.types.push_back(type); inputs.bindings.push_back({id, name});
            inputs.runtime_types.push_back({id, false, false, {}});
        };
        add(7, "Ship", "DUMMY_STARSHIP"); add(8, "Troop", "LAND_UNIT");
        add(9, "Carrier", "TRANSPORT"); add(10, "Company", "DUMMY_GROUND_COMPANY");
        add(11, "Squadron", "DUMMY_SPACE_FIGHTER_SQUADRON");
        add(12, "GroundStructure", "DUMMY_GROUND_STRUCTURE"); add(13, "Starbase", "DUMMY_STAR_BASE");
        add(14, "SpaceStructure", "DUMMY_ORBITAL_STRUCTURE"); add(15, "GroundBase", "DUMMY_GROUND_BASE");
        add(16, "GalacticFleet", "FLEET"); add(17, "GalacticSquadron", "SQUADRON");
        source(10).company_transport = "Carrier"; source(10).company_units = {"Troop", "Troop"};
        source(11).squadron_units = {"Ship", "Ship"}; source(12).political_control = f(2);
        source(13).base_level = 3; source(14).political_control = f(1);
        inputs.fleet_type = 16; inputs.squadron_type = 17;
        source(7).object_class = "SpaceUnit"; source(8).object_class = "GroundUnit";
        source(9).object_class = "TransportUnit"; source(10).object_class = "GroundCompany";
        source(11).object_class = "Squadron"; source(16).object_class = "Container";
        context.control.max_ground_forces = 2;
        for (gc::PlayerId a : {1U, 2U, 3U}) for (gc::PlayerId b : {1U, 2U, 3U})
            context.control.relations.push_back({a, b, a == b});
        for (gc::PlayerId a : {1U, 2U, 3U}) for (gc::PlayerId b : {1U, 2U, 3U})
            inputs.relations.push_back({a, b, a != b && a != 3 && b != 3});
        gc::ControlPlanet control; control.planet = 1; control.surface_accessible = true;
        context.control.planets.push_back(control);
        gc::PlanetProduction production; production.planet = 1; production.ground_slots = 3; production.space_slots = 3;
        context.production.planets.push_back(production);
        galaxy.control = context.control; galaxy.movement = context.movement;
    }
    eawr::units::GalacticType& source(gc::TypeId id) { return inputs.types.types[id - 7]; }
    cp::StartingForceRuntimeType& live(gc::TypeId id) { return inputs.runtime_types[id - 7]; }
    cp::StartingForceRequest request(gc::TypeId id) const {
        return {1, 1, id, inputs.types.types[id - 7].name, true, f(1)};
    }
    auto place(gc::TypeId type, eawr::sim::EntityId next = 100) const {
        return cp::place_starting_force(inputs, request(type), next, galaxy, context);
    }
};
void indexed_nested_creation_preserves_first_matches() {
    Fixture fixture;
    // The catalog and bindings may contain case aliases; the legacy resolver
    // selects the first matching type and then the first binding for that type.
    auto duplicate = fixture.source(7); duplicate.name = "sHiP";
    fixture.inputs.types.types.push_back(duplicate);
    fixture.inputs.bindings.push_back({18, "SHIP"});
    fixture.inputs.runtime_types.push_back({18, false, false, {}});
    fixture.source(11).squadron_units = {"sHiP", "SHIP"};
    const auto old = cp::prepare_nested_creation(fixture.inputs);
    const auto identity = eawr::units::galactic_content_identity(fixture.inputs.types);
    fixture.inputs.types.rebuild_name_index();
    auto copy = fixture.inputs.types;
    expect(copy.find("sHiP") == &copy.types.front() && !copy.find(" SHIP")
        && eawr::units::galactic_content_identity(copy) == identity,
        "index keeps the first folded name, exact whitespace and copied table identity");
    copy.types.erase(copy.types.begin());
    expect(copy.find("ship") == &copy.types.back(), "a resized table falls back to the remaining alias");
    const auto indexed = cp::prepare_initial_nested_creation(fixture.inputs, nullptr, nullptr);
    expect(old && indexed && old.value() == indexed.value(), "indexed nested creation retains first matching type and binding");
    if (indexed) {
        const auto row = std::find_if(indexed.value().types.begin(), indexed.value().types.end(),
            [](const auto& type) { return type.type == 11; });
        expect(row != indexed.value().types.end() && row->members == std::vector<gc::TypeId>{7, 7},
            "case aliases and duplicate authored members retain their first binding and order");
    }
    fixture.source(11).squadron_units = {"missing", "Ship"};
    eawr::core::LoadNoteBuffer old_notes, new_notes;
    std::set<gc::TypeId> old_omitted, new_omitted;
    const auto degraded = cp::prepare_nested_creation(fixture.inputs, &old_notes, &old_omitted);
    const auto indexed_degraded = cp::prepare_initial_nested_creation(fixture.inputs, &new_notes, &new_omitted);
    eawr::core::LoadNoteCollector old_collector, new_collector;
    old_collector.merge(old_notes); new_collector.merge(new_notes);
    expect(degraded && indexed_degraded && degraded.value() == indexed_degraded.value()
        && old_omitted == new_omitted
        && eawr::core::load_notes_json(old_collector.snapshot()) == eawr::core::load_notes_json(new_collector.snapshot()),
        "indexed resolution preserves omitted templates and ordered diagnostics for missing names");
}
void reconciled_placement_contracts() {
    Fixture fixture;
    auto inputs = std::make_shared<const cp::StartingForceInputs>(fixture.inputs);
    const auto creation = cp::prepare_nested_creation(*inputs);
    expect(bool(creation), "reconciliation fixture has qualified constructor facts");
    if (!creation) return;
    const gc::Planet planet{1, {}, 1};
    const auto view = [&] {
        return gc::GalacticSession::NativeForceView{planet, fixture.context.control.planets[0], fixture.context.production.planets[0],
            creation.value(), fixture.context.control.max_ground_forces, fixture.galaxy.fleets, fixture.context.movement.contents, {}};
    };
    const gc::GalacticSession::NativeProductionRequest request{1, 1, 12, {}};
    const auto legacy = cp::stock_native_force_shadow_builder(inputs, request);
    const auto reconcile = cp::stock_native_force_reconciliation_builder(inputs, request);
    auto old = legacy(view(), 100); auto accepted = reconcile(view(), 100);
    expect(old && accepted && accepted.value() && accepted.value()->next_id == old.value().next_id
        && accepted.value()->structures == old.value().structures && accepted.value()->originals == old.value().originals,
        "typed reconciliation placement preserves successful constructor output");
    fixture.context.production.planets[0].ground_slots = 0;
    const auto excess_before = legacy(view(), 100);
    const auto ordinary = reconcile(view(), 100);
    const auto excess_after = legacy(view(), 100);
    expect(excess_before && excess_after && ordinary && ordinary.value()
        && ordinary.value()->next_id == 101
        && ordinary.value()->structures == excess_before.value().structures
        && excess_after.value().structures == excess_before.value().structures,
        "CGS-20: direct and reconciled creation retain the same excess structure without mutating inputs");
    const auto missing = cp::stock_native_force_reconciliation_builder(inputs, {1, 1, 99999, {}})(view(), 100);
    expect(!missing && missing.error().code == std::string(gc::diagnostic_codes::invalid_setup),
        "unbound constructor content remains an error rather than an ordinary refusal");
    auto listed = fixture.inputs; listed.creates_nothing = {99999};
    const auto nothing = cp::stock_native_force_shadow_builder(
        std::make_shared<const cp::StartingForceInputs>(listed), {1, 1, 99999, {}})(view(), 100);
    expect(nothing && nothing.value().next_id == 100 && nothing.value().originals.empty() && nothing.value().fleets.empty(),
        "CGS-09: an original type that is no creation input creates nothing");
    fixture.context.production.planets[0].ground_slots = 3;
    const auto base = cp::stock_native_force_reconciliation_builder(inputs, {1, 1, 13, {}})(view(), 100);
    expect(base && base.value() && base.value()->next_id == 100 && base.value()->starbase,
        "a zero-allocation base write remains an admitted placement");
}
void allocation_and_identity() {
    Fixture fixture;
    auto ship = fixture.place(7);
    expect(ship && ship.value().next_id == 102 && ship.value().fleets[0].id == 100
        && ship.value().fleets[0].members[0].id == 101, "ship allocates fleet before its member");
    auto squadron = fixture.place(11);
    expect(squadron && squadron.value().next_id == 104 && squadron.value().contents[0].container == 101
        && squadron.value().contents[0].children[0].id == 102 && squadron.value().contents[0].children[1].id == 103
        && squadron.value().fleets[0].members[0].type == 11, "squadron keeps logical template and ordered live craft");
    expect(squadron && squadron.value().originals[0].current_type == 16
        && squadron.value().originals[1].current_type == 17
        && squadron.value().originals[1].original_type == 11
        && squadron.value().originals[2].current_type == 7
        && squadron.value().originals[2].generated_source == 0,
        "current squadron container differs from strategic template; production children use ordinary births");
    auto company = fixture.place(10);
    expect(company && company.value().next_id == 103 && company.value().fleets.empty()
        && company.value().landed[0] == gc::SurfaceForce{100, 9, 1}
        && company.value().originals[0].original_type == 10 && company.value().originals[0].container == 1
        && company.value().originals[1].container == 100, "landed company retains original company on its actual carrier");
    expect(company && company.value().originals[0].current_type == 9
        && company.value().originals[1].current_type == 8,
        "company transport and team-member identities use their actual constructed types");
    fixture.context.control.planets[0].surface_accessible = false;
    auto orbit = fixture.place(10);
    expect(orbit && orbit.value().next_id == 104 && orbit.value().fleets[0].id == 103
        && orbit.value().fleets[0].members[0].id == 100 && orbit.value().fleets[0].orbit_slot == 0,
        "orbiting company creates outer fleet after carrier and ordered children");
    expect(!fixture.place(7, std::numeric_limits<eawr::sim::EntityId>::max() - 1), "exhausted frontier refuses atomically");
    expect(fixture.galaxy.fleets.empty() && fixture.context.census.objects.empty(), "pure placement never mutates input state");
}
void guards_and_hostility() {
    Fixture fixture; fixture.live(8).always_spawn_in_orbit = true;
    expect(fixture.place(10).value().landed.empty(), "ordinary always-orbit member stays in orbit without hostile presence");
    fixture.galaxy.fleets = {{50, 2, 1, {{51, 7}}, 1, {}}};
    expect(fixture.place(10).value().landed.size() == 1, "hostile non-stealth fleet allows ordinary always-orbit company to land");
    fixture.galaxy.fleets[0].owner = 3;
    expect(fixture.place(10).value().fleets.size() == 1, "neutral non-ally is not a hostile orbital owner");
    fixture.galaxy.fleets[0].owner = 2;
    fixture.live(8).skips_combat = true;
    fixture.galaxy.planets = {{1, {f(5), {}, {}}, 1}};
    for (std::uint8_t occupied = 0; occupied < 3; ++occupied) {
        Fixture company = fixture;
        company.galaxy.fleets.resize(occupied);
        if (occupied == 2) company.galaxy.fleets[1] = {52, 3, 1, {{53, 7}}, 2, {}};
        auto placed = company.place(10);
        expect(placed && placed.value().fleets.size() == 1 && placed.value().fleets.front().orbit_slot == (occupied + 1) % 3
            && placed.value().fleets.front().motion.position == eawr::sim::math::Vec3{f(23), f(10), {}}
            && placed.value().fleets.front().motion.facing == eawr::sim::math::Vec3{{}, f(1), {}},
            "an orbiting company has the same position and facing in every guard slot");
    }
    auto guard = fixture.place(10);
    expect(guard && guard.value().fleets[0].orbit_slot == 2, "stealth member selects first globally empty guard slot");
    fixture.galaxy.fleets.push_back({52, 3, 1, {{53, 7}}, 2, {}});
    expect(fixture.place(10).value().fleets[0].orbit_slot == 0, "full guard slots fall back to normal orbit");
    fixture.live(8).skips_combat = false; fixture.live(7).skips_combat = true;
    expect(fixture.place(10).value().fleets.size() == 1, "hostile fleet that skips combat does not prevent always-orbit placement");
    fixture.galaxy.fleets[0].members.push_back({54, 9});
    expect(fixture.place(10).value().landed.size() == 1, "an empty transport prevents a hostile fleet from skipping combat");
    fixture.inputs.relations.clear();
    expect(!fixture.place(10), "missing enemy relation cannot default to allied or hostile");
    for (gc::PlayerId a : {1U, 2U, 3U}) for (gc::PlayerId b : {1U, 2U, 3U})
        fixture.inputs.relations.push_back({a, b, a != b && a != 3 && b != 3});
    fixture.live(8).always_spawn_in_orbit = false;
    fixture.context.control.planets[0].landed = {{60, 9, 1}, {61, 9, 1}};
    expect(fixture.place(10).value().fleets.size() == 1, "full surface list forces orbit placement");
}
void duplicate_authored_starbases() {
    // WGS-180: renamed types and changing owners distinguish last-wins from
    // first-wins, highest-level and owner-matched selection.
    for (const std::int64_t second_level : {2, 3, 4}) {
        Fixture fixture;
        auto second = fixture.source(13); second.name = "OtherStation"; second.base_level = second_level;
        fixture.inputs.types.types.push_back(second);
        fixture.inputs.bindings.push_back({18, second.name});
        fixture.inputs.runtime_types.push_back({18, false, false, {}});
        const auto first = fixture.place(13);
        expect(first && cp::apply_starting_force_placement(fixture.inputs, fixture.request(13), first.value(),
            fixture.galaxy, fixture.context), "first authored station commits");
        const cp::StartingForceRequest request{1, 2, 18, second.name, false, f(1)};
        auto placed = cp::place_starting_force(fixture.inputs, request, 100, fixture.galaxy, fixture.context);
        expect(placed && placed.value().starbase == gc::ControlBase{2, static_cast<std::uint32_t>(second_level)}
            && placed.value().starbase_type == 18 && !placed.value().created && placed.value().next_id == 100,
            "second authored station replaces type, level and supplied owner without allocation");
        if (!placed) continue;
        expect(bool(cp::apply_starting_force_placement(fixture.inputs, request, placed.value(),
            fixture.galaxy, fixture.context)), "second authored station commits");
        const auto& production = fixture.context.production.planets.front();
        expect(fixture.context.control.planets.front().starbase == placed.value().starbase
            && production.starbase_type == 18 && production.starbase_owner == 2
            && production.space_level == static_cast<std::uint32_t>(second_level),
            "control and production retain the same last authored station");
    }
    Fixture invalid;
    invalid.source(13).base_level.reset(); expect(!invalid.place(13), "missing station level refuses");
    invalid.source(13).base_level = -1; expect(!invalid.place(13), "negative station level refuses");
    invalid.source(13).base_level = 0; expect(!invalid.place(13), "zero station level refuses");
    invalid.source(13).base_level = 6; expect(!invalid.place(13), "out-of-range station level refuses");
    // #10319: the station chain is data. A planet whose own maximum is 7 keeps a level-7 starting base; level 8 still refuses.
    Fixture seven;
    seven.context.production.planets.front().maximum_space_level = 7;
    seven.source(13).base_level = 7;
    const auto kept_seven = seven.place(13);
    expect(kept_seven && kept_seven.value().starbase == gc::ControlBase{1, 7}, "a level-7 base is kept on a planet whose station maximum is 7");
    seven.source(13).base_level = 8;
    expect(!seven.place(13), "a level-8 base is refused on a planet whose station maximum is 7");
    // The stock floor stays: a planet with a lower maximum still takes level 5 and refuses level 6.
    seven.context.production.planets.front().maximum_space_level = 3;
    seven.source(13).base_level = 5; expect(bool(seven.place(13)), "the stock floor of 5 holds below the planet maximum");
    seven.source(13).base_level = 6; expect(!seven.place(13), "level 6 refuses when the planet maximum is below the stock floor");
}
void transport_ship_has_an_empty_cargo_row() {
    // #6819: a mod's single ship with the transport behaviour (a scout named like a squadron) needs the row a transport reads.
    Fixture fixture;
    auto plain = fixture.place(7);
    expect(plain && plain.value().contents.empty(), "an ordinary starship has no cargo row");
    fixture.source(7).behavior = {"DUMMY_STARSHIP", "TRANSPORT"};
    auto placed = fixture.place(7);
    expect(placed && placed.value().contents.size() == 1 && placed.value().contents.front().container == 101
        && placed.value().contents.front().children.empty(), "a transport starship has one empty cargo row");
}

void starting_ships_take_the_first_orbit_slot() {
    // WGM-134 (#11279): creation names the first orbit slot itself, whatever already stands at the planet. The open-slot
    // chooser (WGM-35) belongs to arrivals and relinks.
    Fixture fixture;
    fixture.galaxy.planets = {{1, {f(-4), f(3), f(5)}, 1}};
    const auto place = [&](const gc::TypeId type, const gc::PlayerId owner, const eawr::sim::EntityId next) {
        auto request = fixture.request(type); request.owner = owner;
        auto placed = cp::place_starting_force(fixture.inputs, request, next, fixture.galaxy, fixture.context);
        expect(bool(placed) && placed.value().fleets.size() == 1, "a starting unit places one outer fleet");
        if (!placed || placed.value().fleets.empty()) return std::uint8_t{99};
        const auto& motion = placed.value().fleets.front().motion;
        expect(motion.position == eawr::sim::math::Vec3{f(14), f(13), f(5)}
            && motion.facing == eawr::sim::math::Vec3{{}, f(1), {}}, "starting ships and squadrons enter orbit beside the planet");
        fixture.galaxy.fleets.push_back(placed.value().fleets.front());
        return placed.value().fleets.front().orbit_slot;
    };
    expect(place(7, 1, 100) == 0, "the first starting ship takes the first slot");
    expect(place(7, 1, 110) == 0, "the second ship shares it");
    expect(place(11, 1, 120) == 0, "a squadron shares it too");
    expect(place(7, 1, 130) == 0, "so does every further ship");
    expect(place(7, 2, 140) == 0, "another owner's ship starts in the first slot as well");
}
void level_one_starbase_clears_space_structures() {
    // CGS-10: a base below level two clears the planet's space special structures; ground structures stay.
    Fixture fixture;
    fixture.source(13).base_level = 1;
    const auto commit = [&](const gc::TypeId type, const eawr::sim::EntityId next) {
        auto placed = fixture.place(type, next);
        expect(bool(placed), "authored structure or base places");
        if (!placed) return placed;
        expect(bool(cp::apply_starting_force_placement(fixture.inputs, fixture.request(type), placed.value(), fixture.galaxy,
            fixture.context)), "authored structure or base commits");
        return placed;
    };
    commit(12, 100);
    const auto space = commit(14, 101);
    auto& production = fixture.context.production.planets.front();
    expect(production.objects.size() == 2, "a ground and a space structure are installed before the base");
    const auto base = commit(13, 102);
    expect(base && base.value().clear_space_structures && base.value().special_control == std::vector<Fixed>{f(2)},
        "a level-one base clears space structures and keeps the ground structure's control");
    expect(production.objects.size() == 1 && production.objects.front().domain == gc::ProductionDomain::ground,
        "only the ground structure remains in production");
    expect(std::none_of(fixture.context.census.objects.begin(), fixture.context.census.objects.end(),
        [&](const auto& object) { return space && object.id == space.value().primary; }), "the cleared structure leaves the census");
    expect(fixture.context.control.planets.front().special_control == std::vector<Fixed>{f(2)},
        "planet special control is recomputed from the remaining structures");
    // A chain whose space structure is followed by a level-one base clears the structure it placed itself: the combined
    // result is applied once, so the placement must not carry the cleared structure.
    Fixture chained;
    chained.source(13).base_level = 1; chained.source(14).additional_creation_type = "Starbase";
    auto together = chained.place(14);
    expect(together && together.value().clear_space_structures && together.value().structures.empty()
        && together.value().starbase == gc::ControlBase{1, 1}, "a chained level-one base clears the space structure placed before it");
    if (together) {
        expect(together.value().cleared_structures == std::vector<eawr::sim::EntityId>{100}
            && together.value().originals.size() == 1, "the cleared chain structure keeps its allocation row but is listed as cleared");
        expect(bool(cp::apply_starting_force_placement(chained.inputs, chained.request(14), together.value(), chained.galaxy,
            chained.context)), "the chained placement commits");
        expect(chained.context.production.planets.front().objects.empty() && chained.context.census.objects.empty(),
            "the real planet keeps no cleared structure and no census row for it");
    }
    // The same rule for a base a script or reward creates in a running galaxy (CGS-10, GOL-08).
    Fixture native;
    native.source(13).base_level = 1;
    const auto inputs = std::make_shared<const cp::StartingForceInputs>(native.inputs);
    const auto creation = cp::prepare_nested_creation(*inputs);
    expect(bool(creation), "the running-galaxy base has qualified constructor facts");
    if (creation) {
        auto held = native.context.production.planets.front();
        held.objects = {{90, 14, 1, {}, gc::ProductionDomain::space, gc::ProductionKind::structure}};
        const gc::GalacticSession::NativeForceView view{{1, {}, 1}, native.context.control.planets.front(), held,
            creation.value(), native.context.control.max_ground_forces, native.galaxy.fleets, native.context.movement.contents, {}};
        const auto made = cp::stock_native_force_shadow_builder(inputs, {1, 1, 13, {}})(view, 100);
        expect(made && made.value().clear_space_structures && made.value().starbase == gc::ControlBase{1, 1}
            && made.value().originals.empty(), "a level-one base created at run time writes the base and clears space structures");
    }
    Fixture raised;
    raised.source(13).base_level = 2;
    const auto kept = raised.place(13);
    expect(kept && !kept.value().clear_space_structures, "a level-two base clears nothing");
}
void bases_structures_and_chains() {
    Fixture fixture;
    auto base = fixture.place(13);
    expect(base && !base.value().created && base.value().next_id == 100 && base.value().starbase == gc::ControlBase{1, 3},
        "starbase updates typed level without allocating an object");
    const auto constructed = [](const auto& placed) {
        std::vector<std::pair<gc::TypeId, std::uint32_t>> out;
        if (placed) for (const auto& row : placed.value().constructed) out.emplace_back(row.type, row.base_level);
        return out;
    };
    using Constructed = std::vector<std::pair<gc::TypeId, std::uint32_t>>;
    expect(constructed(base) == Constructed{{13, 3}}, "RGC-91: a star base is announced with its level although it has no object");
    expect(!fixture.place(15), "direct debug ground-base assertion remains explicit refusal");
    auto ground = fixture.place(12);
    expect(ground && ground.value().structures.size() == 1 && ground.value().ground_base == gc::ControlBase{1, 1}
        && ground.value().special_control == std::vector<Fixed>{f(2)}, "ground special installs base level and authored control");
    if (ground) expect(bool(cp::apply_starting_force_placement(fixture.inputs, fixture.request(12), ground.value(),
        fixture.galaxy, fixture.context)), "typed ground structure commits");
    auto space = fixture.place(14, 101);
    expect(space && space.value().special_control == std::vector<Fixed>{f(2), f(1)},
        "special control retains ground then space category order");
    fixture.context.production.planets[0].ground_slots = 1;
    expect(bool(fixture.place(12, 102)), "CGS-20: exhausted special slots retain direct creation");
    fixture.context.control.planets[0].surface_accessible = false;
    auto skipped = fixture.place(12, 101);
    expect(skipped && !skipped.value().created && skipped.value().next_id == 101, "inaccessible ground structure creates nothing");
    Fixture chain; chain.source(13).additional_creation_type = "Ship";
    auto additional = chain.place(13);
    expect(additional && additional.value().starbase && additional.value().next_id == 102
        && additional.value().fleets.size() == 1 && additional.value().primary == 0,
        "additional creation follows primary dispatch without replacing a null primary");
    expect(constructed(additional) == Constructed{{13, 3}, {7, 0}}, "RGC-91: each creation of an additional chain, in order");
    const auto fleets_before = [](const auto& placed) {
        std::vector<std::size_t> out;
        if (placed) for (const auto& row : placed.value().constructed) out.push_back(row.fleets);
        return out;
    };
    expect(fleets_before(additional) == std::vector<std::size_t>{0, 1}, "WGEP-84: the base is reported before the additional ship's fleet links");
    Fixture primary_chain; primary_chain.source(7).additional_creation_type = "Squadron";
    auto primary_extra = primary_chain.place(7);
    expect(primary_extra && primary_extra.value().primary == 100 && primary_extra.value().fleets.size() == 2,
        "recursive additional fleet cannot replace the primary ship fleet");
    expect(fleets_before(primary_extra) == std::vector<std::size_t>{1, 2}, "WGEP-84: each part of a chain keeps its own fleet");
    chain.source(7).additional_creation_type = "Starbase";
    expect(!chain.place(13), "cyclic additional creation refuses without partial commit");
    // CGS-09: a lone ground unit (no company carries it) creates nothing, and its additional creation still follows.
    Fixture lone;
    auto nothing = lone.place(8);
    expect(nothing && !nothing.value().created && nothing.value().next_id == 100 && nothing.value().primary == 0
        && nothing.value().fleets.empty() && nothing.value().originals.empty(), "a type with no creation class creates nothing");
    expect(constructed(nothing).empty() && nothing, "RGC-91: a null creation is not announced");
    lone.source(8).additional_creation_type = "Ship";
    auto extra = lone.place(8);
    expect(extra && extra.value().primary == 0 && extra.value().fleets.size() == 1,
        "additional creation follows a primary with no creation class");
    Fixture unknown; unknown.inputs.runtime_types.erase(unknown.inputs.runtime_types.begin() + 1);
    expect(!unknown.place(10), "missing nested runtime predicate refuses");
    unknown.source(10).company_transport = "Absent";
    expect(!unknown.place(10), "unbound company carrier refuses");
}
void excess_special_structures() {
    // CGS-20: use renamed types, repeated records, both domains and supplied
    // owners unrelated to the existing controller. Capacity is not placement admission.
    for (const bool ground : {false, true}) for (const std::int64_t slots : {0, 1}) {
        Fixture fixture;
        const gc::TypeId type = ground ? 12U : 14U;
        fixture.source(type).name = "AuthoredFacility";
        fixture.source(type).political_control = Fixed{};
        fixture.inputs.bindings[type - 7].original_type = "AuthoredFacility";
        auto& production = fixture.context.production.planets.front();
        production.ground_slots = slots; production.space_slots = slots;
        fixture.context.control.planets.front().ground_base = gc::ControlBase{3, 0};
        fixture.galaxy.control = fixture.context.control;
        for (eawr::sim::EntityId i = 0; i < 7; ++i) {
            auto request = fixture.request(type); request.owner = static_cast<gc::PlayerId>(i % 3 + 1);
            request.human = i % 2 == 0;
            const auto placed = cp::place_starting_force(fixture.inputs, request, 100 + i, fixture.galaxy, fixture.context);
            expect(placed && placed.value().created && placed.value().next_id == 101 + i
                && placed.value().primary == 100 + i && placed.value().structures.size() == 1,
                "CGS-20: every excess authored record allocates exactly one retained structure");
            if (!placed) break;
            expect(bool(cp::apply_starting_force_placement(fixture.inputs, request, placed.value(), fixture.galaxy,
                fixture.context)), "CGS-20: excess structure commits to the ordered planet list");
            expect(production.objects.size() == i + 1 && fixture.context.census.objects.size() == i + 1,
                "CGS-20: no earlier structure is displaced or skipped");
            if (production.objects.size() != i + 1 || fixture.context.census.objects.size() != i + 1) break;
            const auto& object = production.objects.back();
            const auto& actor = fixture.context.census.objects.back();
            expect(object.id == 100 + i && object.owner == request.owner && object.type == type
                && object.domain == (ground ? gc::ProductionDomain::ground : gc::ProductionDomain::space)
                && actor.id == object.id && actor.owner == request.owner && actor.original_type == type && actor.container == 1,
                "CGS-20: ordered duplicates retain supplied faction and literal census identity");
        }
        expect(production.ground_slots == slots && production.space_slots == slots,
            "CGS-20: retaining excess structures never inflates the authored purchase capacities");
        expect(!ground || fixture.context.control.planets.front().ground_base == gc::ControlBase{1, 5},
            "CGS-20: ground base level remains bounded while all seven structures remain present");
        const auto inputs = std::make_shared<const cp::StartingForceInputs>(fixture.inputs);
        const auto creation = cp::prepare_nested_creation(*inputs);
        expect(bool(creation), "excess native constructor inputs prepare");
        if (!creation) continue;
        const gc::Planet planet{1, {}, 3};
        const gc::GalacticSession::NativeForceView view{planet, fixture.context.control.planets.front(), production,
            creation.value(), fixture.context.control.max_ground_forces, fixture.galaxy.fleets, fixture.context.movement.contents, {}};
        const gc::GalacticSession::NativeProductionRequest request{2, 1, type, {}};
        const auto legacy = cp::stock_native_force_shadow_builder(inputs, request)(view, 107);
        const auto reconciled = cp::stock_native_force_reconciliation_builder(inputs, request)(view, 107);
        expect(legacy && reconciled && reconciled.value() && legacy.value().next_id == 108
            && reconciled.value()->structures == legacy.value().structures && legacy.value().structures.front().owner == 2,
            "CGS-20: both native direct-creation adapters retain over-capacity objects too");
    }
    Fixture chain;
    chain.context.production.planets.front().ground_slots = 0;
    chain.context.production.planets.front().space_slots = 0;
    chain.source(12).additional_creation_type = "SpaceStructure";
    const auto placed = chain.place(12);
    expect(placed && placed.value().primary == 100 && placed.value().next_id == 102
        && placed.value().structures.size() == 2 && placed.value().structures[0].domain == gc::ProductionDomain::ground
        && placed.value().structures[1].domain == gc::ProductionDomain::space,
        "CGS-20: additional creation continues across both full domains and retains the primary identity");
}
std::vector<std::uint8_t> census_section(const gc::GalacticSession& world) {
    const auto bytes = world.canonical_state_bytes();
    const auto read = [&](std::size_t at, unsigned count) {
        std::uint64_t value{};
        for (unsigned i = 0; i < count; ++i) value |= std::uint64_t{bytes.at(at + i)} << (i * 8);
        return value;
    };
    std::size_t at = 16;
    for (std::uint64_t n = 0; n < read(12, 4); ++n) {
        const auto id = read(at, 2), size = read(at + 4, 8); at += 12;
        if (id == static_cast<unsigned>(gc::StateSection::census))
            return {bytes.begin() + static_cast<std::ptrdiff_t>(at), bytes.begin() + static_cast<std::ptrdiff_t>(at + size)};
        at += static_cast<std::size_t>(size);
    }
    return {};
}
void representation_contracts(const gc::GalacticSetup& setup, std::shared_ptr<const cp::StartingForceInputs> inputs,
    const eawr::sim::PartitionExecutor& executor) {
    auto created = gc::GalacticSession::create(setup); expect(bool(created), "representation world constructs"); if (!created) return;
    auto world = std::move(created).value(); world.set_hash_verification(true);
    const auto rows = world.snapshot()->actor_records();
    const auto company = std::find_if(rows.begin(), rows.end(), [](const auto& row) { return row.original_type == 10; });
    expect(company != rows.end(), "representation fixture contains company"); if (company == rows.end()) return;
    const auto actor = company->id;
    auto duplicate = setup;
    duplicate.census->objects.insert(duplicate.census->objects.begin(), duplicate.census->objects.front());
    expect(!gc::validate_setup(duplicate) && !gc::GalacticSession::create(duplicate),
        "duplicate initial actor identity refuses before constructing the record map");
    std::vector<gc::GalacticSession::NativeActorChange> changes; unsigned deliveries{};
    world.set_native_actor_changes_handler([&](const gc::GalacticSnapshot& view, auto payload) {
        ++deliveries;
        for (const auto& change : payload) {
            if (change.kind != gc::GalacticSession::NativeActorChange::Kind::lost)
                expect(bool(view.current_type(change.actor)), "changed actors have completed literal identity");
            changes.push_back(change);
        }
        return eawr::core::Result<void>::success();
    });
    const auto retained = world.snapshot(); const auto hash = world.state_sha256();
    expect(!world.snapshot()->current_type(0) && !world.change_actor_current_type(actor, 0)
        && !world.change_actor_current_type(actor, 99999), "missing and unbound current identity refuse");
    expect(world.state_sha256() == hash && deliveries == 0, "unqualified type changes are atomic");
    expect(bool(world.change_actor_current_type(actor, 8)) && world.snapshot()->current_type(actor).value() == 8
        && retained->current_type(actor).value() == 9, "literal type commit keeps immutable prior snapshot");
    expect(world.snapshot()->actor_records()[static_cast<std::size_t>(company - rows.begin())].original_type == 10
        && changes.size() == 1 && deliveries == 1 && world.cached_state_hash().get() == world.state_sha256(),
        "current change preserves original and invalidates only committed hash state");
    auto game = cp::GameSession::create(setup); expect(bool(game), "representation save owner constructs"); if (!game) return;
    auto section = census_section(world);
    expect(bool(game.value().restore_actor_representations(section)), "saved current facts apply after world reference reconstruction");
    const auto ids = eawr::checkpoint::game_identities(setup);
    auto saved = eawr::checkpoint::save_game_checkpoint(game.value(), ids);
    auto restored = saved ? eawr::checkpoint::load_game_checkpoint(saved.value(), ids, {}, executor)
        : eawr::core::Result<eawr::checkpoint::GameRestore>::failure(saved.error());
    expect(restored && restored.value().session.galaxy().snapshot()->current_type(actor).value() == 8,
        "disk restore preserves current literal distinct from its constructor type");
    if (restored) {
        const auto a = game.value().step(executor), b = restored.value().session.step(executor);
        expect(a && b && a.value().state_hash.get() == b.value().state_hash.get(), "current-type load continuation equals uninterrupted owner");
    }
    const auto before_restore = world.state_sha256(); const auto notification_count = deliveries;
    const auto u32 = [&](std::size_t at) {
        std::uint32_t value{};
        for (unsigned i = 0; i < 4; ++i) value |= std::uint32_t{section.at(at + i)} << (i * 8);
        return value;
    };
    const auto census_size = u32(0);
    const auto saved_section = section;
    const auto refused_for = [&](const std::vector<std::uint8_t>& candidate, std::string_view reason) {
        const auto result = world.restore_actor_representations(candidate);
        return !result && result.error().message.find(reason) != std::string::npos
            && world.state_sha256() == before_restore && deliveries == notification_count;
    };
    // The untouched section (with its story AI-usage tail) is accepted: the diagnostics below are not a blanket refusal.
    expect(bool(world.restore_actor_representations(saved_section)), "the saved section with its story AI-usage tail restores");
    auto census = gc::detail::decode_census(std::span<const std::uint8_t>(section).subspan(4, census_size));
    expect(census && census->objects.size() >= 2, "duplicate restore fixture contains two actor rows");
    if (!census || census->objects.size() < 2) return;
    expect(census->objects[0].id != census->objects[1].id,
        "duplicate restore fixture starts with distinct actor identities");
    census->objects[1].id = census->objects[0].id;
    std::vector<std::uint8_t> encoded;
    gc::detail::encode_census(encoded, *census);
    std::vector<std::uint8_t> duplicate_section;
    gc::detail::put_u32(duplicate_section, static_cast<std::uint32_t>(encoded.size()));
    duplicate_section.insert(duplicate_section.end(), encoded.begin(), encoded.end());
    duplicate_section.insert(duplicate_section.end(), section.begin() + 4 + census_size, section.end());
    section = std::move(duplicate_section);
    expect(refused_for(section, "saved census is malformed"), "duplicate saved actor identity refuses atomically");
    section.resize(3);
    expect(refused_for(section, "section is truncated"), "malformed restore refuses without publication or callbacks");
    {
        // Story AI-usage tail: a trailing byte, a count that does not match the rows, and a fact the live records lack.
        auto longer = saved_section; longer.push_back(0);
        expect(refused_for(longer, "story AI-usage tail is malformed"), "a trailing byte after the story AI-usage tail refuses");
        auto invented = saved_section;
        const auto tail = invented.size() - 4;
        invented[tail] = 1;
        for (unsigned i = 0; i < 8; ++i) invented.push_back(i == 0 ? static_cast<std::uint8_t>(actor & 0xFF) : static_cast<std::uint8_t>((actor >> (i * 8)) & 0xFF));
        invented.push_back(2); invented.push_back(0);
        expect(refused_for(invented, "story AI-usage facts differ from the live records"),
            "a saved story AI-usage fact the live records lack refuses");
        auto old_layout = saved_section; old_layout.resize(old_layout.size() - 4);
        expect(refused_for(old_layout, "story AI-usage tail is missing"), "a census section without the story AI-usage tail refuses by name");
    }
    {
        // A non-empty tail: the owner carries two story facts on one actor and the saved section lists them.
        auto flagged = gc::GalacticSession::create(setup); expect(bool(flagged), "story-fact world constructs");
        auto bare = gc::GalacticSession::create(setup); expect(bool(bare), "story-fact-free world constructs");
        if (flagged && bare) {
            auto& owner = flagged.value();
            expect(bool(owner.set_story_ai_usage(actor, true, std::nullopt)) && bool(owner.set_story_ai_usage(actor, std::nullopt, false)),
                "story AI-usage facts are written to the world actor");
            const auto with_tail = census_section(owner);
            expect(with_tail.size() == saved_section.size() + 10, "the saved section lists the one flagged actor");
            const auto facts = [&](const gc::GalacticSession& session) {
                for (const auto& row : session.snapshot()->actor_records())
                    if (row.id == actor) return row.story_prevent_ai_usage == std::optional<bool>(true)
                        && row.story_prefer_ground == std::optional<bool>(false);
                return false;
            };
            const auto before_owner = owner.state_sha256();
            const auto restored_owner = owner.restore_actor_representations(with_tail);
            expect(bool(restored_owner) && facts(owner) && owner.state_sha256() == before_owner,
                "a non-empty story AI-usage tail that matches the live facts restores and keeps them");
            auto mismatched = with_tail; mismatched.back() = 2;
            const auto refused_owner = owner.restore_actor_representations(mismatched);
            expect(!refused_owner && refused_owner.error().message.find("story AI-usage facts differ from the live records") != std::string::npos
                && facts(owner) && owner.state_sha256() == before_owner, "a tail whose fact differs from the live one refuses and keeps the live facts");
            const auto refused_bare = bare.value().restore_actor_representations(with_tail);
            expect(!refused_bare && refused_bare.error().message.find("story AI-usage facts differ from the live records") != std::string::npos
                && !facts(bare.value()), "a fact-free owner refuses a section that lists facts");
        }
    }
    const gc::GalacticSession::NativeProductionRequest request{1, 1, 10, {}};
    auto private_world = gc::GalacticSession::create(setup); if (!private_world) return;
    auto& private_owner = private_world.value(); unsigned births{};
    private_owner.set_native_actor_changes_handler([&](const auto&, auto payload) {
        births += static_cast<unsigned>(payload.size()); return eawr::core::Result<void>::success();
    });
    auto shadow = private_owner.begin_native_actions(4).value(); const auto frontier = shadow.next_entity_id();
    auto builder = cp::stock_native_force_shadow_builder(inputs, request);
    auto unqualified = [&](const auto& view, auto first) {
        auto placed = builder(view, first);
        if (placed) placed.value().originals.front().current_type = 99999;
        return placed;
    };
    expect(!shadow.create_force(request, unqualified, executor) && shadow.next_entity_id() == frontier
        && shadow.actor_changes().empty(), "unqualified private current type cannot consume identity or birth frontier");
    auto cycle = [&](const auto& view, auto first) {
        auto placed = builder(view, first);
        if (placed && placed.value().originals.size() > 2) {
            placed.value().originals[1].generated_source = placed.value().originals[2].id;
            placed.value().originals[2].generated_source = placed.value().originals[1].id;
        }
        return placed;
    };
    expect(!shadow.create_force(request, cycle, executor) && shadow.next_entity_id() == frontier,
        "cyclic generated-source inheritance refuses before either owner commits");
    auto generated = [&](const auto& view, auto first) {
        auto placed = builder(view, first);
        if (placed) for (auto& row : placed.value().originals)
            if (row.container == first && row.id != first) row.generated_source = first;
        return placed;
    };
    auto made = shadow.create_force(request, generated, executor);
    expect(made && shadow.created_object(frontier) && shadow.created_object(frontier)->current_type == 9,
        "private constructor exposes transport current identity before publication");
    expect(!private_owner.snapshot()->current_type(frontier) && births == 0, "private creation has no world callbacks");
    bool source_seen{};
    for (const auto& change : shadow.actor_changes()) {
        if (change.actor == frontier) source_seen = true;
        if (change.source) expect(source_seen && shadow.created_object(change.actor)->generated_source == frontier,
            "qualified generated source precedes child and is readable in same private pass");
    }
    expect(made && bool(private_owner.commit_native_actions(shadow, true)) && births == 0
        && private_owner.snapshot()->current_type(frontier).value() == 9,
        "prepared private commit suppresses exactly its duplicate birth frontier");
    auto second = private_owner.begin_native_actions(4).value(); const auto second_id = second.next_entity_id();
    auto ordinary = second.create_force(request, builder, executor);
    expect(ordinary && bool(private_owner.commit_native_actions(second)) && births == second.actor_changes().size(),
        "ordinary commit delivers its sparse births exactly once");
    const auto stable = private_owner.snapshot()->actor_records().data(); const auto before_idle = births;
    expect(bool(private_owner.step(executor)) && private_owner.snapshot()->actor_records().data() == stable && births == before_idle,
        "idle tick reuses identity publication with no actor callback work");
    const std::vector<eawr::sim::EntityId> loss{second_id};
    expect(bool(private_owner.apply_battle_losses(loss)) && !private_owner.snapshot()->current_type(second_id)
        && births > before_idle, "actual loss retires identity and emits a separate sparse loss");
    {
        // CGS-10: a level-one base a story script creates removes the planet's space structures at publication.
        auto built = gc::GalacticSession::create(setup); if (!built) return;
        auto& world = built.value(); world.set_hash_verification(true);
        const auto held = world.next_entity_id();
        const auto structure = [&](const auto&, auto first) {
            gc::GalacticSession::NativeForcePlacement placed; placed.next_id = first + 1;
            placed.originals.push_back({first, 10, 1, 1, 1, false, false, 10, 0, gc::ActorCombatRole::unavailable, {}, {}});
            placed.structures.push_back({first, 10, 1, {}, gc::ProductionDomain::space, gc::ProductionKind::structure});
            return eawr::core::Result<gc::GalacticSession::NativeForcePlacement>::success(std::move(placed));
        };
        expect(bool(world.create_native_force(request, structure)) && world.snapshot()->current_type(held),
            "the planet holds a space structure before the base");
        const auto base = [](const auto&, auto first) {
            gc::GalacticSession::NativeForcePlacement placed; placed.next_id = first;
            placed.starbase = gc::ControlBase{1, 1}; placed.starbase_type = 10; placed.clear_space_structures = true;
            return eawr::core::Result<gc::GalacticSession::NativeForcePlacement>::success(std::move(placed));
        };
        auto batch = world.begin_native_actions(1); if (!batch) return;
        const auto made = batch.value().create_force(request, base, executor);
        expect(made && made.value().empty() && bool(world.commit_native_actions(batch.value())),
            "a script's base creation returns no object and publishes");
        const auto snapshot = world.snapshot();
        const auto& objects = snapshot->production()->planets.front().objects; // the campaign's own ground structure stays
        expect(!snapshot->current_type(held)
            && std::none_of(objects.begin(), objects.end(), [&](const auto& object) { return object.id == held; })
            && snapshot->production()->planets.front().space_level == 1, "the space structure leaves with the level-one base");
        expect(bool(world.step(executor)), "the galaxy advances after the removal");
    }
    for (const bool player : {false, true}) for (std::uint8_t slot = 0; slot < 3; ++slot) {
        auto owner = gc::GalacticSession::create(setup).value();
        auto batch = (player ? owner.begin_native_actions(1, 4) : owner.begin_native_actions(4)).value();
        const auto id = batch.next_entity_id();
        const gc::GalacticSession::NativeProductionRequest ship{1, 1, 7, {}};
        const auto build = cp::stock_native_force_shadow_builder(inputs, ship);
        const auto made_ship = batch.create_force(ship, [&](const auto& view, auto first) {
            auto result = build(view, first);
            if (result) for (auto& row : result.value().fleets) {
                row.orbit_slot = slot;
                row.motion = {}; // A provider can supply an unpositioned shell.
            }
            return result;
        }, executor);
        const auto* staged = batch.fleet(id);
        expect(made_ship && staged && staged->orbit_slot == slot
            && staged->motion.position == eawr::sim::math::Vec3{f(18), f(10), {}}
            && staged->motion.facing == eawr::sim::math::Vec3{{}, f(1), {}},
            "script and AI creation expose the orbit point before publication");
        expect(made_ship && owner.commit_native_actions(batch) && owner.snapshot()->fleets().back().id == id
            && owner.snapshot()->fleets().back().motion.position == eawr::sim::math::Vec3{f(18), f(10), {}},
            "the published ship keeps the staged position");
    }
    auto transitions = gc::GalacticSession::create(setup); if (!transitions) return;
    auto& moving = transitions.value(); moving.set_hash_verification(true);
    unsigned transition_batches{};
    moving.set_native_actor_changes_handler([&](const auto&, auto) {
        ++transition_batches; return eawr::core::Result<void>::success();
    });
    const auto launch = moving.launch_native_transport(1, actor);
    expect(launch && launch.value().admitted && moving.snapshot()->current_type(actor).value() == 9
        && transition_batches == 1, "boarding publishes one completed batch and keeps current transport type");
    if (launch && launch.value().admitted) {
        const auto fleet = launch.value().object;
        const auto records = moving.snapshot()->actor_records();
        const auto parent = std::find_if(records.begin(), records.end(), [&](const auto& row) { return row.id == actor; });
        expect(parent != records.end() && parent->container == fleet && moving.snapshot()->current_type(fleet).value() == 16,
            "boarding records typed fleet shell and literal immediate parent");
        const auto landed = moving.land_native_transports(1, fleet);
        expect(landed && landed.value().admitted && moving.snapshot()->current_type(actor).value() == 9
            && !moving.snapshot()->current_type(fleet) && transition_batches == 2,
            "landing preserves current transport while retiring empty fleet in one completed batch");
        const auto returned = moving.snapshot()->actor_records();
        const auto at = std::find_if(returned.begin(), returned.end(), [&](const auto& row) { return row.id == actor; });
        expect(at != returned.end() && at->container == 1 && moving.cached_state_hash().get() == moving.state_sha256(),
            "landing parent and independent full-state hash agree");
    }
}
void representation_continuation_contracts(gc::GalacticSetup setup,
    std::shared_ptr<const cp::StartingForceInputs> inputs, const cp::TacticalReturnState& pending,
    const eawr::checkpoint::GameLoadOptions& load, const eawr::sim::PartitionExecutor& executor,
    std::vector<std::string>& reference) {
    setup.debug_commands = true; setup.rules.maximum_fleet_movement_distance = f(30);
    auto created = cp::GameSession::create(setup);
    expect(bool(created), "representation continuation owner constructs"); if (!created) return;
    auto game = std::move(created).value();
    expect(bool(cp::bind_stock_hero_returns(game, inputs))
        && bool(game.restore_return_state(cp::encode_tactical_return_state(pending))), "continuation owner binds due constructor");
    for (unsigned i = 0; i < 4; ++i) if (!game.step(executor)) { expect(false, "continuation births advance"); return; }
    const auto fleet = game.galaxy().snapshot()->fleets().front().id;
    const auto actor = game.galaxy().snapshot()->fleets().front().members.front().id;
    expect(bool(game.submit({{game.completed_tick(), {1}, 1}, gc::MoveFleet{fleet, {2, 1}, {}}}))
        && bool(game.step(executor)), "representation transit command advances");
    const auto fleets = game.galaxy().snapshot()->fleets();
    const auto moving = std::find_if(fleets.begin(), fleets.end(), [&](const auto& row) { return row.id == fleet; });
    expect(moving != fleets.end() && moving->motion.transit.has_value(), "save boundary is during actual transit");
    if (moving == fleets.end() || !moving->motion.transit) return;
    const auto identities = eawr::checkpoint::game_identities(setup);
    const auto restore = [&] {
        auto saved = eawr::checkpoint::save_game_checkpoint(game, identities);
        return saved ? eawr::checkpoint::load_game_checkpoint(saved.value(), identities, load, executor)
            : eawr::core::Result<eawr::checkpoint::GameRestore>::failure(saved.error());
    };
    auto transit = restore();
    if (!transit) std::cerr << transit.error().message << '\n';
    expect(transit && transit.value().session.state_sha256() == game.state_sha256()
        && transit.value().session.galaxy().snapshot()->current_type(actor).value() == 7,
        "mid-transit checkpoint preserves literal actor facts and full state");
    if (!transit) return;
    for (auto* owner : {&game, &transit.value().session})
        expect(bool(owner->submit({{owner->completed_tick(), {1}, 2}, gc::DebugSetPlanetOwner{3, 1}})),
            "owner change submits to both continuation owners");
    auto changed = game.step(executor), changed_restore = transit.value().session.step(executor);
    expect(changed && changed_restore && changed.value().state_hash.get() == changed_restore.value().state_hash.get(),
        "owner change after transit restore equals uninterrupted play");
    const auto actors = game.galaxy().snapshot()->actor_records();
    const auto planet = std::find_if(actors.begin(), actors.end(), [](const auto& row) { return row.id == 3; });
    expect(planet != actors.end() && planet->owner == 1, "owner commit updates saved typed planet record");
    auto owned = restore();
    if (!owned) std::cerr << owned.error().message << '\n';
    expect(owned && owned.value().session.state_sha256() == game.state_sha256(), "post-owner-change checkpoint restores exactly");
    if (!owned) return;
    std::vector<std::string> hashes;
    for (unsigned i = 0; i < 32; ++i) {
        auto a = game.step(executor), b = transit.value().session.step(executor), c = owned.value().session.step(executor);
        expect(a && b && c && a.value().state_hash.get() == b.value().state_hash.get()
            && a.value().state_hash.get() == c.value().state_hash.get(),
            "transit and ownership reloads continue with uninterrupted full hashes");
        if (!a || !b || !c) return;
        hashes.push_back(a.value().state_hash.get());
    }
    const auto records = game.galaxy().snapshot()->actor_records();
    const auto arrived = std::find_if(records.begin(), records.end(), [&](const auto& row) { return row.id == actor; });
    expect(arrived != records.end() && arrived->planet == 1 && arrived->current_type == 7,
        "continued arrival commits current identity at destination after both reloads");
    if (reference.empty()) reference = hashes;
    else expect(hashes == reference, "transit and owner-change continuation has 1/2/4/8 full-hash parity");
}
std::string actor_state_contracts(gc::GalacticSetup setup, const eawr::sim::PartitionExecutor& executor) {
    if (!setup.census) return {};
    auto& records = setup.census->objects;
    const auto chosen = std::find_if(records.begin(), records.end(), [](const auto& row) {
        return row.original_type == 7 && row.combat_role == gc::ActorCombatRole::ordinary;
    });
    expect(chosen != records.end(), "stealth contract has an actual ordinary craft"); if (chosen == records.end()) return {};
    const auto id = chosen->id; chosen->abilities.present = true;
    auto created = gc::GalacticSession::create(setup); expect(bool(created), "live actor owner constructs"); if (!created) return {};
    auto world = std::move(created).value(); world.set_hash_verification(true);
    unsigned notifications{};
    world.set_native_actor_changes_handler([&](const auto&, auto changes) {
        notifications += static_cast<unsigned>(changes.size()); return eawr::core::Result<void>::success();
    });
    const auto before = world.snapshot(); const auto original_hash = world.state_sha256();
    expect(!world.apply_actor_stealth(0, 0, f(1), true) && !world.apply_actor_stealth(id, id + 1, f(1), true)
        && !world.apply_actor_stealth(99999, 0, f(1), true), "only existing self/null ability targets admit");
    expect(world.state_sha256() == original_hash && !notifications, "unqualified effects are atomic");
    expect(bool(world.apply_actor_stealth(id, 0, f(2), true)) && world.snapshot()->actor_combat_skip(id).value()
        && !before->actor_combat_skip(id).value(), "effect activates one actor and preserves old immutable view");
    const auto applied = world.snapshot()->actor_records();
    const auto actor = std::find_if(applied.begin(), applied.end(), [&](const auto& row) { return row.id == id; });
    expect(actor->abilities.evade_chance == f(1) && actor->abilities.self_target, "apply clamps chance and records self target");
    expect(bool(world.apply_actor_stealth(id, id, f(2), true)) && notifications == 1, "identical scalar write sends no notification");
    expect(bool(world.apply_actor_stealth(id, id, f(-1), true)) && bool(world.apply_actor_stealth(id, 0, f(1), false))
        && !world.snapshot()->actor_combat_skip(id).value(), "one removal clears successive scalar writes");
    expect(bool(world.apply_actor_stealth(id, 0, f(1), true)) && bool(world.set_actor_garrison(id, true))
        && world.snapshot()->actor_garrison(id).value(), "separate retained garrison owner commits");
    expect(!world.snapshot()->actor_garrison(99999) && !world.snapshot()->actor_combat_skip(99999), "missing facts refuse");
    const auto stable = world.snapshot(); const auto count = notifications;
    for (unsigned tick = 0; tick < 3; ++tick) {
        auto step = world.step(executor);
        expect(bool(step), "ordinary tick retains live ability state");
        if (step) expect(tick == 0 ? step.value().work.control_stealth_fleets == setup.fleets.size()
            : step.value().work.control_stealth_fleets == 0,
            "control rebuilds live skip inputs once and does no recursive stealth work on idle ticks");
    }
    expect(world.snapshot()->actor_records().data() == stable->actor_records().data() && notifications == count
        && world.snapshot()->actor_combat_skip(id).value(), "idle ticks reuse publication without automatic clear or actor notifications");
    auto game = cp::GameSession::create(setup); expect(bool(game), "actor checkpoint owner constructs"); if (!game) return {};
    expect(bool(game.value().restore_actor_representations(census_section(world))), "archive restores live fields without construction reset");
    const auto identity = eawr::checkpoint::game_identities(setup);
    auto bytes = eawr::checkpoint::save_game_checkpoint(game.value(), identity);
    expect(bool(bytes), "active stealth/garrison archive writes"); if (!bytes) return {};
    auto loaded = eawr::checkpoint::load_game_checkpoint(bytes.value(), identity, {}, executor);
    expect(bool(loaded), "active stealth/garrison archive loads"); if (!loaded) return {};
    expect(loaded.value().session.galaxy().snapshot()->actor_combat_skip(id).value()
        && loaded.value().session.galaxy().snapshot()->actor_garrison(id).value(), "saved authoritative facts survive fresh owner restore");
    auto live = game.value().step(executor), resumed = loaded.value().session.step(executor);
    expect(live && resumed && live.value().state_hash.get() == resumed.value().state_hash.get(), "load then continue equals uninterrupted owner");
    expect(bool(world.apply_actor_stealth(id, 0, {}, false)) && bool(world.set_actor_garrison(id, false)), "explicit removal and clear commit");
    const auto cleared = world.snapshot()->actor_records();
    const auto removed = std::find_if(cleared.begin(), cleared.end(), [&](const auto& row) { return row.id == id; });
    expect(!removed->abilities.self_target && removed->abilities.evade_chance == Fixed{}
        && !world.snapshot()->actor_combat_skip(id).value() && !world.snapshot()->actor_garrison(id).value(), "removal clears all live scalar fields");
    return live ? live.value().state_hash.get() : std::string{};
}
std::string nested_split_stealth(gc::GalacticSetup setup, const eawr::sim::PartitionExecutor& executor) {
    // The stock constructor can represent a squadron with FLEET behaviour;
    // its actual children remain in MovementContents, outside the root fleet table.
    if (!setup.census || !setup.production || !setup.production->nested_creation) return {};
    for (auto& type : setup.production->nested_creation->types)
        if (type.type == 17) type.combat_role = gc::ActorCombatRole::fleet;
    for (auto& actor : setup.census->objects) {
        if (actor.current_type == 17) actor.combat_role = gc::ActorCombatRole::fleet;
        actor.abilities.present = true;
    }
    const auto nested = std::find_if(setup.census->objects.begin(), setup.census->objects.end(),
        [](const auto& actor) { return actor.current_type == 17; });
    expect(nested != setup.census->objects.end(), "constructed squadron supplies nested fleet actor");
    if (nested == setup.census->objects.end() || setup.fleets.size() != 2) return {};
    const auto nested_id = nested->id;
    const auto parent = std::find_if(setup.fleets.begin(), setup.fleets.end(), [&](const auto& fleet) {
        return std::any_of(fleet.members.begin(), fleet.members.end(), [&](const auto& member) { return member.id == nested_id; });
    });
    if (parent == setup.fleets.end()) return {};
    const auto root = parent->id;
    const auto other = setup.fleets.front().id == root ? setup.fleets.back().id : setup.fleets.front().id;
    const auto contents = std::find_if(setup.movement->contents.begin(), setup.movement->contents.end(),
        [&](const auto& row) { return row.container == nested_id; });
    expect(contents != setup.movement->contents.end() && !contents->children.empty(), "nested fleet has real constructor children");
    if (contents == setup.movement->contents.end() || contents->children.empty()) return {};
    const auto child = contents->children.front().id;
    setup.production->fleet_blockers.emplace();
    for (const auto& fleet : setup.fleets)
        setup.production->fleet_blockers->push_back({fleet.id, false, false, true});
    auto made = gc::GalacticSession::create(setup); expect(bool(made), "split stealth world creates"); if (!made) return {};
    auto world = std::move(made).value(); world.set_hash_verification(true);
    for (const auto& actor : setup.census->objects)
        if (actor.combat_role == gc::ActorCombatRole::ordinary)
            expect(bool(world.apply_actor_stealth(actor.id, 0, f(1), true)), "ordinary constructed child activates");
    const auto admit = [&](const gc::CommandPayload& payload) {
        auto result = world.admit_native_fleet(1, payload);
        expect(result && result.value().admitted, "real membership operation admits");
        return result && result.value().admitted;
    };
    if (!admit(gc::MergeFleets{other, root})) return {};
    expect(world.snapshot()->fleet_combat_skip(root).value(), "merged nested fleet reads all live children");
    expect(bool(world.apply_actor_stealth(child, 0, {}, false)) && !world.snapshot()->fleet_combat_skip(root).value(),
        "nested child removal reaches actual root fleet");
    if (world.snapshot()->production()->fleet_blockers) {
        const auto& blockers = *world.snapshot()->production()->fleet_blockers;
        const auto blocker = std::find_if(blockers.begin(), blockers.end(), [&](const auto& row) { return row.fleet == root; });
        expect(blocker != blockers.end() && !blocker->skips_space_combat, "production root blocker follows nested child removal");
    }
    expect(bool(world.apply_actor_stealth(child, 0, f(1), true)), "nested child reapplies");
    if (!admit(gc::RemoveFleetMembers{root, {nested_id}})) return {};
    const auto split = world.next_entity_id();
    if (!admit(gc::CreateFleet{1, {nested_id}, 0})) return {};
    expect(world.snapshot()->fleet_combat_skip(root).value() && world.snapshot()->fleet_combat_skip(split).value(),
        "split root memberships preserve actual nested breakdown");
    expect(bool(world.apply_actor_stealth(child, 0, {}, false)) && world.snapshot()->fleet_combat_skip(root).value()
        && !world.snapshot()->fleet_combat_skip(split).value(), "child write affects only its new split root");
    if (!admit(gc::MergeFleets{split, root})) return {};
    expect(!world.snapshot()->fleet_combat_skip(root).value() && !world.snapshot()->fleet_combat_skip(split),
        "merge retires source and reflects retained mixed children");
    expect(bool(world.apply_actor_stealth(child, 0, f(1), true)) && world.snapshot()->fleet_combat_skip(root).value(),
        "post-merge child writer follows actual parent chain");
    auto first = world.step(executor), idle = world.step(executor);
    expect(first && idle && first.value().work.control_stealth_fleets == 1 && idle.value().work.control_stealth_fleets == 0,
        "split/merge invalidates control inputs once and idle reuses them");
    return idle ? idle.value().state_hash.get() : std::string{};
}
void nested_live_stealth() {
    std::vector<gc::CensusObject> records(4);
    for (std::size_t i = 0; i < records.size(); ++i) {
        records[i].id = i + 1; records[i].combat_role = gc::ActorCombatRole::ordinary;
        records[i].abilities = {true, true, true, f(1)}; records[i].garrison = false;
    }
    records[0].combat_role = gc::ActorCombatRole::transport; records[1].combat_role = gc::ActorCombatRole::squadron;
    gc::MovementSetup movement; movement.contents = {{1, {{2, 0}}}, {2, {{3, 0}, {4, 0}}}};
    gc::Fleet fleet{10, 1, 1, {{1, 0}}};
    expect(gc::fleet_combat_skip(fleet, records, &movement).value(), "recursive all-stealth transport/squadron skips");
    records[1].combat_role = gc::ActorCombatRole::fleet;
    expect(gc::fleet_combat_skip(fleet, records, &movement).value(),
        "nested fleet constructor uses its explicit payload breakdown outside the outer fleet table");
    records[3].abilities.combat_skip = false;
    expect(!gc::fleet_combat_skip(fleet, records, &movement).value(), "one ordinary payload defeats container's own skip");
    records[3].delete_pending = true;
    expect(gc::fleet_combat_skip(fleet, records, &movement).value(), "deletion pending payload skips before ability dispatch");
    movement.contents[0].children.clear();
    expect(!gc::fleet_combat_skip(fleet, records, &movement).value(), "empty transport never skips with its own flag");
    fleet.members.clear(); expect(!gc::fleet_combat_skip(fleet, records, &movement).value(), "empty fleet never skips");
    fleet.members = {{99, 0}}; expect(!gc::fleet_combat_skip(fleet, records, &movement), "unqualified member refuses");
    fleet.members = {{1, 0}}; movement.contents[0].children = {{1, 0}};
    expect(!gc::fleet_combat_skip(fleet, records, &movement), "cyclic payload refuses boundedly");
}
// WST-40: after each story unit reward the first combat fleet in the planet's orbit list links again without a named slot (WGM-35):
// it takes an open slot and goes to the end of the list. Three starting ships and four rewards leave one fleet in slot 1, one in
// slot 2 and the rest in the first slot, as the original's start with several story heroes shows.
void story_units_relink_the_first_fleet(const gc::GalacticSetup& setup, const cp::CampaignSetupPlan& plan,
    const eawr::data::galactic::GalacticData& data, const unsigned workers, std::string& reference) {
    namespace story = gc::story;
    const eawr::platform::ThreadWorkerAdapter executor(workers);
    auto created = cp::GameSession::create(setup);
    expect(bool(created), "the story unit campaign is created"); if (!created) return;
    auto game = std::move(created).value();
    story::SubPlotDef plot; plot.name = "units.xml"; plot.owner = 1;
    for (const auto* name : {"ONE", "TWO", "THREE", "FOUR"}) {
        story::EventDef event; event.name = name; event.type = "STORY_CLICK_GUI"; event.params[0] = {name};
        event.reward_type = "UNIQUE_UNIT"; event.reward_params[0] = {"Ship"}; event.reward_params[1] = {"A"};
        plot.events.push_back(std::move(event));
    }
    const auto installed = game.install_story({}, {{1, "units.xml"}}, {plot});
    if (!installed) std::cerr << installed.error().message << '\n';
    expect(bool(installed) && bool(cp::bind_story_rewards(game, plan, data)), "the unit rewards install");
    if (!installed) return;
    const auto slots = [&] {
        std::string out;
        for (const auto& fleet : game.galaxy().snapshot()->fleets()) out += std::to_string(fleet.orbit_slot);
        return out;
    };
    std::string trail = slots();
    std::uint64_t sequence{};
    for (const auto* name : {"ONE", "TWO", "THREE", "FOUR"}) {
        expect(bool(game.submit({{game.completed_tick(), {1}, ++sequence}, gc::GuiClick{name}})), "the story click is accepted");
        const auto step = game.step(executor);
        if (!step) std::cerr << step.error().message << '\n';
        expect(bool(step), "the unit reward's step completes"); if (!step) return;
        const auto& triggers = step.value().story_triggers;
        if (triggers.size() != 1 || triggers[0].outcome != "applied")
            std::cerr << name << ": " << (triggers.empty() ? std::string("not triggered") : triggers[0].outcome) << '\n';
        expect(triggers.size() == 1 && triggers[0].outcome == "applied", "the unit reward applies");
        trail += "," + slots();
    }
    // Fleets by identity. The third reward finds slots 1 and 2 held, so its fleet returns to the first slot.
    if (trail != "000,1000,12000,120000,1200000") std::cerr << "slots " << trail << '\n';
    expect(trail == "000,1000,12000,120000,1200000", "each unit reward relinks the first fleet of the orbit list");
    const auto recording = game.record();
    auto copy = cp::GameSession::from_replay(recording);
    expect(copy && bool(cp::bind_story_rewards(copy.value(), plan, data)), "the recording rebuilds with the reward owner");
    if (!copy) return;
    while (copy.value().completed_tick() < recording.final_tick_count) {
        const auto step = copy.value().step(executor);
        if (!step) std::cerr << step.error().message << '\n';
        expect(bool(step), "the recording's step completes"); if (!step) return;
    }
    expect(copy.value().galaxy().state_sha256() == game.galaxy().state_sha256(), "the journal repeats the units and their relinks");
    const auto result = trail + game.state_sha256();
    if (workers == 1U) reference = result;
    expect(result == reference, "story unit slots and state are equal on 1/2/4/8 workers");
}
// WST-31 (#11378): the original's orbit linker tells the plots of every link. The start's ships link while their fleets are empty,
// so an event that asks for a unit waits; a unit reward's relink links a full fleet. The original runs a reward inside its event,
// before the event wakes its dependants or arms itself again, so neither hears of the links that this reward raises. Equal on
// 1/2/4/8 workers, after a load and in a replay.
void story_hears_every_orbit_link(const gc::GalacticSetup& setup, const cp::CampaignSetupPlan& plan,
    const eawr::data::galactic::GalacticData& data, const unsigned workers, std::string& reference) {
    namespace story = gc::story;
    namespace ck = eawr::checkpoint;
    const eawr::platform::ThreadWorkerAdapter executor(workers);
    constexpr const char* file = "links.xml";
    story::SubPlotDef plot; plot.name = file; plot.owner = 1;
    const auto add = [&](const char* name, const char* type, std::vector<std::vector<std::string>> params) -> story::EventDef& {
        story::EventDef event; event.name = name; event.type = type;
        for (std::size_t i = 0; i < params.size(); ++i) event.params[i] = std::move(params[i]);
        plot.events.push_back(std::move(event)); return plot.events.back();
    };
    const auto unit = [](story::EventDef& event, const char* count) {
        event.reward_type = "UNIQUE_UNIT"; event.reward_params[0] = {"Ship"}; event.reward_params[1] = {"A"}; event.reward_params[2] = {count};
    };
    add("PLACED", "STORY_ENTER", {{"A"}, {"FILTER_FRIENDLY_ONLY"}});
    add("PLACED_FOE", "STORY_ENTER", {{"A"}, {"FILTER_ENEMY_ONLY"}});
    add("FULL", "STORY_ENTER", {{"A"}, {}, {"Ship"}});
    add("MOVED", "STORY_MOVE", {{"Ship"}, {"A"}});
    unit(add("GO", "STORY_CLICK_GUI", {{"GO"}}), "1");
    add("AFTER_GO", "STORY_ENTER", {{"A"}}).prereqs = {{"GO"}};
    auto& again = add("AGAIN", "STORY_ENTER", {{"A"}, {}, {"Ship"}}); again.perpetual = true; unit(again, "0");
    unit(add("LATER", "STORY_CLICK_GUI", {{"LATER"}}), "1");
    const auto configure = [&](cp::GameSession& game) -> eawr::core::Result<void> {
        game.set_story_identities({{1, "A"}}, {{1, "REBEL"}, {2, "EMPIRE"}}, {{7, "Ship"}}, {7});
        if (auto installed = game.install_story({}, {{1, file}}, {plot}); !installed) return installed;
        return cp::bind_story_rewards(game, plan, data);
    };
    auto created = cp::GameSession::create(setup);
    expect(bool(created), "the orbit link campaign is created"); if (!created) return;
    auto game = std::move(created).value();
    expect(bool(configure(game)), "the orbit link plot installs");
    std::string trail; std::uint64_t sequence{};
    const auto step = [&](cp::GameSession& owner, const char* click) {
        if (click) expect(bool(owner.submit({{owner.completed_tick(), {1}, ++sequence}, gc::GuiClick{click}})), "the story click is accepted");
        const auto stepped = owner.step(executor);
        if (!stepped) std::cerr << stepped.error().message << '\n';
        expect(bool(stepped), "the orbit link step completes"); if (!stepped) return;
        for (const auto& row : stepped.value().story_triggers) trail += row.event + ":" + row.outcome + ";";
        trail += "|";
    };
    const auto fired = [&](const char* name) { return game.story_engine()->triggered(file, name); };
    step(game, nullptr);
    expect(fired("PLACED") && !fired("PLACED_FOE"), "the start's ships enter their planet's orbit for the plots");
    expect(!fired("FULL") && !fired("MOVED"), "a starting ship's fleet links before the ship joins it");
    step(game, "GO");
    expect(fired("FULL") && fired("MOVED"), "the relink after a unit reward links a full fleet");
    expect(!fired("AFTER_GO"), "an event does not hear the links of the reward whose event wakes it");
    if (trail != "|AGAIN:applied;GO:applied;|") std::cerr << "orbit link triggers " << trail << '\n';
    expect(trail == "|AGAIN:applied;GO:applied;|", "a perpetual event hears a link once and not those of its own reward");

    const auto identities = ck::game_identities(setup);
    ck::GameLoadOptions options; options.script_requirement = cp::ScriptRequirement::none; options.configure_session = configure;
    const auto saved = ck::save_game_checkpoint(game, identities);
    expect(bool(saved), "the orbit link campaign saves"); if (!saved) return;
    auto loaded = ck::load_game_checkpoint(saved.value(), identities, options, executor);
    if (!loaded) std::cerr << loaded.error().message << '\n';
    expect(bool(loaded), "the orbit link save loads"); if (!loaded) return;
    { // A recording that ends on the reward: its last step only repeats the reward, so its links are told once and nothing is given again.
        const auto recording = game.record();
        auto copy = cp::GameSession::from_replay(recording);
        expect(copy && bool(configure(copy.value())), "the recording that ends on a reward rebuilds"); if (!copy) return;
        std::string replayed;
        while (copy.value().completed_tick() < recording.final_tick_count) {
            const auto stepped = copy.value().step(executor);
            if (!stepped) std::cerr << stepped.error().message << '\n';
            expect(bool(stepped), "the recording that ends on a reward steps"); if (!stepped) return;
            for (const auto& row : stepped.value().story_triggers) replayed += row.event + ";";
        }
        if (replayed != "AGAIN;GO;") std::cerr << "replayed orbit link triggers " << replayed << '\n';
        expect(replayed == "AGAIN;GO;", "the last replayed step tells the reward's links once");
        const auto& world = copy.value().galaxy();
        expect(world.native_effects().size() == game.galaxy().native_effects().size() && !world.replaying_native_effects(),
            "the last replayed step adds nothing to the journal and ends the replay");
        expect(copy.value().state_sha256() == game.state_sha256() && copy.value().story_engine()->digest() == game.story_engine()->digest(),
            "the replay ends in the live state");
    }
    const auto finish = [&](cp::GameSession& owner) { trail.clear(); step(owner, nullptr); step(owner, "LATER"); step(owner, nullptr); return trail; };
    const auto before = sequence;
    const auto live_trail = finish(game);
    expect(fired("AFTER_GO"), "the next reward's links reach the event that the first one woke");
    sequence = before;
    const auto loaded_trail = finish(loaded.value().session);
    if (loaded_trail != live_trail) std::cerr << "live " << live_trail << " loaded " << loaded_trail << '\n';
    const auto live = game.state_sha256();
    expect(loaded_trail == live_trail && loaded.value().session.state_sha256() == live, "the loaded campaign hears the same links");
    const auto later = ck::save_game_checkpoint(game, identities);
    expect(bool(later), "the finished orbit link campaign saves"); if (!later) return;
    auto replayed = ck::replay_game_checkpoint_for_testing(later.value(), identities, options, executor);
    if (!replayed) std::cerr << replayed.error().message << '\n';
    expect(replayed && replayed.value().session.state_sha256() == live, "the replay tells the story the same links in the same order");
    if (workers == 1U) reference = live_trail + live;
    expect(live_trail + live == reference, "the orbit links are equal on 1/2/4/8 workers");
}
// WST-33 (#12619): a story plot, and a run of it: each step's triggers, and the same game after a load and in a replay.
struct ConstructionPlot {
    static constexpr const char* file = "built.xml";
    const cp::CampaignSetupPlan& plan;
    const eawr::data::galactic::GalacticData& data;
    gc::story::SubPlotDef plot{};
    std::function<eawr::core::Result<void>(cp::GameSession&)> prepare{}; // what else each fresh session of the campaign needs
    // A step reports a triggered event only when it has a reward or a dialog, so each has one that touches no object.
    gc::story::EventDef& add(const char* name, const char* type, std::vector<std::vector<std::string>> params) {
        gc::story::EventDef event; event.name = name; event.type = type;
        event.reward_type = "SET_FLAG"; event.reward_params[0] = {"HEARD"}; event.reward_params[1] = {"1"};
        for (std::size_t i = 0; i < params.size(); ++i) event.params[i] = std::move(params[i]);
        plot.name = file; plot.owner = 1; plot.events.push_back(std::move(event)); return plot.events.back();
    }
    void give(gc::story::EventDef& event, const char* reward, const char* count) {
        event.reward_type = reward; event.reward_params[0] = {"Ship"}; event.reward_params[1] = {"A"}; event.reward_params[2] = {count};
    }
    eawr::core::Result<void> install(cp::GameSession& game) const {
        game.set_story_identities({{1, "A"}}, {{1, "REBEL"}, {2, "EMPIRE"}}, {{7, "Ship"}, {8, "Troop"}, {9, "Carrier"}, {10, "Company"},
            {11, "Squadron"}, {12, "GroundStructure"}, {13, "Starbase"}, {14, "SpaceStructure"},
            {16, "GalacticFleet"}, {17, "GalacticSquadron"}}, {});
        if (auto installed = game.install_story({}, {{1, file}}, {plot}); !installed) return installed;
        if (auto bound = cp::bind_story_rewards(game, plan, data); !bound || !prepare) return bound;
        return prepare(game);
    }
    bool fired(const cp::GameSession& game, const char* name) const { return game.story_engine()->triggered(file, name); }
    std::string step(cp::GameSession& game, const eawr::sim::PartitionExecutor& executor, const char* click, std::uint64_t sequence) const {
        if (click) expect(bool(game.submit({{game.completed_tick(), {1}, sequence}, gc::GuiClick{click}})), "the construction click is accepted");
        const auto stepped = game.step(executor);
        if (!stepped) std::cerr << stepped.error().message << '\n';
        expect(bool(stepped), "the construction step completes");
        std::string trail;
        if (stepped) for (const auto& row : stepped.value().story_triggers) trail += row.event + ";";
        return trail;
    }
    static std::string state(const cp::GameSession& game) { return game.state_sha256() + game.story_engine()->digest(); }
    // A save rebuilt from its journal and a recording hear the same constructions at the same moments.
    void repeats(const gc::GalacticSetup& setup, const cp::GameSession& game, const std::string& trail, const eawr::sim::PartitionExecutor& executor) const {
        namespace ck = eawr::checkpoint;
        const auto identities = ck::game_identities(setup);
        ck::GameLoadOptions options; options.script_requirement = cp::ScriptRequirement::none;
        options.configure_session = [this](cp::GameSession& fresh) { return install(fresh); };
        const auto saved = ck::save_game_checkpoint(game, identities);
        expect(bool(saved), "the construction campaign saves"); if (!saved) return;
        const auto loaded = ck::load_game_checkpoint(saved.value(), identities, options, executor);
        if (!loaded) std::cerr << loaded.error().message << '\n';
        expect(loaded && state(loaded.value().session) == state(game), "the construction save loads with the same story");
        const auto rebuilt = ck::replay_game_checkpoint_for_testing(saved.value(), identities, options, executor);
        if (!rebuilt) std::cerr << rebuilt.error().message << '\n';
        expect(rebuilt && state(rebuilt.value().session) == state(game), "a save rebuilt from its journal hears the same constructions");
        const auto recording = game.record();
        auto copy = cp::GameSession::from_replay(recording);
        expect(copy && bool(install(copy.value())), "the construction recording rebuilds"); if (!copy) return;
        std::string replayed;
        while (copy.value().completed_tick() < recording.final_tick_count) {
            const auto stepped = copy.value().step(executor);
            if (!stepped) std::cerr << stepped.error().message << '\n';
            expect(bool(stepped), "the construction recording steps"); if (!stepped) return;
            for (const auto& row : stepped.value().story_triggers) replayed += row.event + ";";
        }
        if (replayed != trail) std::cerr << "live " << trail << " replayed " << replayed << '\n';
        expect(replayed == trail && state(copy.value()) == state(game), "the replay triggers the same events in the same order");
    }
};
// WST-33 / WGS-80: the start places its forces through the creation that every other unit takes, and the plots are loaded by then, so
// each placement is a construction: in the authored order, of the authored type, never of a member or a company's transport, after
// the fleet's link, and at a planet that is still neutral.
void story_hears_the_starting_forces(const gc::GalacticSetup& setup, const cp::CampaignSetupPlan& plan,
    const eawr::data::galactic::GalacticData& data, const unsigned workers, std::string& reference) {
    const eawr::platform::ThreadWorkerAdapter executor(workers);
    ConstructionPlot story{plan, data};
    for (const auto& [name, type] : {std::pair{"SHIP", "Ship"}, std::pair{"SQUADRON", "Squadron"}, std::pair{"COMPANY", "Company"},
            std::pair{"GROUNDSTRUCTURE", "GroundStructure"}, std::pair{"STARBASE", "Starbase"}}) story.add(name, "STORY_CONSTRUCT", {{type}});
    story.add("LINK", "STORY_ENTER", {{"A"}});
    // The campaign lists the ground structure before the base, so the base's level finds this event awake.
    story.add("LEVEL", "STORY_CONSTRUCT_LEVEL", {{"A"}, {"3"}, {"SPACE"}}).prereqs = {{"GROUNDSTRUCTURE"}};
    for (const auto& [name, type] : {std::pair{"TROOP", "Troop"}, std::pair{"CARRIER", "Carrier"}, std::pair{"GALACTICFLEET", "GalacticFleet"},
            std::pair{"GALACTICSQUADRON", "GalacticSquadron"}}) story.add(name, "STORY_CONSTRUCT", {{type}});
    story.add("SECOND", "STORY_CONSTRUCT", {{"Ship"}, {"2"}});
    story.add("FRIEND", "STORY_CONSTRUCT", {{"Company"}, {}, {"FILTER_FRIENDLY_ONLY"}});
    story.add("HIGHER", "STORY_CONSTRUCT_LEVEL", {{"A"}, {"4"}, {"SPACE"}});
    auto created = cp::GameSession::create(setup);
    expect(bool(created), "the starting construction campaign is created"); if (!created) return;
    auto game = std::move(created).value();
    const auto installed = story.install(game);
    if (!installed) std::cerr << installed.error().message << '\n';
    expect(bool(installed), "the starting construction plot installs"); if (!installed) return;
    const auto trail = story.step(game, executor, nullptr, 0);
    constexpr std::string_view expected = "GROUNDSTRUCTURE;STARBASE;LEVEL;COMPANY;LINK;SQUADRON;SHIP;";
    if (trail != expected) std::cerr << "starting constructions " << trail << '\n';
    expect(trail == expected, "the plots hear each starting force once, in the authored order");
    for (const char* silent : {"TROOP", "CARRIER", "GALACTICFLEET", "GALACTICSQUADRON"})
        expect(!story.fired(game, silent), "what a starting force carries or comes in is no construction");
    expect(!story.fired(game, "SECOND") && !story.fired(game, "HIGHER"), "a squadron's ships do not count, and a base tells its own level");
    expect(!story.fired(game, "FRIEND"), "the planet is still neutral when its forces are placed");
    expect(story.step(game, executor, nullptr, 0).empty(), "the start is told once");
    story.repeats(setup, game, trail, executor);
    const auto result = trail + ConstructionPlot::state(game);
    if (workers == 1U) reference = result;
    expect(result == reference, "the starting constructions are equal on 1/2/4/8 workers");
}
// WGS-14/70, WGEP-84, CGS-10: the start lists a space structure, a level-one base, a ground structure and the base again. A base adds a
// ship and a ship a squadron. The first base clears the space structure and the second replaces the first, but each was created and
// told. A part's fleet links after the construction before it. The multiplayer hero comes last, when the planet has its owner. A
// reward that gives such a base keeps the same order, in a replay too.
void story_hears_replaced_and_additional_creations(const gc::GalacticSetup& setup, const cp::CampaignSetupPlan& plan,
    const eawr::data::galactic::GalacticData& data, const unsigned workers, std::string& reference) {
    const eawr::platform::ThreadWorkerAdapter executor(workers);
    ConstructionPlot story{plan, data};
    for (const auto& [name, type] : {std::pair{"SPACESTRUCTURE", "SpaceStructure"}, std::pair{"GROUNDSTRUCTURE", "GroundStructure"},
            std::pair{"STARBASE", "Starbase"}, std::pair{"SHIP", "Ship"}, std::pair{"SQUADRON", "Squadron"}, std::pair{"COMPANY", "Company"}})
        story.add(name, "STORY_CONSTRUCT", {{type}}).perpetual = true;
    story.add("TWICE", "STORY_CONSTRUCT", {{"Starbase"}, {"2"}});
    story.add("FRIEND", "STORY_CONSTRUCT", {{"Starbase", "Ship", "GroundStructure", "Company"}, {}, {"FILTER_FRIENDLY_ONLY"}}).perpetual = true;
    story.add("LEVEL", "STORY_CONSTRUCT_LEVEL", {{"A"}, {"1"}, {"SPACE"}}).perpetual = true;
    story.add("LINK", "STORY_ENTER", {{"A"}}).perpetual = true;
    auto& go = story.add("GO", "STORY_CLICK_GUI", {{"GO"}});
    story.give(go, "UNIQUE_UNIT", "1"); go.reward_params[0] = {"Starbase"};
    auto created = cp::GameSession::create(setup);
    expect(bool(created), "the replaced start is created"); if (!created) return;
    auto game = std::move(created).value();
    const auto installed = story.install(game);
    if (!installed) std::cerr << installed.error().message << '\n';
    expect(bool(installed), "the replaced start's plot installs"); if (!installed) return;
    auto trail = story.step(game, executor, nullptr, 0);
    // Events that hear the same notice run in the order of the story table (WST-07/100), which has TWICE before STARBASE.
    constexpr std::string_view placed = "SPACESTRUCTURE;STARBASE;LEVEL;LINK;SHIP;LINK;SQUADRON;GROUNDSTRUCTURE;"
        "TWICE;STARBASE;LEVEL;LINK;SHIP;LINK;SQUADRON;COMPANY;FRIEND;";
    if (trail != placed) std::cerr << "replaced start " << trail << '\n';
    expect(trail == placed, "the start tells what was replaced or cleared, each additional creation after its primary, and the hero at an owned planet");
    const auto given = story.step(game, executor, "GO", 1);
    // The last link is the relink that ends every unit reward.
    constexpr std::string_view reward = "STARBASE;FRIEND;LEVEL;LINK;SHIP;FRIEND;LINK;SQUADRON;LINK;GO;";
    if (given != reward) std::cerr << "chained reward " << given << '\n';
    expect(given == reward, "a reward's additional fleet links after the construction before it");
    trail += given;
    story.repeats(setup, game, trail, executor);
    const auto result = trail + ConstructionPlot::state(game);
    if (workers == 1U) reference = result;
    expect(result == reference, "the replaced start and the chained reward are equal on 1/2/4/8 workers");
}
// WGS-14: the multiplayer campaign heroes are created after political control, one after another. Whether a hero is created at all
// is decided at its own turn; what an earlier hero's record made is told even when a later hero clears or replaces it.
struct HeroStart {
    const char* what;
    std::vector<std::pair<gc::TypeId, const char*>> additional; // the additional creation of a type
    std::vector<eawr::data::galactic::PlacedType> forces;
    std::vector<std::string> heroes;
    const char* trail;
    bool production{true}; // the home planet has production behaviour
    std::vector<std::pair<gc::TypeId, const char*>> behaviors{}; // a further behaviour of a type
    std::vector<std::string> squadron{"Ship", "Ship"};
    bool cleared_chain{}; // the running game creates the chain, see a_cleared_chain_leaves_no_record
    std::size_t budget{};    // a smaller object budget than the hard bound
    std::uint64_t omitted{}; // the first record that this budget leaves out
};
// #12805: a recording of a cut start says where the cut was, and only that start's recording has the value.
void the_start_records_its_cut(const gc::GalacticSetup& setup, const cp::GameSession& game, const HeroStart& start) {
    const auto check = [&](const bool ok, const char* what) {
        if (!ok) std::cerr << start.what << ": " << what << '\n';
        expect(ok, what);
    };
    check(setup.first_omitted_start_record == start.omitted, "the setup records the first record that was left out");
    const auto recorded = game.record();
    auto whole = recorded; whole.setup.first_omitted_start_record = 0;
    const auto bytes = gc::write_replay(recorded), plain = gc::write_replay(whole);
    check(bytes && plain, "the start is recorded with and without its cut"); if (!bytes || !plain) return;
    const std::size_t extra = !start.omitted ? 0 : setup.first_free_entity_id ? 8 : 16;
    check(bytes.value().size() == plain.value().size() + extra, "only a cut start takes room for its cut");
    const auto parsed = gc::parse_replay(bytes.value());
    const auto again = parsed ? gc::write_replay(parsed.value()) : bytes;
    check(parsed && parsed.value().setup == recorded.setup && again && again.value() == bytes.value(), "a recording gives the same cut and the same bytes back");
    if (!start.omitted) return;
    // The reader on its own: only the cut changes. A second value shows where it is.
    auto later = recorded; ++later.setup.first_omitted_start_record;
    const auto moved = gc::write_replay(later);
    check(moved && moved.value().size() == bytes.value().size(), "another cut is written in the same place"); if (!moved) return;
    auto damaged = bytes.value();
    const auto at = std::mismatch(damaged.begin(), damaged.end(), moved.value().begin()).first - damaged.begin();
    damaged.at(static_cast<std::size_t>(at)) = 0;
    check(!gc::parse_replay(damaged), "the reader refuses a cut of zero");
}
void story_hears_the_multiplayer_heroes(const gc::GalacticSetup& setup, const cp::CampaignSetupPlan& plan,
    const eawr::data::galactic::GalacticData& data, const HeroStart& start, const unsigned workers, std::string& reference) {
    const eawr::platform::ThreadWorkerAdapter executor(workers);
    ConstructionPlot story{plan, data};
    for (const auto& [name, type] : {std::pair{"SPACESTRUCTURE", "SpaceStructure"}, std::pair{"GROUNDSTRUCTURE", "GroundStructure"},
            std::pair{"STARBASE", "Starbase"}, std::pair{"SHIP", "Ship"}, std::pair{"SQUADRON", "Squadron"}, std::pair{"COMPANY", "Company"}})
        story.add(name, "STORY_CONSTRUCT", {{type}}).perpetual = true;
    story.add("FRIEND", "STORY_CONSTRUCT", {{"Company"}, {}, {"FILTER_FRIENDLY_ONLY"}}).perpetual = true;
    story.add("LEVEL", "STORY_CONSTRUCT_LEVEL", {{"A"}, {"1"}, {"SPACE"}}).perpetual = true;
    story.add("LINK", "STORY_ENTER", {{"A"}}).perpetual = true;
    auto created = cp::GameSession::create(setup);
    expect(bool(created), "the hero start is created"); if (!created) return;
    auto game = std::move(created).value();
    const auto installed = story.install(game);
    if (!installed) std::cerr << start.what << ": " << installed.error().message << '\n';
    expect(bool(installed), "the hero start's plot installs"); if (!installed) return;
    if (start.budget) the_start_records_its_cut(setup, game, start);
    const auto trail = story.step(game, executor, nullptr, 0);
    if (trail != start.trail) std::cerr << start.what << ": " << trail << ", expected " << start.trail << '\n';
    expect(trail == start.trail, "the plots hear every creation of each admitted hero, and nothing of a skipped one");
    story.repeats(setup, game, trail, executor);
    const auto result = trail + ConstructionPlot::state(game);
    if (workers == 1U) reference = result;
    expect(result == reference, "the hero start is equal on 1/2/4/8 workers");
}
// CGS-10 / GOL-08 (#12963): a space structure created in a running game brings a level-one base as its additional creation, and that
// base clears it again. Like at the campaign start it keeps its identity and is told, but the galaxy holds no record of it. The same
// for a story reward, a script's batch, an AI player's layer and a direct creation.
void a_cleared_chain_leaves_no_record(const gc::GalacticSetup& setup, const cp::CampaignSetupPlan& plan,
    const eawr::data::galactic::GalacticData& data, const std::shared_ptr<const cp::StartingForceInputs>& inputs,
    const unsigned workers, std::string& reference) {
    constexpr gc::TypeId structure = 14;
    const eawr::platform::ThreadWorkerAdapter executor(workers);
    const auto clean = [](const gc::GalacticSnapshot& view) {
        const auto names = [](const auto& row) { return row.original_type == structure; };
        const auto& objects = view.production()->planets.front().objects;
        return std::none_of(view.actor_records().begin(), view.actor_records().end(), names)
            && std::none_of(view.commissioned_originals().begin(), view.commissioned_originals().end(), names)
            && std::none_of(objects.begin(), objects.end(), [](const auto& row) { return row.type == structure; })
            && view.control()->planets.front().starbase == gc::ControlBase{1, 1};
    };
    ConstructionPlot story{plan, data};
    for (const auto& [name, type] : {std::pair{"SPACESTRUCTURE", "SpaceStructure"}, std::pair{"STARBASE", "Starbase"}, std::pair{"SHIP", "Ship"}})
        story.add(name, "STORY_CONSTRUCT", {{type}}).perpetual = true;
    story.add("LEVEL", "STORY_CONSTRUCT_LEVEL", {{"A"}, {"1"}, {"SPACE"}}).perpetual = true;
    auto& go = story.add("GO", "STORY_CLICK_GUI", {{"GO"}});
    story.give(go, "UNIQUE_UNIT", "2"); go.reward_params[0] = {"SpaceStructure"};
    story.give(story.add("LATER", "STORY_CLICK_GUI", {{"LATER"}}), "UNIQUE_UNIT", "1");
    auto created = cp::GameSession::create(setup);
    expect(bool(created), "the cleared chain's campaign is created"); if (!created) return;
    auto game = std::move(created).value();
    const auto installed = story.install(game);
    if (!installed) std::cerr << installed.error().message << '\n';
    expect(bool(installed), "the cleared chain's plot installs"); if (!installed) return;
    auto trail = story.step(game, executor, nullptr, 0);
    const auto first = game.galaxy().next_entity_id();
    const auto given = story.step(game, executor, "GO", 1);
    if (given != "SPACESTRUCTURE;STARBASE;LEVEL;SPACESTRUCTURE;STARBASE;LEVEL;GO;") std::cerr << "cleared chain " << given << '\n';
    expect(given == "SPACESTRUCTURE;STARBASE;LEVEL;SPACESTRUCTURE;STARBASE;LEVEL;GO;",
        "a structure that its own base cleared was created: it is told, and the reward goes on with its next unit");
    expect(game.galaxy().next_entity_id() == first + 2, "each cleared structure keeps the identity it was given");
    expect(clean(*game.galaxy().snapshot()), "a reward's cleared structure leaves no record");
    story.repeats(setup, game, trail + given, executor);
    trail += given + story.step(game, executor, "LATER", 2);
    expect(game.galaxy().snapshot()->current_type(first + 2).has_value(), "the next creation takes the next identity");
    story.repeats(setup, game, trail, executor);

    // The planet also holds such a structure from before, which has no additional creation of its own.
    auto plain = std::make_shared<cp::StartingForceInputs>(*inputs);
    plain->types.types[structure - 7].additional_creation_type.clear();
    const gc::GalacticSession::NativeProductionRequest request{1, 1, structure, {}};
    std::string state;
    for (const char* way : {"direct creation", "script batch", "player layer"}) {
        const auto check = [&](const bool ok, const char* what) {
            if (!ok) std::cerr << way << ": " << what << '\n';
            expect(ok, what);
        };
        auto built = gc::GalacticSession::create(setup);
        check(bool(built), "the cleared chain's galaxy is created"); if (!built) return;
        auto& world = built.value(); world.set_hash_verification(true);
        std::vector<gc::GalacticSession::NativeActorChange> changes;
        world.set_native_actor_changes_handler([&](const auto&, auto rows) {
            changes.insert(changes.end(), rows.begin(), rows.end()); return eawr::core::Result<void>::success();
        });
        const auto held = world.next_entity_id();
        check(bool(world.create_native_force(request, cp::stock_native_force_builder(plain, request)))
            && world.snapshot()->current_type(held).has_value(), "the planet holds a space structure before the chain");
        changes.clear();
        const auto id = world.next_entity_id();
        const std::vector<eawr::sim::EntityId> expected{id};
        if (std::string_view(way) == "direct creation") {
            const auto made = world.create_native_force(request, cp::stock_native_force_builder(inputs, request));
            check(made && made.value() == expected, "the creation returns the structure it made");
        } else {
            auto opened = std::string_view(way) == "script batch" ? world.begin_native_actions(4) : world.begin_native_actions(1, 4);
            check(bool(opened), "the batch opens"); if (!opened) return;
            auto& batch = opened.value();
            const auto made = batch.create_force(request, cp::stock_native_force_shadow_builder(inputs, request), executor);
            check(made && made.value() == expected, "the creation returns the structure it made");
            check(!batch.actor(id) && !batch.created_object(id) && batch.created_objects().empty(), "the batch itself no longer holds the structure");
            // The view keeps the authored-type rows of what stood before the batch; the commit drops them, see below.
            if (const auto view = batch.snapshot()) {
                const auto same = [&](const auto& row) { return row.id == id; };
                check(!view->current_type(id) && !view->current_type(held) && view->production()->planets.front().objects.size() == 1
                    && std::none_of(view->commissioned_originals().begin(), view->commissioned_originals().end(), same),
                    "the player's own view holds no record of it");
            }
            const auto committed = world.commit_native_actions(batch);
            if (!committed) std::cerr << committed.error().message << '\n';
            check(bool(committed), "the batch commits");
        }
        check(clean(*world.snapshot()) && world.next_entity_id() == id + 1, "neither structure leaves a record");
        check(std::none_of(changes.begin(), changes.end(), [&](const auto& row) { return row.actor == id; }),
            "nobody hears of an actor that is gone before the creation ends");
        check(bool(world.step(executor)), "the galaxy advances after the chain");
        const auto bytes = world.canonical_state_bytes();
        const std::string now(bytes.begin(), bytes.end());
        if (state.empty()) state = now;
        check(now == state, "every way to create the chain ends in the same galaxy");
    }
    const auto result = trail + ConstructionPlot::state(game) + state;
    if (workers == 1U) reference = result;
    expect(result == reference, "the cleared chain is equal on 1/2/4/8 workers");
}
// WST-20/33: every unit of a unit reward is a construction, told inside that reward after the unit's own link. So it reaches the
// events alive then and what they trigger runs at once, but not an event that the reward's own event wakes, nor that event armed
// again. The start has a ground structure and three ships.
void story_hears_its_reward_units(const gc::GalacticSetup& setup, const cp::CampaignSetupPlan& plan,
    const eawr::data::galactic::GalacticData& data, const unsigned workers, std::string& reference) {
    const eawr::platform::ThreadWorkerAdapter executor(workers);
    ConstructionPlot story{plan, data};
    story.add("THREE", "STORY_CONSTRUCT", {{"Ship"}, {"3"}});
    story.add("LINK", "STORY_ENTER", {{"A"}}).perpetual = true;
    story.give(story.add("GO", "STORY_CLICK_GUI", {{"GO"}}), "UNIQUE_UNIT", "2");
    story.add("AFTER_GO", "STORY_CONSTRUCT", {{"Ship"}}).prereqs = {{"GO"}};
    // Friendly: silent at the start, then once for each of GO's two ships, and never for the ship it gives itself.
    auto& again = story.add("AGAIN", "STORY_CONSTRUCT", {{"Ship"}, {}, {"FILTER_FRIENDLY_ONLY"}});
    again.perpetual = true; story.give(again, "UNIQUE_UNIT", "1");
    story.add("SEVEN", "STORY_CONSTRUCT", {{"Ship"}, {"7"}});
    story.add("EIGHT", "STORY_CONSTRUCT", {{"Ship"}, {"8"}});
    story.give(story.add("HERO", "STORY_CLICK_GUI", {{"HERO"}}), "SPAWN_HERO", "1");
    auto created = cp::GameSession::create(setup);
    expect(bool(created), "the reward construction campaign is created"); if (!created) return;
    auto game = std::move(created).value();
    const auto installed = story.install(game);
    if (!installed) std::cerr << installed.error().message << '\n';
    expect(bool(installed), "the reward construction plot installs"); if (!installed) return;
    auto trail = story.step(game, executor, nullptr, 0);
    if (trail != "LINK;LINK;LINK;THREE;") std::cerr << "starting ships " << trail << '\n';
    expect(trail == "LINK;LINK;LINK;THREE;", "the three starting ships count, at a planet that is still neutral");
    const auto given = story.step(game, executor, "GO", 1);
    // Per ship its link, then its construction; the construction gives another ship (link, construction, the relink that ends every
    // unit reward) before the next notice of GO. GO's own relink comes last.
    constexpr std::string_view expected = "LINK;LINK;LINK;AGAIN;LINK;LINK;SEVEN;LINK;AGAIN;LINK;GO;";
    if (given != expected) std::cerr << "reward constructions " << given << '\n';
    expect(given == expected, "each unit of a reward is a construction inside that reward, after the unit's own link");
    expect(!story.fired(game, "AFTER_GO"), "an event does not hear the units of the reward whose event wakes it");
    expect(!story.fired(game, "EIGHT") && game.galaxy().snapshot()->fleets().size() == 7, "seven ships exist and each was told once");
    trail += given;
    const auto hero = story.step(game, executor, "HERO", 2);
    expect(story.fired(game, "AFTER_GO") && story.fired(game, "EIGHT"), "a hero reward is a construction too, and reaches the event the first reward woke");
    trail += hero;
    story.repeats(setup, game, trail, executor);
    const auto result = trail + ConstructionPlot::state(game);
    if (workers == 1U) reference = result;
    expect(result == reference, "the reward constructions are equal on 1/2/4/8 workers");
}
// WST-33 (#12770): a returning hero is made by the creation that every unit takes. So the plots hear its fleet's link and then its
// construction, at a planet its owner holds, in the frame it comes back; one that finds no backing structure left is not told.
void story_hears_the_returning_heroes(const gc::GalacticSetup& setup, const cp::CampaignSetupPlan& plan,
    const eawr::data::galactic::GalacticData& data, const std::shared_ptr<const cp::StartingForceInputs>& inputs, const unsigned workers,
    std::string& reference) {
    const eawr::platform::ThreadWorkerAdapter executor(workers);
    ConstructionPlot story{plan, data};
    for (const auto& [name, type] : {std::pair{"SHIP", "Ship"}, std::pair{"COMPANY", "Company"}, std::pair{"SQUADRON", "Squadron"}})
        story.add(name, "STORY_CONSTRUCT", {{type}, {}, {"FILTER_FRIENDLY_ONLY"}}).perpetual = true;
    story.add("LINK", "STORY_ENTER", {}).perpetual = true;
    story.prepare = [inputs](cp::GameSession& game) {
        cp::TacticalReturnState pending; // the fifth, a third company, finds only two backing structures
        pending.heroes = {{901, 7, 0, 1, 2, 3, 1}, {902, 10, 12, 1, 2, 3, 1}, {903, 11, 0, 1, 2, 3, 1},
            {904, 10, 12, 1, 2, 3, 2}, {905, 10, 12, 1, 2, 3, 2}};
        if (auto bound = cp::bind_stock_hero_returns(game, inputs); !bound) return bound;
        return game.restore_return_state(cp::encode_tactical_return_state(pending));
    };
    auto created = cp::GameSession::create(setup);
    expect(bool(created), "the returning hero campaign is created"); if (!created) return;
    auto game = std::move(created).value();
    const auto installed = story.install(game);
    if (!installed) std::cerr << installed.error().message << '\n';
    expect(bool(installed), "the returning hero plot installs"); if (!installed) return;
    std::string trail;
    for (int step = 0; step < 4; ++step) trail += story.step(game, executor, nullptr, 0);
    if (trail != "LINK;SHIP;COMPANY;LINK;SQUADRON;COMPANY;") std::cerr << "returning heroes " << trail << '\n';
    expect(trail == "LINK;SHIP;COMPANY;LINK;SQUADRON;COMPANY;" && game.return_state().heroes.empty(),
        "each hero that returns is told once, after its fleet's link");
    story.repeats(setup, game, trail, executor);
    const auto result = trail + ConstructionPlot::state(game);
    if (workers == 1U) reference = result;
    expect(result == reference, "the returning heroes are equal on 1/2/4/8 workers");
}
// WST-40: the count of a unit reward is the whole number its text starts with, so a fraction is cut off and a text without a number
// is 0. A count of 0 or less creates nothing and is not an error. WST-41: CREDITS keeps the fraction of its amount.
void story_reward_numbers_read_like_the_original(const gc::GalacticSetup& setup, const cp::CampaignSetupPlan& plan,
    const eawr::data::galactic::GalacticData& data, const unsigned workers, std::string& reference) {
    namespace story = gc::story;
    const eawr::platform::ThreadWorkerAdapter executor(workers);
    struct Case { const char* name; const char* count; std::size_t ships; };
    constexpr Case cases[]{{"WHOLE", "2", 2}, {"FRACTION", "1.154893", 1}, {"CUT", "2.9", 2}, {"NONE", "0", 0}, {"MINUS", "-3", 0}, {"WORD", "many", 0}};
    auto created = cp::GameSession::create(setup);
    expect(bool(created), "the reward number campaign is created"); if (!created) return;
    auto game = std::move(created).value();
    story::SubPlotDef plot; plot.name = "units.xml"; plot.owner = 1;
    for (const auto& row : cases) {
        story::EventDef event; event.name = row.name; event.type = "STORY_CLICK_GUI"; event.params[0] = {row.name};
        event.reward_type = "UNIQUE_UNIT"; event.reward_params[0] = {"Ship"}; event.reward_params[1] = {"A"}; event.reward_params[2] = {row.count};
        plot.events.push_back(std::move(event));
    }
    story::EventDef pay; pay.name = "PAY"; pay.type = "STORY_CLICK_GUI"; pay.params[0] = {"PAY"};
    pay.reward_type = "CREDITS"; pay.reward_params[0] = {"2.5"};
    plot.events.push_back(std::move(pay));
    const auto installed = game.install_story({}, {{1, "units.xml"}}, {plot});
    expect(bool(installed) && bool(cp::bind_story_rewards(game, plan, data)), "the numbered rewards install");
    if (!installed) return;
    std::uint64_t sequence{};
    const auto click = [&](const char* name) {
        expect(bool(game.submit({{game.completed_tick(), {1}, ++sequence}, gc::GuiClick{name}})), "the story click is accepted");
        const auto step = game.step(executor);
        if (!step) std::cerr << name << ": " << step.error().message << '\n';
        expect(bool(step), "the numbered reward's step completes"); if (!step) return;
        const auto& triggers = step.value().story_triggers;
        const bool applied = triggers.size() == 1 && triggers[0].outcome == "applied";
        if (!applied) std::cerr << name << ": " << (triggers.empty() ? std::string("not triggered") : triggers[0].outcome) << '\n';
        expect(applied, "the numbered reward applies");
    };
    for (const auto& row : cases) {
        const auto before = game.galaxy().snapshot()->fleets().size();
        click(row.name);
        const auto arrived = game.galaxy().snapshot()->fleets().size() - before;
        if (arrived != row.ships) std::cerr << row.name << ": " << arrived << " ships, expected " << row.ships << '\n';
        expect(arrived == row.ships, "the unit reward gives the count its text starts with");
    }
    const auto credits = [&] {
        const auto snapshot = game.galaxy().snapshot();
        for (const auto& row : snapshot->player_economy()->players) if (row.player == 1) return row.credits;
        return Fixed{};
    };
    expect(bool(game.galaxy().snapshot()->player_economy()), "the reward number campaign has accounts");
    if (!game.galaxy().snapshot()->player_economy()) return;
    const auto held = credits();
    click("PAY");
    expect(credits().raw() - held.raw() == Fixed::from_decimal("2.5").value().raw(), "CREDITS keeps the fraction of its amount");
    const auto recording = game.record();
    auto copy = cp::GameSession::from_replay(recording);
    expect(copy && bool(cp::bind_story_rewards(copy.value(), plan, data)), "the numbered rewards' recording rebuilds"); if (!copy) return;
    while (copy.value().completed_tick() < recording.final_tick_count) {
        const auto step = copy.value().step(executor);
        expect(bool(step), "the numbered rewards' recording steps"); if (!step) return;
    }
    expect(copy.value().galaxy().state_sha256() == game.galaxy().state_sha256(), "the journal repeats the numbered rewards");
    const auto result = game.state_sha256();
    if (workers == 1U) reference = result;
    expect(result == reference, "numbered rewards are equal on 1/2/4/8 workers");
}
// WST-40 / #11377: the relink after a unit reward meets an enemy at the planet (in play a contested planet, when the owner has
// no safe one). Rewards run after the step's conflict tail, so the next step admits the battle and the prompt follows, also in a
// game saved and loaded between the two steps and in a replay.
void story_relink_starts_the_battle(gc::GalacticSetup setup, const cp::CampaignSetupPlan& plan,
    const eawr::data::galactic::GalacticData& data, const unsigned workers, std::string& reference) {
    namespace story = gc::story;
    namespace tactical = eawr::sim::tactical;
    namespace ck = eawr::checkpoint;
    const eawr::platform::ThreadWorkerAdapter executor(workers);
    for (auto& row : setup.movement->access) if (row.player == 1 && row.planet == 1) row.potential_conflict = true;
    unsigned asked{};
    const cp::GameSession::ConflictService service = [&asked, &setup](const auto& snapshot, const auto& event, const auto id) {
        using Result = eawr::core::Result<std::optional<cp::RecordedAdmission>>;
        ++asked;
        cp::ConflictRecord record; record.id = id; record.planet = event.value; record.invader = 1; record.defender = 2;
        record.tactical.content_identity = setup.content_identity; record.tactical.first_free_entity_id = id + 1;
        record.tactical.players = {{1, 1, 1, 1}, {2, 2, 2, 1}};
        for (const auto& fleet : snapshot.fleets()) if (fleet.id == event.subject) for (const auto& member : fleet.members) {
            record.forces.push_back({member.id, member.type, fleet.owner, fleet.id});
            tactical::UnitState unit; unit.entity_id = member.id; unit.type_id = member.type; unit.owner = fleet.owner;
            record.tactical.units.push_back(unit);
        }
        for (const auto& seat : setup.seats) record.seats.push_back({seat.seat_id, seat.player});
        return Result::success(cp::RecordedAdmission{0, std::move(record), {cp::ConflictRoute::pending_tactical, false}});
    };
    const cp::GameSession::ContentResolver content = [](const cp::ConflictRecord&) {
        return eawr::core::Result<tactical::TacticalContent>::success({});
    };
    story::SubPlotDef plot; plot.name = "units.xml"; plot.owner = 1;
    story::EventDef reward; reward.name = "ONE"; reward.type = "STORY_CLICK_GUI"; reward.params[0] = {"ONE"};
    reward.reward_type = "UNIQUE_UNIT"; reward.reward_params[0] = {"Ship"}; reward.reward_params[1] = {"A"};
    plot.events.push_back(std::move(reward));
    const auto configure = [&](cp::GameSession& game) -> eawr::core::Result<void> {
        game.set_conflict_service(service, content, {}, cp::ScriptRequirement::none);
        if (auto installed = game.install_story({}, {{1, "units.xml"}}, {plot}); !installed) return installed;
        return cp::bind_story_rewards(game, plan, data);
    };
    auto created = cp::GameSession::create(setup);
    expect(bool(created), "the relink battle campaign is created"); if (!created) return;
    auto game = std::move(created).value();
    expect(bool(configure(game)), "the story and the battle service install");
    expect(bool(game.submit({{0, {1}, 1}, gc::GuiClick{"ONE"}})), "the story click is accepted");
    const auto rewarded = game.step(executor);
    expect(rewarded && rewarded.value().story_triggers.size() == 1 && rewarded.value().story_triggers[0].outcome == "applied"
        && asked == 0 && !game.pending_conflict(), "the reward applies after its step's conflict check");
    if (!rewarded) return;

    const auto identities = ck::game_identities(setup);
    const auto saved = ck::save_game_checkpoint(game, identities);
    expect(bool(saved), "a save falls between the reward and the battle"); if (!saved) return;
    ck::GameLoadOptions options; options.script_requirement = cp::ScriptRequirement::none;
    options.content = content; options.conflict_service = service; options.configure_session = configure;
    auto loaded = ck::load_game_checkpoint(saved.value(), identities, options, executor);
    if (!loaded) std::cerr << loaded.error().message << '\n';
    expect(bool(loaded), "that save loads"); if (!loaded) return;

    const auto prompt = [&](cp::GameSession& owner) {
        asked = 0;
        unsigned prompts{};
        for (unsigned tick = 0; tick < 8; ++tick) {
            const auto step = owner.step(executor);
            if (!step) std::cerr << step.error().message << '\n';
            expect(bool(step), "the campaign steps to the prompt"); if (!step) return;
            for (const auto& event : step.value().conflict_events) if (event.kind == gc::GalacticEventKind::conflict_pending) ++prompts;
        }
        if (asked != 1 || prompts != 1) std::cerr << "asked " << asked << " prompts " << prompts << '\n';
        expect(asked == 1 && prompts == 1 && owner.pending_conflict() && owner.pending_conflict()->planet == 1 && !owner.battle(),
            "the relink's battle is admitted once and its prompt appears");
    };
    prompt(game); prompt(loaded.value().session);
    const auto live = game.state_sha256();
    expect(loaded.value().session.state_sha256() == live, "the loaded game holds the same prompt");
    const auto later = ck::save_game_checkpoint(game, identities);
    expect(bool(later), "the prompt saves"); if (!later) return;
    auto replayed = ck::replay_game_checkpoint_for_testing(later.value(), identities, options, executor);
    if (!replayed) std::cerr << replayed.error().message << '\n';
    expect(replayed && replayed.value().session.state_sha256() == live, "the replay holds the same prompt");
    if (workers == 1U) reference = live;
    expect(live == reference, "the relink's battle prompt is equal on 1/2/4/8 workers");
}
// WST-40: where a story unit goes when its planet's orbit may be another player's. Planets A (x 20), B (x 2) and C (x 0).
struct UnitPlacement {
    const char* what;
    std::vector<eawr::data::galactic::PlacedType> forces; // authored order = orbit list order
    const char* named;
    gc::PlanetId expected;
    bool battle{}; // the unit meets an enemy fleet there that came first
    bool losing_b{};
};
void story_unit_takes_a_safe_orbit(gc::GalacticSetup setup, const cp::CampaignSetupPlan& plan,
    const eawr::data::galactic::GalacticData& data, const UnitPlacement& placement, const unsigned workers, std::string& reference) {
    namespace story = gc::story;
    const eawr::platform::ThreadWorkerAdapter executor(workers);
    if (placement.losing_b) {
        // B's ground structure sets its target to player 2. Player 1 still holds it during the transition.
        setup.planets[1].owner = setup.control->state[1].current_player = 1;
    }
    auto created = cp::GameSession::create(setup);
    expect(bool(created), "the contested campaign is created"); if (!created) return;
    auto game = std::move(created).value();
    story::EventDef event; event.name = "GIVE"; event.type = "STORY_CLICK_GUI"; event.params[0] = {"GIVE"};
    event.reward_type = "UNIQUE_UNIT"; event.reward_params[0] = {"Ship"}; event.reward_params[1] = {placement.named};
    story::SubPlotDef plot; plot.name = "units.xml"; plot.owner = 1; plot.events = {event};
    const auto installed = game.install_story({}, {{1, "units.xml"}}, {plot});
    expect(bool(installed) && bool(cp::bind_story_rewards(game, plan, data)), "the contested unit reward installs");
    if (!installed) return;
    const auto newest = game.galaxy().next_entity_id();
    expect(bool(game.submit({{game.completed_tick(), {1}, 1}, gc::GuiClick{"GIVE"}})), "the contested story click is accepted");
    const auto step = game.step(executor);
    if (!step) std::cerr << placement.what << ": " << step.error().message << '\n';
    expect(bool(step), "the contested reward's step completes"); if (!step) return;
    const auto& triggers = step.value().story_triggers;
    if (triggers.size() != 1 || triggers[0].outcome != "applied")
        std::cerr << placement.what << ": " << (triggers.empty() ? std::string("not triggered") : triggers[0].outcome) << '\n';
    expect(triggers.size() == 1 && triggers[0].outcome == "applied", "the contested unit reward applies");
    gc::PlanetId at{};
    const auto snapshot = game.galaxy().snapshot();
    if (placement.losing_b)
        expect(snapshot->planets()[1].owner == 1 && snapshot->control()->state[1].target_player == 2,
            "B is still held by the reward owner but targets the other player");
    for (const auto& fleet : snapshot->fleets()) if (fleet.owner == 1 && fleet.id >= newest) at = fleet.orbit;
    if (at != placement.expected) std::cerr << placement.what << ": planet " << at << ", expected " << placement.expected << '\n';
    expect(at == placement.expected, placement.what);
    const auto result = game.state_sha256();
    if (workers == 1U) reference = result;
    expect(result == reference, "story unit placement is equal on 1/2/4/8 workers");
}
// WST-40 / #11377: the reward's unit stays at a contested planet, where the first fleet of the orbit list is the enemy's. The relink
// therefore asks the enemy's access row, which without a station only the new unit makes a conflict (WGM-32), so the rows come from
// a provider as in the game, not by hand. The reward's owner is the invader and the enemy the defender (WGM-202).
void contested_story_unit_starts_its_battle(const gc::GalacticSetup& setup, const cp::CampaignSetupPlan& plan,
    const eawr::data::galactic::GalacticData& data, const char* what, const unsigned workers, std::string& reference) {
    namespace story = gc::story;
    namespace tactical = eawr::sim::tactical;
    namespace ck = eawr::checkpoint;
    const eawr::platform::ThreadWorkerAdapter executor(workers);
    // The live provider's rule for this fixture: an enemy station or an enemy fleet in the orbit. Player 3 is neutral.
    const gc::GalacticSession::MovementAccessProvider provider = [](const gc::GalacticSnapshot& snapshot, const auto&) {
        auto rows = snapshot.movement()->access;
        const auto hostile = [](const gc::PlayerId a, const gc::PlayerId b) { return a != b && a != 3 && b != 3; };
        for (auto& row : rows) {
            row.potential_conflict = std::any_of(snapshot.fleets().begin(), snapshot.fleets().end(), [&](const auto& fleet) {
                return fleet.orbit == row.planet && hostile(row.player, fleet.owner); });
            for (const auto& planet : snapshot.control()->planets)
                if (planet.planet == row.planet && planet.starbase.level && hostile(row.player, planet.starbase.owner)) row.potential_conflict = true;
        }
        return eawr::core::Result<std::vector<gc::MovementAccess>>::success(std::move(rows));
    };
    unsigned asked{};
    // The sides and the admission are the campaign's own policy; only the unit facts are synthetic.
    const cp::GameSession::ConflictService service = [&](const auto& snapshot, const auto& event, const auto id) {
        using Result = eawr::core::Result<std::optional<cp::RecordedAdmission>>;
        ++asked;
        const auto presence = cp::collect_conflict_presence(snapshot, event,
            [](const gc::FleetMember& member, gc::PlayerId owner, eawr::sim::EntityId parent) {
                cp::AdmissionForce row; row.force = {member.id, member.type, owner, parent}; row.space_allowed = row.triggers_space = true;
                return eawr::core::Result<cp::AdmissionForce>::success(row);
            }, [](const gc::Fleet&) { return eawr::core::Result<cp::OuterFleetFacts>::success({false, true, true, false}); });
        if (!presence) return Result::failure(presence.error());
        if (!cp::admits_space_conflict(presence.value())) return Result::success(std::nullopt);
        cp::ConflictRecord record; record.id = id; record.planet = event.value;
        record.invader = presence.value().invader; record.defender = presence.value().defender;
        record.tactical.content_identity = setup.content_identity; record.tactical.first_free_entity_id = id + 1;
        record.tactical.players = {{1, 1, 1, 1}, {2, 2, 2, 1}};
        for (const auto* forces : {&presence.value().invading_forces, &presence.value().orbital_forces}) for (const auto& row : *forces) {
            record.forces.push_back(row.force);
            tactical::UnitState unit; unit.entity_id = row.force.id; unit.type_id = row.force.type; unit.owner = row.force.owner;
            record.tactical.units.push_back(unit);
        }
        const auto by_id = [](const auto& a, const auto& b) { return a.id < b.id; };
        std::sort(record.forces.begin(), record.forces.end(), by_id);
        std::sort(record.tactical.units.begin(), record.tactical.units.end(), [](const auto& a, const auto& b) { return a.entity_id < b.entity_id; });
        for (const auto& seat : setup.seats) record.seats.push_back({seat.seat_id, seat.player});
        return Result::success(cp::RecordedAdmission{0, std::move(record), {cp::ConflictRoute::pending_tactical, false}});
    };
    const cp::GameSession::ContentResolver content = [](const cp::ConflictRecord&) {
        return eawr::core::Result<tactical::TacticalContent>::success({});
    };
    story::SubPlotDef plot; plot.name = "units.xml"; plot.owner = 1;
    story::EventDef reward; reward.name = "ONE"; reward.type = "STORY_CLICK_GUI"; reward.params[0] = {"ONE"};
    reward.reward_type = "UNIQUE_UNIT"; reward.reward_params[0] = {"Ship"}; reward.reward_params[1] = {"A"};
    plot.events.push_back(std::move(reward));
    const auto configure = [&](cp::GameSession& game) -> eawr::core::Result<void> {
        game.set_conflict_service(service, content, {}, cp::ScriptRequirement::none);
        game.set_movement_access_provider(provider);
        if (auto installed = game.install_story({}, {{1, "units.xml"}}, {plot}); !installed) return installed;
        return cp::bind_story_rewards(game, plan, data);
    };
    auto created = cp::GameSession::create(setup);
    expect(bool(created), "the contested battle campaign is created"); if (!created) return;
    auto game = std::move(created).value();
    expect(bool(configure(game)), "the story, the access provider and the battle service install");
    const auto newest = game.galaxy().next_entity_id();
    expect(bool(game.submit({{0, {1}, 1}, gc::GuiClick{"ONE"}})), "the contested story click is accepted");
    const auto rewarded = game.step(executor);
    if (!rewarded) std::cerr << what << ": " << rewarded.error().message << '\n';
    expect(rewarded && rewarded.value().story_triggers.size() == 1 && rewarded.value().story_triggers[0].outcome == "applied"
        && asked == 0 && !game.pending_conflict(), "the contested reward applies after its step's conflict check");
    if (!rewarded) return;
    gc::PlanetId at{};
    for (const auto& fleet : game.galaxy().snapshot()->fleets()) if (fleet.owner == 1 && fleet.id >= newest) at = fleet.orbit;
    expect(at == 1, "the unit stands at the contested planet");

    const auto identities = ck::game_identities(setup);
    const auto saved = ck::save_game_checkpoint(game, identities);
    expect(bool(saved), "a save falls between the contested reward and its battle"); if (!saved) return;
    ck::GameLoadOptions options; options.script_requirement = cp::ScriptRequirement::none;
    options.content = content; options.conflict_service = service; options.configure_session = configure;
    auto loaded = ck::load_game_checkpoint(saved.value(), identities, options, executor);
    if (!loaded) std::cerr << what << ": " << loaded.error().message << '\n';
    expect(bool(loaded), "the contested save loads"); if (!loaded) return;
    const auto run = [&](cp::GameSession& owner, const char* which) {
        asked = 0; unsigned prompts{}; std::string hashes;
        for (unsigned tick = 0; tick < 8; ++tick) {
            const auto step = owner.step(executor);
            if (!step) std::cerr << what << ": " << step.error().message << '\n';
            expect(bool(step), "the contested campaign steps to the prompt"); if (!step) return hashes;
            for (const auto& event : step.value().conflict_events) if (event.kind == gc::GalacticEventKind::conflict_pending) ++prompts;
            hashes += owner.state_sha256() + ';';
        }
        const auto* pending = owner.pending_conflict();
        const bool started = asked == 1 && prompts == 1 && pending && pending->planet == 1 && !owner.battle();
        const bool sides = pending && pending->invader == 1 && pending->defender == 2;
        if (!started || !sides) std::cerr << what << ", " << which << ", " << workers << " workers: asked " << asked << " prompts " << prompts
            << " invader " << (pending ? pending->invader : 0) << " defender " << (pending ? pending->defender : 0) << '\n';
        expect(started, "the contested unit's battle is admitted once and its prompt appears");
        expect(sides, "the reward's owner is the invader and the enemy in orbit the defender");
        return hashes;
    };
    const auto live = run(game, "live");
    expect(run(loaded.value().session, "loaded") == live, "live and loaded agree on every step of the contested battle");
    const auto later = ck::save_game_checkpoint(game, identities);
    expect(bool(later), "the contested prompt saves"); if (!later) return;
    auto replayed = ck::replay_game_checkpoint_for_testing(later.value(), identities, options, executor);
    if (!replayed) std::cerr << what << ": " << replayed.error().message << '\n';
    expect(replayed && replayed.value().session.state_sha256() == game.state_sha256(), "the replay holds the same contested prompt");
    if (workers == 1U) reference = live;
    expect(live == reference, "the contested battle is equal on 1/2/4/8 workers");
}
// CGS-10: a level-one base clears the space structures placed before it, also the last object of the start. The campaign starts, and
// the identity of a cleared structure is never handed out again: not by the start, a load or a replay.
struct ClearedStart {
    const char* what;
    std::vector<eawr::data::galactic::PlacedType> forces;
    std::vector<std::string> heroes;
    bool chained;                    // the space structure brings the base itself
    eawr::sim::EntityId next;        // the first identity the start did not hand out
    eawr::sim::EntityId surviving;   // the one after the highest object that still stands
};
void cleared_start_keeps_its_identities(cp::GameSession& game, const ClearedStart& start, const unsigned workers, std::string& reference) {
    namespace ck = eawr::checkpoint;
    const eawr::platform::ThreadWorkerAdapter executor(workers);
    const auto setup = game.galaxy().setup();
    const auto check = [&](const bool ok, const char* what) {
        if (!ok) std::cerr << start.what << ": " << what << '\n';
        expect(ok, what);
    };
    const auto& objects = setup.production->planets[0].objects;
    check(setup.control->planets[0].starbase.level == 1 && objects.size() == 1 && objects.front().domain == gc::ProductionDomain::ground,
        "the level-one base stands and only the ground structure is left");
    check(game.galaxy().next_entity_id() == start.next, "the start goes on after the last identity it handed out");
    check(setup.first_free_entity_id == (start.next == start.surviving ? 0 : start.next),
        "the setup records the frontier only when the surviving objects do not show it");
    auto survivors = setup; survivors.first_free_entity_id = 0;
    const auto counted = gc::GalacticSession::create(survivors);
    check(counted && counted.value().next_entity_id() == start.surviving, "the surviving objects alone give the expected frontier");
    auto rewound = setup; rewound.first_free_entity_id = start.surviving - 1;
    check(!gc::GalacticSession::create(rewound), "a frontier at a living object is refused");
    const auto recorded = game.record();
    // Setup validation, replay validation and the writer refuse what session creation refuses. The value after the highest object says
    // nothing new, so it is not a second way to write the same start.
    for (const auto bad : {eawr::sim::EntityId{1}, start.surviving - 1, start.surviving, std::numeric_limits<eawr::sim::EntityId>::max()}) {
        auto invalid = recorded; invalid.setup.first_free_entity_id = bad;
        check(!gc::validate_setup(invalid.setup) && !gc::GalacticSession::create(invalid.setup), "setup validation and session creation refuse the frontier");
        check(!gc::validate_replay(invalid) && !gc::write_replay(invalid), "replay validation and the writer refuse the frontier");
    }
    if (setup.first_free_entity_id) {
        // The reader on its own: only the frontier at the end of tag 2 changes. Two valid values show where it is.
        auto later = recorded; ++later.setup.first_free_entity_id;
        const auto good = gc::write_replay(recorded), moved = gc::write_replay(later);
        check(good && moved && good.value().size() == moved.value().size(), "two valid frontiers are written in the same place"); if (!good || !moved) return;
        const auto at = std::mismatch(good.value().begin(), good.value().end(), moved.value().begin()).first - good.value().begin();
        const auto with = [&](const eawr::sim::EntityId value) {
            auto bytes = good.value();
            for (std::size_t i = 0; i < 8; ++i) bytes.at(static_cast<std::size_t>(at) + i) = static_cast<std::uint8_t>(value >> (8 * i));
            return bytes;
        };
        check(with(start.next + 1) == moved.value() && gc::parse_replay(moved.value()), "the reader takes another valid frontier");
        for (const auto bad : {eawr::sim::EntityId{}, start.surviving - 1, start.surviving, std::numeric_limits<eawr::sim::EntityId>::max()})
            check(!gc::parse_replay(with(bad)), "the reader refuses the frontier");
        // An owner saved by a game that never reserved the cleared identity would hand it out again.
        const auto owner = counted ? counted.value().save_checkpoint_state() : game.galaxy().save_checkpoint_state();
        auto target = gc::GalacticSession::create(setup), same = gc::GalacticSession::create(survivors);
        check(owner && target && !target.value().load_checkpoint_state(owner.value()), "an owner below the recorded frontier is not restored");
        check(owner && same && same.value().load_checkpoint_state(owner.value()), "the same owner restores into its own setup");
    }
    const auto bytes = gc::write_replay(recorded);
    check(bool(bytes), "the start is recorded"); if (!bytes) return;
    const auto parsed = gc::parse_replay(bytes.value());
    const auto again = parsed ? gc::write_replay(parsed.value()) : bytes;
    check(parsed && parsed.value().setup.first_free_entity_id == setup.first_free_entity_id && again && again.value() == bytes.value(),
        "a recording gives the same frontier and the same bytes back");
    const auto identities = ck::game_identities(setup);
    const auto saved = ck::save_game_checkpoint(game, identities);
    check(bool(saved), "the start saves"); if (!saved) return;
    auto loaded = ck::load_game_checkpoint(saved.value(), identities, {}, executor);
    if (!loaded) std::cerr << loaded.error().message << '\n';
    check(loaded && loaded.value().session.state_sha256() == game.state_sha256()
        && loaded.value().session.galaxy().next_entity_id() == start.next, "the loaded start has the same frontier");
    if (!loaded) return;
    auto& restored = loaded.value().session;
    // A bought squadron: its order, its fleet, itself and its two craft take the next five identities.
    const gc::GameCommand buy{{0, {1}, 1}, gc::ProductionCommand{1, 11, gc::ProductionAction::buy, gc::ProductionDomain::space, 0, {}}};
    check(game.submit(buy) && restored.submit(buy), "a squadron is bought in both games");
    std::string trail;
    for (int tick = 0; tick < 34; ++tick) {
        const auto live = game.step(executor), again = restored.step(executor);
        if (!live) std::cerr << live.error().message << '\n';
        check(live && again && live.value().state_hash.get() == again.value().state_hash.get(), "the loaded start continues like the uninterrupted one");
        if (!live || !again) return;
        trail += live.value().state_hash.get();
    }
    const auto snapshot = game.galaxy().snapshot();
    check(snapshot->fleets().size() == 1 && snapshot->fleets().front().id == start.next + 1
        && game.galaxy().next_entity_id() == start.next + 5, "the new squadron does not take the identity of the cleared structure");
    const auto later = ck::save_game_checkpoint(game, identities);
    check(bool(later), "the game saves after the purchase"); if (!later) return;
    const auto resumed = ck::load_game_checkpoint(later.value(), identities, {}, executor);
    check(resumed && resumed.value().session.state_sha256() == game.state_sha256(), "the later save loads the same game");
    const auto replayed = ck::replay_game_checkpoint_for_testing(later.value(), identities, {}, executor);
    if (!replayed) std::cerr << replayed.error().message << '\n';
    check(replayed && replayed.value().session.state_sha256() == game.state_sha256(), "the replay from the start ends in the same game");
    if (workers == 1U) reference = trail;
    check(trail == reference, "the cleared start is equal on 1/2/4/8 workers");
}
void root_checkpoint_and_parity(bool positive_planet = false, bool due_heroes = false,
    bool empty_templates = false, bool invalid_transport = false, bool spread_ships = false, bool kept_reinforcement = false,
    const UnitPlacement* placement = nullptr, const bool replaced_start = false, const HeroStart* hero_start = nullptr,
    const ClearedStart* cleared = nullptr) {
    const bool three_planets = due_heroes || kept_reinforcement || placement;
    Fixture fixture;
    if (replaced_start) {
        fixture.source(13).base_level = 1;
        fixture.source(13).additional_creation_type = "Ship"; fixture.source(7).additional_creation_type = "Squadron";
    }
    if (hero_start) {
        fixture.source(13).base_level = 1;
        for (const auto& [type, additional] : hero_start->additional) fixture.source(type).additional_creation_type = additional;
        for (const auto& [type, behavior] : hero_start->behaviors) fixture.source(type).behavior.push_back(behavior);
        fixture.source(11).squadron_units = hero_start->squadron;
    }
    if (kept_reinforcement) { fixture.source(13).base_level = 1; fixture.source(14).additional_creation_type = "Starbase"; }
    if (cleared) fixture.source(13).base_level = 1;
    if (cleared && cleared->chained) fixture.source(14).additional_creation_type = "Starbase";
    if (empty_templates) { fixture.source(10).company_units.clear(); fixture.source(11).squadron_units.clear(); }
    fixture.source(10).population_value = f(3); fixture.source(11).population_value = f(2);
    for (const auto id : {10U, 11U}) {
        fixture.source(id).build_cost_credits = f(1); fixture.source(id).build_time_seconds = f(1);
    }
    eawr::data::galactic::GalacticData data;
    for (const auto& name : {"REBEL", "EMPIRE", "NEUTRAL"}) {
        eawr::data::galactic::Faction faction; faction.name = name;
        faction.is_neutral = std::string_view(name) == "NEUTRAL"; data.factions.push_back(faction);
    }
    eawr::data::galactic::Planet planet; planet.name = "A"; planet.behaviors = {"PLANET"};
    if (replaced_start || (hero_start && hero_start->production)) planet.behaviors.push_back("PRODUCTION");
    planet.galactic_position = eawr::data::galactic::Position{f(0), f(0), f(0)}; planet.planet_credit_value = f(10);
    planet.population_value = positive_planet ? 4 : 0;
    data.planets.push_back(planet);
    data.constants = {{"MaximumFleetMovementDistance", "10", f(10)}, {"Fiscal_Cycle_Time_In_Secs", "45", f(45)},
        {"Credit_Cap_Per_Planet", "100", f(100)}};
    eawr::data::galactic::Campaign campaign; campaign.name = "Fixture"; campaign.planets = {"A"}; campaign.locations = {"A"};
    campaign.starting_forces = {{"REBEL", "A", "GroundStructure"}, {"REBEL", "A", "Starbase"},
        {"REBEL", "A", "Company"}, {"REBEL", "A", "Squadron"}, {"REBEL", "A", "Ship"}};
    // A start with several fleets at one planet (no nested forces, so the nested-allocation contracts stay as they are). The ground
    // structure makes the planet the player's: a story unit goes to a planet its owner holds (WST-40).
    if (spread_ships) campaign.starting_forces = {{"REBEL", "A", "GroundStructure"}, {"REBEL", "A", "Ship"},
        {"REBEL", "A", "Ship"}, {"REBEL", "A", "Ship"}};
    if (cleared) {
        campaign.starting_forces = cleared->forces;
        campaign.home_locations = {{"REBEL", "A"}};
        data.factions[0].multiplayer_campaign_heroes = cleared->heroes;
    }
    if (replaced_start) {
        campaign.starting_forces = {{"REBEL", "A", "SpaceStructure"}, {"REBEL", "A", "Starbase"},
            {"REBEL", "A", "GroundStructure"}, {"REBEL", "A", "Starbase"}};
        campaign.home_locations = {{"REBEL", "A"}};
        data.factions[0].multiplayer_campaign_heroes = {"Company"};
    }
    if (hero_start) {
        campaign.starting_forces = hero_start->forces;
        campaign.home_locations = {{"REBEL", "A"}};
        data.factions[0].multiplayer_campaign_heroes = hero_start->heroes;
    }
    if (three_planets) {
        data.planets[0].galactic_position = eawr::data::galactic::Position{f(20), {}, {}};
        auto near = data.planets[0]; near.name = "B"; near.galactic_position = eawr::data::galactic::Position{f(2), {}, {}};
        auto lost = data.planets[0]; lost.name = "C"; lost.galactic_position = eawr::data::galactic::Position{};
        data.planets.push_back(near); data.planets.push_back(lost);
        campaign.planets = campaign.locations = {"A", "B", "C"};
        campaign.starting_forces = {{"REBEL", "A", "GroundStructure"}, {"REBEL", "B", "GroundStructure"},
            {"EMPIRE", "C", "GroundStructure"}};
        if (kept_reinforcement) campaign.starting_forces = {{"REBEL", "A", "Ship"}, {"EMPIRE", "C", "Ship"}};
        if (placement) campaign.starting_forces = placement->forces;
    }
    campaign.starting_credits = {{"REBEL", 10}};
    data.campaigns.push_back(campaign);
    cp::CampaignSetupOptions options; options.seed = 42; options.types = fixture.inputs.bindings;
    options.players = {{{1, 1, 0}, "REBEL", true}, {{2, 2, 0}, "EMPIRE", true}, {{3, 3, 0}, "NEUTRAL", true}};
    options.seats = {{gc::SeatId{1}, 1, gc::SeatKind::human, 0, true, 1}, {gc::SeatId{2}, 2, gc::SeatKind::ai, 1, true, 0}};
    options.fiscal_players = std::vector<gc::FiscalPlayer>{{1, true, f(1)}, {2, true, f(1)}, {3, false, f(1)}};
    if (replaced_start || hero_start || (cleared && !cleared->heroes.empty())) options.rules_flavour = cp::CampaignRulesFlavour::multiplayer;
    const auto planned = cp::plan_campaign_setup(data, fixture.inputs.types, "Fixture", options);
    expect(bool(planned), "nested starting fixture plans"); if (!planned) return;
    auto& context = fixture.context;
    context.control.change_seconds = f(7); context.control.planets[0].type = 100;
    context.control.planets[0].retains_residual = true;
    context.movement.mode_modifier = f(1);
    context.movement.planets = {{1, f(0), false}}; // explicit synthetic geometry
    for (gc::PlayerId id : {1U, 2U, 3U}) {
        context.control.players.push_back({id, id == 3, id != 3, id});
        context.movement.players.push_back({id, f(1), f(0), false});
        context.movement.access.push_back({id, 1, true, false}); // explicit fixture admission
        context.census.players.push_back({id, 100, false, {}});
        gc::ProductionPlayer producer; producer.player = id; producer.human = id == 1;
        producer.pay_as_you_go = id != 1; producer.uses_population_cap = id == 1;
        context.production.players.push_back(producer);
    }
    context.production.maximum_human_queue = 5;
    if (three_planets) context.production.planets.reserve(3);
    auto& producer = context.production.planets[0]; producer.enabled = true; producer.surface_accessible = true;
    producer.maximum_space_level = 5; producer.maximum_ground_forces = 2;
    for (const auto& binding : fixture.inputs.bindings) {
        const auto& source = fixture.source(binding.id);
        gc::MovementType movement; movement.type = binding.id; movement.hyperspace_speed = f(2);
        movement.hyperspace_eligible = binding.id == 7 || binding.id == 9;
        movement.transport = binding.id == 9; movement.squadron = binding.id == 11; movement.fleet_container = binding.id == 16;
        context.movement.types.push_back(movement);
        context.control.types.push_back({binding.id, static_cast<std::uint8_t>(binding.id == 7 ? 1 : 0), false, binding.id == 8});
        context.control.ground_capability_types.push_back({binding.id, binding.id == 8 ? f(1) : f(0), binding.id == 9, false});
        auto original = cp::prepare_census_type(source, binding.id, fixture.inputs.bindings);
        expect(bool(original), "fixture binds original census types"); if (!original) return;
        context.census.types.push_back(original.value());
    }
    if (invalid_transport) context.movement.types[2].transport = false;
    context.census.types.push_back({100, positive_planet ? f(4) : f(0), 0});
    context.location_originals.push_back({1, 100, 0, 1, 0, false, false, 0, 0, gc::ActorCombatRole::unavailable, {}, {}});
    if (three_planets) for (const gc::PlanetId id : {2ULL, 3ULL}) {
        auto control = context.control.planets[0]; control.planet = id; context.control.planets.push_back(control);
        auto production = context.production.planets[0]; production.planet = id; context.production.planets.push_back(production);
        context.movement.planets.push_back({id, f(0), false});
        for (gc::PlayerId owner : {1U, 2U, 3U}) context.movement.access.push_back({owner, id, true, false});
        context.location_originals.push_back({id, 100, 0, id, 0, false, false, 0, 0, gc::ActorCombatRole::unavailable, {}, {}});
    }
    if (three_planets) std::sort(context.movement.access.begin(), context.movement.access.end(), [](const auto& a, const auto& b) {
        return std::pair{a.player, a.planet} < std::pair{b.player, b.planet};
    });
    for (const auto id : {10U, 11U}) {
        gc::ProductionOffer offer; offer.type = id; offer.affiliated = offer.direct_build_allowed = true;
        offer.domain = id == 10 ? gc::ProductionDomain::ground : gc::ProductionDomain::space;
        offer.population = *fixture.source(id).population_value;
        offer.price = *fixture.source(id).build_cost_credits; offer.seconds = *fixture.source(id).build_time_seconds;
        producer.offers.push_back(offer);
    }
    cp::CampaignSetupServices services;
    services.stock_starting_forces = std::make_shared<const cp::StartingForceInputs>(fixture.inputs);
    services.placement_context = [context](const auto&) { return eawr::core::Result<cp::CampaignPlacementContext>::success(context); };
    services.location = [](const auto&) { return eawr::core::Result<void>::success(); };
    services.home = [](const auto&) { return eawr::core::Result<void>::success(); };
    if (hero_start) services.home_has_production = [&](const auto) { return eawr::core::Result<bool>::success(hero_start->production); };
    if (hero_start && hero_start->budget) services.object_budget = hero_start->budget;
    services.credit_cap = [](const auto&, const auto&) { return eawr::core::Result<Fixed>::success(f(100)); };
    services.assign_tech = [](const auto& tech, const auto&) { return eawr::core::Result<std::int64_t>::success(tech.requested_current); };
    if (!three_planets && !empty_templates && !invalid_transport && !spread_ships && !replaced_start && !hero_start && !cleared) {
        // #10254: a refused income source names the object type, so a player's log says which mod object to look at.
        auto bad = services;
        bad.income = [](const auto&, const gc::GalacticSetup& staged) {
            gc::IncomeSetup income;
            gc::EconomicType ship; ship.type = 7; income.types.push_back(ship);
            for (const auto& row : staged.planets) { gc::EconomicPlanet at; at.planet = row.id; income.planets.push_back(at); }
            income.sources.push_back({999999, 7, staged.planets.front().id, 1, false, true});
            return eawr::core::Result<gc::IncomeSetup>::success(std::move(income));
        };
        const auto refused = cp::CampaignRoot::create(planned.value(), bad);
        expect(!refused && refused.error().message.find("(source 999999 type 7 " + fixture.inputs.bindings.front().original_type) != std::string::npos,
            "a campaign refused for an income source names the object type");
        if (!refused) std::cout << refused.error().message << '\n';
        // A planet's type is not one of the plan's bindings; it takes the planet's own name.
        auto bad_planet = services;
        bad_planet.income = [](const auto&, const gc::GalacticSetup& staged) {
            gc::IncomeSetup income;
            gc::EconomicType world; world.type = 100;
            world.gambling = gc::GamblingIncomeAbility{}; world.gambling->chance = f(2);
            income.types.push_back(world);
            for (const auto& row : staged.planets) { gc::EconomicPlanet at; at.planet = row.id; income.planets.push_back(at); }
            return eawr::core::Result<gc::IncomeSetup>::success(std::move(income));
        };
        const auto refused_planet = cp::CampaignRoot::create(planned.value(), bad_planet);
        expect(!refused_planet && refused_planet.error().message.find("(type 100 A: gambling values out of range)") != std::string::npos,
            "a campaign refused for a planet's income ability names the planet");
        if (!refused_planet) std::cout << refused_planet.error().message << '\n';
        // A setup that also breaks an earlier rule keeps that rule's error: the income one does not replace it.
        auto queue = context; queue.production.technology_types = {{1, 0, false, false, {}}, {1, 0, false, false, {}}};
        const auto with_bad_production = [&](auto broken) {
            broken.placement_context = [queue](const auto&) { return eawr::core::Result<cp::CampaignPlacementContext>::success(queue); };
            return broken;
        };
        const auto production_only = cp::CampaignRoot::create(planned.value(), with_bad_production(services));
        const auto both = cp::CampaignRoot::create(planned.value(), with_bad_production(bad));
        if (!both) std::cout << both.error().message << '\n';
        expect(!production_only && !both && production_only.error().message.find("technology registry requires") != std::string::npos
            && both.error().message == production_only.error().message, "an earlier setup error is reported before the income error");
    }
    std::vector<std::string> reference, continuation_reference; std::string slot_reference, slot_trail, shell_state, relink_battle, reward_numbers, orbit_links, constructions;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto root = cp::CampaignRoot::create(planned.value(), services);
        if (!root) std::cerr << root.error().message << '\n';
        expect(bool(root), "stock allocator creates full persistent CampaignRoot"); if (!root) return;
        if (cleared) { cleared_start_keeps_its_identities(*root.value().game(), *cleared, workers, slot_trail); continue; }
        const auto& setup = root.value().game()->galaxy().setup();
        // #11279: several starting fleets at one planet all stand in the first slot, identically on 1/2/4/8 workers.
        {
            std::string slots;
            for (const auto& fleet : setup.fleets) slots += std::to_string(fleet.id) + ":" + std::to_string(fleet.orbit) + ":"
                + std::to_string(fleet.orbit_slot) + ";";
            if (workers == 1U) slot_reference = slots;
            expect(slots == slot_reference, "starting fleet slots are equal on 1/2/4/8 workers");
            if (spread_ships) {
                std::set<std::uint8_t> used;
                for (const auto& fleet : setup.fleets) if (fleet.owner == 1 && fleet.orbit == 1) used.insert(fleet.orbit_slot);
                expect(setup.fleets.size() == 3 && used == std::set<std::uint8_t>({0}), "three starting fleets at one planet share the first slot");
                story_units_relink_the_first_fleet(setup, planned.value(), data, workers, slot_trail);
                story_relink_starts_the_battle(setup, planned.value(), data, workers, relink_battle);
                story_reward_numbers_read_like_the_original(setup, planned.value(), data, workers, reward_numbers);
                story_hears_every_orbit_link(setup, planned.value(), data, workers, orbit_links);
                story_hears_its_reward_units(setup, planned.value(), data, workers, constructions);
                continue;
            }
        }
        if (replaced_start) {
            story_hears_replaced_and_additional_creations(setup, planned.value(), data, workers, constructions);
            continue;
        }
        if (hero_start && hero_start->cleared_chain) {
            a_cleared_chain_leaves_no_record(setup, planned.value(), data, services.stock_starting_forces, workers, constructions);
            continue;
        }
        if (hero_start) {
            story_hears_the_multiplayer_heroes(setup, planned.value(), data, *hero_start, workers, constructions);
            continue;
        }
        if (!three_planets && !empty_templates && !invalid_transport)
            story_hears_the_starting_forces(setup, planned.value(), data, workers, constructions);
        if (placement) {
            story_unit_takes_a_safe_orbit(setup, planned.value(), data, *placement, workers, slot_trail);
            if (placement->battle) contested_story_unit_starts_its_battle(setup, planned.value(), data, placement->what, workers, relink_battle);
            continue;
        }
        if (invalid_transport) {
            const auto notes = root.value().load_notes();
            expect(std::any_of(notes.begin(), notes.end(), [](const auto& note) {
                return note.code == "EAWR-LOAD-1300" && note.action == eawr::core::LoadAction::skipped_object;
            }), "invalid transport produces a load note");
            const auto& census = setup.census->types;
            const auto company = std::find_if(census.begin(), census.end(), [](const auto& row) { return row.type == 10; });
            expect(company != census.end() && !company->company && !company->transport,
                "invalid company is removed from the census construction binding");
            const auto& nested = *setup.production->nested_creation;
            const auto row = std::find_if(nested.types.begin(), nested.types.end(), [](const auto& value) { return value.type == 10; });
            const auto squadron = std::find_if(nested.types.begin(), nested.types.end(), [](const auto& value) { return value.type == 11; });
            expect(row != nested.types.end() && row->role == gc::NestedCreationRole::other
                && squadron != nested.types.end() && squadron->role == gc::NestedCreationRole::squadron && squadron->members.size() == 2,
                "invalid company is omitted while a valid composite remains intact");
            const auto& offers = setup.production->planets.front().offers;
            expect(!offers[0].direct_build_allowed && offers[1].direct_build_allowed,
                "only the unusable company offer is disabled");
            auto& game = *root.value().game();
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            const gc::GalacticSession::NativeProductionRequest request{1, 1, 10, {}};
            auto world = gc::GalacticSession::create(setup);
            expect(bool(world), "omitted company setup creates a direct-construction owner");
            if (!world) return;
            const auto frontier = world.value().next_entity_id();
            auto placed = world.value().place_due_hero(request, cp::stock_native_force_builder(services.stock_starting_forces, request), executor);
            expect(placed && !placed.value().primary && world.value().next_entity_id() == frontier,
                "direct construction of an omitted company safely produces no actors");
            auto shadow = world.value().begin_native_actions(1);
            expect(bool(shadow), "native action shadow opens for an omitted company");
            if (shadow) {
                auto made = shadow.value().create_force(request, cp::stock_native_force_shadow_builder(services.stock_starting_forces, request), executor);
                expect(made && made.value().empty() && shadow.value().next_entity_id() == frontier,
                    "shadow construction of an omitted company safely produces no actors");
            }
            const auto stepped = game.step(executor);
            expect(bool(stepped), "campaign with unusable company transport advances");
            if (stepped) {
                const auto hash = game.state_sha256();
                if (reference.empty()) reference.push_back(hash);
                else expect(hash == reference.front(), "unusable company continuation is deterministic across workers");
            }
            continue;
        }
        if (empty_templates) {
            const auto notes = root.value().load_notes();
            expect(std::count_if(notes.begin(), notes.end(), [](const auto& note) {
                return note.code == "EAWR-LOAD-1032" && note.action == eawr::core::LoadAction::skipped_object;
            }) == 1, "only the empty squadron emits a skipped-object note");
            const auto& nested = *setup.production->nested_creation;
            const auto company = std::find_if(nested.types.begin(), nested.types.end(),
                [](const auto& value) { return value.type == 10; });
            const auto squadron = std::find_if(nested.types.begin(), nested.types.end(),
                [](const auto& value) { return value.type == 11; });
            expect(company != nested.types.end() && company->role == gc::NestedCreationRole::company && company->members.empty(),
                "CGS-31: a company without members keeps its transport template");
            expect(squadron != nested.types.end() && squadron->role == gc::NestedCreationRole::other,
                "empty squadron template is omitted before production validation");
            const auto& offers = setup.production->planets.front().offers;
            expect(offers[0].direct_build_allowed && !offers[1].direct_build_allowed, "only the empty squadron cannot be produced");
            // CGS-31 at the campaign start: the transport lands, carries nothing and keeps the company as its original.
            const auto& objects = setup.census->objects;
            const auto carried = std::find_if(objects.begin(), objects.end(),
                [](const auto& row) { return row.original_type == 10; });
            expect(carried != objects.end() && carried->current_type == 9
                && setup.control->planets.front().landed.size() == 1, "CGS-31: the start lands the empty company's transport");
            if (carried != objects.end()) {
                const auto& contents = setup.movement->contents;
                const auto row = std::find_if(contents.begin(), contents.end(),
                    [&](const auto& value) { return value.container == carried->id; });
                expect(row != contents.end() && row->children.empty(), "CGS-31: the transport has an empty cargo row");
            }
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            // CGS-31: a save with the empty company on its planet loads and continues like the uninterrupted game.
            {
                auto game = cp::GameSession::create(setup); expect(bool(game), "a start with an empty company creates a game");
                if (!game) return;
                const auto ids = eawr::checkpoint::game_identities(setup);
                const auto saved = eawr::checkpoint::save_game_checkpoint(game.value(), ids);
                expect(bool(saved), "CGS-31: a game with an empty company saves"); if (!saved) return;
                auto loaded = eawr::checkpoint::load_game_checkpoint(saved.value(), ids, {}, executor);
                if (!loaded) std::cerr << loaded.error().message << '\n';
                expect(bool(loaded), "CGS-31: a game with an empty company loads"); if (!loaded) return;
                const auto a = game.value().step(executor), b = loaded.value().session.step(executor);
                expect(a && b && a.value().state_hash.get() == b.value().state_hash.get(),
                    "CGS-31: the loaded game continues like the uninterrupted one");
            }
            // CGS-31 spawned by script or a finished build: the same creation, equal on every worker count.
            auto world = gc::GalacticSession::create(setup);
            expect(bool(world), "a start with an empty company creates a session");
            if (world) {
                const gc::GalacticSession::NativeProductionRequest request{1, 1, 10, {}};
                const auto frontier = world.value().next_entity_id();
                auto placed = world.value().place_due_hero(request,
                    cp::stock_native_force_builder(services.stock_starting_forces, request), executor);
                expect(placed && placed.value().primary == frontier && world.value().next_entity_id() == frontier + 1,
                    "CGS-31: a spawned empty company is one transport");
                const auto state = world.value().canonical_state_bytes();
                if (shell_state.empty()) shell_state.assign(state.begin(), state.end());
                else expect(shell_state == std::string(state.begin(), state.end()),
                    "CGS-31: spawned state is equal on 1/2/4/8 workers");
            }
            auto stepped = root.value().game()->step(executor);
            expect(bool(stepped), "campaign with empty templates advances");
            if (stepped) {
                const auto hash = root.value().game()->state_sha256();
                if (reference.empty()) reference.push_back(hash);
                else expect(hash == reference.front(), "empty-template continuation is deterministic across workers");
            }
            continue;
        }
        if (kept_reinforcement) {
            // TL-20 with a real galaxy: each story reinforcement is a galactic object of its type for its owner at the battle's
            // planet from the moment its creation runs, made by the stock spawner (the due-hero constructor, as the live campaign
            // binds it). After the battle the temporary one is gone, so is a kept one whose unit fell, and a kept one that stands
            // stays.
            if (workers != 1U) continue;
            namespace tactical = eawr::sim::tactical;
            auto created = cp::GameSession::create(setup);
            expect(bool(created), "the kept-reinforcement owner constructs"); if (!created) return;
            auto game = std::move(created).value();
            expect(bool(cp::bind_stock_hero_returns(game, services.stock_starting_forces)), "the stock placement service binds");
            const auto& fleets = setup.fleets;
            const auto ours = std::find_if(fleets.begin(), fleets.end(), [](const auto& row) { return row.owner == 1; });
            const auto theirs = std::find_if(fleets.begin(), fleets.end(), [](const auto& row) { return row.owner == 2; });
            expect(ours != fleets.end() && theirs != fleets.end(), "both sides start with a fleet");
            if (ours == fleets.end() || theirs == fleets.end()) return;
            cp::ConflictRecord conflict;
            conflict.id = game.galaxy().next_entity_id(); conflict.planet = ours->orbit; conflict.invader = 1; conflict.defender = 2;
            conflict.tactical.content_identity = setup.content_identity; conflict.tactical.first_free_entity_id = conflict.id + 20;
            conflict.tactical.story = tactical::StoryBattleSetup{}; // a story battle: its creations are reinforcements
            constexpr gc::PlayerId stranger = 4; // a player of the battle the campaign does not have
            conflict.tactical.players = {{1, 1, 1, 1}, {2, 2, 2, 1}, {stranger, 4, 1, 1}};
            for (const auto& fleet : {*ours, *theirs}) {
                const auto member = fleet.members.front();
                conflict.forces.push_back({member.id, member.type, fleet.owner, fleet.id});
                tactical::UnitState unit; unit.entity_id = member.id; unit.type_id = member.type; unit.owner = fleet.owner;
                conflict.tactical.units.push_back(unit);
            }
            for (const auto& seat : setup.seats) conflict.seats.push_back({seat.seat_id, seat.player});
            tactical::TacticalContent content;
            tactical::DurabilityProfile hull; hull.type_id = 7; hull.max_hull = f(100); content.durability.profiles.push_back(hull);
            content.victory.condition = tactical::VictoryCondition::all_enemy_units_destroyed;
            content.victory.contenders = {1, 2}; content.victory.controlled_players = {1, 2};
            content.victory.humans = {1}; content.victory.countdown_frames = 2; content.victory.relevant_types = {7};
            content.economy.players = {{1, {}, 0, true}, {2, {}, 0, true}};
            constexpr gc::TypeId unbound = 4242; // a type the stock builder has no original for: it refuses the placement
            constexpr gc::TypeId station = 13; // a star base: its placement raises the planet's level and makes no object
            constexpr gc::TypeId cleared = 14; // a space structure that its own additional base clears again (#12963)
            content.economy.footprints = {tactical::FootprintProfile{7, std::nullopt, Fixed{}}, tactical::FootprintProfile{station, std::nullopt, Fixed{}},
                tactical::FootprintProfile{cleared, std::nullopt, Fixed{}},
                tactical::FootprintProfile{unbound, std::nullopt, Fixed{}}};
            const auto layer = [&](tactical::PlayerCommand command) {
                tactical::TacticalReplay replay; replay.setup.players = conflict.tactical.players;
                replay.final_tick_count = 1; replay.commands.push_back(std::move(command));
                const auto bytes = tactical::write_replay(replay).value();
                const auto header = static_cast<std::size_t>(bytes[10]) | (static_cast<std::size_t>(bytes[11]) << 8U);
                const auto start = header + replay.setup.players.size() * 24 + 4;
                return gc::TacticalLayerCommand{conflict.id, bytes[start + 20],
                    std::vector<std::uint8_t>(bytes.begin() + static_cast<std::ptrdiff_t>(start), bytes.end())};
            };
            const auto reinforce = [&](std::uint64_t slot, bool kept, gc::TypeId type = 7, gc::PlayerId owner = 1) {
                return layer({{0, 1, 1}, {}, tactical::ScriptCreateObjectPayload{type, owner, {},
                    tactical::script_creation_namespace | (slot << tactical::script_reference_member_bits),
                    tactical::script_creation_reinforcement | (kept ? tactical::script_creation_kept : 0U)}});
            };
            const auto ships_at = [&](gc::PlanetId planet) {
                std::size_t count = 0;
                for (const auto& fleet : game.galaxy().snapshot()->fleets()) if (fleet.owner == 1 && fleet.orbit == planet)
                    count += static_cast<std::size_t>(std::count_if(fleet.members.begin(), fleet.members.end(),
                        [](const auto& member) { return member.type == 7; }));
                return count;
            };
            const auto before = ships_at(conflict.planet);
            const eawr::sim::InlineExecutor serial;
            const auto staged_battle = game.stage_battle(conflict, content, cp::ScriptRequirement::none);
            if (!staged_battle) std::cerr << staged_battle.error().message << '\n';
            expect(bool(staged_battle), "the battle stages"); if (!staged_battle) return;
            (void)game.step(serial);
            expect(bool(game.submit({{2, {1}, 1}, reinforce(1, false)})) && bool(game.submit({{2, {1}, 2}, reinforce(2, true)}))
                && bool(game.submit({{2, {1}, 3}, reinforce(3, true)})) && bool(game.submit({{2, {1}, 4}, reinforce(4, true)}))
                && bool(game.submit({{2, {1}, 5}, reinforce(5, true, unbound)})) && bool(game.submit({{2, {1}, 6}, reinforce(6, false, station)}))
                && bool(game.submit({{2, {1}, 7}, reinforce(7, true, station)})) && bool(game.submit({{2, {1}, 8}, reinforce(8, true, 7, stranger)}))
                && bool(game.submit({{2, {1}, 9}, reinforce(9, true, cleared)})),
                "the script's reinforcements submit");
            const auto block = [](std::uint64_t slot) {
                return tactical::script_creation_namespace | (slot << tactical::script_reference_member_bits);
            };
            // The script polls the first three; the fourth, whose block it dropped, waits until the battle ends.
            expect(bool(game.submit({{2, {1}, 10}, layer({{0, 1, 1}, {block(1), block(2), block(3)}, tactical::ScriptPollCreationsPayload{}})})),
                "the script's poll submits");
            std::vector<std::string> warnings;
            const auto collect = [&](const auto& tick) {
                for (const auto& line : tick.diagnostics) if (line.code == "EAWR-RETURN-0001") warnings.push_back(line.message);
            };
            while (game.completed_tick() < 4) {
                auto tick = game.step(serial);
                if (!tick) { std::cerr << tick.error().message << '\n'; expect(false, "a refused stock placement does not stop the battle"); return; }
                collect(tick.value());
            }
            expect(game.battle() != nullptr && ships_at(conflict.planet) == before + 4,
                "TL-20: every reinforcement is a galactic ship at the battle's planet while the battle runs");
            const auto station_level = [&](const cp::GameSession& session) {
                const auto snapshot = session.galaxy().snapshot();
                for (const auto& row : snapshot->control()->planets) if (row.planet == conflict.planet) return static_cast<int>(row.starbase.level);
                return -1;
            };
            expect(station_level(game) == 0, "#9627: a star base type, which has no galactic object, leaves the planet's level alone");
            {
                const auto identities = eawr::checkpoint::game_identities(setup);
                eawr::checkpoint::GameLoadOptions load; load.script_requirement = cp::ScriptRequirement::none;
                load.content = [content](const auto&) { return eawr::core::Result<tactical::TacticalContent>::success(content); };
                load.configure_session = [inputs = services.stock_starting_forces](cp::GameSession& fresh) { return cp::bind_stock_hero_returns(fresh, inputs); };
                const auto saved = eawr::checkpoint::save_game_checkpoint(game, identities);
                if (!saved) std::cerr << saved.error().message << '\n';
                expect(bool(saved), "the reinforced battle saves"); if (!saved) return;
                const auto loaded = eawr::checkpoint::load_game_checkpoint(saved.value(), identities, load, serial);
                if (!loaded) std::cerr << loaded.error().message << '\n';
                expect(loaded && station_level(loaded.value().session) == 0 && loaded.value().session.state_sha256() == game.state_sha256(),
                    "#9627: a battle saved after refused reinforcements restores the same galaxy");
            }
            std::optional<eawr::sim::EntityId> doomed; // the third reinforcement's unit
            const auto third = block(3);
            if (game.battle()) expect(game.battle()->waiting_creation_owner(block(4)) == 1 && !game.battle()->waiting_creation_owner(third),
                "TL-20: only the reinforcement no script polls still waits");
            if (game.battle()) for (const auto& [identity, unit] : game.battle()->script_references())
                if (identity >= third && identity < third + tactical::script_reference_member_limit) doomed = unit;
            expect(doomed.has_value(), "the third reinforcement stands in the battle"); if (!doomed) return;
            expect(bool(game.submit({{5, {1}, 11}, layer({{0, 1, 1}, {*doomed}, tactical::DamagePayload{f(1000)}})}))
                && bool(game.submit({{8, {1}, 12}, layer({{0, 1, 1}, {theirs->members.front().id}, tactical::DamagePayload{f(1000)}})})),
                "the shots submit");
            std::optional<cp::BattleResult> result;
            while (game.completed_tick() < 20) {
                auto tick = game.step(serial);
                if (!tick) { std::cerr << tick.error().message << '\n'; expect(false, "the reinforced battle steps"); return; }
                if (tick.value().result) result = tick.value().result;
                collect(tick.value());
            }
            expect(result && result->winner == 1, "the reinforced battle returns a win for the invader");
            const auto warns = [&](std::size_t at, std::string_view subject, std::string_view reason) {
                return at < warnings.size() && warnings[at].find(subject) != std::string::npos && warnings[at].find(reason) != std::string::npos;
            };
            for (const auto& line : warnings) std::cout << line << '\n';
            expect(warnings.size() == 4 && warns(0, "type 4242", "unbound") && warns(1, "type 13", "no galactic object of its own")
                && warns(2, "for player 4", "no such type, planet or player") && warns(3, "type 14", "no galactic object of its own"),
                "#9627: each kept reinforcement the stock spawner refuses warns with its own reason, and only those do");
            expect(ships_at(conflict.planet) == before + 2,
                "TL-20: after the battle the kept reinforcements that stand or never arrived are galactic ships; the temporary and the fallen ones are gone");
            continue;
        }
        if (due_heroes) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto& game = *root.value().game();
            auto inputs = services.stock_starting_forces;
            story_hears_the_returning_heroes(setup, planned.value(), data, inputs, workers, constructions);
            cp::TacticalReturnState pending;
            pending.heroes = {{901, 7, 0, 1, 2, 3, 1}, {902, 10, 12, 1, 2, 3, 1},
                {903, 11, 0, 1, 2, 3, 1}, {904, 10, 12, 1, 2, 3, 1}, {905, 10, 12, 1, 2, 3, 1}};
            expect(bool(cp::bind_stock_hero_returns(game, inputs)), "stock due owner binds to the live campaign");
            expect(bool(game.restore_return_state(cp::encode_tactical_return_state(pending))), "fixture schedules due records");
            const auto identities = eawr::checkpoint::game_identities(setup);
            eawr::checkpoint::GameLoadOptions load;
            // Fixture scheduling is replayed by its owner; retail schedules come from recorded defeat.
            load.configure_session = [inputs, pending](cp::GameSession& fresh) {
                if (auto bound = cp::bind_stock_hero_returns(fresh, inputs); !bound) return bound;
                return fresh.restore_return_state(cp::encode_tactical_return_state(pending));
            };
            representation_continuation_contracts(setup, inputs, pending, load, executor, continuation_reference);
            const auto saved = eawr::checkpoint::save_game_checkpoint(game, identities);
            expect(bool(saved), "pending due heroes save before their deadline"); if (!saved) return;
            auto loaded = eawr::checkpoint::load_game_checkpoint(saved.value(), identities, load, executor);
            if (!loaded) std::cerr << loaded.error().message << '\n';
            expect(bool(loaded), "fresh checkpoint owner rebinds stock due placement"); if (!loaded) return;
            std::vector<std::string> hashes;
            for (unsigned tick = 0; tick < 4; ++tick) {
                game.scramble_storage_for_testing(); loaded.value().session.scramble_storage_for_testing();
                auto stepped = game.step(executor); auto restored = loaded.value().session.step(executor);
                if (!stepped) std::cerr << stepped.error().message << '\n';
                if (!restored) std::cerr << restored.error().message << '\n';
                expect(stepped && restored, "live due production commits succeed"); if (!stepped || !restored) return;
                expect(stepped.value().state_hash.get() == restored.value().state_hash.get(), "pending due checkpoint continuation equals live control");
                hashes.push_back(stepped.value().state_hash.get());
            }
            const auto snapshot = game.galaxy().snapshot();
            expect(game.return_state().heroes.empty() && snapshot->fleets().size() == 2,
                "ordinary, company and squadron heroes consume only successful primary placement");
            expect(snapshot->fleets().front().orbit == 2 && snapshot->fleets().front().members.front().type == 7
                && snapshot->fleets().front().motion.position == eawr::sim::math::Vec3{f(20), f(10), {}}
                && snapshot->fleets().front().motion.facing == eawr::sim::math::Vec3{{}, f(1), {}},
                "lost-planet hero enters orbit beside the nearest owned planet");
            expect(snapshot->control()->planets[1].landed.size() == 2
                && snapshot->movement()->contents.size() == 3
                && snapshot->movement()->contents.front().children.size() == 2
                && snapshot->fleets().back().members.front().type == 11
                && snapshot->movement()->contents.back().children.size() == 2,
                "nearest backing site receives two companies; third cancels against newly committed exact-original census");
            const auto frontier = game.galaxy().next_entity_id();
            auto after = eawr::checkpoint::save_game_checkpoint(game, identities);
            expect(bool(after), "placed hero trees save after success"); if (!after) return;
            auto resumed = eawr::checkpoint::load_game_checkpoint(after.value(), identities, load, executor);
            if (!resumed) std::cerr << resumed.error().message << '\n';
            expect(resumed && resumed.value().session.state_sha256() == game.state_sha256(), "placed trees restore with primary record erased");
            if (!resumed) return;
            auto next = game.step(executor); auto restored_next = resumed.value().session.step(executor);
            expect(next && restored_next && next.value().state_hash.get() == restored_next.value().state_hash.get()
                && game.galaxy().next_entity_id() == frontier, "restored success never creates a second hero");
            // Direct creation may commit an additional result while reporting a null primary.
            auto extra_world = gc::GalacticSession::create(setup);
            expect(bool(extra_world), "secondary-only placement gets a separate persistent owner"); if (!extra_world) return;
            auto chain_inputs = std::make_shared<cp::StartingForceInputs>(*inputs);
            chain_inputs->types.types[6].additional_creation_type = "Ship"; // authored Starbase row
            const gc::GalacticSession::NativeProductionRequest extra_request{1, 2, 13, {}};
            auto secondary = extra_world.value().place_due_hero(extra_request, cp::stock_native_force_builder(chain_inputs, extra_request), executor);
            if (!secondary) std::cerr << secondary.error().message << '\n';
            expect(secondary && secondary.value().primary == 0 && secondary.value().objects.size() == 2
                && extra_world.value().snapshot()->fleets().size() == 1, "secondary tree commits without claiming primary success");
            // WGEP-84: a creation outside a reward (a script's Spawn_Unit) tells its additional creation in the same order.
            auto told_world = gc::GalacticSession::create(setup);
            expect(bool(told_world), "the announced placement gets its own owner"); if (!told_world) return;
            std::string told;
            told_world.value().set_fleet_story_handler([&](const auto&) { told += "link;"; return eawr::core::Result<void>::success(); });
            told_world.value().set_construct_story_handler([&](const auto& notice) {
                told += (notice.kind == gc::GalacticSession::ConstructStoryNotice::Kind::built ? "built " : "level ") + std::to_string(notice.type) + ";";
                return eawr::core::Result<void>::success();
            });
            const auto chained = cp::stock_native_force_builder(chain_inputs, extra_request);
            const auto announced = told_world.value().place_due_hero(extra_request, [&](const gc::GalacticSnapshot& view, const eawr::sim::EntityId first) {
                auto made = chained(view, first);
                if (made) made.value().announce_construction = true;
                return made;
            }, executor);
            if (told != "built 13;level 13;link;built 7;") std::cerr << "announced chain " << told << '\n';
            expect(announced && told == "built 13;level 13;link;built 7;", "a script's additional fleet links after its primary's construction");
            if (reference.empty()) reference = hashes;
            else expect(reference == hashes, "live due placement hashes equal on 1/2/4/8 workers");
            continue;
        }
        expect(setup.planets[0].owner == 1 && setup.control->state[0].current_player == 1 && setup.fleets.size() == 2
            && setup.control->planets[0].landed.size() == 1 && setup.production->planets[0].objects.size() == 1,
            "initial no-trade political ownership follows all nested starting forces");
        expect(root.value().game()->galaxy().next_entity_id() == 12, "all nested allocations share the root frontier");
        if (workers == 1) {
            auto malformed = setup; malformed.production->nested_creation->types[3].transport = 0;
            expect(!gc::validate_setup(malformed), "unbound completion transport refuses before campaign creation");
            malformed = setup; malformed.production->nested_creation->types[4].members = {0};
            expect(!gc::validate_setup(malformed), "unbound completion craft refuses before campaign creation");
            malformed = setup; malformed.production->nested_creation->relations.pop_back();
            expect(!gc::validate_setup(malformed), "incomplete completion enemy relations refuse before campaign creation");
        }
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        if (!positive_planet) {
            representation_contracts(setup, services.stock_starting_forces, executor);
            const auto actor_hash = actor_state_contracts(setup, executor);
            static std::string first_actor_hash;
            if (first_actor_hash.empty()) first_actor_hash = actor_hash;
            else expect(first_actor_hash == actor_hash, "live actor hashes equal on 1/2/4/8 workers");
            const auto split_hash = nested_split_stealth(setup, executor);
            static std::string first_split_hash;
            if (first_split_hash.empty()) first_split_hash = split_hash;
            else expect(first_split_hash == split_hash, "nested split/merge and cached control equal on 1/2/4/8 workers");
        }
        const auto identities = eawr::checkpoint::game_identities(setup);
        auto saved = eawr::checkpoint::save_game_checkpoint(*root.value().game(), identities);
        expect(bool(saved), "nested root saves at tick zero"); if (!saved) return;
        auto loaded = eawr::checkpoint::load_game_checkpoint(saved.value(), identities, {}, executor);
        expect(loaded && loaded.value().session.state_sha256() == root.value().game()->state_sha256(),
            "nested root has canonical tick-zero checkpoint equality");
        if (!loaded) return;
        std::vector<std::string> hashes;
        for (int tick = 0; tick < 12; ++tick) {
            auto stepped = root.value().game()->step(executor); auto restored = loaded.value().session.step(executor);
            expect(stepped && restored && stepped.value().state_hash.get() == restored.value().state_hash.get(),
                "nested root checkpoint continuation matches");
            if (!stepped || !restored) return;
            hashes.push_back(stepped.value().state_hash.get());
        }
        auto& game = *root.value().game();
        const auto buy_tick = game.completed_tick();
        expect(bool(game.submit({{buy_tick, {1}, 1}, gc::ProductionCommand{1, 10, gc::ProductionAction::buy, gc::ProductionDomain::ground, 0, {}}})), "company buy submitted");
        expect(bool(game.submit({{buy_tick, {1}, 2}, gc::ProductionCommand{1, 11, gc::ProductionAction::buy, gc::ProductionDomain::space, 0, {}}})), "squadron buy submitted");
        for (int tick = 0; tick < 5; ++tick) expect(bool(game.step(executor)), "nested production queue advances");
        const auto midway = eawr::checkpoint::save_game_checkpoint(game, identities);
        expect(bool(midway), "mid-queue nested production saves"); if (!midway) return;
        auto restored_queue = eawr::checkpoint::load_game_checkpoint(midway.value(), identities, {}, executor);
        if (!restored_queue) std::cerr << restored_queue.error().message << '\n';
        expect(bool(restored_queue), "mid-queue nested production reconstructs"); if (!restored_queue) return;
        expect(game.galaxy().snapshot()->production()->planets[0].queues[0].size() == 1
            && game.galaxy().snapshot()->production()->planets[0].queues[1].size() == 1, "both nested purchases queued");
        for (int tick = 0; tick < 28; ++tick) {
            auto stepped = game.step(executor); auto continued = restored_queue.value().session.step(executor);
            if (!stepped) std::cerr << stepped.error().message << '\n';
            expect(stepped && continued && stepped.value().state_hash.get() == continued.value().state_hash.get(),
                "nested completion matches after mid-queue checkpoint");
            if (!stepped || !continued) return;
            expect(game.galaxy().state_sha256() == game.galaxy().cached_state_hash().get(),
                "nested completion cached hashes equal a fresh encoding of all live sections");
            expect(game.state_sha256() == stepped.value().state_hash.get(),
                "nested completion root hash includes the retained mode timeline");
            hashes.push_back(stepped.value().state_hash.get());
        }
        const auto snapshot = game.galaxy().snapshot();
        expect(snapshot->control()->planets[0].landed.back() == gc::SurfaceForce{14, 9, 1}
            && snapshot->fleets().back().id == 17 && snapshot->fleets().back().members[0] == gc::FleetMember{18, 11}
            && game.galaxy().next_entity_id() == 21, "purchases share startup nested ID ordering and placement");
        expect(snapshot->movement()->contents.back().children == std::vector<gc::FleetMember>{{19, 7}, {20, 7}},
            "purchased squadron retains ordered repeated craft");
        expect(snapshot->current_type(14) && snapshot->current_type(14).value() == 9
            && snapshot->current_type(18) && snapshot->current_type(18).value() == 17,
            "paid completion publishes current transport and squadron identities");
        expect(restored_queue.value().session.galaxy().snapshot()->actor_records().size() == snapshot->actor_records().size()
            && restored_queue.value().session.galaxy().snapshot()->current_type(18).value() == 17,
            "restored completion publishes the same current representations");
        expect(snapshot->production()->planets[0].queues[0].empty() && snapshot->production()->planets[0].queues[1].empty(),
            "nested purchases finish once");
        const auto& counts = snapshot->production()->players[0].counts;
        for (const auto id : {10U, 11U}) {
            const auto at = std::find_if(counts.begin(), counts.end(), [&](const auto& row) { return row.type == id; });
            expect(at != counts.end() && at->historical == 1 && at->owned >= 2, "nested completion updates owned and historical census");
        }
        expect(snapshot->population()[0].used == f(positive_planet ? 8 : 10) && snapshot->population()[0].reserved == f(0),
            "nested population moves reservation into owned original usage");
        expect(bool(game.submit({{game.completed_tick(), {1}, 3}, gc::ProductionCommand{1, 10, gc::ProductionAction::buy, gc::ProductionDomain::ground, 0, {}}})),
            "company purchase with full landed capacity submitted");
        for (int tick = 0; tick < 32; ++tick) {
            auto stepped = game.step(executor); expect(bool(stepped), "full-capacity company production advances");
            if (!stepped) return;
            hashes.push_back(stepped.value().state_hash.get());
        }
        const auto full = game.galaxy().snapshot();
        for (const auto& row : full->fleets())
            expect(row.motion.position == eawr::sim::math::Vec3{f(18), f(10), {}}
                && row.motion.facing == eawr::sim::math::Vec3{{}, f(1), {}},
                "the purchased squadron and overflow company share the starting fleets' orbit point");
        expect(full->control()->planets[0].landed.size() == 2 && full->fleets().back().id == 25
            && full->fleets().back().members[0] == gc::FleetMember{22, 9}
            && full->movement()->contents.back().children == std::vector<gc::FleetMember>{{23, 8}, {24, 8}}
            && game.galaxy().next_entity_id() == 26, "full ground capacity purchases the same orbiting transport structure as startup");
        expect(full->population()[0].used == f(positive_planet ? 11 : 13), "orbiting purchased company retains its logical population type");
        expect(full->player_economy()->players[0].credits == f(7), "three priced nested purchases debit the funded campaign once each");
        const auto finished_save = eawr::checkpoint::save_game_checkpoint(game, identities);
        auto finished_load = finished_save ? eawr::checkpoint::load_game_checkpoint(finished_save.value(), identities, {}, executor)
            : eawr::core::Result<eawr::checkpoint::GameRestore>::failure(finished_save.error());
        expect(finished_load && finished_load.value().session.state_sha256() == game.state_sha256(),
            "post-completion reconstruction preserves live journal without rewriting tick-zero setup");
        auto invasion_replay = game.record(); invasion_replay.setup.debug_commands = true;
        auto invasion_world = gc::GalacticSession::from_replay(invasion_replay);
        expect(bool(invasion_world), "purchased-company invasion fixture reconstructs"); if (!invasion_world) return;
        auto& invasion = invasion_world.value();
        for (std::uint64_t tick = 0; tick < game.completed_tick(); ++tick)
            if (!invasion.step(executor)) { expect(false, "invasion fixture advances through purchases"); return; }
        expect(std::none_of(invasion.setup().movement->contents.begin(), invasion.setup().movement->contents.end(),
            [](const auto& row) { return row.container == 22; }), "purchased company is absent from immutable tick-zero contents");
        // Stage an empty hostile surface through the trusted battle-return and debug boundaries.
        gc::ControlBattleReturn cleared; cleared.planet = 1; cleared.invader = 2; cleared.defender = 1;
        cleared.winner = 2; cleared.land = true;
        expect(bool(invasion.apply_control_battle(cleared)), "enemy land victory clears the prior surface presence");
        const auto invasion_tick = invasion.completed_tick();
        expect(bool(invasion.submit({{invasion_tick, {1}, 4}, gc::DebugSetPlanetOwner{1, 2}}))
            && bool(invasion.submit({{invasion_tick, {1}, 5}, gc::LandFleet{25, 1}})), "purchased company hostile landing submitted");
        const auto landed = invasion.step(executor); expect(bool(landed), "purchased company hostile landing advances");
        if (!landed) return;
        expect(std::any_of(landed.value().snapshot->events().begin(), landed.value().snapshot->events().end(), [](const auto& event) {
            return event.kind == gc::GalacticEventKind::command_executed && event.sequence == 5 && event.subject == 25;
        }) && landed.value().snapshot->control()->planets[0].landed == std::vector<gc::SurfaceForce>{{22, 9, 1}},
            "purchased company qualifies from live payload contents and lands on an empty hostile surface");
        expect(invasion.state_sha256() == landed.value().state_hash.get(), "purchased landing cached hash equals fresh encoding");
        hashes.push_back(landed.value().state_hash.get());
        auto casualty_world = gc::GalacticSession::from_replay(game.record());
        expect(bool(casualty_world), "mutable return-boundary fixture reconstructs recorded purchases"); if (!casualty_world) return;
        auto& world = casualty_world.value();
        for (std::uint64_t tick = 0; tick < game.completed_tick(); ++tick)
            if (!world.step(executor)) { expect(false, "return-boundary fixture advances to purchased company"); return; }
        expect(world.state_sha256() == game.galaxy().state_sha256(), "return-boundary fixture equals live campaign before casualties");
        const std::vector<eawr::sim::EntityId> casualties{22, 23, 24, 25};
        expect(bool(world.apply_battle_losses(casualties)), "purchased orbital company casualties commit through owning return boundary");
        const auto loss_tick = world.step(executor); expect(bool(loss_tick), "post-casualty population refresh advances");
        if (!loss_tick) return;
        expect(world.snapshot()->population()[0].used == f(positive_planet ? 8 : 10)
            && std::none_of(world.snapshot()->movement()->contents.begin(), world.snapshot()->movement()->contents.end(),
                [](const auto& row) { return row.container == 22; }), "purchased carrier and payload deaths leave no live census contribution or contents");
        expect(world.state_sha256() == loss_tick.value().state_hash.get(), "casualty journal cleanup invalidates cached census hash");
        hashes.push_back(loss_tick.value().state_hash.get());
        if (workers == 1) reference = hashes; else expect(hashes == reference, "nested starting forces and purchases have 1/2/4/8 parity");
    }
    auto conflict = services; conflict.unify_human_guard_fleets = [](auto, auto, const auto& setup) {
        return eawr::core::Result<std::vector<gc::Fleet>>::success(setup.fleets);
    };
    expect(!cp::CampaignRoot::create(planned.value(), conflict), "stock debug allocator rejects a competing guard-unification owner");
}
void story_units_and_contested_orbits() {
    const eawr::data::galactic::PlacedType a{"REBEL", "A", "GroundStructure"}, b{"REBEL", "B", "GroundStructure"},
        c{"EMPIRE", "C", "GroundStructure"}, station{"REBEL", "A", "Starbase"}, ours{"REBEL", "A", "Ship"},
        enemy_a{"EMPIRE", "A", "Ship"}, enemy_b{"EMPIRE", "B", "Ship"},
        losing_b{"EMPIRE", "B", "GroundStructure"}, kept_c{"REBEL", "C", "GroundStructure"};
    for (const UnitPlacement& placement : {
            UnitPlacement{"the owner's station holds the orbit with an enemy fleet there", {a, b, c, station, enemy_a}, "A", 1, true},
            UnitPlacement{"without a station the first fleet, the owner's, holds the orbit", {a, b, c, ours, enemy_a}, "A", 1},
            UnitPlacement{"an enemy fleet that came first sends the unit away", {a, b, c, enemy_a, ours}, "A", 2},
            UnitPlacement{"only a planet the owner holds is safe", {a, b, c, enemy_b}, "C", 1},
            UnitPlacement{"the named planet is being lost, so the unit goes to C", {a, losing_b, kept_c}, "B", 3, false, true},
            UnitPlacement{"leaving contested A skips the closer empty orbit at B while losing B",
                {a, losing_b, kept_c, enemy_a}, "A", 3, false, true},
            UnitPlacement{"with no safe planet the unit stays at the contested one", {a, b, c, enemy_a, enemy_b}, "A", 1, true}})
        root_checkpoint_and_parity(false, false, false, false, false, false, &placement);
}
void starts_whose_last_structure_is_cleared() {
    const eawr::data::galactic::PlacedType ground{"REBEL", "A", "GroundStructure"}, orbital{"REBEL", "A", "SpaceStructure"},
        station{"REBEL", "A", "Starbase"};
    // The planet has identity 1; every structure takes one, a base none.
    for (const ClearedStart& start : {
            ClearedStart{"a hero's base clears the hero structure placed last", {orbital, station, ground}, {"SpaceStructure", "Starbase"}, false, 5, 4},
            ClearedStart{"the start's base clears the structure placed last", {ground, orbital, station}, {}, false, 4, 3},
            ClearedStart{"the last structure brings the base that clears it", {ground, orbital}, {}, true, 4, 3},
            ClearedStart{"a structure that stands follows the cleared one", {orbital, station, ground}, {}, false, 4, 4}})
        root_checkpoint_and_parity(false, false, false, false, false, false, nullptr, false, nullptr, &start);
}
void story_multiplayer_hero_starts() {
    const eawr::data::galactic::PlacedType ground{"REBEL", "A", "GroundStructure"}, orbital{"REBEL", "A", "SpaceStructure"},
        station{"REBEL", "A", "Starbase"};
    for (const HeroStart& start : {
            // CGS-10: the ship's level-one base clears the structure that the company brought.
            HeroStart{"a later hero clears an earlier hero's structure", {{10, "SpaceStructure"}, {7, "Starbase"}}, {ground},
                {"Company", "Ship"}, "GROUNDSTRUCTURE;COMPANY;FRIEND;SPACESTRUCTURE;LINK;SHIP;STARBASE;LEVEL;"},
            // The planet's ground structure and the squadron's ships are already the player's. The structure was created once, so
            // its second record is skipped although the base cleared it.
            HeroStart{"heroes the player already has are skipped", {{11, "Starbase"}}, {ground},
                {"SpaceStructure", "Squadron", "SpaceStructure", "GroundStructure", "Ship"},
                "GROUNDSTRUCTURE;SPACESTRUCTURE;LINK;SQUADRON;STARBASE;LEVEL;"},
            HeroStart{"a hero structure whose starting twin was cleared is created", {}, {orbital, station, ground},
                {"SpaceStructure", "Starbase", "Company"},
                "SPACESTRUCTURE;STARBASE;LEVEL;GROUNDSTRUCTURE;SPACESTRUCTURE;STARBASE;LEVEL;COMPANY;FRIEND;"},
            // The same without the company: the structure that the last base clears is the last object of the start.
            HeroStart{"a hero structure that is cleared as the last object is created", {}, {orbital, station, ground},
                {"SpaceStructure", "Starbase"},
                "SPACESTRUCTURE;STARBASE;LEVEL;GROUNDSTRUCTURE;SPACESTRUCTURE;STARBASE;LEVEL;"},
            HeroStart{"a hero structure whose starting twin stands is skipped with its additional creation", {{14, "Ship"}},
                {station, orbital, ground}, {"SpaceStructure", "Company"},
                "STARBASE;LEVEL;SPACESTRUCTURE;LINK;SHIP;GROUNDSTRUCTURE;COMPANY;FRIEND;"},
            HeroStart{"a home without production creates no hero", {}, {station, ground}, {"Company", "Starbase", "SpaceStructure"},
                "STARBASE;LEVEL;GROUNDSTRUCTURE;", false},
            // CGS-09: a type with both structure behaviours is placed on the ground, so CGS-10 leaves it standing.
            HeroStart{"a base leaves a ground structure that also has the orbital behaviour", {{11, "Starbase"}}, {ground},
                {"SpaceStructure", "Squadron", "SpaceStructure", "GroundStructure", "Ship"},
                "GROUNDSTRUCTURE;SPACESTRUCTURE;LINK;SQUADRON;STARBASE;LEVEL;", true, {{12, "DUMMY_ORBITAL_STRUCTURE"}}},
            // CGS-10 clears what stands at the planet, not what a squadron there carries.
            HeroStart{"a base leaves a space structure that a squadron holds", {{11, "Starbase"}}, {ground},
                {"Squadron", "SpaceStructure", "GroundStructure", "Ship"},
                "GROUNDSTRUCTURE;LINK;SQUADRON;STARBASE;LEVEL;", true, {}, {"Ship", "SpaceStructure"}},
            HeroStart{"a space structure that only a later squadron holds is created first", {}, {ground},
                {"SpaceStructure", "Squadron", "SpaceStructure"},
                "GROUNDSTRUCTURE;SPACESTRUCTURE;LINK;SQUADRON;", true, {}, {"Ship", "SpaceStructure"}},
            HeroStart{"a running game creates a structure that its own base clears", {{14, "Starbase"}}, {ground}, {}, "", true, {},
                {"Ship", "Ship"}, true}})
        root_checkpoint_and_parity(false, false, false, false, false, false, nullptr, false, &start);
}
// #12805: a start that the object budget cuts off tells the plots what was placed, in the order of an uncut start, and nothing of the
// record that did not fit or of a later one, also when that one is a base or would still have fitted. The planet takes one object of
// the budget, a structure one, a ship with its fleet two, a base none.
void story_starts_over_the_object_budget() {
    const eawr::data::galactic::PlacedType ground{"REBEL", "A", "GroundStructure"}, orbital{"REBEL", "A", "SpaceStructure"},
        station{"REBEL", "A", "Starbase"}, ship{"REBEL", "A", "Ship"}, squadron{"REBEL", "A", "Squadron"}, company{"REBEL", "A", "Company"},
        foe_ground{"EMPIRE", "A", "GroundStructure"}, foe_orbital{"EMPIRE", "A", "SpaceStructure"}, foe_station{"EMPIRE", "A", "Starbase"},
        foe_ship{"EMPIRE", "A", "Ship"};
    const auto run = [](const char* what, std::vector<eawr::data::galactic::PlacedType> forces, std::vector<std::string> heroes,
        const char* trail, const std::size_t budget, const std::uint64_t omitted, std::vector<std::pair<gc::TypeId, const char*>> additional = {}) {
        HeroStart start{what, std::move(additional), std::move(forces), std::move(heroes), trail};
        start.budget = budget; start.omitted = omitted;
        root_checkpoint_and_parity(false, false, false, false, false, false, nullptr, false, &start);
    };
    const std::vector mixed{ground, foe_orbital, foe_station, ship, foe_ground, orbital, station, squadron, company, foe_ship};
    constexpr const char* whole = "GROUNDSTRUCTURE;SPACESTRUCTURE;STARBASE;LEVEL;LINK;SHIP;GROUNDSTRUCTURE;SPACESTRUCTURE;STARBASE;LEVEL;"
        "LINK;SQUADRON;COMPANY;LINK;SHIP;";
    run("a start below the budget", mixed, {}, whole, 1000, 0);
    run("a cut at the first record", mixed, {"Starbase", "SpaceStructure"}, "", 1, 1);
    run("a cut at a space structure of the other faction", mixed, {}, "GROUNDSTRUCTURE;", 2, 2);
    // The base takes no object, so it is placed although the budget is used up exactly.
    run("a cut at a ship, after a base that still fitted", mixed, {}, "GROUNDSTRUCTURE;SPACESTRUCTURE;STARBASE;LEVEL;", 3, 4);
    // The first base cleared the space structure, so the budget has room for the ship and the ground structure.
    run("a cut at a space structure, with bases and units of both factions after it", mixed, {},
        "GROUNDSTRUCTURE;SPACESTRUCTURE;STARBASE;LEVEL;LINK;SHIP;GROUNDSTRUCTURE;", 5, 6);
    run("a cut at a squadron, after the second base", mixed, {"Starbase"},
        "GROUNDSTRUCTURE;SPACESTRUCTURE;STARBASE;LEVEL;LINK;SHIP;GROUNDSTRUCTURE;SPACESTRUCTURE;STARBASE;LEVEL;", 6, 8);
    run("a cut at a base whose additional ship does not fit", {ground, foe_station, orbital, station}, {}, "GROUNDSTRUCTURE;", 3, 2, {{13, "Ship"}});
    // The base cleared the structure placed last: the recording holds the identity frontier and the cut.
    run("a cut after a cleared structure", {ground, orbital, station, ship, foe_station}, {}, "GROUNDSTRUCTURE;SPACESTRUCTURE;STARBASE;LEVEL;", 3, 4);
    run("a cut in the forces leaves every hero out", {ground, ship, foe_station}, {"SpaceStructure", "Starbase"}, "GROUNDSTRUCTURE;", 3, 2);
    run("a cut at a hero", {ground}, {"SpaceStructure", "Ship", "Starbase"}, "GROUNDSTRUCTURE;SPACESTRUCTURE;", 4, 3);
}
void initial_ability_predicates() {
    Fixture fixture;
    fixture.source(8).initial_stealth = {{{}, {}, {}}}; // specific omission defaults
    const auto prepare = [&] { return cp::prepare_initial_starting_force_inputs(fixture.inputs.types,
        fixture.inputs.bindings, fixture.inputs.relations, 16, 17); };
    auto initial = prepare();
    expect(initial && initial.value().runtime_types[1].skips_combat && !initial.value().runtime_types[0].skips_combat,
        "fresh automatic galactic stealth activates while an ordinary object does not skip");
    fixture.source(8).initial_stealth[0].initially_enabled = false;
    expect(prepare() && !prepare().value().runtime_types[1].skips_combat, "disabled initial galactic stealth does not activate");
    fixture.source(8).initial_stealth[0].initially_enabled.reset();
    fixture.source(8).initial_stealth[0].activation_style = "User_Input";
    expect(prepare() && prepare().value().runtime_types[1].skips_combat, "specific stealth validation corrects manual style to automatic");
    fixture.source(8).initial_stealth[0].activation_style = "Space_Automatic";
    expect(prepare() && prepare().value().runtime_types[1].skips_combat, "specific stealth validation corrects tactical style to galactic");
    fixture.source(8).initial_stealth[0].activation_style = "Unknown";
    expect(prepare() && prepare().value().runtime_types[1].skips_combat, "specific stealth validation corrects invalid style");
    fixture.source(8).initial_stealth[0].activation_style.clear();
    fixture.inputs.types.issues.push_back({eawr::data::galactic::IssueKind::bad_value, {}, 0, "Troop",
        "Abilities/Galactic_Stealth_Ability/Initially_Enabled", "Unknown", {}});
    expect(!prepare(), "malformed authored initial enabled value cannot become a constructor default");
}
void initial_movement_roles() {
    Fixture fixture; fixture.source(7).hyperspace_capable = true; fixture.source(9).hyperspace_capable = true;
    fixture.source(8).initial_stealth = {{{}, {}, {}}};
    auto initial = cp::prepare_initial_starting_force_inputs(fixture.inputs.types, fixture.inputs.bindings, fixture.inputs.relations, 16, 17);
    eawr::data::galactic::GalacticData data;
    eawr::data::galactic::Constant speed; speed.tag = "Object_Max_Speed_Multiplier_Galactic"; speed.number = f(1);
    data.constants.push_back(speed);
    auto movement = initial ? cp::prepare_initial_movement_inputs(initial.value(), data, {}) : eawr::core::Result<cp::MovementInputs>::failure(initial.error());
    expect(movement && movement.value().types[0].hyperspace_eligible && movement.value().types[2].transport
        && movement.value().types[2].hyperspace_eligible && movement.value().types[4].squadron
        && movement.value().types[9].fleet_container && movement.value().types[1].skips_combat,
        "fresh movement roles preserve current carrier dispatch, logical squadron containers and activated payload stealth");
}
void initial_relations() {
    eawr::data::galactic::GalacticData data;
    for (const auto* name : {"A", "B", "Neutral"}) {
        eawr::data::galactic::Faction faction; faction.name = name; data.factions.push_back(faction);
    }
    data.factions[0].allies = {"b", "Neutral"}; data.factions[0].enemies = {"B", "A", "Neutral"};
    data.factions[2].is_neutral = true;
    std::vector<cp::CampaignPlayerBinding> players(4);
    for (std::size_t i = 0; i < players.size(); ++i) {
        players[i].player.player_id = static_cast<gc::PlayerId>(i + 1);
        players[i].faction = i == 1 ? "B" : i == 2 ? "Neutral" : "A";
    }
    auto relations = cp::prepare_initial_campaign_relations(data, players);
    expect(relations && relations.value().control.size() == 16 && relations.value().placement.size() == 16,
        "fresh relations cover every directed player pair");
    if (!relations) return;
    const auto allied = [&](std::size_t a, std::size_t b) { return relations.value().control[a * 4 + b].allied; };
    const auto hostile = [&](std::size_t a, std::size_t b) { return relations.value().placement[a * 4 + b].enemy; };
    expect(allied(0, 0) && allied(0, 3) && !hostile(0, 3), "self and same faction bypass hostile authored lists");
    expect(!allied(0, 1) && hostile(0, 1) && !allied(1, 0) && !hostile(1, 0),
        "enemies override allies case insensitively, while the reverse direction remains neutral");
    expect(!allied(0, 2) && !hostile(0, 2) && !allied(2, 0) && !hostile(2, 0) && allied(2, 2),
        "either neutral faction precedes authored lists except for self");
    data.factions[0].enemies.clear(); relations = cp::prepare_initial_campaign_relations(data, players);
    expect(relations && allied(0, 1) && !hostile(0, 1), "authored ally applies without an enemy override");
    players[0].faction = "Missing";
    expect(!cp::prepare_initial_campaign_relations(data, players), "missing faction input explicitly refuses");
}
void initial_geometry() {
    eawr::assets::Model model;
    auto bounds = cp::prepare_initial_movement_planet(1, model, f(3));
    expect(bounds && bounds.value().bounds_half_z == f(3) && !bounds.value().corrupted,
        "initial movement geometry scales the collision-empty unit box and starts uncorrupted");
    eawr::assets::Mesh mesh; mesh.collidable = true; mesh.bounds_min = {-10, -20, -7}; mesh.bounds_max = {10, 20, 5};
    model.meshes.push_back(mesh);
    bounds = cp::prepare_initial_movement_planet(1, model, f(3));
    expect(bounds && bounds.value().bounds_half_z == f(18), "movement Z half-extent uses collision bounds times scale");
    expect(!cp::prepare_initial_movement_planet(1, model, {}) && !cp::prepare_initial_movement_planet(0, model, f(3)),
        "missing scale or planet identity refuse");
}
} // namespace
int case_galactic_starting_forces_tests() {
#if defined(_MSC_VER)
    expect(_putenv_s("EAWR_VERIFY_GALACTIC_HASH", "1") == 0, "full galactic hash verifier enabled");
#else
    expect(setenv("EAWR_VERIFY_GALACTIC_HASH", "1", 1) == 0, "full galactic hash verifier enabled");
#endif
    native_actor_change_rollback();
    indexed_nested_creation_preserves_first_matches();
    reconciled_placement_contracts();
    duplicate_authored_starbases();
    transport_ship_has_an_empty_cargo_row();
    starting_ships_take_the_first_orbit_slot();
    level_one_starbase_clears_space_structures();
    excess_special_structures();
    allocation_and_identity(); nested_live_stealth(); guards_and_hostility(); bases_structures_and_chains(); root_checkpoint_and_parity(); root_checkpoint_and_parity(true); root_checkpoint_and_parity(false, true); root_checkpoint_and_parity(false, false, true); root_checkpoint_and_parity(false, false, false, true); root_checkpoint_and_parity(false, false, false, false, true); root_checkpoint_and_parity(false, false, false, false, false, true); root_checkpoint_and_parity(false, false, false, false, false, false, nullptr, true); story_multiplayer_hero_starts(); story_starts_over_the_object_budget(); story_units_and_contested_orbits(); starts_whose_last_structure_is_cleared(); initial_ability_predicates(); initial_relations(); initial_geometry(); initial_movement_roles();
    return galactic_test::failures ? 1 : 0;
}
