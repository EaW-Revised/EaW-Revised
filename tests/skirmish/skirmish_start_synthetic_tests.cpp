#include "skirmish_start_support.hpp"
#include "../../src/sim/tactical/combat_internal.hpp"
#include "../../apps/viewer/src/space_removed_records.hpp"
#include "../../apps/viewer/src/land_point_models.hpp"
#include "eawr/core/build_identity.hpp"
#include "eawr/core/result.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/sim/match_identity.hpp"
#include "eawr/sim/world.hpp"
#include "eawr/sim/math/geometry.hpp"
#include "eawr/battle/arrival_plan.hpp"
#include "eawr/sim/tactical/visibility.hpp"
#include "eawr/sim/tactical/fog_cells.hpp"
#include "eawr/sim/tactical/types.hpp"
#include "eawr/units/unit_tables_common.hpp"
#include "eawr/units/revised_fixes.hpp"
#include "eawr/units/unit_tables_combat.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iostream>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace skirmish_start_test_support {


eawr::units::UnitTables synthetic_tables() {
    eawr::units::UnitTables tables;
    auto station_a = unit_type("Station_A", UnitKind::station, "Rebel", 100);
    station_a.hull = whole(1600);
    station_a.fow_reveal_range = whole(2000);
    station_a.reveal = true;
    station_a.victory_relevant = true;
    eawr::units::Spawner spawner;
    spawner.starting.push_back({"Fighter_Squadron", 2, 2});
    spawner.delay_seconds = whole(10);
    spawner.reserves.push_back({"Fighter_Squadron", 2, -1});
    station_a.spawner = spawner;
    tables.units.push_back(station_a);
    tables.units.push_back(unit_type("Station_B", UnitKind::station, "Empire", 200));
    auto squadron = unit_type("Fighter_Squadron", UnitKind::squadron, "Rebel, Empire", std::nullopt);
    for (int member = 0; member < 3; ++member) squadron.members.push_back({"Fighter", 4, std::nullopt});
    squadron.team_type = "Team";
    squadron.team_reveal_range = whole(800); // #271: the squadron reveals through its container
    tables.units.push_back(squadron);
    auto cruiser = unit_type("Cruiser", UnitKind::ship, "Rebel, Empire", 50);
    cruiser.fow_reveal_range = whole(1200);
    cruiser.reveal = true;
    tables.units.push_back(cruiser);
    auto fighter = unit_type("Fighter", UnitKind::craft, "Rebel, Empire", 7);
    fighter.fow_reveal_range = whole(500); // authored, but no REVEAL: no sensor (#271)
    tables.units.push_back(fighter);
    return tables;
}

skirmish::Fixture synthetic_fixture() {
    skirmish::Fixture fixture;
    fixture.map = "data/art/maps/test.ted";
    fixture.map_sha256 = std::string(64, 'a');
    fixture.slots.push_back({1, "Rebel", 0, true, {"Cruiser"}});
    fixture.slots.push_back({2, "Empire", 1, false, {}});
    fixture.slots.push_back({3, "Rebel", 0, false, {"Cruiser"}});
    fixture.seed = 5;
    return fixture;
}

skirmish::StartInputs synthetic_inputs(const eawr::units::UnitTables& tables) {
    skirmish::StartInputs inputs;
    inputs.map = "data/art/maps/test.ted";
    inputs.map_sha256 = std::string(64, 'a');
    inputs.tables = &tables;
    // Retail ownership: Rebel and Empire are playable, Pirates and Neutral get a skirmish
    // player, Wildlife (index 4) is non-playable without one.
    inputs.factions = {{"Rebel", true, false, false, std::nullopt, "BasicRebel"}, {"Empire", true, false, false, std::nullopt, "BasicEmpire"},
        {"Pirates", false, true, false, std::nullopt}, {"Neutral", false, true, true, std::nullopt}, {"Wildlife", false, false, false, std::nullopt}};
    inputs.faction_forces = {{"Rebel", {"Fighter_Squadron"}}, {"Empire", {"Fighter_Squadron", "Cruiser"}}};
    inputs.lobby_colours = {{"MP_Color_Blue", {1, 2, 3}}, {"MP_Color_Red", {4, 5, 6}}, {"MP_Color_Green", {7, 8, 9}}};
    auto station = marker(0, "Team_00_Space_Station", at(100, 200), 90);
    station.marker_for = {{"Station_C", "Underworld"}, {"Station_A", "Rebel"}, {"Station_B", "Empire"}};
    inputs.placements.push_back(station);
    inputs.placements.push_back(marker(1, "Team_00_Spawn_Point_Marker", at(10, 20), 0));
    inputs.placements.push_back(marker(2, "team_00_spawn_point_marker", at(30, 40), 180));
    auto enemy_station = marker(3, "Team_01_Space_Station", at(-100, -200), 270);
    enemy_station.marker_for = station.marker_for;
    inputs.placements.push_back(enemy_station);
    inputs.placements.push_back(marker(4, "Team_01_Spawn_Point_Marker", at(-10, -20), 45));
    inputs.placements.push_back(marker(5, "Team_01_Base_Position_Marker", at(-50, -50), 45));
    inputs.placements.push_back(object(6, "Pad", "SpaceBuildable", 3, "Neutral", at(5, 5), 45));
    inputs.placements.push_back(object(7, "Rock", "SpaceProp", 3, "Neutral", at(6, 6), 0));
    inputs.placements.push_back(object(8, "Box", "SpaceStructure", 1, "Empire", at(7, 7), 0));
    auto crate = object(9, "Crate", "SpaceStructure", 3, "Neutral", at(8, 8), 30);
    crate.orientation_degrees = Vec3{whole(10), whole(20), whole(30)};
    inputs.placements.push_back(crate);
    auto beacon = object(11, "Beacon", "SpaceStructure", 4, "Wildlife", at(9, 9), 0);
    beacon.decoration = true;
    beacon.discardable = false;
    inputs.placements.push_back(beacon);
    auto debris = object(12, "Debris", "SpaceStructure", 4, "Wildlife", at(10, 10), 0);
    debris.decoration = true; // discardable by default
    inputs.placements.push_back(debris);
    inputs.placements.push_back(object(13, "Buoy", "SpaceStructure", 9, "", at(11, 11), 0));
    inputs.placements.push_back(object(14, "Hulk", "SpaceStructure", 2, "Pirates", at(12, 12), 0));
    inputs.placements.push_back(marker(10, "Team_00_Space_Station", at(300, 400), 0));
    inputs.placements.back().marker_for = station.marker_for;
    return inputs;
}

void synthetic_special_sources() {
    auto tables = synthetic_tables();
    auto source = unit_type("Test_Planetary_A", UnitKind::ship, "Rebel", std::nullopt);
    source.special_weapon = true;
    source.planetary_weapon = eawr::units::UnitType::PlanetaryWeapon{0, 1, 4};
    eawr::units::Weapon weapon;
    weapon.min_recharge_seconds = whole(30); weapon.max_recharge_seconds = whole(30);
    weapon.pulse_count = 3; weapon.pulse_delay_seconds = Fixed::from_decimal("0.52").value();
    source.weapon = weapon;
    tables.units.push_back(source);
    auto inputs = synthetic_inputs(tables);
    inputs.factions[0].standalone_special_weapons[0] = source.id;
    auto fixture = synthetic_fixture();
    auto fallback = skirmish::build_start(fixture, inputs);
    expect(fallback && std::count_if(fallback.value().units.begin(), fallback.value().units.end(),
        [](const auto& unit) { return unit.role == skirmish::UnitRole::special_weapon; }) == 2,
        "WSW-01: one source per playable Rebel player, no implicit Empire or neutral source");
    if (!fallback) return;
    for (const auto& unit : fallback.value().units) if (unit.role == skirmish::UnitRole::special_weapon)
        expect(unit.state.position == Vec3{} && unit.state.rotation == eawr::sim::math::identity_quat()
            && !unit.hull && !unit.combat_power && !unit.reveal_range,
            "WSW-01: absent map source falls back to the origin without ship health, power or sensor");
    auto overflow_fixture = fixture;
    overflow_fixture.slots.push_back({4, "Rebel", 0, false, {}});
    inputs.lobby_colours.push_back({"Test_Overflow_Colour", {10, 11, 12}});
    const auto overflow_source = skirmish::build_start(overflow_fixture, inputs);
    expect(overflow_source && std::count_if(overflow_source.value().units.begin(), overflow_source.value().units.end(),
        [](const auto& unit) { return unit.state.owner == 4 && unit.role == skirmish::UnitRole::special_weapon; }) == 1
        && std::none_of(overflow_source.value().units.begin(), overflow_source.value().units.end(),
            [](const auto& unit) { return unit.state.owner == 4 && unit.role != skirmish::UnitRole::special_weapon; }),
        "WSW-01/WSS-54: an overflow playable player retains its standalone source but gets no fleet");
    auto backdrop = object(40, "Test_Planet", "SpaceProp", 3, "Neutral", at(700, -900), 90);
    backdrop.special_weapon_source = true;
    backdrop.orientation_degrees->x = whole(12);
    backdrop.orientation_degrees->y = whole(-7);
    inputs.placements.push_back(backdrop);
    auto placed = skirmish::build_start(fixture, inputs);
    expect(static_cast<bool>(placed), "WSW-01: source-bearing planet backdrop creates source objects");
    if (!placed) return;
    for (const auto& unit : placed.value().units) if (unit.role == skirmish::UnitRole::special_weapon)
        expect(unit.state.position == Vec3{whole(700), whole(-900), whole(0)}
            && unit.yaw_degrees == whole(90) && unit.state.rotation.x != Fixed{} && unit.state.rotation.y != Fixed{},
            "WSW-01, LZ-05: a tilted scenic backdrop supplies its map position (its Layer_Z_Adjust not added) and full orientation");
    fixture.match = skirmish::MatchOptions{}; fixture.match->allow_superweapons = false;
    auto denied = skirmish::build_start(fixture, inputs);
    expect(denied && denied.value().units.size() == placed.value().units.size(),
        "WSW-01: match purchase denial does not erase persistent source identity");
    inputs.factions[0].standalone_special_weapons[1] = source.id;
    expect(!skirmish::build_start(fixture, inputs), "WSW-44: unsupported multi-instance mapping stays gated");
    const auto combat = eawr::units::combat_table(tables);
    expect(static_cast<bool>(combat), "WSW-14: planetary content binds");
    if (!combat) return;
    const auto* profile = combat.value().find(skirmish::type_id(source.id));
    expect(profile && profile->planetary_weapon && profile->planetary_weapon->recharge_frames == 900
        && profile->planetary_weapon->pulse_delay_frames == 16,
        "WSW-19: planetary timing uses nearest frames, independently of ordinary gun clocks");
    tactical::TacticalSetup setup;
    setup.players = placed.value().setup.players;
    for (const auto& unit : placed.value().units) if (unit.role == skirmish::UnitRole::special_weapon) setup.units.push_back(unit.state);
    std::vector<std::string> hashes;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto session = tactical::TacticalSession::create(setup, {}, {}, {}, std::nullopt, combat.value());
        expect(static_cast<bool>(session), "WSW-14: dormant planetary session creates");
        if (!session) return;
        for (const auto& instance : session.value().snapshot()->instances())
            expect(instance.planetary_weapon && instance.planetary_weapon->readiness == whole(1)
                && instance.planetary_weapon->state.pulses_left == 0 && !instance.durability,
                "WSW-14: planetary source starts fully ready without an autonomous burst");
        eawr::platform::ThreadWorkerAdapter executor(workers);
        for (int frame = 0; frame != 35; ++frame) {
            auto step = session.value().step(executor);
            expect(static_cast<bool>(step), "WSW-14: dormant source steps");
            if (!step) return;
            if (workers == 1) hashes.push_back(step.value().state_sha256);
            else expect(hashes[frame] == step.value().state_sha256, "WSW-14: source hashes equal across worker counts");
            expect(session.value().snapshot()->projectiles().empty(), "WSW-14: dormant source never fires autonomously");
        }
        const auto bytes = tactical::write_replay(session.value().record());
        expect(static_cast<bool>(bytes), "WSW-14: source replay writes");
        if (!bytes) return;
        const auto replay = tactical::parse_replay(bytes.value(), "synthetic special source");
        expect(static_cast<bool>(replay), "WSW-14: source replay round trips");
        if (!replay) return;
        auto reproduced = tactical::TacticalSession::from_replay(replay.value(), {}, {}, {}, std::nullopt, combat.value());
        expect(static_cast<bool>(reproduced), "WSW-14: replay rebuilds source state from content");
        if (!reproduced) return;
        for (const auto& hash : hashes) {
            const auto step = reproduced.value().step(executor);
            expect(step && step.value().state_sha256 == hash, "WSW-14: every dormant source replay tick matches");
        }
    }
    auto changed = tables;
    changed.units.back().planetary_weapon->valid_targets ^= 8;
    expect(eawr::units::content_identity(changed) != eawr::units::content_identity(tables),
        "WSW-14: planetary admission metadata binds replay content identity");
}

void synthetic_roster_gate() {
    {
        eawr::units::UnitTables tables;
        auto rejected = unit_type("Rejected_Unit", UnitKind::ship, "Empire", 100);
        eawr::units::Ability misplaced;
        misplaced.type = "HARMONIC_BOMB";
        misplaced.target_position_z_offset = whole(1);
        rejected.abilities.push_back(misplaced); // A spawn offset the project cannot place (U-10): rejected by the ability loader.
        tables.units.push_back(rejected);
        // #5704 (WHE-79): a replenish row with no team type is not a rejection; the lenient load drops the row and keeps the type.
        auto bare_replenish = unit_type("Bare_Replenish_Unit", UnitKind::ship, "Empire", 100);
        eawr::units::Ability replenish;
        replenish.type = "REPLENISH_WINGMEN";
        bare_replenish.abilities.push_back(replenish);
        tables.units.push_back(bare_replenish);
        auto retained = unit_type("Warning_Unit", UnitKind::ship, "Empire", 100);
        eawr::units::Ability bomb;
        bomb.type = "HARMONIC_BOMB";
        bomb.recharge_seconds = whole(20);
        retained.abilities.push_back(bomb); // Empty Spawned_Object_Type: ability retained with a warning.
        tables.units.push_back(retained);
        std::vector<eawr::core::Diagnostic> diagnostics;
        const auto content = eawr::units::ability_table(tables, {}, nullptr, true,
            eawr::units::ContentErrors::skip_object, &diagnostics);
        // SKP-14: a spawn offset with nothing to spawn is ignored, so the ability table rejects no type any more; a
        // synthetic rejection stands in for a type whose data cannot be read at all.
        expect(content && skirmish::skipped_type_ids(diagnostics).empty(),
            "SKP-14: an unplaceable spawn offset degrades, it does not reject the type");
        eawr::core::Diagnostic unreadable;
        unreadable.message = "skipped unit type 'Rejected_Unit': synthetic unreadable data";
        diagnostics.push_back(unreadable);
        expect(skirmish::skipped_type_ids(diagnostics) == std::vector<std::string>{"Rejected_Unit"},
            "#5064: only the actually rejected type enters the skip set");
        expect(skirmish::content_load_summary(diagnostics) == "1 unit type skipped, 2 units with content warnings",
            "#5064: rejected and retained warning types (a dropped replenish row included) have separate counts");
        if (content) {
            const auto* kept = content.value().find(eawr::assets::object_type_crc("Warning_Unit"));
            expect(kept && kept->abilities.size() == 1 && kept->abilities[0].unresolved_spawn
                    && kept->abilities[0].unresolved_spawn->empty() && kept->abilities[0].recharge_frames == 600
                    && content.value().find(eawr::assets::object_type_crc("Rejected_Unit")) != nullptr,
                "#5064: warning retains the authored ability and cooldown; SKP-14 keeps the unplaceable-offset type's ability too");
        }
        expect(std::any_of(diagnostics.begin(), diagnostics.end(), [](const auto& diagnostic) {
            return diagnostic.severity == eawr::core::Severity::warning
                && diagnostic.message.find("creation skipped; ability retained") != std::string::npos;
        }), "#5064: the detailed retained-ability warning survives");
    }
    eawr::units::UnitTables ability_tables;
    auto authored = unit_type("Admonitor_Star_Destroyer", UnitKind::ship, "Empire", 100);
    eawr::units::Ability unsupported;
    unsupported.type = "POWER_TO_WEAPONS";
    unsupported.modifiers.push_back({"UNMODELLED_MULTIPLIER", whole(2)});
    unsupported.modifiers.push_back({"SPEED_MULTIPLIER", whole(2)});
    eawr::units::Ability supported;
    supported.type = "TURBO";
    authored.abilities = {unsupported, supported};
    ability_tables.units.push_back(authored);
    const auto ordinary = eawr::units::ability_table(ability_tables);
    expect(ordinary && ordinary.value().profiles.size() == 1 && ordinary.value().profiles[0].abilities.size() == 2
        && ordinary.value().profiles[0].abilities[0].kind == tactical::AbilityKind::power_to_weapons
        && ordinary.value().profiles[0].abilities[0].modifiers.speed == whole(2)
        && ordinary.value().profiles[0].abilities[1].kind == tactical::AbilityKind::turbo,
        "AB-26: unknown modifiers retain the ability and known modifiers that follow them");
    ability_tables.units[0].abilities[0].modifiers.clear();
    const auto modelled = eawr::units::ability_table(ability_tables);
    expect(modelled && modelled.value().profiles.size() == 1 && modelled.value().profiles[0].abilities.size() == 2,
        "RG-03: control models both abilities before applying the roster policy");
    const auto allowed = eawr::units::ability_table(ability_tables, {}, [](std::string_view unit, std::string_view ability) {
        return skirmish::roster_ability_reason(unit, ability).empty();
    });
    expect(allowed && allowed.value().profiles.size() == 1 && allowed.value().profiles[0].abilities.size() == 2
        && skirmish::roster_ability_reason("Admonitor_Star_Destroyer", "POWER_TO_WEAPONS").empty(),
        "RG-03/WHE-22: roster admission retains the supported hero mode and another supported ability");
    {
        // #4992: FoC fills one slot per ability kind in authored order, so a repeated kind keeps
        // its last entry (AaW authors ION_CANNON_SHOT twice on 33 types); the load warns once.
        eawr::units::UnitTables twice;
        auto twin = unit_type("Twin_Turbo", UnitKind::ship, "Empire", 100);
        eawr::units::Ability first; first.type = "TURBO"; first.recharge_seconds = whole(25);
        eawr::units::Ability last = first; last.recharge_seconds = whole(10);
        eawr::units::Ability hunt_too; hunt_too.type = "HUNT";
        twin.abilities = {first, hunt_too, last};
        twice.units.push_back(twin);
        std::vector<eawr::core::Diagnostic> notes;
        const auto kept = eawr::units::ability_table(twice, {}, nullptr, true, eawr::units::ContentErrors::strict, &notes);
        const auto* profile = kept ? kept.value().find(eawr::assets::object_type_crc("Twin_Turbo")) : nullptr;
        expect(profile && profile->abilities.size() == 2 && profile->abilities[0].kind == tactical::AbilityKind::hunt
                && profile->abilities[1].kind == tactical::AbilityKind::turbo && profile->abilities[1].recharge_frames == 300,
            "#4992: a repeated ability kind keeps its last authored entry, in place");
        expect(notes.size() == 1 && notes[0].severity == eawr::core::Severity::warning
                && notes[0].message.find("TURBO") != std::string::npos && skirmish::skipped_type_ids(notes).empty(),
            "#4992: the repeat is a warning, not a skipped type");
    }
    auto hunter = unit_type("TIE_Interceptor", UnitKind::ship, "Empire", 100);
    eawr::units::Ability hunt;
    hunt.type = "HUNT";
    hunter.abilities.push_back(hunt);
    ability_tables.units.push_back(hunter);
    const auto live_content = eawr::units::ability_table(ability_tables, {},
        [](std::string_view unit, std::string_view ability) { return skirmish::roster_ability_reason(unit, ability).empty(); });
    expect(static_cast<bool>(live_content), "WAB-50: Hunt binds through the skirmish content ability filter");
    if (live_content) {
        const auto* profile = live_content.value().find(eawr::assets::object_type_crc("TIE_Interceptor"));
        expect(profile && eawr::sim::tactical::ability_slot(*profile, eawr::sim::tactical::AbilityKind::hunt)
                   && skirmish::roster_ability_reason("TIE_Interceptor", "HUNT").empty(),
            "RG-03/WAB-50: the supported Hunt slot survives the roster gate");
    }
    auto tables = synthetic_tables();
    auto fixture = synthetic_fixture();
    for (const auto& row : skirmish::roster_disabled_units()) {
        tables.units.push_back(unit_type(std::string(row.unit), UnitKind::ship, "Rebel", 10));
        fixture.slots[0].fleet.push_back(std::string(row.unit));
        expect(!skirmish::roster_disabled_reason(row.unit).empty(), "each generated disabled ship has a reason");
    }
    auto inputs = synthetic_inputs(tables);
    tables.units.push_back(unit_type("Kedalbe_Battleship", UnitKind::ship, "Rebel", 10));
    tables.units.push_back(unit_type("Vengeance_Frigate", UnitKind::ship, "Rebel", 10));
    tables.units.push_back(unit_type("Krayt_Class_Destroyer", UnitKind::ship, "Rebel", 10));
    inputs.faction_forces[0].space_skirmish_default_forces.push_back("Kedalbe_Battleship");
    inputs.faction_forces[0].space_skirmish_default_forces.push_back("Krayt_Class_Destroyer");
    fixture.slots[0].fleet.push_back("Vengeance_Frigate");
    fixture.free_starting_units = true;
    auto built = skirmish::build_start(fixture, inputs);
    expect(static_cast<bool>(built), "gated starting fleet builds by skipping its disabled ships");
    if (!built) return;
    for (const auto& unit : built.value().units) {
        expect(skirmish::roster_disabled_reason(unit.type).empty(), "starting forces contain no gated ship");
    }
    for (const std::string_view carrier : {"Kedalbe_Battleship", "Vengeance_Frigate", "Krayt_Class_Destroyer"}) {
        expect(std::any_of(built.value().units.begin(), built.value().units.end(),
            [&](const auto& unit) { return unit.type == carrier; }),
            "MD-01, WAD-33, RG-05: supported mass-driver and SPECIAL default/authored fleets are deployed");
    }
    {
        // An unresolved default-force name is skipped with a note, never a refusal; the resolved neighbours still deploy.
        auto unresolved = inputs;
        unresolved.faction_forces[0].space_skirmish_default_forces = {"Undefined_Squadron", "Kedalbe_Battleship", "Undefined_Squadron"};
        auto skipped_start = skirmish::build_start(fixture, unresolved);
        expect(static_cast<bool>(skipped_start), "an unresolved default-force name is skipped, not refused");
        if (skipped_start) {
            expect(std::none_of(skipped_start.value().units.begin(), skipped_start.value().units.end(),
                       [](const auto& unit) { return unit.type == "Undefined_Squadron"; })
                    && std::any_of(skipped_start.value().units.begin(), skipped_start.value().units.end(),
                       [](const auto& unit) { return unit.type == "Kedalbe_Battleship"; }),
                "the unresolved default force deploys nothing and the resolved one still deploys");
            const auto& notes = skipped_start.value().load_notes;
            expect(std::count_if(notes.begin(), notes.end(), [](const auto& note) {
                       return note.code == "EAWR-LOAD-0457" && note.authored_value == "Undefined_Squadron"; }) == 1,
                "a skipped default-force name leaves one note (identical notes merge)");
        }
    }
    const auto ai = skirmish::ai_setup(built.value(), inputs, tables);
    for (const auto& type : ai.content.types) {
        expect(skirmish::roster_disabled_reason(type.name).empty(), "AI discovery never offers a gated ship");
    }
    expect(skirmish::roster_disabled_reason("Krayt_Class_Destroyer").empty()
        && skirmish::roster_disabled_reason("kRaYt_cLaSs_dEsTrOyEr") == skirmish::roster_disabled_reason("Krayt_Class_Destroyer"),
        "WAD-33: reviewed SPECIAL admission uses case-insensitive XML identity");
    expect(skirmish::roster_ability_reason("Kedalbe_Battleship", "LEECH_SHIELDS").empty()
        && skirmish::roster_ability_reason("Vengeance_Frigate", "STEALTH").empty(),
        "RG-03, WLS-01, WST-01: both implemented optional abilities are available");
}

// A fleet or default force name no mounted definition answers to (the loader keeps an empty row for it) is reported and
// left out, never spawned as an empty ship.
void synthetic_undefined_names() {
    auto tables = synthetic_tables();
    auto fixture = synthetic_fixture();
    for (const std::string name : {"Undefined_Fleet_Ship", "Undefined_Default_Ship"}) {
        eawr::units::UnitType stub;
        stub.id = name;
        tables.units.push_back(stub);
        tables.unresolved.push_back({name, "type", name, "object not found"});
    }
    auto inputs = synthetic_inputs(tables);
    fixture.slots[0].fleet.push_back("Undefined_Fleet_Ship");
    inputs.faction_forces[0].space_skirmish_default_forces.push_back("Undefined_Default_Ship");
    fixture.free_starting_units = true;
    auto built = skirmish::build_start(fixture, inputs);
    expect(static_cast<bool>(built), "undefined names never refuse the start");
    if (!built) return;
    for (const std::string_view name : {"Undefined_Fleet_Ship", "Undefined_Default_Ship"}) {
        expect(std::none_of(built.value().units.begin(), built.value().units.end(),
            [&](const auto& unit) { return unit.type == name; }), "an undefined name is not spawned");
        expect(std::any_of(built.value().load_notes.begin(), built.value().load_notes.end(),
            [&](const auto& note) { return note.code == "EAWR-LOAD-0457" && note.authored_value == name; }),
            "an undefined name is reported");
    }
}

// SSU-09: a type only a script names is lookup-only: it decides no victory and is no starbase of the match.
void synthetic_lookup_only_types() {
    auto tables = synthetic_tables();
    auto script_station = unit_type("Script_Station", UnitKind::station, "Rebel", 100);
    script_station.victory_relevant = true;
    tables.units.push_back(script_station);
    const eawr::sim::tactical::TacticalSetup setup;
    const std::array<eawr::sim::tactical::PlayerId, 1> humans{1};
    const auto contains = [](const auto& list, const std::string_view name) {
        return std::find(list.begin(), list.end(), skirmish::type_id(std::string(name))) != list.end();
    };
    auto rules = skirmish::victory_rules(setup, tables, humans);
    expect(contains(rules.starbase_types, "Script_Station") && contains(rules.relevant_types, "Script_Station"),
        "SSU-09 control: an ordinary victory-relevant station counts");
    tables.script_named = {"Script_Station"};
    rules = skirmish::victory_rules(setup, tables, humans);
    expect(!contains(rules.starbase_types, "Script_Station") && !contains(rules.relevant_types, "Script_Station"),
        "SSU-09: a lookup-only station is neither a starbase type nor a relevant type");
    expect(contains(rules.starbase_types, "Station_A"), "SSU-09: the roster's own station still counts");
}

static void synthetic_route_boxes() {
    using Mode = eawr::units::RouteBoxMode;
    using Domain = tactical::BattleDomain;
    auto tables = synthetic_tables();
    auto& ship = tables.units[3];
    auto& box = ship.footprint;
    box.collision_x = whole(138);
    box.collision_y = whole(608);
    ship.multisample_fow = true;
    const auto original = eawr::units::content_identity(tables);
    eawr::units::RevisedFixes settings;
    box.route_box = settings.resolve({}, ship, Domain::space);
    expect(original == eawr::units::content_identity(tables), "Off preserves unit identity");
    settings.global = Mode::always;
    box.route_box = settings.resolve({}, ship, Domain::space);
    expect(original != eawr::units::content_identity(tables), "resolved mode participates in unit identity");
    auto excluded = ship;
    excluded.kind = UnitKind::station;
    expect(settings.resolve({}, excluded, Domain::space) == Mode::off, "station retains original fog and route box");
    excluded.kind = UnitKind::ship;
    excluded.movement.space_layer = "StaticObject";
    excluded.footprint.hazard.nebula = true;
    expect(settings.resolve({}, excluded, Domain::space) == Mode::off, "static hazard stays unchanged");
    excluded = ship;
    excluded.footprint.space_obstacle = true;
    expect(settings.resolve({}, excluded, Domain::space) == Mode::off, "soft-radius obstacle stays unchanged");
    excluded = ship;
    excluded.footprint.collision_x.reset();
    expect(settings.resolve({}, excluded, Domain::space) == Mode::off
        && settings.resolve({}, ship, Domain::land) == Mode::off, "no model and land stay unchanged");

    struct Example { std::optional<int> x, y; int off_x, off_y, missing_x, missing_y; };
    for (const auto& row : {Example{{}, {}, 138, 608, 608, 138}, Example{750, {}, 750, 608, 750, 138},
             Example{{}, 175, 138, 175, 608, 175}, Example{750, 175, 750, 175, 750, 175},
             Example{0, 175, 138, 175, 608, 175}, Example{-1, -2, 138, 608, 608, 138}}) {
        box.custom_hard_x = row.x ? std::optional{whole(*row.x)} : std::nullopt;
        box.custom_hard_y = row.y ? std::optional{whole(*row.y)} : std::nullopt;
        for (const auto mode : {Mode::off, Mode::missing_only, Mode::always}) {
            box.route_box = mode;
            const auto x = mode == Mode::off ? row.off_x : mode == Mode::always ? 608 : row.missing_x;
            const auto y = mode == Mode::off ? row.off_y : mode == Mode::always ? 138 : row.missing_y;
            expect(eawr::units::route_box_extents(box) == std::pair{whole(x), whole(y)}, "route box axis table");
            ship.scale_factor = whole(2);
            tables.units[4].footprint = box;
            tables.units[2].footprint = box;
            const auto combat = eawr::units::combat_table(tables);
            const auto* target = combat ? combat.value().footprint(skirmish::type_id(ship.id)) : nullptr;
            expect(target && target->x_extent == whole(2 * x) && target->y_extent == whole(2 * y)
                && target->bow_extent == whole(2 * row.missing_x) && target->beam_extent == whole(2 * row.missing_y),
                "approach pair scales once and single-axis target range stays unchanged");
            for (const auto id : {"Fighter", "Fighter_Squadron"}) {
                const auto* member = combat ? combat.value().footprint(skirmish::type_id(id)) : nullptr;
                expect(member && member->x_extent == whole(row.off_x) && member->y_extent == whole(row.off_y),
                    "squadron targeting keeps both original member and team pairs");
            }
            if (combat) {
                const std::array<std::optional<tactical::TypeId>, 1> members{skirmish::type_id("Fighter")};
                const auto team = tactical::detail::formation_target_footprint(combat.value(), nullptr, members, {});
                expect(team && team.value().x_extent == whole(row.off_x) && team.value().y_extent == whole(row.off_y),
                    "ideal squadron target box stays unchanged");
            }
            const auto sensors = skirmish::sensor_table(tables);
            const auto sensor = std::find_if(sensors.begin(), sensors.end(), [&](const auto& profile) {
                return profile.type_id == skirmish::type_id(ship.id);
            });
            expect(sensor != sensors.end() && target && sensor->half_extents == eawr::sim::math::Vec2{
                target->x_extent, target->y_extent}, "multisample fog uses the scaled route box");
        }
    }
    std::swap(box.collision_x, box.collision_y);
    expect(eawr::units::route_box_extents(box) == std::pair{whole(138), whole(608)}, "wide ship stays wide");
}

static void space_fog_spacing(const skirmish::Fixture& fixture, const skirmish::SkirmishStart& start,
    skirmish::StartInputs inputs) {
    const auto extents = [&](float width, float height) {
        inputs.map_extents = std::pair{std::bit_cast<std::uint32_t>(width), std::bit_cast<std::uint32_t>(height)};
    };
    inputs.fog_cell_size = whole(24);
    extents(72, 48);
    const auto exact = skirmish::fog_rules(inputs);
    expect(exact && exact.value() && exact.value()->cells_wide == 3 && exact.value()->cells_tall == 2
        && exact.value()->cell_size == whole(24), "V-18: exact multiples retain the requested spacing");
    extents(16384, 16384);
    const auto capped = skirmish::fog_rules(inputs);
    expect(capped && capped.value() && capped.value()->cells_wide == 512 && capped.value()->cells_tall == 512
        && capped.value()->cell_size == whole(32), "V-18: cells grow after the count reaches the cap");
    extents(72, 71);
    const auto uneven = skirmish::fog_rules(inputs);
    expect(uneven && uneven.value() && uneven.value()->cell_size == whole(24) && uneven.value()->cells_wide == 3
        && uneven.value()->cells_tall == 3, "V-18: axes that fit to different sizes keep the authored square cells");
    extents(142, 71);
    const auto fitted = Fixed::from_raw((71 * Fixed::scale + 1) / 3);
    const auto grid = skirmish::fog_rules(inputs);
    expect(grid && grid.value() && grid.value()->cells_wide == 6 && grid.value()->cells_tall == 3
        && grid.value()->cell_size == fitted && grid.value()->map_left == whole(-71)
        && grid.value()->map_top.raw() == 71 * Fixed::scale / 2,
        "V-18: each axis fits its own count, rounding spacing to nearest Q24");

    auto setup = skirmish::recording_setup(fixture, start);
    expect(setup.fitted_space_fog, "V-18: new space skirmishes request tag 29");
    for (const bool tagged : {false, true}) {
        setup.fitted_space_fog = tagged;
        const auto bytes = tactical::write_replay({setup, 0, {}});
        const auto parsed = bytes ? tactical::parse_replay(bytes.value())
            : eawr::core::Result<tactical::TacticalReplay>::failure(bytes.error());
        expect(parsed && parsed.value().setup.fitted_space_fog == tagged, "V-18: both replay policies round-trip");
        if (!parsed) continue;
        const auto& header = parsed.value().setup;
        const auto restored = skirmish::replay_fixture(fixture, inputs, header);
        expect(restored && skirmish::recording_setup(restored.value(), start).fitted_space_fog == tagged,
            "V-18: resuming and recording a saved skirmish preserves its spacing policy");
        const auto context = skirmish::replay_fog_context(header);
        if (!context) { expect(false, "V-18: replay context resolves"); continue; }
        const auto rules = skirmish::fog_rules(inputs, context.value());
        const auto expected = tagged ? fitted : inputs.fog_cell_size;
        expect(rules && rules.value() && rules.value()->cell_size == expected,
            "V-18: only tag 29 selects the fitted grid on playback");
        if (!rules || !rules.value()) continue;
        tactical::TacticalContent content;
        content.fog = rules.value();
        auto live = tactical::TacticalSession::create(setup, content);
        auto loaded = tactical::TacticalSession::from_replay(parsed.value(), content);
        if (!live || !loaded) { expect(false, "V-18: both fog sessions start"); continue; }
        const auto state = live.value().save_checkpoint_state();
        expect(state && loaded.value().load_checkpoint_state(state.value()) && loaded.value().fog_cells()
            && loaded.value().fog_cells()->rules().cell_size == expected
            && loaded.value().record().setup.fitted_space_fog == tagged,
            "V-18: checkpoint restoration keeps both the cell size and the next recording's rule");
    }
}

void synthetic_start() {
    synthetic_route_boxes();
    {
        auto selected_tables = synthetic_tables();
        auto selected_fixture = synthetic_fixture();
        selected_fixture.slots.resize(2);
        selected_fixture.slots[0].fleet.push_back("Courier");
        selected_fixture.slots[1].faction = "Nova";
        auto selected_inputs = synthetic_inputs(selected_tables);
        selected_inputs.factions.push_back({"Nova", true, false, false, std::nullopt, "Nova_AI"});
        selected_inputs.faction_forces.push_back({"nOvA", {"Spindle"}});
        selected_inputs.faction_forces.push_back({"Unused", {"Unselected_Force"}});
        for (auto& placement : selected_inputs.placements) {
            if (placement.type == "Team_01_Space_Station") {
                placement.marker_for.push_back({"Observatory", "Wildlife, NOVA"});
                placement.marker_for.push_back({"Unselected_Station", "Unused"});
            }
        }
        const auto missing = skirmish::missing_start_types(selected_fixture, selected_inputs, selected_tables);
        expect(missing == std::set<std::string>{"Courier", "Observatory", "Spindle"},
            "SC-01: selected fleet, arbitrary-named station and faction forces extend the closure without unrelated factions");
        expect(!skirmish::build_start(selected_fixture, selected_inputs),
            "SC-01: selected types outside the loaded roots cannot start before extension");
        selected_tables.units.push_back(unit_type("Observatory", UnitKind::station, "Nova", 100));
        selected_tables.units.push_back(unit_type("Spindle", UnitKind::ship, "Nova", 20));
        selected_tables.units.push_back(unit_type("Courier", UnitKind::ship, "Rebel", 10));
        expect(skirmish::missing_start_types(selected_fixture, selected_inputs, selected_tables).empty(),
            "SC-01: an already loaded closure needs no reload");
        const auto selected_start = skirmish::build_start(selected_fixture, selected_inputs);
        expect(static_cast<bool>(selected_start), "SC-01: nonstock faction starts with its authored types");
        if (selected_start) {
            for (const auto& [name, owner] : std::vector<std::pair<std::string, std::uint32_t>>{
                    {"Observatory", 2}, {"Spindle", 2}, {"Courier", 1}}) {
                expect(std::any_of(selected_start.value().units.begin(), selected_start.value().units.end(),
                    [&](const auto& unit) { return unit.type == name && unit.state.owner == owner; }),
                    "SC-01: extended start places the selected authored type for its owner");
            }
        }
    }
    const auto tables = synthetic_tables();
    const auto fixture = synthetic_fixture();
    const auto inputs = synthetic_inputs(tables);
    auto built = skirmish::build_start(fixture, inputs);
    expect(static_cast<bool>(built), "synthetic start builds");
    if (!built) {
        std::cerr << eawr::core::format_diagnostic(built.error()) << '\n';
        return;
    }
    const auto& start = built.value();

    // FL-13: a map-placed squadron spawner keeps the garrison-spawn flag its map record stores (off when the record stores none);
    // a marker-created station stays off.
    auto spawning_tables = synthetic_tables();
    for (const char* name : {"Crate", "Hulk"}) {
        auto carrier = unit_type(name, UnitKind::ship, "Rebel, Empire, Pirates, Neutral", 50);
        eawr::units::Spawner hangar;
        hangar.starting.push_back({"Fighter_Squadron", 1, 1});
        carrier.spawner = hangar;
        spawning_tables.units.push_back(carrier);
    }
    auto flag_inputs = synthetic_inputs(spawning_tables);
    for (auto& placement : flag_inputs.placements) if (placement.record == 9) placement.garrison_spawn = true;
    const auto flagged = skirmish::build_start(fixture, flag_inputs);
    expect(static_cast<bool>(flagged), "garrison flag fixture builds");
    if (!flagged) std::cerr << eawr::core::format_diagnostic(flagged.error()) << '\n';
    if (flagged) {
        const auto flag_of = [&](const std::uint32_t record, const std::string_view type) -> std::optional<bool> {
            for (const auto& unit : flagged.value().units)
                if (unit.record == record && unit.type == type) return unit.state.garrison_enabled;
            return std::nullopt;
        };
        expect(flag_of(9, "Crate") == std::optional<bool>(true), "FL-13: a map-placed spawner whose record stores the flag spawns its garrison");
        expect(flag_of(14, "Hulk") == std::optional<bool>(false), "FL-13: a map-placed spawner whose record stores no flag spawns none");
        expect(flag_of(10, "Station_A") == std::optional<bool>(false), "FL-13: a marker-created station spawns none");
    }

    // The new-marker ownership pass removes playable-owned pads but leaves a neutral pad live.
    auto pad_inputs = synthetic_inputs(tables);
    pad_inputs.placements.push_back(object(40, "Playable_Pad_A", "SpaceBuildable", 0, "Rebel", at(15, 15), 0));
    pad_inputs.placements.push_back(object(41, "Playable_Pad_B", "SpaceBuildable", 1, "Empire", at(16, 16), 0));
    auto pads = skirmish::build_start(fixture, pad_inputs);
    expect(static_cast<bool>(pads), "new-marker pad fixture builds");
    if (pads) {
        namespace view = eawr::presentation::godot_backend;
        for (const std::uint32_t record : {40U, 41U}) {
            expect(view::removed_space_record(&pads.value(), record), "playable pad is removed before presentation");
            eawr::scene::SpacePlacementDecision decision{};
            decision.role = eawr::scene::SpaceRole::drawn;
            expect(view::suppress_removed_space_placement(&pads.value(), record, decision), "removed pad is excluded");
            expect(decision.role == eawr::scene::SpaceRole::not_drawable, "removed pad is not composed");
        }
        expect(!view::removed_space_record(&pads.value(), 6), "neutral control is not removed");
        eawr::scene::SpacePlacementDecision neutral{};
        neutral.role = eawr::scene::SpaceRole::drawn;
        expect(!view::suppress_removed_space_placement(&pads.value(), 6, neutral)
            && neutral.role == eawr::scene::SpaceRole::drawn, "neutral control remains eligible for composition");
        expect(std::any_of(pads.value().units.begin(), pads.value().units.end(), [](const auto& unit) {
            return unit.record == 6 && unit.role == skirmish::UnitRole::map_object;
        }), "neutral pad remains a live map object");

        // #6144: the land static composition keeps no placement the start removed. Records 40 and 41 are removed, record 6 is
        // the neutral control; each placement is fully drawable before the strip (asset, transform, a supported surface).
        eawr::scene::Scene land_scene;
        for (const std::uint32_t record : {40U, 41U, 6U}) {
            eawr::scene::Placement placement;
            placement.scene_ordinal = land_scene.placements.size();
            placement.record_ordinal = record;
            placement.object_id = "Static_" + std::to_string(record);
            placement.model_path = "data/art/models/static.alo";
            placement.asset_id = 1;
            placement.transform.emplace();
            eawr::scene::Surface surface;
            surface.supported = true;
            placement.surfaces.push_back(surface);
            placement.effects.push_back({"proxy", "data/art/models/effect.alo", 0, false});
            land_scene.placements.push_back(std::move(placement));
        }
        expect(std::all_of(land_scene.placements.begin(), land_scene.placements.end(),
            [](const auto& placement) { return placement.drawable(); }), "land placements start drawable");
        expect(view::strip_removed_placements(land_scene, nullptr) == 0, "no start strips nothing");
        expect(view::strip_removed_placements(land_scene, &pads.value()) == 2, "the two removed records are stripped");
        for (const auto& placement : land_scene.placements) {
            const bool removed = placement.record_ordinal != 6U;
            expect(placement.drawable() == !removed, "a removed record is not composed; the neutral one still is");
            expect(!removed || (placement.model_path.empty() && placement.surfaces.empty() && placement.effects.empty()
                && placement.asset_id == 0), "a removed record keeps no model, asset, surface or attached effect");
        }
        expect(land_scene.drawable_count() == 1, "only the neutral control is drawable");
    }

    // #6992: the map marker records of the structures the land session draws (pads, pre-built structures) leave the static
    // composition; any other record, including a start unit the session does not draw, keeps its map placement.
    {
        namespace view = eawr::presentation::godot_backend;
        eawr::scene::Scene owned_scene;
        for (const std::uint32_t record : {50U, 51U, 52U}) {
            eawr::scene::Placement placement;
            placement.scene_ordinal = owned_scene.placements.size();
            placement.record_ordinal = record;
            placement.object_id = "Marker_" + std::to_string(record);
            placement.model_path = "data/art/models/static.alo";
            placement.asset_id = 1;
            placement.transform.emplace();
            eawr::scene::Surface surface;
            surface.supported = true;
            placement.surfaces.push_back(surface);
            owned_scene.placements.push_back(std::move(placement));
        }
        expect(view::strip_session_owned_placements(owned_scene, {}) == 0, "no drawn structure strips nothing");
        expect(view::strip_session_owned_placements(owned_scene, {50U, 50U, 99U}) == 1, "only the drawn structure's record is stripped");
        for (const auto& placement : owned_scene.placements)
            expect(placement.drawable() == (placement.record_ordinal != 50U), "a drawn structure's marker is not composed; others are");
    }

    // A faction replacement can supply a crest without a capture profile. Retire only the
    // marker whose live replacement can actually draw, leaving unsupported mod art alone.
    {
        namespace view = eawr::presentation::godot_backend;
        eawr::units::LandStaticObject point;
        point.id = "Custom_Faction_Landing";
        expect(view::land_point_model(point) == view::LandPointModel::none, "unrelated static stays on the map");
        point.reinforcement_point = true;
        expect(view::land_point_model(point) == view::LandPointModel::reinforcement,
            "a non-capturable reinforcement station uses its resolved type");
        std::array<eawr::battle::StartUnit, 4> roots{};
        for (std::size_t i = 0; i < roots.size(); ++i) {
            roots[i].state.entity_id = static_cast<eawr::sim::EntityId>(i + 1);
            roots[i].state.type_id = skirmish::type_id(point.id);
            roots[i].role = eawr::battle::UnitRole::station;
        }
        roots[1].role = eawr::battle::UnitRole::map_object;
        roots[2].map_record = false;
        roots[3].state.type_id = skirmish::type_id("Other_Station");
        const auto stations = view::land_reinforcement_stations(roots, {skirmish::type_id(point.id)});
        expect(stations.size() == 1 && stations.contains(roots.front().state.entity_id)
            && stations.at(roots.front().state.entity_id) == skirmish::type_id(point.id),
            "only a reinforcement replacement with a map record can claim a marker");
        auto control = point;
        control.capture_point = true;
        expect(view::land_point_model(control) == view::LandPointModel::capture,
            "a capturable reinforcement point keeps capture presentation");
        control.reinforcement_point = false;
        expect(view::land_point_model(control) == view::LandPointModel::capture,
            "ordinary capture points still bind");

        eawr::scene::Placement model;
        model.object_id = point.id;
        model.asset_id = 1;
        model.model_path = "custom.alo";
        model.transform.emplace();
        auto& surface = model.surfaces.emplace_back();
        surface.shader = "MeshGloss.fx";
        surface.supported = true;
        eawr::scene::LiveUnitTags tags;
        eawr::scene::Scene markers;
        for (const auto record : {60U, 61U, 62U}) {
            auto& marker = markers.placements.emplace_back(model);
            marker.record_ordinal = record;
            marker.object_id = "Custom_Marker";
        }
        std::vector<std::uint32_t> bound;
        if (view::drawable_land_point(model, tags, 1.0F)) bound.push_back(60U);
        tags.marker = true;
        if (view::drawable_land_point(model, tags, 1.0F)) bound.push_back(61U);
        model.capture_point = true;
        expect(view::drawable_land_point(model, tags, 1.0F)
            && eawr::scene::classify_live_unit(model, tags, false, 1.0F).role == eawr::scene::SpaceRole::marker,
            "a live land capture marker draws its model without changing space marker admission");
        model.capture_point = false;
        model.reinforcement_point = true;
        expect(view::drawable_land_point(model, tags, 1.0F)
            && eawr::scene::classify_live_unit(model, tags, false, 1.0F).role == eawr::scene::SpaceRole::marker,
            "a reinforcement-only marker draws its faction crest on land alone");
        model.surfaces.clear();
        if (view::drawable_land_point(model, tags, 1.0F)) bound.push_back(62U);
        expect(view::strip_session_owned_placements(markers, bound) == 1
            && !markers.placements[0].drawable() && markers.placements[1].drawable() && markers.placements[2].drawable(),
            "only a drawable live crest replaces its marker, once");
    }

    // MPS-6: domains can be extended by GC; order and worker scheduling are irrelevant.
    const auto identity = skirmish::match_identity(inputs);
    expect(identity == skirmish::match_identity(inputs), "match identity is stable across two runs");
    expect(!eawr::core::build_identity().empty(), "configure-time build identity is available to the handshake");
    auto reordered = identity;
    std::reverse(reordered.domains.begin(), reordered.domains.end());
    expect(eawr::sim::compute_match_identity(reordered) == identity, "domain input order has one canonical identity");
    expect(!eawr::sim::validate_match_identity(reordered), "noncanonical domain order is refused");
    auto duplicate = identity;
    duplicate.domains.push_back(duplicate.domains.front());
    duplicate = eawr::sim::compute_match_identity(std::move(duplicate));
    expect(!eawr::sim::validate_match_identity(duplicate), "duplicate domain names are refused");
    auto bad_version = identity;
    bad_version.version = 2;
    bad_version = eawr::sim::compute_match_identity(std::move(bad_version));
    expect(!eawr::sim::validate_match_identity(bad_version), "unsupported match identity versions are refused");
    for (std::size_t index = 0; index < identity.domains.size(); ++index) {
        auto changed = identity;
        changed.domains[index].digest[0] ^= 1U;
        changed = eawr::sim::compute_match_identity(std::move(changed));
        const auto mismatch = eawr::sim::describe_mismatch(identity, changed);
        expect(changed.sha256 != identity.sha256 && mismatch
            && mismatch->code == eawr::sim::match_identity_mismatch_code
            && mismatch->message.find(identity.domains[index].name) != std::string::npos,
            "each changed domain flips the identity and names the mismatch");
        changed = identity;
        ++changed.domains[index].version;
        expect(eawr::sim::compute_match_identity(changed).sha256 != identity.sha256,
            "each domain version participates in the combined identity");
    }
    auto campaign = identity;
    campaign.domains.push_back(eawr::sim::identity_domain("eawr-campaign-setup", "campaign", 1));
    campaign = eawr::sim::compute_match_identity(std::move(campaign));
    const auto additional = eawr::sim::describe_mismatch(identity, campaign);
    expect(additional && additional->message.find("eawr-campaign-setup") != std::string::npos,
        "additional GC domains are named");
    expect(eawr::sim::describe_mismatch(eawr::sim::MatchAgreement{"build-a", identity},
        eawr::sim::MatchAgreement{"build-b", identity}).has_value(), "handshake rejects a different build");

    space_fog_spacing(fixture, start, inputs);
    const auto recorded_setup = skirmish::recording_setup(fixture, start);
    const auto encoded = tactical::write_replay({recorded_setup, 8, {}});
    auto different_arrivals = start;
    different_arrivals.arrivals.rows.clear();
    different_arrivals.arrivals.add(1, "Unplanned_Visual_Type", 120, eawr::battle::ArrivalSource::reinforcement_pool);
    const auto replanned_setup = skirmish::recording_setup(fixture, different_arrivals);
    const auto replanned_bytes = tactical::write_replay({replanned_setup, 8, {}});
    expect(replanned_setup == recorded_setup && encoded && replanned_bytes && encoded.value() == replanned_bytes.value(),
        "arrival plans never enter tactical setup or replay bytes");
    auto original_session = tactical::TacticalSession::create(recorded_setup);
    auto replanned_session = tactical::TacticalSession::create(replanned_setup);
    expect(original_session && replanned_session, "arrival metadata comparison starts both sessions");
    if (original_session && replanned_session) for (int tick = 0; tick < 8; ++tick) {
        const auto original = original_session.value().step(eawr::sim::InlineExecutor{});
        const auto replanned = replanned_session.value().step(eawr::sim::InlineExecutor{});
        expect(original && replanned && original.value().state_sha256 == replanned.value().state_sha256,
            "arrival metadata does not change canonical simulation hashes");
    }
    if (original_session && replanned_session) {
        const auto original_checkpoint = original_session.value().save_checkpoint_state();
        const auto replanned_checkpoint = replanned_session.value().save_checkpoint_state();
        expect(original_checkpoint && replanned_checkpoint
            && original_checkpoint.value() == replanned_checkpoint.value(),
            "arrival plans never enter tactical checkpoint bytes");
    }

    const auto parsed_identity = encoded ? tactical::parse_replay(encoded.value())
        : eawr::core::Result<tactical::TacticalReplay>::failure(encoded.error());
    expect(parsed_identity && parsed_identity.value().setup.match_identity == identity,
        "MTID round trips in v4/v5 replay metadata");
    if (parsed_identity) {
        auto changed_inputs = inputs;
        changed_inputs.ai_data_digest = "changed AI XML";
        const auto refused = skirmish::replay_fixture(fixture, changed_inputs, parsed_identity.value().setup);
        expect(!refused && refused.error().code == eawr::sim::match_identity_mismatch_code
            && refused.error().message.find("ai-data") != std::string::npos,
            "playback refuses mismatched installed content before activation");
    }
    if (encoded) {
        auto corrupt = encoded.value();
        const auto header_size = static_cast<std::size_t>(corrupt[10]) + (static_cast<std::size_t>(corrupt[11]) << 8U);
        const std::array<std::uint8_t, 8> tag{29, 0, 4, 0, 1, 0, 0, 0};
        expect(std::equal(tag.begin(), tag.end(), corrupt.begin() + header_size - tag.size()),
            "V-18: tag 29 carries a single version word");
        corrupt[header_size - 1] ^= 1U;
        expect(!tactical::parse_replay(corrupt), "V-18: an unknown spacing version is refused");
        corrupt = encoded.value();
        const auto digest = std::search(corrupt.begin(), corrupt.end(), identity.sha256.begin(), identity.sha256.end());
        expect(digest != corrupt.end(), "the recording carries the match digest");
        if (digest != corrupt.end()) *digest ^= 1U;
        const auto refused = tactical::parse_replay(corrupt);
        expect(!refused && refused.error().code == eawr::sim::match_identity_invalid_code,
            "corrupt MTID digest is refused at parse time");
    }
    for (const auto version : {2U, 3U, 4U, 5U}) {
        auto legacy = start.setup;
        legacy.match_identity.reset();
        legacy.free_garrisons.clear();
        legacy.match_policy.reset();
        for (auto& unit : legacy.units) unit.garrison_enabled = true;
        if (version == 2 || version == 4) legacy.squadrons.clear();
        if (version == 4 || version == 5) legacy.queue_identities = true;
        const auto bytes = tactical::write_replay({legacy, 8, {}});
        const auto read = bytes ? tactical::parse_replay(bytes.value())
            : eawr::core::Result<tactical::TacticalReplay>::failure(bytes.error());
        expect(bytes && tactical::peek_replay_format_version(bytes.value()) == version
            && read && read.value().setup == legacy, "old v2/v3/v4/v5 replays still load unchanged");
    }
    std::optional<tactical::TacticalReplay> first_record;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto session = tactical::TacticalSession::create(recorded_setup);
        eawr::platform::ThreadWorkerAdapter executor(workers);
        expect(static_cast<bool>(session), "identity recording session starts");
        if (!session) continue;
        for (int tick = 0; tick < 8; ++tick)
            expect(static_cast<bool>(session.value().step(executor)), "identity session advances");
        auto record = session.value().record();
        expect(record.setup.match_identity == identity, "identity is stable on 1/2/4/8 workers");
        if (!first_record) first_record = record;
        expect(record == *first_record, "identity replay agrees on 1/2/4/8 workers");
    }
    {
        const auto directory = std::filesystem::temp_directory_path()
            / ("eawr-match-identity-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(directory / "scripts");
        std::filesystem::create_directories(directory / "xml");
        const auto write = [&](const char* path, const char* text) { std::ofstream(directory / path, std::ios::binary) << text; };
        write("scripts/test.lua", "return 1");
        write("xml/test.xml", "<AI><Value>1</Value></AI>");
        const eawr::vfs::MountSpec mount{.layer_id = "identity-test", .data_root = directory,
            .loose_logical_prefix = "data", .active_archives = {}};
        const auto read = [&]() {
            auto files = eawr::vfs::Vfs::mount(std::span<const eawr::vfs::MountSpec>(&mount, 1));
            return files ? skirmish::read_data_identity(files.value())
                : eawr::core::Result<skirmish::DataIdentity>::failure(files.error());
        };
        // A presentation-only built-in layer must not alter the effective identity;
        // ordinary Revised XML and user-mod winners still do.
        const auto revised = directory / "revised";
        const auto mod = directory / "mod";
        std::filesystem::create_directories(revised / "xml");
        std::filesystem::create_directories(mod / "xml");
        std::ofstream(directory / "xml/SelectionControls.xml") << "stock";
        std::ofstream(revised / "xml/SelectionControls.xml") << "presentation";
        std::ofstream(revised / "xml/RevisedPlanetSearch.xml") << "<Planet_Search/>";
        std::ofstream(revised / "xml/RevisedGiftSFX.xml") << "<SFXEvents/>";
        std::ofstream(revised / "xml/RevisedBuildTray.xml") << "<Revised_Build_Tray/>";
        std::ofstream(revised / "xml/RevisedBuildTrayGroups.xml") << "<Revised_Build_Tray_Groups/>";
        std::ofstream(revised / "xml/RevisedIncomeBreakdown.xml") << "<Revised_Income_Breakdown/>";
        std::ofstream(revised / "xml/RevisedLightScale.xml") << "<Revised_Light_Scale><Sun>1</Sun></Revised_Light_Scale>";
        const eawr::vfs::MountSpec revised_mount{.layer_id = std::string(eawr::vfs::revised_layer_id),
            .data_root = revised, .loose_logical_prefix = "data", .active_archives = {}};
        const eawr::vfs::MountSpec mod_mount{.layer_id = "mod", .data_root = mod,
            .loose_logical_prefix = "data", .active_archives = {}};
        const auto read_layers = [&](const std::vector<eawr::vfs::MountSpec>& specs) {
            auto files = eawr::vfs::Vfs::mount(specs);
            return files ? skirmish::read_data_identity(files.value())
                : eawr::core::Result<skirmish::DataIdentity>::failure(files.error());
        };
        const auto without = read_layers({mount});
        const auto with = read_layers({revised_mount, mount});
        expect(without && with && without.value().ai_data_digest == with.value().ai_data_digest,
            "presentation layer falls back to stock identity");
        std::ofstream(revised / "xml/RevisedPlanetSearch.xml") << "<Planet_Search>restyled</Planet_Search>";
        std::ofstream(revised / "xml/RevisedGiftSFX.xml") << "<SFXEvents><!-- alternate presentation --></SFXEvents>";
        std::ofstream(revised / "xml/RevisedBuildTray.xml") << "<Revised_Build_Tray><Max_Rows>4</Max_Rows></Revised_Build_Tray>";
        std::ofstream(revised / "xml/RevisedBuildTrayGroups.xml") << "<Revised_Build_Tray_Groups><Made_For>x</Made_For></Revised_Build_Tray_Groups>";
        std::ofstream(revised / "xml/RevisedIncomeBreakdown.xml") << "<Revised_Income_Breakdown><Decimals>2</Decimals></Revised_Income_Breakdown>";
        const auto restyled = read_layers({revised_mount, mount});
        expect(without && restyled && without.value().ai_data_digest == restyled.value().ai_data_digest,
            "restyling Revised search and gift presentation leaves identity unchanged");
        if (without && with) {
            auto host = inputs;
            host.script_manifest_digest = with.value().script_manifest_digest;
            host.ai_data_digest = with.value().ai_data_digest;
            auto joiner = inputs;
            joiner.script_manifest_digest = without.value().script_manifest_digest;
            joiner.ai_data_digest = without.value().ai_data_digest;
            const auto host_identity = skirmish::match_identity(host);
            const auto joiner_identity = skirmish::match_identity(joiner);
            expect(!eawr::sim::describe_mismatch(eawr::sim::MatchAgreement{"same-build", host_identity},
                eawr::sim::MatchAgreement{"same-build", joiner_identity}), "layer on and off agree at join");
            expect(host_identity.sha256 == joiner_identity.sha256, "simulation identity remains equal");
            auto host_setup = recorded_setup;
            auto joiner_setup = recorded_setup;
            host_setup.match_identity = host_identity;
            joiner_setup.match_identity = joiner_identity;
            auto host_session = tactical::TacticalSession::create(host_setup);
            auto joiner_session = tactical::TacticalSession::create(joiner_setup);
            expect(host_session && joiner_session, "layer on and off sessions start");
            if (host_session && joiner_session) for (int tick = 0; tick < 8; ++tick) {
                const auto a = host_session.value().step(eawr::sim::InlineExecutor{});
                const auto b = joiner_session.value().step(eawr::sim::InlineExecutor{});
                expect(a && b && a.value().state_sha256 == b.value().state_sha256,
                    "layer on and off sessions have equal simulation digests");
            }
        }
        std::ofstream(revised / "xml/other.xml") << "simulation";
        const auto extra = read_layers({revised_mount, mount});
        expect(without && extra && without.value().ai_data_digest != extra.value().ai_data_digest,
            "other Revised XML remains in identity");
        std::filesystem::remove(revised / "xml/other.xml");
        std::ofstream(mod / "xml/SelectionControls.xml") << "mod";
        const auto override_result = read_layers({mod_mount, revised_mount, mount});
        expect(without && override_result && without.value().ai_data_digest != override_result.value().ai_data_digest,
            "user mod winner remains in identity");
        std::filesystem::remove(mod / "xml/SelectionControls.xml");
        for (const auto name : {"RevisedPlanetSearch.xml", "RevisedGiftSFX.xml", "RevisedBuildTray.xml", "RevisedBuildTrayGroups.xml",
                 "RevisedIncomeBreakdown.xml", "RevisedLightScale.xml", "RevisedMpChat.xml"}) {
            const auto path = mod / "xml" / name;
            std::ofstream(path) << "user mod presentation";
            const auto mod_presentation = read_layers({mod_mount, revised_mount, mount});
            expect(without && mod_presentation && without.value().ai_data_digest != mod_presentation.value().ai_data_digest,
                "user mod search and gift XML remains in identity");
            std::filesystem::remove(path);
        }
        const auto base = read();
        write("scripts/test.lua", "return 2");
        const auto script = read();
        write("scripts/test.lua", "return 1");
        write("xml/test.xml", "<AI><Value>2</Value></AI>");
        const auto ai = read();
        expect(base && script && ai
            && base.value().script_manifest_digest != script.value().script_manifest_digest
            && base.value().ai_data_digest == script.value().ai_data_digest
            && base.value().script_manifest_digest == ai.value().script_manifest_digest
            && base.value().ai_data_digest != ai.value().ai_data_digest,
            "one Lua byte and one AI XML value change their respective effective data domains");
        if (base && script && ai) {
            auto selected = inputs;
            selected.script_manifest_digest = base.value().script_manifest_digest;
            selected.ai_data_digest = base.value().ai_data_digest;
            const auto source_identity = skirmish::match_identity(selected);
            selected.script_manifest_digest = script.value().script_manifest_digest;
            const auto script_identity = skirmish::match_identity(selected);
            selected.script_manifest_digest = base.value().script_manifest_digest;
            selected.ai_data_digest = ai.value().ai_data_digest;
            const auto ai_identity = skirmish::match_identity(selected);
            const auto script_mismatch = eawr::sim::describe_mismatch(source_identity, script_identity);
            const auto ai_mismatch = eawr::sim::describe_mismatch(source_identity, ai_identity);
            expect(script_mismatch && script_mismatch->message.find("script-manifest") != std::string::npos
                && ai_mismatch && ai_mismatch->message.find("ai-data") != std::string::npos,
                "actual source-byte changes flip and name the right match domains");
        }
        const auto lower = revised / "xml/RevisedFixes.xml";
        const auto upper = mod / "xml/RevisedFixes.xml";
        const std::vector<eawr::vfs::MountSpec> layers{mod_mount, revised_mount, mount};
        const auto no_file = read_layers(layers);
        std::ofstream(lower) << R"(<Revised_Fixes><Space_Route_Box Mode="Off"/></Revised_Fixes>)";
        const auto off = read_layers(layers);
        std::ofstream(lower) << R"(<Revised_Fixes><Space_Route_Box Mode="Always"/></Revised_Fixes>)";
        std::ofstream(upper) << "<Revised_Fixes/>";
        const auto active = read_layers(layers);
        std::ofstream(lower) << R"(<Revised_Fixes><!-- same --><Space_Route_Box Mode="ALWAYS"/></Revised_Fixes>)";
        const auto comment = read_layers(layers);
        std::ofstream(lower) << R"(<Revised_Fixes><Space_Route_Box Mode="Missing_Only"/></Revised_Fixes>)";
        const auto different = read_layers(layers);
        expect(no_file && off && active && comment && different
            && no_file.value().ai_data_digest == off.value().ai_data_digest
            && active.value().ai_data_digest == comment.value().ai_data_digest
            && active.value().ai_data_digest != different.value().ai_data_digest,
            "merged settings hash lower copies and ignore comments and empty defaults");
        write("xml/GameObjectFiles.xml", "<Game_Object_Files><File>ships.xml</File></Game_Object_Files>");
        write("xml/ships.xml", R"(<Objects><SpaceUnit Name="Base"/><SpaceUnit Name="Parent"/><SpaceUnit Name="Own"/></Objects>)");
        std::ofstream(lower) << R"(<Revised_Fixes><Space_Route_Box Mode="Missing_Only">
            <Object Name="Base" Mode="Always"/><Object Name="Parent" Mode="Off"/></Space_Route_Box></Revised_Fixes>)";
        std::ofstream(upper) << R"(<REVISED_FIXES><Bad/><space_route_box mode="Always">
            <Object name="parent" mode="bad"/><Object Name="Unknown" Mode="Always"/>
            <Object Name="Own" Mode="Off"/><Object Name="OWN" Mode="Missing_Only"/></space_route_box></REVISED_FIXES>)";
        using Mode = eawr::units::RouteBoxMode;
        const auto settings = [&](const eawr::data::Catalog* catalog = nullptr) {
            auto files = eawr::vfs::Vfs::mount(layers);
            std::vector<eawr::units::InputFile> consumed;
            auto fixes = eawr::units::read_revised_fixes(files.value(), catalog, &consumed);
            expect(consumed.size() == 2, "both settings copies are consumed");
            return fixes;
        };
        const auto unfiltered = settings();
        expect(unfiltered.objects.size() == 4 && unfiltered.objects.contains("unknown") && unfiltered.notes.size() == 2,
            "identity keeps undeclared names without unknown-unit notes");
        const auto files = eawr::vfs::Vfs::mount(layers);
        eawr::data::LoadOptions options;
        options.parse_unregistered_xml = false;
        const auto registry = eawr::data::load_catalog(files.value(), eawr::data::Profile::foc, options);
        expect(static_cast<bool>(registry), "route settings fixture catalog loads");
        const auto merged = settings(registry ? &registry.value().catalog : nullptr);
        expect(!merged.objects.contains("unknown") && merged.canonical() != unfiltered.canonical(),
            "only catalog-backed reads discard undeclared names");
        auto ship = unit_type("Own", UnitKind::ship, "Rebel", 1);
        ship.footprint.collision_x = whole(1);
        ship.footprint.collision_y = whole(2);
        const std::vector<std::string> chain{"Own", "Parent", "Base"};
        expect(merged.global == Mode::always && merged.objects.size() == 3 && merged.notes.size() == 3
            && merged.resolve(chain, ship, tactical::BattleDomain::space) == Mode::missing_only
            && merged.resolve(std::span(chain).subspan(1), ship, tactical::BattleDomain::space) == Mode::off,
            "case, last duplicate, own then nearest parent before higher global, unknown entries ignored");
        for (const auto invalid : {"<Revised_Fixes>", "<Wrong/>"}) {
            std::ofstream(upper) << invalid;
            const auto skipped = settings();
            expect(skipped.global == Mode::missing_only && skipped.objects.size() == 2 && skipped.notes.size() == 1,
                "broken XML or wrong root skips just that layer");
        }
        std::filesystem::remove_all(directory);
    }

    auto garrison_inputs = inputs;
    for (auto& faction : garrison_inputs.faction_forces) faction.garrison_delay_frames = 600;
    const auto registered = skirmish::build_start(fixture, garrison_inputs);
    expect(registered && registered.value().setup.free_garrisons.size() == fixture.slots.size(),
        "FL-14: faction delays bind only lobby players' free starting forces");
    if (registered) for (const auto& binding : registered.value().setup.free_garrisons) {
        expect(binding.delay_frames == 600 && !binding.templates.empty() && !binding.registered.empty(),
            "FL-14: recorded binding retains faction delay, templates and actual objects");
        for (const auto id : binding.registered) {
            const auto unit = std::find_if(registered.value().units.begin(), registered.value().units.end(),
                [id](const auto& value) { return value.state.entity_id == id; });
            expect(unit != registered.value().units.end() && unit->state.owner == binding.player
                && (unit->role == skirmish::UnitRole::craft || (unit->role == skirmish::UnitRole::free_unit && unit->craft == 0)),
                "FL-14: registered objects are free craft/generic companies, never containers or fixture ships");
        }
    }
    auto without_free = fixture;
    without_free.match = start.match;
    without_free.match->free_starting_units = false;
    const auto disabled_free = skirmish::build_start(without_free, garrison_inputs);
    expect(disabled_free && disabled_free.value().setup.free_garrisons.empty(),
        "FL-14: free-starting-units off cannot schedule replenishment");

    // WSS-35: use content for all factions, including modded names; humans and
    // non-lobby players do not acquire controllers from a faction's Basic_AI.
    auto ai_start = start;
    auto ai_inputs = inputs;
    ai_start.players[2].faction = "uNdErWoRlD";
    ai_inputs.factions.push_back({"Underworld", true, false, false, std::nullopt, "AI_Player_Underworld"});
    auto ai = skirmish::ai_setup(ai_start, ai_inputs, tables);
    // WNO-13: forwarding preserves every independent authored fog-state combination.
    for (unsigned flags = 0; flags != 4; ++flags) {
        auto fog_tables = tables;
        fog_tables.units.front().initial_state_visible_under_fow = (flags & 1U) != 0;
        fog_tables.units.front().last_state_visible_under_fow = (flags & 2U) != 0;
        const auto fog_ai = skirmish::ai_setup(ai_start, ai_inputs, fog_tables);
        const auto fog_type = std::find_if(fog_ai.content.types.begin(), fog_ai.content.types.end(), [&](const auto& type) {
            return type.type_id == skirmish::type_id(fog_tables.units.front().id);
        });
        expect(fog_type != fog_ai.content.types.end()
            && fog_type->initial_state_visible_under_fow == ((flags & 1U) != 0)
            && fog_type->last_state_visible_under_fow == ((flags & 2U) != 0),
            "WNO-13: authored initial/last fog-state flags reach typed AI data unchanged");
    }
    expect(ai.players[0].player_type.empty() && !ai.players[0].ai, "WSS-35: the human Rebel has no AI controller");
    expect(ai.players[1].player_type == "BasicEmpire", "WSS-35: Empire retains its authored controller");
    expect(ai.players[2].player_type == "AI_Player_Underworld", "WSS-35: Underworld gets its authored controller");
    expect(ai.players[3].player_type.empty() && !ai.players[3].ai, "WSS-35: non-lobby players retain their control policy");
    expect(ai.players[0].human && !ai.players[1].human && !ai.players[2].human
        && !ai.players[3].human && !ai.players[4].human,
        "GS-05: only the human lobby player contributes to the proposal cap's human count");
    ai_start.players[3].human = true;
    ai = skirmish::ai_setup(ai_start, ai_inputs, tables);
    expect(!ai.players[3].human, "GS-05: non-playable faction players are not active human lobby players");

    auto ffa_tables = tables;
    ffa_tables.units.push_back(unit_type("Station_C", UnitKind::station, "Underworld", 200));
    auto ffa_inputs = ai_inputs;
    ffa_inputs.tables = &ffa_tables;
    ffa_inputs.faction_forces.push_back({"Underworld", {}});
    auto third_station = marker(30, "Team_02_Space_Station", at(1000, 0), 0);
    third_station.marker_for = {{"Station_C", "Underworld"}};
    ffa_inputs.placements.push_back(third_station);
    ffa_inputs.placements.push_back(marker(31, "Team_02_Spawn_Point_Marker", at(1000, 100), 0));
    auto ffa_fixture = fixture;
    ffa_fixture.slots[2].faction = "Underworld";
    ffa_fixture.slots[2].team = 2;
    ffa_fixture.slots[2].fleet.clear();
    const auto ffa_start = skirmish::build_start(ffa_fixture, ffa_inputs);
    expect(static_cast<bool>(ffa_start), "GS-05 / WSS-62: Rebel/Empire/Underworld three-team FFA builds");
    if (!ffa_start) std::cerr << eawr::core::format_diagnostic(ffa_start.error()) << '\n';
    if (ffa_start) {
        const auto ffa_ai = skirmish::ai_setup(ffa_start.value(), ffa_inputs, ffa_tables);
        expect(ffa_ai.players.size() == 5 && ffa_ai.players[0].human && !ffa_ai.players[0].ai
            && ffa_ai.players[1].ai && !ffa_ai.players[1].human && ffa_ai.players[1].player_type == "BasicEmpire"
            && ffa_ai.players[2].ai && !ffa_ai.players[2].human && ffa_ai.players[2].player_type == "AI_Player_Underworld"
            && !ffa_ai.players[3].human && !ffa_ai.players[4].human,
            "GS-05 / WSS-35: FFA preserves both AI controllers and excludes the non-playable players from humans");
        expect(ffa_start.value().players[0].player.team_id == 0 && ffa_start.value().players[1].player.team_id == 1
            && ffa_start.value().players[2].player.team_id == 2,
            "WSS-62: the three factions retain distinct FFA teams");
    }
    ai_start.players[0].human = false;
    ai = skirmish::ai_setup(ai_start, ai_inputs, tables);
    expect(ai.players[0].player_type == "BasicRebel", "WSS-35: AI Rebel retains its authored controller");
    ai_inputs.factions.back().name = "Custom";
    ai_inputs.factions.back().basic_ai = "CustomController";
    ai_start.players[2].faction = "CUSTOM";
    ai = skirmish::ai_setup(ai_start, ai_inputs, tables);
    expect(ai.players[2].player_type == "CustomController", "WSS-35: faction lookup does not hardcode the retail pair");
    ai_inputs.factions.back().basic_ai.clear();
    ai = skirmish::ai_setup(ai_start, ai_inputs, tables);
    expect(ai.players[2].player_type.empty(), "WSS-35: an absent Basic_AI does not invent a fallback controller");

    // Players: lobby slots in slot order, then one per non-playable faction with a skirmish
    // player, in faction order.
    expect(start.players.size() == 5, "three lobby players and the Pirates and Neutral players");
    if (start.players.size() == 5) {
        const auto& rebel = start.players[0];
        expect(rebel.player == tactical::Player{1, 0, skirmish::faction_id("Rebel"), tactical::player_flag_commandable},
               "slot 1 player record");
        expect(rebel.lobby && rebel.human && rebel.start_side == "Team_00", "slot 1 is the human on Team_00");
        expect(rebel.colour && rebel.colour->constant == "MP_Color_Blue", "slot 1 takes the first MP colour");
        expect(start.players[1].colour && start.players[1].colour->constant == "MP_Color_Red",
               "slot 2 takes the second MP colour");
        expect(start.players[2].player.player_id == 3 && start.players[2].colour->constant == "MP_Color_Green",
               "slot 3 takes the third MP colour");
        expect(rebel.income && rebel.production_queue && rebel.population_cap,
               "SK-30, SK-31 (#530): a lobby player earns, builds and has a population cap");
        expect(start.players[3].player == tactical::Player{4, 2, skirmish::faction_id("Pirates"), 0U}
                   && start.players[3].owner_index == 2 && !start.players[3].lobby,
               "Pirates (index 2) is a non-commandable player after the lobby");
        expect(start.players[4].player == tactical::Player{5, 3, skirmish::faction_id("Neutral"), 0U}
                   && start.players[4].owner_index == 3,
               "Neutral (index 3) follows it; playable Empire and player-less Wildlife get none");
        expect(rebel.combat_power_tick_zero == whole(200 + 21 + 50), "team stations, squadron craft sum and cruiser");
        expect(rebel.combat_power_launches == Fixed{}, "FL-13: skirmish stations contribute no authored garrison power");
        expect(start.players[1].combat_power_tick_zero == whole(200 + 21 + 50), "slot 2 power");
        expect(start.players[1].combat_power_launches == Fixed{}, "Station_B has no spawner");
    }

    struct Expected {
        std::string type;
        skirmish::UnitRole role;
        tactical::PlayerId owner;
        std::uint32_t record;
    };
    // WSS-61: both team station markers belong to the first teammate. SK-11
    // retains reverse record order; the teammates receive distinct spawn markers.
    const std::vector<Expected> expected{
        {"Station_A", skirmish::UnitRole::station, 1, 10},
        {"Station_A", skirmish::UnitRole::station, 1, 0},
        {"Fighter_Squadron", skirmish::UnitRole::free_unit, 1, 2},
        {"Cruiser", skirmish::UnitRole::fleet, 1, 2},
        {"Station_B", skirmish::UnitRole::station, 2, 3},
        {"Fighter_Squadron", skirmish::UnitRole::free_unit, 2, 4},
        {"Cruiser", skirmish::UnitRole::free_unit, 2, 4},
        {"Fighter_Squadron", skirmish::UnitRole::free_unit, 3, 1},
        {"Cruiser", skirmish::UnitRole::fleet, 3, 1},
        {"Pad", skirmish::UnitRole::map_object, 5, 6},
        {"Crate", skirmish::UnitRole::map_object, 5, 9},
        {"Beacon", skirmish::UnitRole::map_object, 5, 11}, // non-discardable decoration: Neutral
        {"Buoy", skirmish::UnitRole::map_object, 5, 13},   // owner index past the factions: Neutral
        {"Hulk", skirmish::UnitRole::map_object, 4, 14},
        // #75: each squadron company's craft, in company then member order, on the company's record.
        {"Fighter", skirmish::UnitRole::craft, 1, 2},
        {"Fighter", skirmish::UnitRole::craft, 1, 2},
        {"Fighter", skirmish::UnitRole::craft, 1, 2},
        {"Fighter", skirmish::UnitRole::craft, 2, 4},
        {"Fighter", skirmish::UnitRole::craft, 2, 4},
        {"Fighter", skirmish::UnitRole::craft, 2, 4},
        {"Fighter", skirmish::UnitRole::craft, 3, 1},
        {"Fighter", skirmish::UnitRole::craft, 3, 1},
        {"Fighter", skirmish::UnitRole::craft, 3, 1},
    };
    expect(start.units.size() == expected.size(),
           "unit count (the SpaceProp is not a unit; the Empire Box and Wildlife Debris are deleted)");
    const std::vector<std::tuple<std::uint32_t, std::string, std::string, skirmish::Removal>> removed_expected{
        {8, "Box", "Empire", skirmish::Removal::playable_faction},
        {12, "Debris", "Wildlife", skirmish::Removal::no_player}};
    std::vector<std::tuple<std::uint32_t, std::string, std::string, skirmish::Removal>> removed;
    for (const auto& entry : start.removed) removed.emplace_back(entry.record, entry.type, entry.faction, entry.reason);
    expect(removed == removed_expected, "a playable faction's object and a discardable decoration are deleted");
    for (std::size_t index = 0; index < expected.size() && index < start.units.size(); ++index) {
        const auto& unit = start.units[index];
        const auto label = "unit " + std::to_string(index + 1) + " " + expected[index].type;
        expect(unit.state.entity_id == index + 1U, label + ": entity ID");
        expect(unit.type == expected[index].type && unit.state.type_id == skirmish::type_id(expected[index].type),
               label + ": type");
        expect(unit.role == expected[index].role, label + ": role");
        expect(unit.state.owner == expected[index].owner, label + ": owner");
        expect(unit.record == expected[index].record, label + ": record");
        expect(unit.state.order == tactical::Order{}, label + ": no order");
    }
    if (start.units.size() == expected.size()) {
        // Station at its marker, rotated by the marker yaw (90 degrees: +X to +Y).
        const auto& station = start.units[1].state;
        expect(station.position == at(100, 200), "station on its marker");
        expect(station.rotation.x == Fixed{} && station.rotation.y == Fixed{}, "yaw-only quaternion");
        expect(near(station.rotation.z, 11863283) && near(station.rotation.w, 11863283), "90 degree yaw quaternion");
        const auto matrix = eawr::sim::math::to_matrix(station.rotation, station.position);
        expect(matrix && near(matrix.value().rows[0][0], 0) && near(matrix.value().rows[1][0], Fixed::scale),
               "the station's +X axis points along +Y");
        // Companies without collision bounds stand on the spawn marker (PL-02); slot 3 is team
        // 0's second player.
        expect(start.units[2].state.position == at(30, 40) && start.units[3].state.position == at(30, 40),
               "slot 1 companies on the first team-0 spawn marker in search order");
        expect(start.units[7].state.position == at(10, 20), "slot 3 on the second team-0 spawn marker in search order");
        expect(start.units[2].state.rotation.z == Fixed::from_raw(Fixed::scale) && start.units[2].state.rotation.w == Fixed{},
               "180 degree yaw is exact");
        expect(start.units[2].craft == 3 && start.units[2].craft_type == "Fighter", "squadron craft");
        expect(start.units[0].reveal_range == whole(2000) && start.units[3].reveal_range == whole(1200)
                   && start.units[2].reveal_range == whole(800),
               "reveal ranges from the tables; a squadron company reveals with its container's range");
        expect(start.units[2].combat_power == whole(21), "squadron power is the craft sum");
        expect(start.units[0].state.position == at(300, 400) && start.units[0].hull == whole(1600)
                   && start.units[0].victory_relevant,
               "slot 1 station on team 0's last station marker, with hull and victory flag");
        expect(!start.units[9].dropped_orientation_degrees, "a yaw-only map object drops nothing");
        expect(start.units[10].dropped_orientation_degrees == Vec3{whole(10), whole(20), whole(30)},
               "roll and pitch of a map object are reported");
        expect(start.units[10].yaw_degrees == whole(30), "the map object keeps its yaw");
    }

    expect(start.launches.empty(), "FL-13: skirmish stations have no authored garrison launches");
    for (const auto& unit : start.units) {
        expect(unit.state.garrison_enabled == (unit.role != skirmish::UnitRole::station),
            "FL-13: only marker-created skirmish stations disable garrison spawning");
    }

    std::vector<std::pair<std::uint32_t, skirmish::MarkerUse>> markers;
    for (const auto& entry : start.markers) markers.emplace_back(entry.record, entry.use);
    const std::vector<std::pair<std::uint32_t, skirmish::MarkerUse>> expected_markers{
        {0, skirmish::MarkerUse::station}, {1, skirmish::MarkerUse::spawn}, {2, skirmish::MarkerUse::spawn},
        {3, skirmish::MarkerUse::station}, {4, skirmish::MarkerUse::spawn}, {5, skirmish::MarkerUse::base_position},
        {10, skirmish::MarkerUse::station}};
    expect(markers == expected_markers, "markers in record order with their use");

    expect(start.setup.seed == 5, "fixture seed");
    expect(start.setup.content_identity == eawr::units::content_identity(tables), "content identity is the tables'");
    expect(start.setup.players.size() == start.players.size() && start.setup.units.size() == start.units.size(),
           "setup mirrors the start");
    expect(static_cast<bool>(tactical::validate_setup(start.setup)), "setup validates");

    // The sensor table (#271): every type with a sensor range, sorted by type ID. The
    // craft authors a range but has no REVEAL; the squadron reveals through its container.
    const auto sensors = skirmish::sensor_table(tables);
    expect(sensors.size() == 3 && static_cast<bool>(tactical::validate_sensors(sensors)), "three sensor profiles");
    auto fog_tables = tables;
    auto& fog_type = fog_tables.units.front();
    fog_type.multisample_fow = true;
    fog_type.dense_fow_multiplier = Fixed::from_raw(Fixed::scale / 5);
    fog_type.scale_factor = whole(2);
    fog_type.footprint.custom_hard_x = whole(40);
    fog_type.footprint.collision_x = whole(100);
    fog_type.footprint.collision_y = whole(300);
    fog_type.fog_box_offset = {whole(5), whole(-7), Fixed{}};
    fog_type.collision = eawr::units::CollisionBounds{{whole(-100), whole(-200), Fixed{}},
        {whole(100), whole(400), Fixed{}}};
    const auto fog_sensors = skirmish::sensor_table(fog_tables);
    const auto fog_sensor = std::find_if(fog_sensors.begin(), fog_sensors.end(), [&](const auto& profile) {
        return profile.type_id == skirmish::type_id(fog_type.id);
    });
    expect(fog_sensor != fog_sensors.end() && fog_sensor->multisample
        && fog_sensor->dense_multiplier == fog_type.dense_fow_multiplier
        && fog_sensor->half_extents == eawr::sim::math::Vec2{whole(80), whole(600)}
        && fog_sensor->box_offset == eawr::sim::math::Vec2{whole(10), whole(-14)}
        && fog_sensor->flash_offset == Vec3{Fixed{}, whole(100), Fixed{}}
        && fog_sensor->flash_radius == whole(300), "V-21/V-19: hard sample extents and model flash bounds stay distinct");
    eawr::units::ObstacleType fog_obstacle;
    fog_obstacle.id = "Dense_Hazard";
    fog_obstacle.scale_factor = whole(99);
    fog_obstacle.footprint.space_obstacle = true;
    fog_obstacle.footprint.obstacle_radius = whole(400);
    fog_obstacle.footprint.custom_soft_radius = whole(900);
    fog_obstacle.footprint.hazard.nebula = true;
    fog_obstacle.footprint.hazard.obstacle_offset = {whole(100), whole(-200), Fixed{}};
    fog_tables.obstacles.push_back(fog_obstacle);
    auto dense_inputs = synthetic_inputs(fog_tables);
    dense_inputs.placements.clear();
    dense_inputs.map_extents = std::pair<std::uint32_t, std::uint32_t>{0x464b2000U, 0x464b2000U};
    skirmish::MapPlacement dense_placement;
    dense_placement.type = fog_obstacle.id;
    dense_placement.position = Vec3{whole(300), whole(400), Fixed{}};
    dense_inputs.placements.push_back(dense_placement);
    const auto dense_rules = skirmish::fog_rules(dense_inputs, skirmish::SpaceFogContext::campaign);
    expect(dense_rules && dense_rules.value() && dense_rules.value()->dense_circles.size() == 1
        && dense_rules.value()->dense_circles.front().centre == Vec3{whole(400), whole(200), Fixed{}}
        && dense_rules.value()->dense_circles.front().radius == whole(400),
        "V-22/WHZ-09: dense map circle uses raw offset/radius, ignoring scale and soft radius");
    {
        // WGT-30 (legacy #11880): the odds values bind beside the fog grid of a campaign battle, never of a skirmish.
        auto odds_tables = fog_tables;
        odds_tables.constants.overrun_multiple = whole(7);
        auto odds_inputs = dense_inputs;
        odds_inputs.tables = &odds_tables;
        const auto defaulted = skirmish::fog_rules(odds_inputs, skirmish::SpaceFogContext::campaign);
        expect(defaulted && defaulted.value() && defaulted.value()->overrun_first_frame == 300,
            "WGT-30/WGM-93: an omitted minimum time is ten seconds");
        odds_tables.constants.overrun_seconds = whole(100);
        const auto bound = skirmish::fog_rules(odds_inputs, skirmish::SpaceFogContext::campaign);
        expect(bound && bound.value() && bound.value()->overrun_multiple == whole(7) && bound.value()->overrun_first_frame == 3000,
            "WGT-30: the authored multiple and minimum time bind");
        const auto standalone = skirmish::fog_rules(odds_inputs);
        expect(standalone && standalone.value() && standalone.value()->overrun_multiple == Fixed{}, "WGT-30: a skirmish binds no multiple");
        expect(dense_rules && dense_rules.value() && dense_rules.value()->overrun_multiple == Fixed{}, "WGT-30: an omitted multiple is off");
    }
    {
        // Reproduce the live recorder's order: skip placements, bind skipped
        // types, then construct the recording header from the resulting start.
        auto skipped_start = start;
        const auto before = skipped_start.setup.units.size();
        eawr::core::Diagnostic skipped;
        skipped.message = "skipped unit type 'Cruiser': synthetic unsupported placement";
        const std::vector<eawr::core::Diagnostic> diagnostics{skipped};
        skirmish::drop_skipped_starts(skipped_start, diagnostics);
        skirmish::bind_skipped_types(skipped_start, skirmish::skipped_type_ids(diagnostics));
        const auto setup = skirmish::recording_setup(fixture, skipped_start);
        expect(setup.first_free_entity_id && setup.units.size() < before && !setup.campaign
            && setup.skirmish && !setup.skirmish->campaign_origin,
            "skipped skirmish placement records an allocator without campaign origin");
        tactical::TacticalContent live_content;
        live_content.fog = skirmish::fog_rules(dense_inputs).value();
        auto live = tactical::TacticalSession::create(setup, live_content);
        expect(static_cast<bool>(live), "skirmish with a skipped placement starts with its live fog policy");
        if (live) {
            const auto live_replay = tactical::write_replay(live.value().record());
            const auto replay = live_replay ? tactical::parse_replay(live_replay.value())
                : eawr::core::Result<tactical::TacticalReplay>::failure(live_replay.error());
            expect(static_cast<bool>(replay), "skipped skirmish live recording round-trips");
            if (replay) {
                const auto context = skirmish::replay_fog_context(replay.value().setup);
                expect(static_cast<bool>(context), "recorded skirmish identity disambiguates its shared allocator");
                const auto replay_fog = context ? skirmish::fog_rules(dense_inputs, context.value())
                    : eawr::core::Result<std::optional<tactical::FogRules>>::failure(context.error());
                expect(replay.value().setup.first_free_entity_id == setup.first_free_entity_id
                    && context && context.value().origin == skirmish::SpaceFogContext::skirmish && replay_fog
                    && replay_fog.value() && replay_fog.value()->dense_circles.empty(),
                    "viewer and headless replay retain skirmish fog despite the recorded allocator");
            }
        }
    }
    // V-22: normal skirmish setup does not activate the shared density mask.
    // Exercise each data flag, independent of type name, and both source locations.
    for (unsigned flag = 0; flag < 4; ++flag) {
        auto& hazard = fog_tables.obstacles.back().footprint.hazard;
        hazard.nebula = flag == 0;
        hazard.asteroid_field = flag == 1;
        hazard.impassable_asteroid = flag == 2;
        hazard.ion_storm = flag == 3;
        const auto campaign_fog = skirmish::fog_rules(dense_inputs, skirmish::SpaceFogContext::campaign);
        expect(campaign_fog && campaign_fog.value() && campaign_fog.value()->dense_circles.size() == 1,
            "V-22: campaign entry keeps the authored hazard mask");
        const auto skirmish_fog = skirmish::fog_rules(dense_inputs);
        expect(skirmish_fog && skirmish_fog.value() && skirmish_fog.value()->dense_circles.empty(),
            "V-22: skirmish hazard flags do not activate dense fog");
        if (!skirmish_fog || !skirmish_fog.value()) continue;
        const std::vector<tactical::Player> players{{1, 0, 1, tactical::player_flag_commandable}};
        std::vector<std::uint8_t> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            for (const auto source_inside : {false, true}) {
                tactical::FogCells cells(*skirmish_fog.value(), players);
                const auto source = source_inside ? at(400, 200) : at(1300, 200);
                const std::vector<tactical::FogRevealer> revealers{
                    {1, 1, source, whole(1000), Fixed::from_raw(Fixed::scale / 5)}};
                expect(static_cast<bool>(cells.advance(0, false, revealers, executor)),
                    "V-22: full skirmish reveal succeeds");
                expect(cells.revealed(0, source_inside ? at(1300, 200) : at(400, 200)),
                    "V-22: a contact at 0.9R appears across the field boundary in either direction");
                expect(cells.revealed(0, {source.x, whole(1100), Fixed{}})
                    && !cells.revealed(0, {source.x, whole(1300), Fixed{}}),
                    "V-22: open-space contacts retain the same normal range cutoff");
                if (!source_inside) {
                    std::vector<std::uint8_t> bytes;
                    cells.append_state(bytes);
                    if (reference.empty()) reference = bytes;
                    else expect(bytes == reference, "V-22: skirmish fog equals across 1/2/4/8 workers");
                }
            }
        }
    }
    fog_tables.obstacles.back().footprint.hazard = fog_obstacle.footprint.hazard;
    {
        // V-22: the same contacts in a battle launched from the campaign. Field centre (400, 200), radius 400; the
        // scout sees 1000 far, 200 into dense cells. A checkpoint taken in between keeps the mask.
        const auto scout_type = skirmish::type_id("V22_Scout");
        const auto contact_type = skirmish::type_id("V22_Contact");
        const auto mask = skirmish::fog_rules(dense_inputs, skirmish::SpaceFogContext::campaign);
        const auto open = skirmish::fog_rules(dense_inputs, skirmish::SpaceFogContext::skirmish);
        expect(mask && mask.value() && open && open.value(), "V-22: both fog policies are built");
        const auto seen = [&](const tactical::FogRules& rules, const Vec3 scout, const Vec3 contact,
                              const std::size_t workers, std::vector<std::string>& hashes) {
            tactical::TacticalSetup setup;
            setup.seed = 7;
            setup.players = {{1, 1, 1, tactical::player_flag_commandable}, {2, 2, 2, tactical::player_flag_commandable}};
            setup.units.resize(2);
            setup.units[0].entity_id = 1; setup.units[0].type_id = scout_type; setup.units[0].owner = 1; setup.units[0].position = scout;
            setup.units[1].entity_id = 2; setup.units[1].type_id = contact_type; setup.units[1].owner = 2; setup.units[1].position = contact;
            for (auto& placed : setup.units) placed.rotation = eawr::sim::math::identity_quat();
            tactical::TacticalContent content;
            content.sensors = {{scout_type, whole(1000)}};
            content.sensors.front().dense_multiplier = Fixed::from_raw(Fixed::scale / 5);
            content.fog = rules;
            auto created = tactical::TacticalSession::create(setup, content);
            expect(static_cast<bool>(created), "V-22: the sight session is created");
            if (!created) return false;
            auto session = std::move(created).value();
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::array<bool, 2> visible{};
            for (std::size_t half = 0; half < 2; ++half) {
                for (int tick = 0; tick < 40; ++tick) {
                    const auto stepped = session.step(executor);
                    expect(static_cast<bool>(stepped), "V-22: the sight session steps");
                    if (!stepped) return false;
                    hashes.push_back(stepped.value().state_sha256);
                }
                const auto instances = session.snapshot()->instances();
                const auto found = std::find_if(instances.begin(), instances.end(),
                    [](const auto& instance) { return instance.entity_id == 2; });
                visible[half] = found != instances.end() && (found->visible_to & 1U) != 0;
                if (half == 1) break;
                const auto saved = session.save_checkpoint_state();
                auto loaded = tactical::TacticalSession::create(setup, content);
                expect(saved && loaded && loaded.value().load_checkpoint_state(saved.value()).has_value()
                    && loaded.value().canonical_state_bytes() == session.canonical_state_bytes(),
                    "V-22: a checkpoint between the two looks restores the fog");
                if (loaded) session = std::move(loaded).value();
            }
            expect(visible[0] == visible[1], "V-22: sight is the same before and after loading");
            return visible[1];
        };
        struct Look { Vec3 scout, contact; bool campaign, skirmish; const char* what; };
        const Look looks[]{{at(1300, 200), at(400, 200), false, true, "900 into the field"},
            {at(550, 200), at(400, 200), true, true, "150 inside the field"},
            {at(400, 200), at(1300, 200), true, true, "900 out of the field"},
            {at(1300, 200), at(2200, 200), true, true, "900 in open space"},
            {at(1300, 200), at(2800, 200), false, false, "1500 in open space"}};
        for (const auto& look : looks) {
            std::vector<std::string> campaign_reference, skirmish_reference;
            for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
                std::vector<std::string> campaign_hashes, skirmish_hashes;
                if (mask && mask.value()) expect(seen(*mask.value(), look.scout, look.contact, workers, campaign_hashes) == look.campaign,
                    std::string("V-22: campaign sight ") + look.what);
                if (open && open.value()) expect(seen(*open.value(), look.scout, look.contact, workers, skirmish_hashes) == look.skirmish,
                    std::string("V-22: skirmish sight ") + look.what);
                if (workers == 1) { campaign_reference = campaign_hashes; skirmish_reference = skirmish_hashes; }
                else expect(campaign_hashes == campaign_reference && skirmish_hashes == skirmish_reference,
                    "V-22: sight hashes equal across 1/2/4/8 workers");
            }
        }
    }
    auto& collision_unit = fog_tables.units.front();
    collision_unit.id = "SYNTH_QLU1MOI5PTT3";
    collision_unit.table_order = 10;
    collision_unit.footprint = fog_obstacle.footprint;
    collision_unit.footprint.obstacle_radius = whole(100);
    fog_tables.obstacles.back().id = "SYNTH_OIVRHNPFF4K4";
    fog_tables.obstacles.back().table_order = 1;
    dense_inputs.placements.front().type = collision_unit.id;
    auto collision_fog = skirmish::fog_rules(dense_inputs, skirmish::SpaceFogContext::campaign);
    expect(collision_fog && collision_fog.value() && collision_fog.value()->dense_circles.size() == 1
        && collision_fog.value()->dense_circles.front().radius == whole(400),
        "fog uses the earlier obstacle on a unit-obstacle CRC collision");
    fog_tables.obstacles.back().table_order = 20;
    collision_fog = skirmish::fog_rules(dense_inputs, skirmish::SpaceFogContext::campaign);
    expect(collision_fog && collision_fog.value() && collision_fog.value()->dense_circles.size() == 1
        && collision_fog.value()->dense_circles.front().radius == whole(100),
        "fog uses the earlier unit on a unit-obstacle CRC collision");
    for (const auto* id : {"Station_A", "Cruiser", "Fighter_Squadron"}) {
        expect(std::any_of(sensors.begin(), sensors.end(),
                   [&](const tactical::SensorProfile& profile) { return profile.type_id == skirmish::type_id(id); }),
               std::string("sensor profile for ") + id);
    }
    // Sensors change the tick-zero snapshot, never the state hash.
    const auto sensed = tactical::TacticalSession::create(start.setup, sensors);
    const auto blind = tactical::TacticalSession::create(start.setup);
    expect(sensed && blind && sensed.value().state_sha256() == blind.value().state_sha256()
               && sensed.value().snapshot()->sha256() != blind.value().snapshot()->sha256(),
           "the sensor table feeds the snapshot, not the state");

    if (sensed && blind) {
        // Supply loaded content independently of the sensor count argument: the census
        // must read every tick-zero value from the actual session.
        const skirmish::CensusTickZero tick_zero{sensed.value().completed_tick(), sensed.value().state_sha256(),
            sensed.value().snapshot()->sha256(), sensed.value().next_entity_id()};
        const auto loaded_census = skirmish::census_json(start.setup, nullptr, {}, &tick_zero);
        expect(loaded_census && loaded_census.value().find(sensed.value().snapshot()->sha256()) != std::string::npos
                   && loaded_census.value().find(sensed.value().state_sha256()) != std::string::npos,
               "census uses the loaded session tick-zero snapshot and state");
    }

    // The census with and without the start agree on everything the setup holds.
    const auto named = skirmish::census_json(start.setup, &start);
    const auto bare = skirmish::census_json(start.setup, nullptr);
    expect(named && bare, "census builds with and without the start");
    if (named && bare) {
        std::istringstream left(named.value());
        std::istringstream right(bare.value());
        std::vector<std::string> named_lines;
        std::vector<std::string> bare_lines;
        for (std::string line; std::getline(left, line);) named_lines.push_back(line);
        for (std::string line; std::getline(right, line);) bare_lines.push_back(line);
        std::size_t rows = 0;
        for (const auto& line : bare_lines) {
            if (line.rfind("  \"tick_zero\"", 0) == 0) {
                expect(std::find(named_lines.begin(), named_lines.end(), line) != named_lines.end(),
                       "tick-zero hashes agree");
            }
            if (line.rfind("    {\"player_id\"", 0) != 0 && line.rfind("    {\"entity_id\"", 0) != 0) continue;
            const auto stem = line.substr(0, line.find_last_of('}'));
            const bool found = std::any_of(named_lines.begin(), named_lines.end(),
                [&](const std::string& other) { return other.rfind(stem + ", ", 0) == 0; });
            expect(found, "named census extends the bare row: " + stem);
            ++rows;
        }
        expect(rows == start.players.size() + start.units.size(), "bare census lists every player and unit");
        expect(bare.value().find("\"source\": \"replay\"") != std::string::npos
                   && named.value().find("\"source\": \"fixture\"") != std::string::npos,
               "census source");
        expect(named.value().find("\"simulated\": false") == std::string::npos, "disabled station garrisons are absent from the census");
        expect(named.value().find("{\"record\": 8, \"type\": \"Box\", \"faction\": \"Empire\", \"reason\": \"playable_faction\"}")
                   != std::string::npos,
               "the census lists the deleted map objects");
    }
}


// SK-20b: a mod's other team structure markers (research and defence station positions) are replaced like the
// Space_Station marker: one object per marker for the team's first player, chosen by the faction in the candidate's
// Affiliation. A marker with no candidate for the faction, or whose candidate type is not loaded, stays unreplaced,
// and so does a marker of the wrong class, of a team nobody plays, or a second player's share of the team's markers.
void synthetic_other_station_markers() {
    // Retail replaces only the structure-marker class; a plain marker-class object keeps its list for other readers.
    const auto structure_marker = [](const std::uint32_t record, std::string name, const Vec3 position) {
        auto placement = marker(record, std::move(name), position, 0);
        placement.element = "MultiplayerStructureMarker";
        return placement;
    };
    auto tables = synthetic_tables();
    const auto base_tables = tables;
    tables.units.push_back(unit_type("Research_A", UnitKind::station, "Rebel", 100));
    tables.units.push_back(unit_type("Research_B", UnitKind::station, "Empire", 100));
    tables.units.push_back(unit_type("Defence_Static", UnitKind::station, "Neutral, Rebel, Empire", 50));
    const auto fixture = synthetic_fixture();
    auto inputs = synthetic_inputs(tables);
    for (const std::uint32_t record : {20U, 21U}) {
        auto research = structure_marker(record,
            record == 20U ? "Team_00_Space_Research_Station" : "team_01_space_research_station", at(500, 600));
        research.marker_for = {{"Research_B", "Empire"}, {"Research_A", "Rebel"}};
        inputs.placements.push_back(research);
    }
    auto defence = structure_marker(22, "Team_00_Space_Defence_Station", at(700, 800));
    defence.marker_for = {{"Defence_Static", "Neutral, Rebel, Empire"}};
    inputs.placements.push_back(defence);
    auto other_faction = structure_marker(23, "Team_00_Space_Odd_Station", at(900, 100));
    other_faction.marker_for = {{"Station_C", "Underworld"}};
    inputs.placements.push_back(other_faction);
    auto unloaded = structure_marker(24, "Team_00_Space_Unloaded_Station", at(950, 150));
    unloaded.marker_for = {{"Not_Loaded", "Rebel"}};
    inputs.placements.push_back(unloaded);
    auto plain = marker(25, "Shipyard_1_Marker", at(960, 160), 0);
    plain.marker_for = {{"Research_A", "Rebel"}};
    inputs.placements.push_back(plain);
    // The class gate: a Marker-class object with the team prefix and a candidate list is not a structure marker.
    auto wrong_class = marker(26, "Team_00_Space_Plain_Station", at(970, 170), 0);
    wrong_class.marker_for = {{"Plain_Type", "Rebel"}};
    inputs.placements.push_back(wrong_class);
    // A team with no lobby slot keeps its markers.
    auto idle_team = structure_marker(27, "Team_02_Space_Research_Station", at(980, 180));
    idle_team.marker_for = {{"Research_A", "Rebel"}};
    inputs.placements.push_back(idle_team);
    // A second marker of team 0, to pin the order among replaced markers.
    auto extra = structure_marker(28, "Team_00_Space_Extra_Station", at(990, 190));
    extra.marker_for = {{"Defence_Static", "Neutral, Rebel, Empire"}};
    inputs.placements.push_back(extra);

    const auto built = skirmish::build_start(fixture, inputs);
    expect(static_cast<bool>(built), "SK-20b: a start with research and defence station markers builds");
    if (!built) {
        std::cerr << eawr::core::format_diagnostic(built.error()) << '\n';
        return;
    }
    const auto& start = built.value();
    const auto placed = [&](const std::uint32_t record) {
        return std::count_if(start.units.begin(), start.units.end(), [&](const auto& unit) { return unit.record == record; });
    };
    const auto find_unit = [&](const std::uint32_t record) {
        return std::find_if(start.units.begin(), start.units.end(), [&](const auto& unit) { return unit.record == record; });
    };
    const auto research_a = find_unit(20);
    expect(research_a != start.units.end() && research_a->type == "Research_A" && research_a->state.owner == 1
            && research_a->role == skirmish::UnitRole::station && research_a->state.position == at(500, 600),
        "SK-20b: the team 0 research marker becomes the Rebel candidate, owned by the team's first player, on the marker");
    const auto research_b = find_unit(21);
    expect(research_b != start.units.end() && research_b->type == "Research_B" && research_b->state.owner == 2,
        "SK-20b: the team 1 research marker becomes the Empire candidate for the Empire player");
    const auto static_defence = find_unit(22);
    expect(static_defence != start.units.end() && static_defence->type == "Defence_Static" && static_defence->state.owner == 1,
        "SK-20b: a defence marker whose candidate lists the faction among several affiliations is replaced");
    expect(placed(20) == 1 && placed(21) == 1 && placed(22) == 1, "SK-20b: each marker is replaced exactly once");
    expect(placed(23) == 0, "SK-20b: a marker with no candidate for the team's faction stays unreplaced");
    expect(placed(24) == 0, "SK-20b: a marker whose candidate type is not loaded stays unreplaced");
    expect(placed(25) == 0, "SK-20b: a candidate list on a marker outside the team prefix is not a team structure");
    expect(placed(26) == 0, "SK-20b: a team-prefixed Marker-class object with a candidate list is not replaced");
    expect(placed(27) == 0, "SK-20b: the markers of a team with no lobby slot stay unreplaced");
    expect(placed(28) == 1, "SK-20b: a further team 0 structure marker is replaced once");
    // Slot 3 is the second Rebel player of team 0: it owns none of the team's stations.
    expect(std::none_of(start.units.begin(), start.units.end(), [](const auto& unit) {
        return unit.state.owner == 3 && unit.role == skirmish::UnitRole::station;
    }), "SK-20b: a second player of the team gets no share of the team's structure markers");
    const auto index_of = [&](const std::uint32_t record) {
        return std::distance(start.units.begin(), find_unit(record));
    };
    expect(index_of(0) < index_of(28) && index_of(10) < index_of(28) && index_of(28) < index_of(22)
            && index_of(22) < index_of(20),
        "SK-20b: the Space_Station units come first, then the other markers in reverse record order");
    expect(!start.units.empty() && start.units.front().type == "Station_A" && start.units.front().record == 10,
        "SK-20b: the Space_Station marker's station is still the first unit");
    for (const std::uint32_t record : {20U, 21U, 22U}) {
        expect(std::any_of(start.markers.begin(), start.markers.end(), [&](const auto& entry) {
            return entry.record == record && entry.use == skirmish::MarkerUse::station;
        }), "SK-20b: the replaced marker is listed with the station use");
    }

    // The same start on the content without those types needs them loaded first: the closure names them for the
    // factions of the lobby slots only.
    auto unloaded_tables = base_tables;
    auto unloaded_inputs = inputs;
    unloaded_inputs.tables = &unloaded_tables;
    const auto missing = skirmish::missing_start_types(fixture, unloaded_inputs, unloaded_tables);
    expect(missing == std::set<std::string>{"Defence_Static", "Not_Loaded", "Research_A", "Research_B"},
        "SK-20b: the closure names the structure-marker candidates of the slot factions' teams, no other faction's, "
        "no Marker-class object's and no unoccupied team's");
}

// SK-20 (legacy #10092): a mod map whose script brings its own bases authors base and spawn markers but no station
// marker. The start goes ahead without a pre-built station for that team and says so in the load summary.
void synthetic_no_station_markers() {
    const auto tables = synthetic_tables();
    const auto fixture = synthetic_fixture();
    auto inputs = synthetic_inputs(tables);
    std::erase_if(inputs.placements, [](const auto& placement) { return placement.record == 3U; }); // team 1's only station
    const auto built = skirmish::build_start(fixture, inputs);
    expect(static_cast<bool>(built), "SK-20: a team without a station marker does not refuse the start");
    if (!built) {
        std::cerr << eawr::core::format_diagnostic(built.error()) << '\n';
        return;
    }
    const auto& start = built.value();
    expect(std::none_of(start.units.begin(), start.units.end(), [](const auto& unit) {
        return unit.state.owner == 2 && unit.role == skirmish::UnitRole::station;
    }), "SK-20: no station is invented for the team without a marker");
    expect(std::any_of(start.units.begin(), start.units.end(), [](const auto& unit) {
        return unit.state.owner == 1 && unit.role == skirmish::UnitRole::station;
    }), "SK-20: the other team keeps its station");
    expect(std::any_of(start.units.begin(), start.units.end(), [](const auto& unit) { return unit.state.owner == 2; }),
        "SK-20: the team without a station keeps its starting forces");
    const auto notes = std::count_if(start.load_notes.begin(), start.load_notes.end(), [](const auto& row) {
        return row.code == "EAWR-LOAD-0460" && row.object == "Team_01";
    });
    expect(notes == 1, "SK-20: the load summary names the team without a station marker once");
}

} // namespace skirmish_start_test_support
