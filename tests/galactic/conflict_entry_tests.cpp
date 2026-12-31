#include "galactic_support.hpp"
#include "../support/temp_dir.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/campaign/conflict_entry.hpp"
#include "eawr/campaign/space_rule_inputs.hpp"
#include "eawr/campaign/debug_console_live.hpp"
#include "eawr/campaign/standalone_replay.hpp"
#include "eawr/campaign/space_entry.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/campaign/synthetic.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/platform/live_game_session.hpp"
#include "eawr/platform/campaign_service_configuration.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/skirmish/start.hpp"
#include "eawr/assets/map.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "../../src/campaign/battle_return_internal.hpp"

#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <sstream>

namespace {
using namespace eawr;
namespace tactical = sim::tactical;
using galactic_test::expect;
using sim::math::Fixed;
Fixed whole(const std::int64_t n) { return Fixed::from_integer(n).value(); }

units::UnitTables synthetic_tables() {
    units::UnitTables tables;
    for (const auto tag : {"Object_Max_Health_Multiplier_Space", "Hull_Vs_Hard_Points_Health_Constraint",
        "Engines_Disabled_Speed_Modifier", "Health_Low_Percent_Threshold", "ShieldRechargeIntervalInSecs",
        "Depleted_Shield_Disable_Time", "Depleted_Shield_Damage_Increment", "Depleted_Shield_Regen_Cap",
        "EnergyRechargeIntervalInSecs", "EnergyToShieldExchangeRate", "Object_Max_Speed_Multiplier_Space",
        "XYExpansionDistanceSpace", "TurnInPlaceSlowdownCorvette", "TurnInPlaceSlowdownFrigate", "TurnInPlaceSlowdownCapital"}) {
        units::NamedConstant constant; constant.tag = tag; constant.value = whole(1);
        tables.constants.scalars.push_back(constant);
    }
    units::NamedConstant rotations; rotations.tag = "MaxRotationsSpace"; rotations.value = whole(8);
    tables.constants.scalars.push_back(rotations);
    for (const auto& [name, kind] : {std::pair{"Ship", units::UnitKind::ship}, {"Station", units::UnitKind::station},
        {"Squadron", units::UnitKind::squadron}, {"Craft", units::UnitKind::craft}}) {
        units::UnitType type; type.id = name; type.kind = kind; type.victory_relevant = true;
        if (kind != units::UnitKind::squadron) type.hull = whole(100);
        if (kind == units::UnitKind::ship || kind == units::UnitKind::craft) {
            type.living_projectile_collision = true;
            type.movement.max_speed = whole(2); type.movement.min_speed = whole(1);
            type.movement.max_rate_of_turn = whole(1); type.movement.max_lift = whole(1);
            type.movement.space_layer = "Corvette";
        }
        if (kind == units::UnitKind::squadron) { type.members = {{"Craft", 0, {}}, {"Craft", 0, {}}}; }
        tables.units.push_back(type);
    }
    auto reserve = tables.units.front(); reserve.id = "ReserveShip"; tables.units.push_back(reserve);
    units::UnitType pad; pad.id = "Pad"; pad.kind = units::UnitKind::station;
    pad.hull = whole(100); pad.capture_point = true; pad.build_pad = true;
    pad.capture_radius = whole(100); pad.capture_seconds = whole(1);
    pad.affiliation = "Rebel, Empire";
    tables.units.push_back(pad);
    return tables;
}
skirmish::MapPlacement marker(const std::uint32_t ordinal, std::string name, const std::int64_t x) {
    skirmish::MapPlacement p; p.record = ordinal; p.type = std::move(name); p.marker = true;
    p.position = sim::math::Vec3{whole(x), {}, {}}; p.orientation_degrees = sim::math::Vec3{};
    return p;
}
skirmish::StartInputs synthetic_inputs(const units::UnitTables& tables) {
    skirmish::StartInputs inputs; inputs.tables = &tables;
    inputs.map = "data/art/maps/conflict-test.ted"; inputs.map_sha256 = std::string(64, 'a');
    inputs.factions = {{"Rebel", true, false, false, {}}, {"Empire", true, false, false, {}},
        {"Neutral", false, true, true, {}}};
    // Deliberately no lobby palette or Team_NN markers: selection owns the entry points.
    inputs.placements = {marker(1, "AttackerPoint", -1000),
        marker(2, "DefenderPoint", 1000), marker(3, "StationPoint", 1200)};
    skirmish::MapPlacement map; map.record = 4; map.type = "Pad"; map.element = "SpaceStructure";
    map.owner_index = 2; map.position = sim::math::Vec3{whole(1000), {}, {}}; map.orientation_degrees = sim::math::Vec3{};
    inputs.placements.push_back(map);
    return inputs;
}
skirmish::Fixture fixture_for(const skirmish::StartInputs& inputs) {
    skirmish::Fixture fixture; fixture.map = inputs.map; fixture.map_sha256 = inputs.map_sha256;
    fixture.slots = {{1, "Rebel", 0, true, {}}, {2, "Empire", 1, false, {}}};
    fixture.victory_condition = tactical::VictoryCondition::all_enemy_units_destroyed;
    return fixture;
}
void native_content_selection() {
    auto raw = synthetic_tables(); raw.campaign_scene = true; raw.campaign_multiplayer = true;
    raw.units[0].id = "Renamed_Carrier";
    // #9052: diagnostic provenance for the battle's load notes (outside identity).
    raw.units[0].source = {"data/xml/mod_carrier.xml", "mod-layer", 12};
    raw.constants_file = {"data/xml/gameconstants.xml", "mod-layer", 0};
    raw.constant_sources = {{"MaxRotationsSpace", {"data/xml/gameconstants.xml", "mod-layer", 40}}};
    raw.units[2].id = "Renamed_Squadron"; raw.units[2].members[0].craft = "Renamed_Craft";
    raw.units[2].members[1].craft = "Renamed_Craft";
    for (auto& member : raw.units[2].members) { member.craft_index = 3; }
    raw.units[3].id = "Renamed_Craft";
    raw.units[0].production.buildable_campaign = {{"Mod_Faction", {"Renamed_Squadron"}}};
    units::LoadInput original; original.types = {"Renamed_Carrier", "Unrelated_Prototype"};
    original.obstacles = {"Renamed_Prop"};
    auto scene = campaign::native_scene_selection(original, raw);
    scene.battle_types = {"Renamed_Carrier"};
    const auto narrowed = campaign::native_scene_tables(raw, scene, {});
    expect(narrowed && narrowed.value().units.size() == 3
        && narrowed.value().find("Renamed_Carrier") && narrowed.value().find("Renamed_Squadron")
        && narrowed.value().find("Renamed_Craft") && !narrowed.value().find("Station"),
        "native selection follows renamed campaign production and squadron references without FoC type lists");
    if (!narrowed) return;
    expect(narrowed.value().constants == raw.constants && narrowed.value().campaign_multiplayer,
        "native narrowing retains original global constants and multiplayer campaign mode");
    expect(narrowed.value().constants_file == raw.constants_file && narrowed.value().constant_sources == raw.constant_sources
        && narrowed.value().find("Renamed_Carrier") && narrowed.value().find("Renamed_Carrier")->source == raw.units[0].source,
        "#9052: GC battle tables keep the GameConstants and type provenance for their motion notes");
    const auto exact = campaign::native_scene_selection(original, narrowed.value());
    expect(exact.source_types == original.types && exact.source_obstacles == original.obstacles,
        "native header keeps original loader inputs independently of the reachable battle subset");
    const auto again = campaign::native_scene_tables(raw, exact, {});
    expect(again && units::content_identity(again.value()) == units::content_identity(narrowed.value()),
        "recorded exact roots reconstruct the same canonical campaign content identity");
    raw.campaign_scene = false;
    expect(!campaign::native_scene_tables(raw, exact, {}), "native replay cannot bind skirmish-mode profiles");
    raw.campaign_scene = true; raw.campaign_multiplayer = false;
    expect(!campaign::native_scene_tables(raw, exact, {}), "native replay rejects the wrong campaign multiplayer mode");
}

void native_rocket_selection() {
    auto raw = synthetic_tables(); raw.campaign_scene = true;
    // Renamed fleet, purchased unit and squadron craft expose all route profiles transitively.
    raw.units[0].production.buildable_campaign = {{"Custom_Faction", {"Station", "Squadron"}}};
    for (auto& member : raw.units[2].members) member.craft_index = 3;
    const std::array<std::array<int, 5>, 12> routes{{{{400, 5, 300, 20000, 1}}, {{800, 5, 400, 20000, 1}},
        {{400, 180, 120, 3000, 1}}, {{400, 5, 300, 20000, 0}}, {{1000, 0, 10000, 500, 1}},
        {{1000, 0, 10000, 950, 1}}, {{200, 0, 20000, 17500, 1}}, {{200, 0, 20000, 3000, 1}},
        {{200, 0, 20000, 6000, 1}}, {{200, 10, 500, 1800, 0}}, {{250, 150, 150, 1800, 0}},
        {{800, 250, 400, 9000, 1}}}};
    for (std::size_t i = 0; i < routes.size(); ++i) {
        units::Projectile p; p.id = "Route_" + std::to_string(i); p.category = "ROCKET";
        p.rocket_curve_distance = whole(routes[i][0]); p.rocket_curve_offset = whole(routes[i][1]);
        p.rocket_straight_distance = whole(routes[i][2]); p.max_flight_distance = whole(routes[i][3]);
        p.explode_at_target_radius = routes[i][4] != 0;
        raw.projectiles.push_back(p);
    }
    for (const auto index : {0U, 1U, 3U}) {
        raw.units[index].weapon.emplace(); raw.units[index].weapon->projectile_index = index == 3 ? 2 : index;
    }
    units::Hardpoint launcher; launcher.id = "Custom_Rocket_Launcher"; launcher.weapon = raw.units[1].weapon;
    raw.units[1].hardpoints.push_back(launcher); raw.units[1].weapon.reset();
    for (std::uint32_t i = 3; i < routes.size(); ++i) raw.units[0].death_projectile_indices.push_back(i);
    auto unreachable = raw.projectiles.front(); unreachable.id = "Unreachable_Bad_Route";
    unreachable.rocket_curve_distance = Fixed{}; raw.projectiles.push_back(unreachable);
    units::LoadInput source; source.types = {"Ship"};
    auto scene = campaign::native_scene_selection(source, raw); scene.battle_types = {"Ship"};
    const auto selected = campaign::native_scene_tables(raw, scene, {});
    expect(selected && selected.value().projectiles.size() == routes.size(),
        "RFL-03/05: GC admits every reachable seeded and extended route and excludes unrelated invalid prototypes");
    if (selected) {
        const auto* station = selected.value().find("Station");
        expect(station && !station->hardpoints.empty() && station->hardpoints.front().weapon
            && selected.value().projectiles[station->hardpoints.front().weapon->projectile_index].id == "Route_1",
            "GC follows and rebinds the unit-to-hardpoint-to-rocket leg");
    }
    if (selected) for (const auto& p : raw.projectiles) {
        if (p.id == unreachable.id) continue;
        const auto at = std::find_if(selected.value().projectiles.begin(), selected.value().projectiles.end(),
            [&](const auto& candidate) { return candidate.id == p.id; });
        expect(at != selected.value().projectiles.end() && *at == p, "reachable rocket route values survive GC projection");
    }
    raw.projectiles[0].rocket_curve_distance = Fixed{};
    raw.projectiles[2].rocket_curve_distance = whole(-1);
    const auto invalid = campaign::native_scene_tables(raw, scene, {});
    expect(!invalid && invalid.error().message.find("Route_0") != std::string::npos
        && invalid.error().message.find("Route_2") != std::string::npos
        && invalid.error().message.find(unreachable.id) == std::string::npos,
        "GC route guard reports every failing reachable projectile together");
}

// SSU-09 in a GC-launched space battle: a type the mounted scripts name only in Lua (a mod's height dummy that its ship
// script spawns by name) is in the battle's tables, after the battle's own closure and lookup-only, so Find_Object_Type
// finds it. The campaign's raw tables list the scripts' names as `script_named` (the space-entry load does that).
void native_script_lookup_selection() {
    auto raw = synthetic_tables(); raw.campaign_scene = true;
    for (auto& member : raw.units[2].members) member.craft_index = 3;
    units::UnitType dummy; dummy.id = "LAYER_Z_DUMMY"; dummy.kind = units::UnitKind::ship; dummy.armor_type = "Armor_Height_Dummy";
    // AB-73: an ability's armor type is indexed like the object's own, here and in a skirmish load.
    units::Ability brace; brace.type = "LURE"; brace.armor_type = "Armor_Dummy_Brace";
    dummy.abilities.push_back(brace);
    raw.units.push_back(dummy);
    for (auto& unit : raw.units)
        if (unit.id == "Craft") { brace.armor_type = "Armor_Craft_Brace"; unit.abilities.push_back(brace); }
    units::UnitType broken; broken.id = "Broken_Lookup"; broken.kind = units::UnitKind::ship; broken.constructed_type = "Not_Loaded_Type";
    raw.units.push_back(broken);
    units::LoadInput source; source.types = {"Squadron"};
    auto scene = campaign::native_scene_selection(source, raw); scene.battle_types = {"Squadron"};
    const auto tables = [&](const auto& roots) {
        auto result = campaign::native_scene_tables(raw, roots, {});
        expect(static_cast<bool>(result), "the battle tables build");
        return result ? std::move(result).value() : units::UnitTables{};
    };
    const auto plain = tables(scene);
    expect(!plain.find("LAYER_Z_DUMMY") && plain.script_named.empty(), "without script names a battle holds only its own closure");
    raw.script_named = {"Broken_Lookup", "Craft", "LAYER_Z_DUMMY"};
    const auto battle = tables(scene);
    std::vector<std::string> ids;
    for (const auto& unit : battle.units) ids.push_back(unit.id);
    expect(ids == std::vector<std::string>{"Squadron", "Craft", "LAYER_Z_DUMMY"},
        "a Lua-named type the battle's forces do not reach joins its tables after the closure; one whose own closure is not prepared stays out");
    expect(battle.script_named == std::vector<std::string>{"LAYER_Z_DUMMY"} && battle.is_script_named("LAYER_Z_DUMMY")
        && !battle.is_script_named("Craft"), "only the added type is lookup-only; a named type the closure reaches stays ordinary");
    expect(battle.lookup_only_armor_types == std::vector<std::string>{"armor_dummy_brace", "armor_height_dummy"},
        "an armor name only the lookup-only type uses, its ability's too, is indexed after the ordinary names");
    expect(units::content_identity(battle) != units::content_identity(plain), "the lookup-only type is part of the battle's content identity");
    const auto recorded = campaign::native_scene_selection(source, battle);
    expect(recorded.battle_types == std::vector<std::string>{"Squadron", "Craft"}, "the replay header records only the ordinary roots");
    const auto again = tables(recorded);
    expect(units::content_identity(again) == units::content_identity(battle) && again.script_named == battle.script_named,
        "the standalone replay rebuilds the same tables, lookup-only type included");
}

// SSU-09 in GC battles, content errors: every battle binds its content strictly, so a Lua-named type whose data cannot bind
// would refuse every GC battle of the campaign. The campaign load admits only the named types whose own closure binds; a
// broken one is left out of the lookups with a load note, and the battle starts without it.
void native_script_lookup_admission() {
    auto raw = synthetic_tables(); raw.campaign_scene = true;
    for (auto& member : raw.units[2].members) member.craft_index = 3;
    auto good = raw.units[0]; good.id = "Height_Dummy"; raw.units.push_back(good);
    auto bad = raw.units[0]; bad.id = "Broken_Height_Dummy";
    units::Hardpoint unhealthy; unhealthy.id = "HP_Without_Health"; unhealthy.destroyable = true;
    bad.hardpoints.push_back(unhealthy);
    raw.units.push_back(bad);
    raw.script_named = {"Broken_Height_Dummy", "Height_Dummy"};
    units::LoadInput source; source.types = {"Ship"};
    auto scene = campaign::native_scene_selection(source, raw); scene.battle_types = {"Ship"};
    units::SpawnPolicy policy; policy.mode = units::SpawnPolicy::Mode::campaign_scene;
    const auto unadmitted = campaign::native_scene_tables(raw, scene, {});
    expect(unadmitted && unadmitted.value().find("Broken_Height_Dummy")
        && !skirmish::session_content(unadmitted.value(), {}, policy),
        "control: a broken Lua-named type in a battle's tables refuses its strict content");
    std::vector<core::LoadNote> notes;
    campaign::admit_script_lookup_types(raw, &notes);
    expect(raw.script_named == std::vector<std::string>{"Height_Dummy"}, "only the Lua-named type whose data binds stays a lookup");
    expect(notes.size() == 1 && notes.front().code == "EAWR-LOAD-0451" && notes.front().object == "Broken_Height_Dummy"
        && notes.front().action == core::LoadAction::skipped_object, "the broken Lua-named type is reported as a skipped object");
    const auto battle = campaign::native_scene_tables(raw, scene, {});
    expect(battle && battle.value().find("Height_Dummy") && !battle.value().find("Broken_Height_Dummy")
        && battle.value().is_script_named("Height_Dummy") && skirmish::session_content(battle.value(), {}, policy),
        "the GC battle still binds its content: with the good Lua-named type, without the broken one");
}

// WSD-01: one ability the strict table check refuses never refuses a campaign battle. A SELF_DESTRUCT without
// Expiration_Seconds is inert in the original, and one naming an object that is no area blast keeps the ability.
void native_campaign_ability_refusal() {
    auto tables = synthetic_tables(); tables.campaign_scene = true;
    units::Projectile dud; dud.id = "Dud"; tables.projectiles.push_back(dud);
    units::Ability bare; bare.type = "SELF_DESTRUCT"; bare.authored_type = bare.type;
    auto spawner = bare; spawner.expiration_seconds = whole(1); spawner.spawned_object = "Dud";
    spawner.spawned_projectile_index = 0;
    tables.units[0].abilities = {bare};
    tables.units[1].abilities = {spawner};
    units::SpawnPolicy policy; policy.mode = units::SpawnPolicy::Mode::campaign_scene;
    expect(!skirmish::session_content(tables, {}, {}), "control: a strict skirmish still refuses the rows");
    const auto content = skirmish::session_content(tables, {}, policy);
    expect(static_cast<bool>(content), "WSD-01: a campaign battle binds despite the refused rows");
    if (!content) return;
    const auto& abilities = content.value().abilities;
    const auto* inert = abilities.find(skirmish::type_id("Ship"));
    expect(!inert || !tactical::ability_slot(*inert, tactical::AbilityKind::self_destruct),
        "WSD-01: the row without an expiration is inert");
    const auto* kept = abilities.find(skirmish::type_id("Station"));
    expect(kept && tactical::ability_slot(*kept, tactical::AbilityKind::self_destruct),
        "WSD-01: the row with a non-blast object stays");
    expect(std::any_of(content.value().load_notes.begin(), content.value().load_notes.end(),
        [](const auto& note) { return note.code == "EAWR-LOAD-0451" && note.object == "ability table"; }),
        "the refusal is reported as a load note");
    for (const auto* name : {"Ship", "Station"})
        expect(std::count_if(content.value().load_notes.begin(), content.value().load_notes.end(), [&](const auto& note) {
            return note.object == name && note.tag == "Unit_Ability" && note.message.find(name) != std::string::npos;
        }) == 1, "the dropped row and the skipped spawn each name their unit once");
}

// WST-45: a solo campaign's story lookups are admitted the same way, in one bind of the whole set, a refused set split down
// to the types that do not bind: the broken candidate is left out (no note: no script names it) and the others stay, and
// a story battle takes them as lookup-only types while an ordinary battle does not.
void native_story_lookup_admission() {
    auto raw = synthetic_tables(); raw.campaign_scene = true;
    for (auto& member : raw.units[2].members) member.craft_index = 3;
    for (const auto* name : {"Story_Dummy_A", "Story_Dummy_B"}) { auto good = raw.units[0]; good.id = name; raw.units.push_back(good); }
    auto bad = raw.units[0]; bad.id = "Broken_Story_Dummy";
    units::Hardpoint unhealthy; unhealthy.id = "HP_Without_Health"; unhealthy.destroyable = true;
    bad.hardpoints.push_back(unhealthy);
    raw.units.push_back(bad);
    campaign::admit_story_lookup_types(raw, {"Broken_Story_Dummy", "Story_Dummy_A", "Story_Dummy_B"});
    expect(raw.story_named == std::vector<std::string>{"Story_Dummy_A", "Story_Dummy_B"},
        "WST-45: the story candidates that bind stay lookups; the broken one alone is left out");
    units::LoadInput source; source.types = {"Ship"};
    auto scene = campaign::native_scene_selection(source, raw); scene.battle_types = {"Ship"};
    units::SpawnPolicy policy; policy.mode = units::SpawnPolicy::Mode::campaign_scene;
    const auto story = campaign::native_scene_tables(raw, scene, {}, true);
    expect(story && story.value().is_script_named("Story_Dummy_A") && story.value().is_script_named("Story_Dummy_B")
        && !story.value().find("Broken_Story_Dummy") && skirmish::session_content(story.value(), {}, policy),
        "WST-45: a story battle takes the admitted story lookups as lookup-only types and still binds");
    const auto ordinary = campaign::native_scene_tables(raw, scene, {});
    expect(ordinary && !ordinary.value().find("Story_Dummy_A"), "an ordinary battle takes no story lookups");
}

void native_lookup_mesh_admission() {
    auto raw = synthetic_tables(); raw.campaign_scene = true;
    auto good = raw.units.front(); good.id = "Mesh_Dummy";
    good.collision = units::CollisionBounds{{}, {whole(2), whole(2), whole(2)}};
    units::CollisionMesh mesh; mesh.name = "Hull";
    mesh.triangles = units::IndexedCollisionTriangles(
        {{}, {whole(1), {}, {}}, {{}, whole(1), {}}, {{}, {}, whole(2)}},
        {{0, 1, 2}, {0, 2, 1}, {0, 1, 2}, {0, 1, 2}, {0, 2, 1}, {0, 1, 2}, {1, 2, 3}});
    good.collision_meshes.push_back(mesh);
    auto bad = good; bad.id = "Broken_Mesh";
    bad.collision_meshes.front().hardpoint = tactical::max_hardpoints_per_type;
    raw.units.push_back(good); raw.units.push_back(bad);
    const std::vector<std::string> names{bad.id, good.id};
    raw.script_named = names;
    std::vector<core::LoadNote> notes;
    campaign::admit_script_lookup_types(raw, &notes);
    campaign::admit_story_lookup_types(raw, names);
    expect(raw.script_named == std::vector<std::string>{good.id} && raw.story_named == raw.script_named
        && notes.size() == 1 && notes.front().message.find("invalid collision mesh") != std::string::npos,
        "both lookup checks still refuse a mesh with an invalid source hardpoint");
    const auto battle = campaign::native_scene_tables(raw, {}, {}, true);
    const auto* admitted = battle ? battle.value().find(good.id) : nullptr;
    expect(admitted && admitted->collision_meshes == good.collision_meshes,
        "the battle keeps all original triangles after the temporary admission binds");
}

// WST-45, across maps: the campaign's maps share one set of raw tables, and a battle roots only the placements of its own
// map. A type map A places that the tables hold as a unit (a damageable prop) is a story lookup on map B, and stays the
// placed object of map A.
void native_story_lookup_cross_map() {
    auto raw = synthetic_tables(); raw.campaign_scene = true;
    for (auto& member : raw.units[2].members) member.craft_index = 3;
    auto prop = raw.units[0]; prop.id = "Placed_Prop"; raw.units.push_back(prop);
    campaign::admit_story_lookup_types(raw, {"Placed_Prop"});
    expect(raw.story_named == std::vector<std::string>{"Placed_Prop"}, "WST-45: a placed type the tables hold as a unit is a story lookup");
    skirmish::MapPlacement placed; placed.record = 1; placed.type = "Placed_Prop"; placed.element = "SpaceUnit";
    units::LoadInput source; source.types = {"Ship"};
    auto scene = campaign::native_scene_selection(source, raw); scene.battle_types = {"Ship"};
    units::SpawnPolicy policy; policy.mode = units::SpawnPolicy::Mode::campaign_scene;
    const auto map_b = campaign::native_scene_tables(raw, scene, {}, true);
    expect(map_b && map_b.value().find("Placed_Prop") && map_b.value().is_script_named("Placed_Prop")
        && skirmish::session_content(map_b.value(), {}, policy),
        "WST-45: a story battle on a map that does not place the type finds it as a lookup-only type");
    const auto map_a = campaign::native_scene_tables(raw, scene, {placed}, true);
    expect(map_a && map_a.value().find("Placed_Prop") && !map_a.value().is_script_named("Placed_Prop"),
        "on the map that places it the type stays that map's ordinary placed object");
}

// DS-10 in a GC space battle (legacy #10138): the battle's tables are a part of the campaign's, so a destruction survivor
// entry must be renumbered for them, and its type must join them although no force, menu or hangar names it.
void native_destruction_survivors() {
    auto raw = synthetic_tables(); raw.campaign_scene = true;
    for (auto& member : raw.units[2].members) member.craft_index = 3;
    raw.units[1] = raw.units[0]; raw.units[1].id = "Death_Dummy"; raw.units[1].model_path = "data/art/models/death_dummy.alo";
    raw.units[4].destruction_survivors = {{"Death_Dummy", whole(1), 1}};
    units::LoadInput source; source.types = {"Squadron", "ReserveShip"};
    auto scene = campaign::native_scene_selection(source, raw); scene.battle_types = {"Squadron", "ReserveShip"};
    units::SpawnPolicy policy; policy.mode = units::SpawnPolicy::Mode::campaign_scene;
    const auto battle = campaign::native_scene_tables(raw, scene, {});
    expect(static_cast<bool>(battle), "DS-10: the battle tables build");
    if (!battle) return;
    expect(battle.value().find("Death_Dummy") != nullptr, "DS-10: a survivor type no force names joins the battle's tables");
    const auto* dying = battle.value().find("ReserveShip");
    expect(dying && dying->destruction_survivors.size() == 1
        && dying->destruction_survivors[0].type_index < battle.value().units.size()
        && battle.value().units[dying->destruction_survivors[0].type_index].id == "Death_Dummy",
        "DS-10: the survivor entry follows the authored type to its place in the battle's tables");
    const auto content = skirmish::session_content(battle.value(), {}, policy);
    expect(static_cast<bool>(content), "DS-10: the battle binds with its survivor type");
    if (!content) return;
    const auto source_type = assets::object_type_crc("ReserveShip"), survivor_type = assets::object_type_crc("Death_Dummy");
    tactical::TacticalSetup setup;
    setup.seed = 7;
    setup.players = {{1, 0, assets::object_type_crc("Rebel"), tactical::player_flag_commandable},
        {2, 1, assets::object_type_crc("Empire"), tactical::player_flag_commandable}};
    setup.units = {{1, source_type, 1, {whole(100), whole(200), {}}, sim::math::identity_quat(), {}},
        {2, source_type, 2, {whole(4000), {}, {}}, sim::math::identity_quat(), {}}};
    auto made = tactical::TacticalSession::create(setup, content.value().sensors, content.value().durability, content.value().motion,
        std::nullopt, content.value().combat);
    expect(static_cast<bool>(made), "DS-10: the death fixture starts");
    if (!made) return;
    auto world = std::move(made).value();
    expect(static_cast<bool>(world.submit({{0, 1, 0}, {1}, tactical::DamagePayload{whole(100000)}})), "DS-10: the destruction submits");
    const platform::ThreadWorkerAdapter executor(1);
    expect(static_cast<bool>(world.step(executor)), "DS-10: the death step runs");
    std::vector<std::pair<sim::EntityId, tactical::TypeId>> born;
    for (const auto& unit : world.units()) if (unit.entity_id > 2) born.emplace_back(unit.entity_id, unit.type_id);
    expect(born.size() == 1 && born[0].second == survivor_type, "DS-10: a death in a GC battle creates the authored survivor type");

    // A survivor type that cannot bind creates nothing; it never keeps a battle from starting.
    units::Hardpoint unhealthy; unhealthy.id = "HP_Without_Health"; unhealthy.destroyable = true;
    raw.units[1].hardpoints.push_back(unhealthy);
    std::vector<core::LoadNote> notes;
    campaign::admit_destruction_survivor_types(raw, &notes);
    expect(raw.units[4].destruction_survivors.size() == 1 && raw.units[4].destruction_survivors[0].type_index == units::no_index
        && notes.size() == 1 && notes.front().code == "EAWR-LOAD-0459" && notes.front().object == "Death_Dummy",
        "DS-10: a survivor type that cannot bind is left out with a note");
    const auto without = campaign::native_scene_tables(raw, scene, {});
    expect(without && !without.value().find("Death_Dummy") && skirmish::session_content(without.value(), {}, policy),
        "DS-10: the battle still binds without it");
}

// A mod's reference tag may spell a type in another case than its declaration: one type, listed once, and no battle refused.
void native_scene_name_spellings() {
    auto raw = synthetic_tables(); raw.campaign_scene = true;
    units::LoadInput source;
    source.types = {"HoundsTooth", "Houndstooth", "Station", "", std::string(65536, 'x')};
    source.obstacles = {"Prop", "PROP"};
    const auto scene = campaign::native_scene_selection(source, raw);
    expect(scene.source_types == std::vector<std::string>{"HoundsTooth", "Station"}
            && scene.source_obstacles == std::vector<std::string>{"Prop"},
        "a battle's native scene lists a type once whatever its case and no name it cannot record");
    std::vector<core::LoadNote> notes;
    const auto names = campaign::campaign_type_names(source.types, nullptr, &notes);
    expect(names == scene.source_types && notes.size() == 3 && notes[0].code == "campaign_type_name_spellings"
            && notes[0].object == "HoundsTooth" && notes[0].authored_value == "Houndstooth"
            && notes[1].code == "campaign_type_name_left_out" && notes[2].code == "campaign_type_name_left_out",
        "a second spelling and an unusable name are each noted");
    expect(campaign::campaign_type_names(names, nullptr, nullptr) == names, "an already listed set is unchanged");
}

// WST-45: the story lookup candidates are our cut of the type table (standalone_replay.hpp): squadrons and types with a space
// model and a body; a placed type is a candidate too. Markers, projectiles, particles, bodiless and ground-only types are not.
void story_lookup_candidate_filter() {
    const auto root = std::filesystem::temp_directory_path()
        / ("eawr-story-candidates-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto write = [](const std::filesystem::path& path, const std::string_view value) {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream stream(path, std::ios::binary);
        stream.write(value.data(), static_cast<std::streamsize>(value.size()));
    };
    write(root / "XML" / "GameObjectFiles.xml", "<Game_Object_Files><File>objects.xml</File></Game_Object_Files>");
    write(root / "XML" / "objects.xml", R"xml(<Objects>
<Squadron Name="Story_Squadron"><Squadron_Units>Story_Fighter, 3</Squadron_Units></Squadron>
<SpaceUnit Name="Story_Fighter"><Space_Model_Name>f.alo</Space_Model_Name><Max_Speed>4</Max_Speed></SpaceUnit>
<SpaceUnit Name="Story_Hulk"><Space_Model_Name>h.alo</Space_Model_Name><Tactical_Health>100</Tactical_Health></SpaceUnit>
<SpaceUnit Name="Placed_Prop"><Space_Model_Name>p.alo</Space_Model_Name><Tactical_Health>50</Tactical_Health></SpaceUnit>
<SpaceUnit Name="Bodiless_Model"><Space_Model_Name>b.alo</Space_Model_Name></SpaceUnit>
<SpaceUnit Name="Dead_Hulk"><Space_Model_Name>d.alo</Space_Model_Name><Tactical_Health>0</Tactical_Health></SpaceUnit>
<SpaceUnit Name="Story_Marker"><Space_Model_Name>m.alo</Space_Model_Name><Tactical_Health>1</Tactical_Health><Is_Marker>Yes</Is_Marker></SpaceUnit>
<Projectile Name="Story_Bolt"><Space_Model_Name>o.alo</Space_Model_Name><Max_Speed>10</Max_Speed><Behavior>PROJECTILE</Behavior></Projectile>
<SpaceUnit Name="Story_Spark"><Space_Model_Name>s.alo</Space_Model_Name><Max_Speed>1</Max_Speed><SpaceBehavior>PARTICLE</SpaceBehavior></SpaceUnit>
<GroundInfantry Name="Ground_Trooper"><Land_Model_Name>t.alo</Land_Model_Name><Tactical_Health>30</Tactical_Health></GroundInfantry>
</Objects>)xml");
    {
        const std::array mounts{vfs::MountSpec{"base", root, "data", {}}};
        auto mounted = vfs::Vfs::mount(mounts);
        expect(static_cast<bool>(mounted), "the candidate fixture mounts");
        if (mounted) {
            auto loaded = data::load_catalog(mounted.value(), data::Profile::foc);
            expect(static_cast<bool>(loaded), "the candidate fixture loads");
            if (loaded) expect(campaign::story_lookup_candidates(loaded.value().catalog)
                    == std::vector<std::string>{"Placed_Prop", "Story_Fighter", "Story_Hulk", "Story_Squadron"},
                "WST-45: squadrons and space types with a body are candidates, a placed one too; the rest are not");
        }
    }
    testing::remove_temp_directory(root);
}

void queued_pending_alerts() {
    namespace gc = sim::galactic;
    const auto setup = gc::synthetic_galaxy({7, 2, 2, 1, 1, false});
    std::array<campaign::ConflictRecord, 2> conflicts;
    for (std::size_t i = 0; i < conflicts.size(); ++i) {
        auto& conflict = conflicts[i];
        conflict.id = 100 + i;
        conflict.planet = setup.planets[i].id;
        conflict.invader = i == 0 ? 1U : 2U;
        conflict.defender = i == 0 ? 2U : 1U;
        conflict.layer = i == 0 ? campaign::BattleLayer::space : campaign::BattleLayer::land;
        conflict.tactical.first_free_entity_id = conflict.id + 1;
        conflict.tactical.content_identity = setup.content_identity;
    }
    auto services = std::make_shared<platform::CampaignServiceConfiguration>();
    services->configure = [conflicts](campaign::GameSession& game) {
        game.set_conflict_service([](const auto&, const auto&, auto) {
            return core::Result<std::optional<campaign::RecordedAdmission>>::success({});
        }, [](const auto&) {
            return core::Result<tactical::TacticalContent>::success({});
        }, {}, eawr::campaign::ScriptRequirement::none);
        game.set_auto_resolver([](const auto& conflict, const auto&, const auto&, const auto&) {
            campaign::AutoResolveOutcomeApplication outcome;
            outcome.planet = conflict.planet;
            outcome.planet_type = "FixturePlanet";
            outcome.invader = conflict.invader; outcome.defender = conflict.defender;
            outcome.land = conflict.layer == campaign::BattleLayer::land;
            outcome.result.conflict = conflict.id; outcome.result.winner = conflict.defender;
            return core::Result<std::optional<campaign::AutoResolveOutcomeApplication>>::success(outcome);
        });
        campaign::AutoResolveOutcomeServices outcomes;
        outcomes.control = [](auto&, const auto&) { return core::Result<void>::success(); };
        game.set_auto_resolve_outcome_services(std::move(outcomes));
        campaign::Arbitration arbitration; arbitration.route = campaign::ConflictRoute::instant_auto;
        for (const auto& conflict : conflicts)
            if (auto queued = game.queue_conflict(conflict, arbitration); !queued) return queued;
        return core::Result<void>::success();
    };
    std::vector<std::string> reference;
    for (const auto workers : std::array<std::size_t, 4>{1, 2, 4, 8}) {
        const platform::ThreadWorkerAdapter executor(workers);
        auto game = campaign::GameSession::create(setup).value();
        expect(bool(services->configure(game)), "two conflicts queue before the first conflict retires");
        std::size_t emitted = 0;
        std::vector<std::string> hashes;
        std::map<sim::EntityId, gc::PlayerId> invasions;
        for (int tick = 0; tick < 8; ++tick) {
            auto step = game.step(executor);
            expect(bool(step), "queued automatic conflicts step successfully");
            if (!step) { std::cerr << step.error().message << '\n'; return; }
            for (const auto& row : step.value().land_invasions)
                expect(invasions.insert(row).second, "a land invasion is announced once");
            hashes.push_back(step.value().state_hash.get());
            for (const auto& event : step.value().conflict_events) {
                if (event.kind != gc::GalacticEventKind::conflict_pending) continue;
                const auto found = step.value().pending_alerts.find(event.subject);
                expect(found != step.value().pending_alerts.end(), "GameTick retains every emitted conflict alert");
                if (found != step.value().pending_alerts.end() && emitted < conflicts.size()) {
                    const auto& conflict = conflicts[emitted];
                    expect(event.subject == conflict.id && found->second.invader == conflict.invader
                        && found->second.defender == conflict.defender
                        && found->second.land == (conflict.layer == campaign::BattleLayer::land),
                        "alert context follows the emitted subject through automatic retirement");
                }
                ++emitted;
            }
        }
        expect(emitted == 2 && !game.pending_conflict(), "both queued conflicts emit once and retire");
        expect(invasions == std::map<sim::EntityId, gc::PlayerId>{{conflicts[1].id, conflicts[1].invader}},
            "WGP-206: only the land conflict names an invader");
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "queued conflict hashes match on 1/2/4/8 workers");
        platform::LiveGameSession::Options options;
        options.workers = workers; options.pacing = platform::LiveGameSession::Pacing::driven;
        options.services = services;
        auto started = platform::LiveGameSession::start(setup, options);
        expect(bool(started), "queued conflict publication owner starts");
        if (!started) return;
        auto live = std::move(started).value();
        live->advance_to(8);
        expect(live->wait_for(8, std::chrono::seconds(10)), "both queued alerts reach publication");
        const auto publication = live->galactic_events_after(0);
        std::size_t published = 0;
        for (const auto& row : publication.events) {
            const bool begins_on_land = row.event.kind == gc::GalacticEventKind::planet_combat_begin && row.event.value == conflicts[1].id;
            expect(row.land_invader == (begins_on_land ? std::optional(conflicts[1].invader) : std::nullopt),
                "WGP-206: the invader is published on the beginning of its land combat only");
            if (row.event.kind != gc::GalacticEventKind::conflict_pending) continue;
            expect(row.pending_alert.has_value(), "publisher attaches metadata for both queued subjects");
            if (row.pending_alert && published < conflicts.size()) {
                const auto& conflict = conflicts[published];
                expect(row.event.subject == conflict.id && row.pending_alert->invader == conflict.invader
                    && row.pending_alert->defender == conflict.defender
                    && row.pending_alert->land == (conflict.layer == campaign::BattleLayer::land),
                    "published queued alert retains its own players and layer");
            }
            ++published;
        }
        expect(published == 2 && live->galactic_events_after(publication.through).events.empty(),
            "both pending alerts publish exactly once with exclusive cursors");
        expect(live->tick_hashes() == reference, "live queued conflict hashes equal direct 1/2/4/8 results");
        live->stop();
    }
}
// WST-128: a linked battle with the battle-pending dialog (option 13, the seventh stored option) off still emits its
// conflict_pending event, but no alert for the pending sound and music; with the dialog on the alert stays.
void linked_start_pending_alert() {
    namespace gc = sim::galactic;
    const auto setup = gc::synthetic_galaxy({7, 2, 2, 1, 1, false});
    for (const std::uint8_t dialog : {std::uint8_t{0}, std::uint8_t{1}}) {
        campaign::ConflictRecord conflict;
        conflict.id = 100; conflict.planet = setup.planets[0].id; conflict.invader = 1; conflict.defender = 2;
        conflict.layer = campaign::BattleLayer::space;
        conflict.tactical.first_free_entity_id = conflict.id + 1;
        conflict.tactical.content_identity = setup.content_identity;
        conflict.linked_mission_options = {1, 0, 0, 1, 0, 1, dialog, 0};
        auto game = campaign::GameSession::create(setup).value();
        game.set_conflict_service([](const auto&, const auto&, auto) {
            return core::Result<std::optional<campaign::RecordedAdmission>>::success({});
        }, [](const auto&) {
            return core::Result<tactical::TacticalContent>::success({});
        }, {}, eawr::campaign::ScriptRequirement::none);
        game.set_auto_resolver([](const auto& entry, const auto&, const auto&, const auto&) {
            campaign::AutoResolveOutcomeApplication outcome;
            outcome.planet = entry.planet; outcome.planet_type = "FixturePlanet";
            outcome.invader = entry.invader; outcome.defender = entry.defender;
            outcome.result.conflict = entry.id; outcome.result.winner = entry.defender;
            return core::Result<std::optional<campaign::AutoResolveOutcomeApplication>>::success(outcome);
        });
        campaign::AutoResolveOutcomeServices outcomes;
        outcomes.control = [](auto&, const auto&) { return core::Result<void>::success(); };
        game.set_auto_resolve_outcome_services(std::move(outcomes));
        campaign::Arbitration arbitration; arbitration.route = campaign::ConflictRoute::instant_auto;
        expect(bool(game.queue_conflict(conflict, arbitration)), "WST-128: the linked conflict queues");
        const platform::ThreadWorkerAdapter executor(1);
        std::size_t pending = 0, alerts = 0;
        for (int tick = 0; tick < 8; ++tick) {
            auto step = game.step(executor);
            expect(bool(step), "WST-128: the linked conflict steps");
            if (!step) { std::cerr << step.error().message << '\n'; return; }
            for (const auto& event : step.value().conflict_events) {
                if (event.kind != gc::GalacticEventKind::conflict_pending) continue;
                ++pending;
                alerts += step.value().pending_alerts.count(event.subject);
            }
        }
        expect(pending == 1, "WST-128: the linked conflict emits one conflict_pending event");
        expect(alerts == (dialog == 0 ? 0U : 1U), dialog == 0
            ? "WST-128: a link that starts once loaded has no battle-pending alert"
            : "WST-128: a link with the battle-pending dialog on keeps its alert");
    }
}
// WHZ-40: only a single-player campaign space battle delays capture, and its content identity says so.
void capture_countdown_content() {
    auto tables = synthetic_tables();
    auto inputs = synthetic_inputs(tables);
    const auto fixture = fixture_for(inputs);
    campaign::ConflictRecord record; record.id = 90; record.invader = 1; record.defender = 2; record.map_identity = inputs.map;
    record.forces = {{7, skirmish::type_id("Ship"), 1}, {21, skirmish::type_id("Ship"), 2}};
    const std::vector<campaign::ForcePlacement> placements{{7, 1}, {21, 2}};
    const auto countdown = [&](const units::UnitTables& authored, std::vector<core::LoadNote>* notes = nullptr) {
        auto bound = inputs; bound.tables = &authored;
        const auto built = campaign::build_conflict_entry(record, fixture, bound, placements, 100, 11);
        expect(static_cast<bool>(built), "WHZ-40: the campaign battle builds");
        if (!built) { std::cerr << built.error().message << '\n'; return std::uint32_t{0xffffffffU}; }
        if (notes) {
            core::LoadNoteBuffer buffer;
            const auto rules = skirmish::capture_rules(built.value().conflict.tactical, bound, authored, &buffer);
            expect(rules && rules.value() == built.value().content.economy.pads, "WHZ-40: the notes come from the battle's own rules");
            core::LoadNoteCollector collector; collector.merge(buffer);
            for (auto& note : collector.snapshot()) if (note.tag == "Space_Capture_Allowed_Countdown_Seconds") notes->push_back(note);
        }
        return built.value().content.economy.pads.capture_countdown_frames;
    };
    tables.constants.space_capture_countdown = Fixed::from_decimal("12.55").value();
    expect(countdown(tables) == 0, "WHZ-40: content that is no campaign scene has no delay");
    const auto plain = units::content_identity(tables);
    auto other = tables; other.constants.space_capture_countdown.reset();
    expect(units::content_identity(other) == plain, "WHZ-40: a skirmish identity does not carry the countdown");
    tables.campaign_scene = true;
    std::vector<core::LoadNote> notes;
    expect(countdown(tables, &notes) == 377 && notes.empty(), "WHZ-40: 12.55 s x 30 + 0.5 is 377 frames, without a note");
    other = tables; other.constants.space_capture_countdown = whole(-5);
    expect(countdown(other, &notes) == 0 && notes.size() == 1 && notes.front().code == "EAWR-LOAD-0351",
        "WHZ-40: a negative countdown is no delay and is reported");
    expect(units::content_identity(other) != units::content_identity(tables), "WHZ-40: the countdown is part of a campaign battle's identity");
    notes.clear();
    other.constants.space_capture_countdown.reset();
    expect(countdown(other, &notes) == 900 && notes.size() == 1 && notes.front().code == "EAWR-LOAD-0352",
        "WHZ-40: an absent countdown takes the stock 30 s and is reported");
    auto multiplayer = tables; multiplayer.campaign_multiplayer = true;
    expect(countdown(multiplayer) == 0, "WHZ-40: a multiplayer campaign battle has no delay");
    other = multiplayer; other.constants.space_capture_countdown.reset();
    expect(units::content_identity(other) == units::content_identity(multiplayer),
        "WHZ-40: a multiplayer campaign identity does not carry the countdown");
}
void conflict_zoom_hold(campaign::BattleLayer);
void console_move_conflict_prompt();
void console_spawn_conflict_prompt();

void contracts() {
    auto tables = synthetic_tables();
    tables.units.back().footprint.space_obstacle = true;
    tables.units.back().footprint.obstacle_radius = whole(400);
    tables.units.back().footprint.hazard.nebula = true;
    auto inputs = synthetic_inputs(tables);
    inputs.map_extents = std::pair<std::uint32_t, std::uint32_t>{0x464b2000U, 0x464b2000U};
    const auto fixture = fixture_for(inputs);
    campaign::ConflictRecord record; record.id = 90; record.invader = 1; record.defender = 2;
    record.map_identity = inputs.map; record.station = 45; record.station_type = skirmish::type_id("Station");
    record.forces = {{7, skirmish::type_id("Squadron"), 1}, {21, skirmish::type_id("Ship"), 2},
        {45, record.station_type, 2, 0, campaign::ForceRole::escort},
        {79, skirmish::type_id("ReserveShip"), 1, 0, campaign::ForceRole::reinforcement}};
    const std::vector<campaign::ForcePlacement> placements{{7, 1}, {21, 2}, {45, 3}};
    auto built = campaign::build_conflict_entry(record, fixture, inputs, placements, 100, 11);
    expect(static_cast<bool>(built), "selected sparse conflict builds");
    if (!built) { std::cerr << built.error().message << '\n'; return; }
    const auto& entry = built.value();
    expect(entry.conflict.tactical.seed == campaign::child_seed(11, 90), "seed derives from conflict identity");
    expect(entry.conflict.forces == record.forces && record.tactical.units.empty(), "record is copied without mutating admission inputs");
    const auto& setup = entry.conflict.tactical;
    expect(setup.units.size() == 6 && setup.units[0].entity_id == 7 && setup.units[1].entity_id == 21
        && setup.units[2].entity_id == 45 && setup.units[3].entity_id == 100
        && setup.units[4].entity_id == 101 && setup.units[5].entity_id == 102,
        "persistent forces keep IDs, reserve stays absent, map object then craft use shared allocator");
    expect(setup.first_free_entity_id == 103 && setup.squadrons == std::vector<tactical::Squadron>{{7, {101, 102}}},
        "craft links and first-free boundary translated together");
    expect(setup.units[2].garrison_enabled && setup.units[2].position.x == whole(1200), "selected station uses shared transform and explicit garrison input");
    expect(setup.skirmish->slots.front().fleet == std::vector<std::string>{"Squadron", "ReserveShip"},
        "replay content closure includes reserve-only types without deploying them");
    auto reversed = placements; std::reverse(reversed.begin(), reversed.end());
    auto reordered = campaign::build_conflict_entry(record, fixture, inputs, reversed, 100, 11);
    expect(reordered && reordered.value().conflict.tactical == setup, "placement lookup order cannot change creation or allocation order");
    // #9742: space entry rebuilds the content from its final setup, so its scene builds can skip it; the scene itself is unchanged.
    auto scene_only = campaign::build_conflict_entry(record, fixture, inputs, placements, 100, 11, false);
    expect(scene_only && scene_only.value().conflict.tactical == setup && scene_only.value().start.units.size() == entry.start.units.size()
        && !scene_only.value().content.fog,
        "a scene-only build keeps the setup and units and leaves the content empty");
    expect(entry.content.fog.has_value(), "the default build still carries its content");
    // #9742: a remembered table identity answers for the table it was taken from, and for no other table the inputs point at later.
    {
        const auto digest = units::content_identity(tables);
        auto remembered = inputs;
        skirmish::remember_tables_identity(remembered, digest);
        expect(skirmish::tables_identity(remembered) == digest && skirmish::tables_identity(inputs) == digest,
            "a remembered table identity equals the identity of its table");
        expect(skirmish::match_identity(remembered).sha256 == skirmish::match_identity(inputs).sha256
            && skirmish::match_identity(inputs, {}, digest).sha256 == skirmish::match_identity(inputs).sha256,
            "a remembered table identity gives the same match identity");
        auto other = tables;
        other.units.push_back(other.units.front());
        other.units.back().id += "_other";
        remembered.tables = &other;
        expect(skirmish::tables_identity(remembered) == units::content_identity(other) && skirmish::tables_identity(remembered) != digest,
            "inputs repointed to another table never answer with the remembered identity");
    }
    auto rebuilt_content = campaign::conflict_entry_content(setup, inputs);
    expect(static_cast<bool>(rebuilt_content), "export reconstructs content from its metadata");
    if (!rebuilt_content) return;
    expect(!setup.campaign && !tables.campaign_scene,
        "generic selected-force campaign has no optional campaign extensions");
    const auto encoded = tactical::write_replay({setup, 1, {}, {}});
    const auto decoded = encoded ? tactical::parse_replay(encoded.value())
        : core::Result<tactical::TacticalReplay>::failure(encoded.error());
    const auto replay_context = decoded ? skirmish::replay_fog_context(decoded.value().setup)
        : core::Result<skirmish::SpaceFogContext>::failure(decoded.error());
    expect(decoded && decoded.value().setup.skirmish->campaign_origin && replay_context
        && replay_context.value().origin == skirmish::SpaceFogContext::campaign && replay_context.value().fitted,
        "generic campaign records explicit origin for both replay fog binders");
    {
        auto uneven = inputs;
        uneven.fog_cell_size = whole(64);
        auto old_setup = setup;
        old_setup.fitted_space_fog = false;
        const auto old_child = campaign::conflict_entry_content(old_setup, uneven);
        const auto new_child = campaign::conflict_entry_content(setup, uneven);
        expect(old_child && old_child.value().fog && new_child && new_child.value().fog
            && old_child.value().fog->cell_size == whole(64) && new_child.value().fog->cell_size < whole(64)
            && old_child.value().fog->dense_circles == new_child.value().fog->dense_circles,
            "V-18: a saved campaign child keeps authored spacing without tag 29 and retains its dense mask");
    }
    auto ambiguous = setup;
    ambiguous.skirmish->campaign_origin = false;
    expect(!skirmish::replay_fog_context(ambiguous),
        "old selected-force replay without explicit origin is refused rather than guessed as skirmish");
    expect(entry.content.fog && entry.content.fog->dense_circles.size() == 1,
        "V-22: generic campaign entry keeps its authored dense mask");
    expect(rebuilt_content.value().fog && rebuilt_content.value().fog->dense_circles.size() == 1,
        "V-22: generic campaign replay keeps its authored dense mask");
    expect(entry.content.economy.pads.neutral == 3 && entry.content.economy.pads.capture.size() == 1
        && rebuilt_content.value().economy.pads == entry.content.economy.pads,
        "campaign and exported child both retain neutral-pad capture content");
    // #5383: an authored pad time outside the bound reaches the child's load notes; a value inside it writes none.
    const auto pad_time_notes = [](const tactical::TacticalContent& content) {
        std::vector<core::LoadNote> found;
        for (const auto& note : content.load_notes) if (note.code == "EAWR-LOAD-0351") found.push_back(note);
        return found;
    };
    for (const bool outside : {false, true}) {
        auto timed = tables;
        const auto pad = std::find_if(timed.units.begin(), timed.units.end(), [](const auto& type) { return type.id == "Pad"; });
        expect(pad != timed.units.end(), "fixture has a pad");
        if (pad == timed.units.end()) return;
        pad->tactical_respawn_seconds = whole(outside ? 100000 : 20);
        pad->pad_rebuild_seconds = whole(outside ? 100000 : 10);
        auto timed_inputs = inputs; timed_inputs.tables = &timed;
        const auto timed_entry = campaign::build_conflict_entry(record, fixture, timed_inputs, placements, 100, 11);
        expect(static_cast<bool>(timed_entry), "a pad time never stops the campaign battle");
        if (!timed_entry) { std::cerr << timed_entry.error().message << '\n'; return; }
        const auto& content = timed_entry.value().content;
        const auto notes = pad_time_notes(content);
        expect(notes.size() == (outside ? 2U : 0U)
            && std::all_of(notes.begin(), notes.end(), [](const auto& note) { return note.object == "Pad"; }),
            "campaign entry reports each clamped pad time once and no valid one");
        const auto& pads = content.economy.pads;
        const std::uint32_t frames = outside ? 86400U * 30U : 0U;
        expect(pads.respawn.size() == 1 && pads.capture.size() == 1
            && (!outside || (pads.respawn[0].frames == frames && pads.capture[0].rebuild_frames == frames)),
            "the clamped pad times are the ones the child uses");
    }
    std::vector<std::string> reference;
    for (const auto workers : std::array<std::size_t, 4>{1, 2, 4, 8}) {
        const platform::ThreadWorkerAdapter executor(workers);
        auto live = tactical::TacticalSession::create(setup, entry.content);
        expect(static_cast<bool>(live), "built content creates tactical session");
        if (!live) { std::cerr << live.error().message << '\n'; return; }
        expect(static_cast<bool>(live.value().submit({{0, 1, 1}, {21}, tactical::DamagePayload{whole(10)}})), "entry accepts ordinary tactical input");
        std::vector<std::string> hashes;
        for (int tick = 0; tick < 40; ++tick) hashes.push_back(live.value().step(executor).value().state_hash.get());
        const auto live_units = live.value().units();
        const auto pad = std::find_if(live_units.begin(), live_units.end(),
            [](const auto& unit) { return unit.entity_id == 100; });
        expect(pad != live_units.end() && pad->owner == 2,
            "AI defender captures neutral pad inside the campaign child");
        const auto replay = tactical::parse_replay(tactical::write_replay(live.value().record()).value()).value();
        auto alone = tactical::TacticalSession::from_replay(replay, rebuilt_content.value()).value();
        for (const auto& hash : hashes) expect(alone.step(executor).value().state_hash.get() == hash, "ordinary replay exactly reproduces child hashes");
        if (reference.empty()) reference = hashes;
        else expect(reference == hashes, "1/2/4/8 worker hashes agree");
    }
    const auto refuses = [&](const campaign::ConflictRecord& value, const std::vector<campaign::ForcePlacement>& selected,
        const sim::EntityId boundary = 100) { return !campaign::build_conflict_entry(value, fixture, inputs, selected, boundary, 11); };
    expect(refuses(record, placements, 79), "reserves cannot collide with first-free boundary");
    expect(refuses(record, placements, std::numeric_limits<sim::EntityId>::max()), "ephemeral allocation overflow refused");
    auto changed = record; changed.layer = campaign::BattleLayer::land; expect(refuses(changed, placements), "land stays gated");
    changed = record; changed.forces[1].id = 7; expect(refuses(changed, placements), "duplicate persistent IDs refused");
    changed = record; changed.forces[1].type = 999; expect(refuses(changed, placements), "unknown type refused");
    auto missing = placements; missing.pop_back(); expect(refuses(record, missing), "missing station selection refused");
    missing = placements; missing.push_back({79, 1}); expect(refuses(record, missing), "reserve placement refused");
    missing = placements; missing.front().marker = 999; expect(refuses(record, missing), "missing map marker refused");
    missing = placements; missing.push_back(placements.front()); expect(refuses(record, missing), "duplicate selection refused");
    auto wrong = inputs; wrong.map_sha256 = std::string(64, 'b');
    expect(!campaign::conflict_entry_content(setup, wrong), "export rejects wrong map identity");
}

// Minimap squadron icons (round 3): a GC fleet holding a fighter squadron must enter the battle as ONE
// squadron (container + registered members), both when deployed at the start and when it arrives later
// from the reinforcement pool; otherwise every craft is its own unit (per-craft bars, per-craft minimap marks).
void gc_fighter_squadron_registers_one_squadron() {
    auto tables = synthetic_tables();
    // PU-31: a drop point must be revealed, so the deployed squadron sees around itself.
    for (auto& type : tables.units)
        if (type.id == "Squadron") type.team_reveal_range = whole(2000);
    auto inputs = synthetic_inputs(tables);
    inputs.map_extents = std::pair<std::uint32_t, std::uint32_t>{0x464b2000U, 0x464b2000U};
    inputs.factions[0].space_unit_cap = 20;
    inputs.factions[1].space_unit_cap = 20;
    const auto fixture = fixture_for(inputs);
    campaign::ConflictRecord record; record.id = 90; record.invader = 1; record.defender = 2;
    record.map_identity = inputs.map; record.station = 45; record.station_type = skirmish::type_id("Station");
    record.forces = {{7, skirmish::type_id("Squadron"), 1}, {21, skirmish::type_id("Ship"), 2},
        {45, record.station_type, 2, 0, campaign::ForceRole::escort},
        {79, skirmish::type_id("Squadron"), 1, 0, campaign::ForceRole::reinforcement}};
    const std::vector<campaign::ForcePlacement> placements{{7, 1}, {21, 2}, {45, 3}};
    auto built = campaign::build_conflict_entry(record, fixture, inputs, placements, 100, 11);
    expect(static_cast<bool>(built), "GC fleet with a fighter squadron builds");
    if (!built) { std::cerr << built.error().message << "\n"; return; }
    auto entry = std::move(built).value();
    // The players' accounts and the reserve pool, as a campaign battle has them.
    campaign::SpaceRuleInputs rules;
    for (const tactical::PlayerId id : {1U, 2U}) {
        campaign::SpaceRulePlayer player;
        player.player = id; player.credits = whole(1000); player.tech = 1; player.max_tech = 1; player.owned_planets = 1;
        player.ai = id == 2U;
        rules.players.push_back(player);
    }
    const auto ruled = campaign::apply_space_rules(entry, inputs, rules);
    expect(static_cast<bool>(ruled), "the squadron battle takes the campaign space rules");
    if (!ruled) { std::cerr << ruled.error().message << "\n"; return; }
    const platform::ThreadWorkerAdapter executor(1);
    auto session = tactical::TacticalSession::create(entry.conflict.tactical, entry.content);
    expect(static_cast<bool>(session), "GC squadron battle session creates");
    if (!session) return;
    auto& live = session.value();
    const auto registered = [&](const sim::EntityId container) {
        for (const auto& squadron : live.squadrons())
            if (squadron.container == container) return squadron.members.size();
        return std::size_t{};
    };
    expect(registered(7) == 2, "a deployed GC squadron is one squadron of its two craft");
    expect(!live.ledgers().empty(), "the squadron battle has an economy ledger for the reinforcement leg");
    if (live.ledgers().empty()) return;
    const auto pool = live.ledgers().front().pool_tokens;
    expect(!pool.empty(), "the reserve squadron is offered by the reinforcement pool");
    if (pool.empty()) return;
    expect(static_cast<bool>(live.submit({{0, 1, 1}, {}, tactical::ReinforcePayload{skirmish::type_id("Squadron"),
        {whole(-500), {}, {}}, pool.front()}})), "reinforcing the reserve squadron is accepted");
    for (int tick = 0; tick < 8; ++tick) {
        const auto stepped = live.step(executor);
        expect(static_cast<bool>(stepped), "the reinforcement step runs");
        if (!stepped) { std::cerr << stepped.error().message << '\n'; return; }
        for (const auto& event : stepped.value().snapshot->events())
            if (event.kind == tactical::EventKind::order_rejected)
                std::cerr << "GC squadron test: order rejected, reason " << static_cast<int>(event.reason) << '\n';
    }
    std::size_t reinforced_teams{}, craft_total{};
    for (const auto& squadron : live.squadrons()) if (squadron.container != 7) { ++reinforced_teams; craft_total += squadron.members.size(); }
    if (reinforced_teams != 1 || craft_total != 2)
        std::cerr << "GC squadron test: reinforced teams " << reinforced_teams << ", craft in them " << craft_total
            << ", units " << live.units().size() << ", still pooled " << live.ledgers().front().pool.size() << '\n';
    expect(reinforced_teams == 1 && craft_total == 2,
        "a reinforced GC squadron registers as one squadron of its two craft, not as separate solo fighters");
}

// #9932 (Remake 3.5 Revisited): a GC fleet holding a squadron wider than its Max_Squad_Size (the mod's 18-craft Y-wing
// squadron, default maximum 10) enters the battle as several teams (FL-06). Only the first team keeps the force's
// persistent ID; the further teams are battle-created containers. The entry used to hand every fleet-role unit a
// persistent ID and ran out of them ("invalid vector subscript" at Begin Battle).
void gc_oversized_squadron_tail_team_is_battle_only() {
    auto tables = synthetic_tables();
    units::UnitType wide; wide.id = "WideSquadron"; wide.kind = units::UnitKind::squadron; wide.victory_relevant = true;
    wide.members.assign(12, units::SquadronMember{"Craft", 0, {}});
    tables.units.push_back(wide);
    auto inputs = synthetic_inputs(tables);
    inputs.map_extents = std::pair<std::uint32_t, std::uint32_t>{0x464b2000U, 0x464b2000U};
    const auto fixture = fixture_for(inputs);
    campaign::ConflictRecord record; record.id = 90; record.invader = 1; record.defender = 2;
    record.map_identity = inputs.map; record.station = 45; record.station_type = skirmish::type_id("Station");
    record.forces = {{7, skirmish::type_id("WideSquadron"), 1}, {21, skirmish::type_id("Ship"), 2},
        {45, record.station_type, 2, 0, campaign::ForceRole::escort}};
    const std::vector<campaign::ForcePlacement> placements{{7, 1}, {21, 2}, {45, 3}};
    auto built = campaign::build_conflict_entry(record, fixture, inputs, placements, 100, 11);
    expect(static_cast<bool>(built), "a fleet with a squadron wider than Max_Squad_Size builds its battle entry");
    if (!built) { std::cerr << built.error().message << "\n"; return; }
    const auto& setup = built.value().conflict.tactical;
    std::size_t first_team{}, tail_teams{}, tail_craft{};
    for (const auto& squadron : setup.squadrons) {
        if (squadron.container == 7) first_team = squadron.members.size();
        else if (squadron.container >= 100 && squadron.members.size() <= 12 && squadron.members.size() > 0
                 && squadron.members.front() >= 100) { ++tail_teams; tail_craft += squadron.members.size(); }
    }
    expect(first_team == 10, "the first team keeps the force's own ID and holds Max_Squad_Size craft");
    expect(tail_teams == 1 && tail_craft == 2, "the remaining two craft form one further team with a battle-only ID");
}

void campaign_map_admission() {
    auto tables = synthetic_tables();
    for (const auto name : {"WorkHull", "MissionHull", "PermanentFrame"}) {
        auto type = tables.units.front(); type.id = name; type.victory_relevant = false;
        tables.units.push_back(std::move(type));
    }
    auto inputs = synthetic_inputs(tables);
    inputs.factions[0].name = "Side_A"; inputs.factions[0].can_control_planets = true;
    inputs.factions[1].name = "Side_B"; inputs.factions[1].can_control_planets = true;
    inputs.factions.push_back({"Side_C", true, false, false, {}});
    inputs.factions.back().can_control_planets = true;
    inputs.factions.push_back({"Ambient", true, false, false, {}}); // playable but cannot control planets
    auto fixture = fixture_for(inputs);
    fixture.slots = {{1, "Side_A", 0, true, {}}, {2, "Side_B", 1, false, {}},
        {4, "Side_C", 2, false, {}}, {5, "Ambient", 3, false, {}}};
    fixture.victory_condition = tactical::VictoryCondition::all_enemy_units_destroyed;
    const auto append = [&](std::uint32_t record, std::string type, std::int32_t owner) -> skirmish::MapPlacement& {
        skirmish::MapPlacement placement;
        placement.record = record; placement.type = std::move(type); placement.element = "SpaceUnit";
        placement.owner_index = owner; placement.position = sim::math::Vec3{whole(record * 100), {}, {}};
        placement.orientation_degrees = sim::math::Vec3{}; placement.hull = whole(100);
        inputs.placements.push_back(std::move(placement));
        return inputs.placements.back();
    };
    append(10, "WorkHull", 1); // defender
    append(11, "WorkHull", 0); // attacker, without authored retention
    append(12, "WorkHull", 3).loads_when_faction_present = true; // flag cannot admit an unrelated side
    append(13, "MissionHull", 0).loads_when_faction_present = true;
    append(14, "PermanentFrame", 3).branched_discardable = false;
    append(15, "WorkHull", 2); // neutral
    append(16, "WorkHull", 4); // non-neutral, non-planet-controlling side
    append(17, "Pad", 3); // a build pad is not a MARKER exception
    append(18, "Marker", 3).marker = true;
    auto& gated = append(19, "PermanentFrame", 1);
    gated.branched_discardable = false; gated.enable_at_level = 2;
    append(20, "WorkHull", 1).enable_at_level = -1;
    append(21, "WorkHull", 3).marker_behavior = true; // MARKER behaviour without Is_Marker or marker class
    campaign::ConflictRecord record;
    record.id = 90; record.invader = 1; record.defender = 2; record.map_identity = inputs.map;
    record.station_level = 1;
    record.forces = {{7, skirmish::type_id("Ship"), 1}, {21, skirmish::type_id("Ship"), 2}};
    const std::array<campaign::ForcePlacement, 2> forces{{{7, 1}, {21, 2}}};
    const auto records = [](const skirmish::SkirmishStart& start) {
        std::vector<std::uint32_t> result;
        for (const auto& unit : start.units) if (unit.role == skirmish::UnitRole::map_object) result.push_back(unit.record);
        return result;
    };
    auto built = campaign::build_conflict_entry(record, fixture, inputs, forces, 100, 11);
    expect(bool(built), "WGT-121 renamed Fondor-like campaign map builds");
    if (!built) { std::cerr << built.error().message << '\n'; return; }
    const std::vector<std::uint32_t> kept{4, 10, 13, 14, 15, 16, 20, 21};
    expect(records(built.value().start) == kept,
        "WGT-121 keeps defender, qualified attacker, branch override, neutral and noncontrolling owners in record order");
    expect(built.value().start.setup.first_free_entity_id == 100 + kept.size(),
        "WGT-121 rejected objects consume no campaign IDs");
    expect(built.value().start.removed.size() == 4 && std::all_of(built.value().start.removed.begin(),
        built.value().start.removed.end(), [](const auto& row) { return row.reason == skirmish::Removal::campaign_branch; }),
        "WGT-121 reports ordinary attacker, foreign hull, foreign build pad and level-gated override removal");
    // The shared entry seam without a filter retains its previous map-first contract.
    const std::array<skirmish::SelectedStartUnit, 2> selected{{{1, "Ship", skirmish::UnitRole::fleet, 1},
        {2, "Ship", skirmish::UnitRole::fleet, 2}}};
    auto unfiltered = skirmish::build_selected_start(fixture, inputs, selected, true);
    expect(unfiltered && records(unfiltered.value()).size() == kept.size() + 4,
        "WGT-121 optional filter leaves the shared builder default unchanged");
    record.corruption_mission = true;
    auto corrupted = campaign::build_conflict_entry(record, fixture, inputs, forces, 100, 11);
    const std::vector<std::uint32_t> corruption_kept{4, 10, 11, 13, 14, 15, 16, 20, 21};
    expect(corrupted && records(corrupted.value().start) == corruption_kept,
        "WGT-121 active corruption retains attacker objects without admitting unrelated owners");
    record.corruption_mission = false; record.station_level = 2;
    auto higher = campaign::build_conflict_entry(record, fixture, inputs, forces, 100, 11);
    auto higher_kept = kept; higher_kept.insert(std::lower_bound(higher_kept.begin(), higher_kept.end(), 19U), 19);
    expect(higher && records(higher.value().start) == higher_kept, "WGT-121 authored enable level admits at equality");
    auto other_defender = record;
    other_defender.station_level = 1;
    other_defender.defender = 4; other_defender.forces.back().owner = 4;
    auto owned = campaign::build_conflict_entry(other_defender, fixture, inputs, forces, 100, 11);
    const std::vector<std::uint32_t> other_kept{4, 12, 13, 14, 15, 16, 17, 21};
    expect(owned && records(owned.value().start) == other_kept,
        "WGT-121 the same hulls and build pad survive when their authored faction becomes defender");
    std::vector<std::string> reference;
    for (const auto workers : std::array<std::size_t, 4>{1, 2, 4, 8}) {
        const platform::ThreadWorkerAdapter executor(workers);
        auto child = tactical::TacticalSession::create(built.value().conflict.tactical, built.value().content);
        expect(bool(child), "WGT-121 filtered scene creates child");
        if (!child) return;
        std::vector<std::string> hashes;
        for (int tick = 0; tick < 12; ++tick) hashes.push_back(child.value().step(executor).value().state_hash.get());
        const auto replay = tactical::parse_replay(tactical::write_replay(child.value().record()).value()).value();
        auto restored = tactical::TacticalSession::from_replay(replay, built.value().content).value();
        for (const auto& hash : hashes) expect(restored.step(executor).value().state_hash.get() == hash,
            "WGT-121 resolved child replay never readmits discarded placements");
        if (reference.empty()) reference = hashes;
        else expect(reference == hashes, "WGT-121 filtered child hashes equal on 1/2/4/8 workers");
    }
}

// The two-seat space-conflict galaxy shared by the handoff corpus and the admission tests. Owned by address:
// the start inputs and the service closures point into it.
struct Handoff {
    units::UnitTables tables;
    skirmish::StartInputs inputs;
    skirmish::Fixture fixture;
    sim::galactic::GalacticSetup galaxy;
    campaign::GameSession::ContentResolver content;
    campaign::GameSession::ConflictService service;
};
std::unique_ptr<Handoff> make_handoff(const bool fiscal_enabled) {
    namespace gc = sim::galactic;
    auto handoff = std::make_unique<Handoff>();
    handoff->tables = synthetic_tables(); handoff->inputs = synthetic_inputs(handoff->tables);
    handoff->fixture = fixture_for(handoff->inputs);
    const auto ship = skirmish::type_id("Ship");
    auto& galaxy = handoff->galaxy; galaxy.seed = 17; galaxy.content_identity = units::content_identity(handoff->tables);
    galaxy.players = {{1, 1, 0}, {2, 2, 0}};
    galaxy.seats = {{{1}, 1, gc::SeatKind::human, 0, true, 1}, {{2}, 2, gc::SeatKind::ai, 1, true, 0}};
    galaxy.planets = {{1, {}, 1}, {2, {whole(12), {}, {}}, 2}};
    galaxy.fleets = {{10, 1, 1, {{20, ship}}}, {12, 2, 2, {{21, ship}}}};
    galaxy.rules.maximum_fleet_movement_distance = whole(12); galaxy.rules.fiscal_cycle_frames = 5;
    if (fiscal_enabled) {
        galaxy.player_economy = gc::PlayerEconomySetup{{{1, {}, whole(1000), 0, 0}, {2, {}, whole(1000), 0, 0}}};
        galaxy.fiscal = gc::FiscalSetup{whole(1000), {{1, true, whole(1)}, {2, true, whole(1)}},
            {{1, whole(11)}, {2, whole(13)}}};
    }
    galaxy.fleet_control.emplace(); galaxy.fleet_control->types = {{ship, false, true, false}};
    galaxy.movement.emplace(); auto& movement = *galaxy.movement;
    movement.mode_modifier = whole(1); movement.types = {{ship, whole(2), whole(100), 0, true, false, false, false}};
    movement.players = {{1, whole(1), whole(1), false}, {2, whole(1), whole(1), false}};
    movement.planets = {{1, whole(1), false}, {2, whole(1), false}};
    for (const auto& p : galaxy.players) for (const auto& planet : galaxy.planets)
        movement.access.push_back({p.player_id, planet.id, true, p.player_id == 1 && planet.id == 2});
    handoff->content = [handoff = handoff.get()](const auto& record) {
        return campaign::conflict_entry_content(record.tactical, handoff->inputs);
    };
    const campaign::ForceQualifier qualify = [&](const gc::FleetMember& member, gc::PlayerId owner, sim::EntityId parent) {
        campaign::AdmissionForce row; row.force = {member.id, member.type, owner, parent};
        row.space_allowed = row.triggers_space = true; row.population = whole(1); row.power = whole(10);
        return core::Result<campaign::AdmissionForce>::success(row);
    };
    handoff->service = [handoff = handoff.get(), qualify](const auto& snapshot, const auto& event, sim::EntityId next) {
        const auto& inputs = handoff->inputs; const auto& fixture = handoff->fixture; const auto& galaxy = handoff->galaxy;
        using Result = core::Result<std::optional<campaign::RecordedAdmission>>;
        auto presence = campaign::collect_conflict_presence(snapshot, event, qualify, [](const auto&) { return core::Result<campaign::OuterFleetFacts>::success({false, true, true, false}); });
        if (!presence) return Result::failure(presence.error());
        if (!campaign::admits_space_conflict(presence.value())) return Result::success({});
        campaign::ConflictRecord record; record.id = next; record.planet = event.value;
        record.map_identity = fixture.map;
        record.invader = presence.value().invader; record.defender = presence.value().defender;
        for (const auto& seat : snapshot.seats()) record.seats.push_back({seat.seat_id, seat.player});
        std::vector<campaign::ForcePlacement> placements;
        for (const auto* rows : {&presence.value().invading_forces, &presence.value().orbital_forces}) for (const auto& row : *rows) {
            record.forces.push_back(row.force); placements.push_back({row.force.id, row.force.owner == 1 ? 1U : 2U});
        }
        std::sort(record.forces.begin(), record.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        auto entry = campaign::build_conflict_entry(record, fixture, inputs, placements, next + 1, galaxy.seed);
        if (!entry) return Result::failure(entry.error());
        campaign::ArbitrationInputs arbitration; arbitration.local_involved = true; arbitration.queue_tactical = true;
        return Result::success(campaign::RecordedAdmission{0, entry.value().conflict, campaign::arbitrate_conflict(arbitration).value()});
    };
    return handoff;
}


// #9970: the console's fleet move onto an enemy fleet queues the battle prompt like an arrival (the end-to-end path of the
// console spawn's recheck: orbit test -> movement_conflict -> conflict tail -> alert). Equal on 1/2/4/8 workers.
void console_move_conflict_prompt() {
    namespace gc = sim::galactic;
    const auto handoff = make_handoff(false);
    std::vector<std::string> reference;
    for (const auto workers : std::array<std::size_t, 4>{1, 2, 4, 8}) {
        const platform::ThreadWorkerAdapter executor(workers);
        auto galaxy = handoff->galaxy;
        galaxy.debug_commands = true;
        auto game = campaign::GameSession::create(galaxy).value();
        game.set_conflict_service(handoff->service, handoff->content, {}, campaign::ScriptRequirement::none);
        expect(bool(game.set_interactive_seat(gc::SeatId{1})), "the solo viewer policy installs");
        expect(bool(game.submit({{0, gc::SeatId{1}, 1}, gc::DebugSetFleetOrbit{10, 2}})), "the console move submits");
        bool alert = false;
        for (int i = 0; i < 30 && !alert; ++i) {
            auto step = game.step(executor);
            expect(bool(step), "the console move steps");
            if (!step) return;
            for (const auto& event : step.value().conflict_events)
                if (event.kind == gc::GalacticEventKind::conflict_pending) alert = true;
        }
        expect(alert && game.pending_conflict() && game.pending_conflict()->planet == 2 && !game.battle(),
            "#9970 a console move onto an enemy fleet raises the battle prompt without any further arrival");
        if (reference.empty()) reference.push_back(game.state_sha256());
        else expect(reference.front() == game.state_sha256(), "console move prompt is equal on 1/2/4/8 workers");
    }
}

// #9970 / #9988: the owner's exact case. A console SPAWN of a hostile fleet onto a planet that holds an enemy fleet queues the
// battle prompt like an arrival, with the conflict service installed (the stock spawn test has none). The galaxy is the handoff
// galaxy plus the control, census and production services the console's direct placement needs. Live == journal replay ==
// direct restore, and the prompt state is equal on 1/2/4/8 workers.
void console_spawn_conflict_prompt() {
    namespace gc = sim::galactic;
    const auto handoff = make_handoff(true);
    const auto ship = skirmish::type_id("Ship");
    auto galaxy = handoff->galaxy;
    galaxy.debug_commands = true;
    // The control service needs a neutral player: a third faction that owns nothing, with its rows in every per-player table.
    galaxy.players.push_back({3, 3, 0});
    galaxy.movement->players.push_back({3, whole(1), whole(1), false});
    for (const auto& planet : galaxy.planets) galaxy.movement->access.push_back({3, planet.id, true, false});
    galaxy.player_economy->players.push_back({3, {}, whole(1000), 0, 0});
    galaxy.fiscal->players.push_back({3, true, whole(1)});
    galaxy.control.emplace(); auto& control = *galaxy.control;
    control.change_seconds = whole(7); control.max_ground_forces = 10;
    control.players = {{1, false, true, 1}, {2, false, true, 2}, {3, true, false, 3}};
    for (const auto& a : control.players) for (const auto& b : control.players) control.relations.push_back({a.player, b.player, a.player == b.player});
    control.types = {{ship, 1, false, false}};
    for (const auto& planet : galaxy.planets) {
        gc::ControlPlanet row; row.planet = planet.id; row.type = 100 + planet.id; row.surface_accessible = true;
        control.planets.push_back(row);
    }
    galaxy.census.emplace(); galaxy.census->types = {{ship, whole(1), 0}};
    for (const auto& player : galaxy.players) galaxy.census->players.push_back({player.player_id, 100, true, {}});
    for (const auto& fleet : galaxy.fleets) for (const auto& member : fleet.members) {
        gc::CensusObject actor; actor.id = member.id; actor.original_type = actor.current_type = member.type;
        actor.owner = fleet.owner; actor.planet = fleet.orbit; actor.container = fleet.id;
        actor.combat_role = gc::ActorCombatRole::ordinary;
        galaxy.census->objects.push_back(actor);
    }
    std::sort(galaxy.census->objects.begin(), galaxy.census->objects.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    galaxy.production.emplace(); auto& production = *galaxy.production; production.maximum_human_queue = 5;
    for (const auto& player : galaxy.players) {
        gc::ProductionPlayer row; row.player = player.player_id;
        row.human = player.player_id == 1; row.pay_as_you_go = !row.human;
        row.uses_population_cap = row.human; row.population_capacity = whole(100);
        production.players.push_back(row);
    }
    for (std::size_t i = 0; i < galaxy.planets.size(); ++i) {
        gc::PlanetProduction row; row.planet = galaxy.planets[i].id;
        row.target_owner = galaxy.planets[i].owner; row.enabled = true; row.surface_accessible = true;
        row.maximum_space_level = 5; row.ground_slots = 3; row.space_slots = 3;
        row.maximum_ground_forces = control.max_ground_forces;
        production.planets.push_back(row);
    }
    production.nested_creation.emplace(); auto& nested = *production.nested_creation;
    nested.fleet_type = ship;
    { gc::NestedCreationType type; type.type = ship; type.combat_role = gc::ActorCombatRole::ordinary; nested.types.push_back(type); }
    for (const auto& relation : control.relations) nested.relations.push_back({relation.player, relation.other, !relation.allied});
    // The test creation: one fleet holding one ship of the spawned type, built like the stock direct placement does.
    using Placement = gc::GalacticSession::NativeForcePlacement;
    const auto build = [ship](const gc::GalacticSession::NativeProductionRequest& request, sim::EntityId first) {
        Placement result; result.next_id = first + 2; result.primary = first;
        result.fleets.push_back({first, request.player, request.planet, {{first + 1, request.type}}});
        for (unsigned i = 0; i < 2; ++i) {
            gc::CensusObject actor; actor.id = first + i; actor.original_type = actor.current_type = ship;
            actor.owner = request.player; actor.planet = request.planet; actor.container = i == 0 ? request.planet : first;
            actor.combat_role = gc::ActorCombatRole::ordinary;
            result.originals.push_back(actor);
        }
        return core::Result<Placement>::success(std::move(result));
    };
    campaign::DebugCreation creation;
    creation.stage = [build](const gc::GalacticSession& world, const gc::GalacticSession::NativeProductionRequest& request) {
        auto staged = build(request, world.next_entity_id());
        return core::Result<bool>::success(staged && staged.value().primary != 0);
    };
    creation.place = [build](gc::GalacticSession& world, const gc::GalacticSession::NativeProductionRequest& request,
        const sim::PartitionExecutor& executor) {
        auto placed = world.place_due_hero(request, [&](const auto&, sim::EntityId first) { return build(request, first); }, executor);
        if (!placed) return core::Result<bool>::failure(placed.error());
        return core::Result<bool>::success(placed.value().primary != 0);
    };
    const auto bind = [creation, &handoff](campaign::GameSession& game) {
        game.set_conflict_service(handoff->service, handoff->content, {}, campaign::ScriptRequirement::none);
        return campaign::bind_debug_console_verbs(game, creation);
    };
    constexpr gc::PlanetId target = 2;
    std::vector<std::string> reference;
    for (const auto workers : std::array<std::size_t, 4>{1, 2, 4, 8}) {
        const platform::ThreadWorkerAdapter executor(workers);
        auto created = campaign::GameSession::create(galaxy);
        expect(bool(created), "the spawn galaxy creates");
        if (!created) { std::cerr << created.error().message << '\n'; return; }
        auto game = std::move(created).value();
        const auto bound = bind(game);
        expect(bool(bound), "the conflict service and the console creation install");
        if (!bound) { std::cerr << bound.error().message << '\n'; return; }
        expect(bool(game.set_interactive_seat(gc::SeatId{1})), "the solo viewer policy installs");
        const auto before = game.galaxy().snapshot()->fleets().size(); // size only: the temporary snapshot is not kept
        expect(bool(game.submit({{0, gc::SeatId{1}, 1}, gc::encode_debug_verb(gc::DebugSpawnArgs{1, target, ship, 1})})),
            "the console spawn submits");
        bool alert = false;
        for (int i = 0; i < 30 && !alert; ++i) {
            auto step = game.step(executor);
            expect(bool(step), "the console spawn steps");
            if (!step) { std::cerr << step.error().message << '\n'; return; }
            for (const auto& event : step.value().conflict_events)
                if (event.kind == gc::GalacticEventKind::conflict_pending) alert = true;
        }
        const auto after = game.galaxy().snapshot();
        const auto fleets = after->fleets();
        expect(fleets.size() == before + 1 && std::any_of(fleets.begin(), fleets.end(), [&](const auto& fleet) {
            return fleet.owner == 1 && fleet.orbit == target && fleet.id != 10;
        }), "#9970 the console spawn placed a fleet of the local player at the enemy planet");
        expect(alert && game.pending_conflict() && game.pending_conflict()->planet == target && !game.battle(),
            "#9970 a console spawn onto an enemy fleet raises the battle prompt without any further arrival");
        if (!alert) return;
        const auto live = game.state_sha256();
        if (reference.empty()) reference.push_back(live);
        else expect(reference.front() == live, "console spawn prompt is equal on 1/2/4/8 workers");
        const auto identities = checkpoint::game_identities(galaxy);
        const auto saved = checkpoint::save_game_checkpoint(game, identities);
        expect(bool(saved), "the pending spawn prompt can be saved");
        if (!saved) { std::cerr << saved.error().message << '\n'; return; }
        checkpoint::GameLoadOptions options;
        options.script_requirement = campaign::ScriptRequirement::none;
        options.content = handoff->content;
        options.conflict_service = handoff->service;
        options.configure_session = bind;
        auto replayed = checkpoint::replay_game_checkpoint_for_testing(saved.value(), identities, options, executor);
        expect(bool(replayed), "the spawn prompt replays from its journal");
        if (!replayed) { std::cerr << replayed.error().message << '\n'; return; }
        auto restored = checkpoint::load_game_checkpoint(saved.value(), identities, options, executor);
        expect(bool(restored), "the spawn prompt restores directly");
        if (!restored) { std::cerr << restored.error().message << '\n'; return; }
        expect(replayed.value().session.state_sha256() == live && restored.value().session.state_sha256() == live,
            "#9970 console spawn prompt: live == replay == restore");
        expect(replayed.value().session.pending_conflict() && replayed.value().session.pending_conflict()->planet == target
            && restored.value().session.pending_conflict() && restored.value().session.pending_conflict()->planet == target,
            "the replayed and the restored session hold the same pending battle prompt");
    }
}

// #9377: the alert precedes the player's Begin; the solo camera holds child entry until its report. #10158: a land
// invasion waits the same way as a space battle.
void conflict_zoom_hold(const campaign::BattleLayer layer) {
    namespace gc = sim::galactic;
    const auto handoff = make_handoff(false);
    // The handoff's fight, admitted on the layer under test.
    const campaign::GameSession::ConflictService service = [&](const auto& snapshot, const auto& event, sim::EntityId next) {
        auto admitted = handoff->service(snapshot, event, next);
        if (admitted && admitted.value()) admitted.value()->conflict.layer = layer;
        return admitted;
    };
    // The stock galaxy refuses land tactical entry, so the land case registers its own synthetic provider.
    const auto add_land_provider = [&](campaign::GameSession& game) {
        if (layer != campaign::BattleLayer::land) return core::Result<void>::success();
        campaign::GameSession::ConflictLayerServices land;
        land.content = handoff->content;
        land.script_requirement = campaign::ScriptRequirement::none;
        return game.install_conflict_layer(layer, std::move(land));
    };
    const auto install = [&](campaign::GameSession& game) {
        game.set_conflict_service(service, handoff->content, {}, campaign::ScriptRequirement::none);
        expect(bool(add_land_provider(game)), "the conflict layer under test installs");
    };
    for (const bool human_attacks : {true, false}) {
      std::vector<std::string> reference;
      for (const auto workers : std::array<std::size_t, 4>{1, 2, 4, 8}) {
        const platform::ThreadWorkerAdapter executor(workers);
        auto galaxy = handoff->galaxy;
        if (!human_attacks) { galaxy.seats[0].player = 2; galaxy.seats[1].player = 1; }
        auto game = campaign::GameSession::create(galaxy).value();
        install(game);
        game.set_manual_ability_players({1}); // AB-45: player 1 turned the autofire default off
        expect(bool(game.set_interactive_seat(gc::SeatId{1})), "the solo viewer policy installs");
        const gc::SeatId mover{human_attacks ? 1U : 2U};
        expect(bool(game.submit({{0, mover, 1}, gc::MoveFleet{10, {1, 2}, {}}})), "the invading fleet moves");
        bool alert = false;
        for (int i = 0; i < 30 && !alert; ++i) {
            auto step = game.step(executor);
            expect(bool(step), "the conflict admission steps");
            if (!step) return;
            for (const auto& event : step.value().conflict_events)
                if (event.kind == gc::GalacticEventKind::conflict_pending) alert = true;
            if (const auto view = game.pending_conflict_view(); view) expect(!view->zoom_wait, "arrival never starts the battle zoom");
        }
        expect(alert && game.pending_conflict() && !game.battle(), "the alert is published before Begin");
        if (!alert || !game.pending_conflict()) return;
        expect(game.pending_conflict()->layer == layer, "the alert is for the layer under test");
        const auto id = game.pending_conflict()->id;
        expect(bool(game.submit({{game.completed_tick(), {1}, 2}, gc::BattleChoice{id, true}})), "Begin is submitted");
        auto choice = game.step(executor);
        expect(bool(choice), "the Begin choice steps");
        if (!choice) return;
        auto view = game.pending_conflict_view();
        expect(view && view->zoom_wait && !view->choice_ready && !game.battle(), "Begin starts the zoom and holds child entry");
        if (workers == 1) {
            const auto identities = checkpoint::game_identities(galaxy);
            const auto saved = checkpoint::save_game_checkpoint(game, identities);
            expect(bool(saved), "the pending camera flight can be saved");
            if (!saved) return;
            checkpoint::GameLoadOptions options;
            options.script_requirement = campaign::ScriptRequirement::none;
            options.content = handoff->content;
            options.conflict_service = service;
            options.configure_session = add_land_provider;
            auto loaded = checkpoint::load_game_checkpoint(saved.value(), identities, options, executor);
            expect(bool(loaded), "the pending camera flight can be restored");
            if (!loaded) return;
            auto& restored = loaded.value().session;
            expect(bool(restored.set_interactive_seat(gc::SeatId{1})), "the viewer policy reinstalls after restore");
            const auto restored_view = restored.pending_conflict_view();
            expect(restored_view && restored_view->zoom_wait && !restored.battle(), "restore restarts the pending flight");
            expect(bool(restored.submit({{restored.completed_tick(), {1}, 3}, gc::ConflictZoomDone{id}})), "the restored flight reports completion");
            auto resumed = restored.step(executor);
            if (!resumed) std::cerr << "restored camera release: " << resumed.error().message << '\n';
            else if (!restored.battle()) {
                std::cerr << "restored camera release: no child; diagnostics=";
                for (const auto& diagnostic : resumed.value().diagnostics) std::cerr << diagnostic.message << "; ";
                std::cerr << '\n';
            }
            expect(bool(resumed) && restored.battle(), "the restored flight releases the tactical child");
        }
        std::vector<std::string> hashes{choice.value().state_hash.get()};
        for (int i = 0; i < 3; ++i) {
            auto held = game.step(executor);
            expect(bool(held), "the camera hold steps");
            if (!held) return;
            const auto held_view = game.pending_conflict_view();
            expect(!game.battle() && held_view && held_view->zoom_wait, "child entry stays held until the camera reports");
            hashes.push_back(held.value().state_hash.get());
        }
        expect(bool(game.submit({{game.completed_tick(), {1}, 3}, gc::ConflictZoomDone{id}})), "camera completion is submitted");
        auto released = game.step(executor);
        if (!released) std::cerr << "camera release: " << released.error().message << '\n';
        else if (!game.battle()) {
            std::cerr << "camera release: no child; diagnostics=";
            for (const auto& diagnostic : released.value().diagnostics) std::cerr << diagnostic.message << "; ";
            std::cerr << '\n';
        }
        expect(bool(released) && game.battle(), "camera completion releases the tactical child");
        if (!released) return;
        if (game.conflict()) {
            const auto& players = game.conflict()->tactical.players;
            expect(std::any_of(players.begin(), players.end(), [](const auto& player) { return player.player_id == 1; })
                && std::all_of(players.begin(), players.end(), [](const auto& player) {
                       return ((player.flags & eawr::sim::tactical::player_flag_manual_abilities) != 0U) == (player.player_id == 1);
                   }), "AB-45: the entered battle's setup carries only that player's preference");
        }
        hashes.push_back(released.value().state_hash.get());
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "post-Begin zoom hashes agree on 1/2/4/8 workers");
      }
    }
    for (const bool fight : {true, false}) {
        const platform::ThreadWorkerAdapter executor(1);
        auto game = campaign::GameSession::create(handoff->galaxy).value();
        install(game);
        if (!fight) expect(bool(game.set_interactive_seat(gc::SeatId{1})), "the viewer policy installs for auto-resolve");
        expect(bool(game.submit({{0, {1}, 1}, gc::MoveFleet{10, {1, 2}, {}}})), "the fleet moves for the unheld path");
        for (int i = 0; i < 30; ++i) {
            const auto view = game.pending_conflict_view();
            if (view && view->choice_ready) break;
            if (!game.step(executor)) { expect(false, "the unheld conflict reaches its alert"); return; }
        }
        const auto pending = game.pending_conflict_view();
        expect(pending && pending->choice_ready, "the unheld path presents its choice");
        if (!pending) return;
        const auto id = pending->conflict.id;
        expect(bool(game.submit({{game.completed_tick(), {1}, 2}, gc::BattleChoice{id, fight}})), "the unheld choice is submitted");
        const auto selected = game.step(executor);
        expect(bool(selected), "the unheld choice steps");
        if (!selected) return;
        const auto after = game.pending_conflict_view();
        expect(!after || !after->zoom_wait, "headless tactical entry and auto-resolve never start a camera hold");
        if (fight) expect(game.battle(), "headless Begin enters tactical without a presentation report");
    }
    {
        const platform::ThreadWorkerAdapter executor(1);
        auto galaxy = handoff->galaxy;
        galaxy.networked_transport = true;
        auto game = campaign::GameSession::create(galaxy).value();
        install(game);
        expect(bool(game.configure_multiplayer_votes(30)), "multiplayer voting is configured");
        expect(bool(game.set_interactive_seat(gc::SeatId{1})), "a multiplayer observer is accepted without a solo camera policy");
        expect(bool(game.submit({{0, {1}, 1}, gc::MoveFleet{10, {1, 2}, {}}})), "the multiplayer fleet moves");
        for (int i = 0; i < 30; ++i) {
            const auto view = game.pending_conflict_view();
            if (view && view->choice_ready) break;
            if (!game.step(executor)) { expect(false, "the multiplayer conflict reaches its alert"); return; }
        }
        const auto pending = game.pending_conflict_view();
        expect(pending && pending->choice_ready && !pending->zoom_wait, "multiplayer reaches its alert without a camera hold");
        if (!pending) return;
        expect(bool(game.submit({{game.completed_tick(), {1}, 2}, gc::BattleChoice{pending->conflict.id, true}})), "the multiplayer vote is submitted");
        const auto selected = game.step(executor);
        expect(bool(selected), "the multiplayer vote steps");
        if (!selected) return;
        const auto after = game.pending_conflict_view();
        expect(!after || !after->zoom_wait, "multiplayer voting never waits for a solo camera report");
    }
}

void handoff_corpus(bool fiscal_enabled = false) {
    namespace gc = sim::galactic;
    const auto handoff = make_handoff(fiscal_enabled);
    const auto& galaxy = handoff->galaxy; const auto& content = handoff->content; const auto& service = handoff->service;
    std::vector<std::string> reference;
    for (const auto workers : std::array<std::size_t, 4>{1, 2, 4, 8}) {
        auto services = std::make_shared<platform::CampaignServiceConfiguration>();
        services->configure = [&](campaign::GameSession& owner) {
            owner.set_conflict_service(service, content, {}, eawr::campaign::ScriptRequirement::none);
            return core::Result<void>::success();
        };
        platform::LiveGameSession::Options live_options;
        live_options.workers = workers; live_options.pacing = platform::LiveGameSession::Pacing::driven;
        live_options.services = services;
        auto live = platform::LiveGameSession::start(galaxy, live_options).value();
        live->submit({{0, {1}, 1}, gc::MoveFleet{10, {1, 2}, {}}});
        live->advance_to(6);
        expect(live->wait_for(6, std::chrono::seconds(10)), "pending alert reaches its publication boundary");
        const auto alerts = live->galactic_events_after(0);
        std::size_t alert_count = 0;
        for (const auto& published : alerts.events) if (published.event.kind == gc::GalacticEventKind::conflict_pending) {
            ++alert_count;
            expect(published.pending_alert && published.pending_alert->invader == 1
                && published.pending_alert->defender == 2 && !published.pending_alert->land,
                "retained pending alert carries the conflict owner's exact players and layer");
        }
        expect(alert_count == 1 && live->galactic_events_after(alerts.through).events.empty(),
            "pending alert publishes once with an exclusive consumer cursor on 1/2/4/8 workers");
        live->stop();
        expect(!live->galactic_events_after(0).events.empty(), "pending publication survives owner stop");
        const platform::ThreadWorkerAdapter executor(workers);
        auto game = campaign::GameSession::create(galaxy).value(); game.set_conflict_service(service, content, {}, eawr::campaign::ScriptRequirement::none);
        const auto fiscal_paid_once = [&] {
            if (!fiscal_enabled) return true;
            const auto& accounts = game.galaxy().snapshot()->player_economy()->players;
            return accounts[0].credits == whole(11) && accounts[1].credits == whole(13);
        };
        const auto identities = checkpoint::game_identities(galaxy);
        checkpoint::GameLoadOptions initial_options; initial_options.script_requirement = eawr::campaign::ScriptRequirement::none; initial_options.content = content; initial_options.conflict_service = service;
        auto initial_saved = checkpoint::save_game_checkpoint(game, identities).value();
        auto initial_loaded = checkpoint::load_game_checkpoint(initial_saved, identities, initial_options, executor);
        expect(bool(initial_loaded) && initial_loaded.value().session.recording().conflict_services
            && initial_loaded.value().session.state_sha256() == game.state_sha256(),
            "conflict service context survives an empty admission checkpoint before arrival");
        if (!initial_loaded) return;
        game = std::move(initial_loaded.value().session);
        std::vector<std::string> hashes; int applied = 0;
        game.set_result_applier([&](auto&, const auto&) { ++applied; return core::Result<void>::success(); });
        expect(bool(game.submit({{0, {1}, 1}, gc::MoveFleet{10, {1, 2}, {}}})), "handoff corpus movement accepted");
        while (!game.pending_conflict() && game.completed_tick() < 20) {
            auto step = game.step(executor);
            expect(bool(step), "arrival/admission step succeeds");
            if (!step) { std::cerr << step.error().message << '\n'; return; }
            hashes.push_back(step.value().state_hash.get());
        }
        expect(game.pending_conflict() && !game.battle(), "arrival admits a pending conflict before loading child");
        if (!game.pending_conflict()) return;
        const auto record = *game.pending_conflict();
        expect(game.galaxy().clock().pause_depth == 0 && game.recording().admissions.size() == 1,
            "GFD18 arrival t announces without arbitrating or pausing");
        const auto announced_frame = game.galaxy().clock().galactic_frame;
        const auto announced_cycle = game.galaxy().clock().fiscal_cycle;
        if (fiscal_enabled) expect(game.galaxy().snapshot()->player_economy()->players[0].credits == Fixed{},
            "configured fiscal does not pay before the retained deadline frame");
        auto arbitration_tick = game.step(executor).value(); hashes.push_back(arbitration_tick.state_hash.get());
        expect(!game.battle() && game.pending_conflict() && game.galaxy().clock().galactic_frame == announced_frame
            && !arbitration_tick.conflict_events.empty(), "GFD18 next eligible tail t+1 arbitrates and retains pending choice");
        expect(announced_frame == 5 && game.galaxy().clock().fiscal_cycle == announced_cycle + 1
            && arbitration_tick.galaxy_work.fiscal_cycles == 1,
            "GFD26 paused arbitration pays a due fiscal window once at the retained frame");
        expect(fiscal_paid_once(), "configured fiscal pays both owners once when arbitration pauses the deadline frame");
        const auto paused_frame = game.galaxy().clock().galactic_frame;
        expect(game.galaxy().clock().pause_depth == 1, "pending conflict owns one nested pause");
        expect(bool(game.submit({{game.completed_tick(), {2}, 1}, gc::BattleChoice{record.id, true}})), "AI choice shape is valid");
        auto ai_choice = game.step(executor).value(); hashes.push_back(ai_choice.state_hash.get());
        expect(!ai_choice.diagnostics.empty() && game.pending_conflict() && !game.battle(),
            "AI-side input cannot select the human's pending battle");
        // #7798: with only the conflict's own pause level up, a player resume must not unfreeze the galaxy under the prompt.
        expect(bool(game.submit({{game.completed_tick(), {1}, 1}, gc::ResumeGalaxy{}})), "resume under a pending prompt is a valid shape");
        auto refused_resume = game.step(executor).value(); hashes.push_back(refused_resume.state_hash.get());
        expect(!refused_resume.diagnostics.empty() && game.pending_conflict() && game.galaxy().clock().pause_depth == 1
            && game.galaxy().clock().galactic_frame == paused_frame, "a player resume cannot take the pending battle's pause level");
        expect(bool(game.submit({{game.completed_tick(), {1}, 2}, gc::PauseGalaxy{}})), "player adds its own pause");
        hashes.push_back(game.step(executor).value().state_hash.get());
        expect(game.galaxy().clock().galactic_frame == paused_frame && game.galaxy().clock().pause_depth == 2,
            "pending conflict freezes galactic time and preserves independent pause");
        expect(game.galaxy().clock().fiscal_cycle == announced_cycle + 1,
            "GFD26 pending pause does not repeat the retained frame fiscal payment");
        expect(fiscal_paid_once(), "pending pause does not repeat configured fiscal credits");
        const auto saved = checkpoint::save_game_checkpoint(game, identities).value();
        checkpoint::GameLoadOptions options; options.script_requirement = eawr::campaign::ScriptRequirement::none; options.content = content;
        options.apply_result = [&](auto&, const auto&) { ++applied; return core::Result<void>::success(); };
        auto genesis = campaign::GameSession::from_recording(game.recording(), content, {},
            eawr::campaign::ScriptRequirement::none);
        expect(bool(genesis), "handoff genesis recording constructs");
        if (!genesis) return;
        std::vector<std::string> genesis_hashes;
        while (genesis.value().completed_tick() < game.completed_tick()) {
            auto step = genesis.value().step(executor);
            expect(bool(step), "handoff genesis replay succeeds");
            if (!step) { std::cerr << step.error().message << '\n'; return; }
            genesis_hashes.push_back(step.value().state_hash.get());
        }
        expect(genesis_hashes == hashes, "arrival and pending phase reproduce every pre-save hash from genesis");
        auto oracle = checkpoint::replay_game_checkpoint_for_testing(saved, identities, options, executor);
        expect(bool(oracle), "pending checkpoint replays from genesis with the unbounded oracle");
        if (!oracle) { std::cerr << oracle.error().message << '\n'; return; }
        expect(oracle.value().work.resimulated_ticks == game.completed_tick()
            && oracle.value().session.state_sha256() == game.state_sha256(),
            "genesis oracle reaches the saved pending state");
        auto loaded = checkpoint::load_game_checkpoint(saved, identities, options, executor);
        expect(bool(loaded), "pending conflict checkpoint restores");
        if (!loaded) { std::cerr << loaded.error().message << '\n'; return; }
        expect(loaded.value().session.state_sha256() == game.state_sha256()
            && loaded.value().session.pending_conflict() && *loaded.value().session.pending_conflict() == record,
            "pending restore retains policy, roster, content and nested pause");
        game = std::move(loaded.value().session);
        expect(fiscal_paid_once(), "pending checkpoint retains the already-paid fiscal ledger");
        expect(bool(game.submit({{game.completed_tick(), {1}, 3}, gc::BattleChoice{record.id + 1, true}})), "stale choice shape is valid");
        auto rejected = game.step(executor).value(); hashes.push_back(rejected.state_hash.get());
        expect(!rejected.diagnostics.empty() && game.pending_conflict(), "stale conflict choice cannot load child");
        expect(bool(game.submit({{game.completed_tick(), {1}, 4}, gc::BattleChoice{record.id, true}})), "tactical choice accepted");
        auto chosen = game.step(executor).value(); hashes.push_back(chosen.state_hash.get());
        expect(game.battle() && !game.pending_conflict() && game.galaxy().clock().galactic_frame == paused_frame,
            "choice builds FT09 child while retained galaxy remains frozen");
        expect(content(record).value().economy.pads.capture.size() == 1, "child resolver retains pad capture content");
        tactical::TacticalReplay envelope; envelope.setup.players = record.tactical.players;
        envelope.final_tick_count = 1; envelope.commands = {{{0, 1, 1}, {}, tactical::QuitPayload{}}};
        const auto bytes = tactical::write_replay(envelope).value();
        const auto header = static_cast<std::size_t>(bytes[10]) | (static_cast<std::size_t>(bytes[11]) << 8U);
        const auto start = header + envelope.setup.players.size() * 24 + 4;
        gc::TacticalLayerCommand quit{record.id, bytes[start + 20],
            std::vector<std::uint8_t>(bytes.begin() + static_cast<std::ptrdiff_t>(start), bytes.end())};
        expect(bool(game.submit({{game.completed_tick(), {1}, 5}, quit})), "child quit routes through session envelope");
        while (game.battle() && game.completed_tick() < 600) {
            auto step = game.step(executor);
            expect(bool(step), "child/result step succeeds");
            if (!step) { std::cerr << step.error().message << '\n'; return; }
            hashes.push_back(step.value().state_hash.get());
            expect(game.galaxy().clock().galactic_frame == paused_frame, "child never services galactic parent");
            expect(fiscal_paid_once(), "child never repeats parent fiscal credits");
        }
        expect(!game.battle() && applied == 1, "result applies exactly once then tears down child");
        expect(game.galaxy().clock().pause_depth == 1, "return removes only conflict-owned nested pause");
        expect(bool(game.submit({{game.completed_tick(), {1}, 6}, gc::ResumeGalaxy{}})), "player resumes remaining pause");
        hashes.push_back(game.step(executor).value().state_hash.get());
        expect(game.galaxy().clock().galactic_frame == paused_frame + 1, "galaxy resumes after child/result return");
        expect(fiscal_paid_once(), "result return and resume preserve the one paid fiscal window");
        // The session was loaded from `saved`, so its history is the window after that save: replay it on that save's state.
        const auto recording = game.recording();
        auto replay_options = options; replay_options.apply_result = {};
        auto replayed_load = checkpoint::load_game_checkpoint(saved, identities, replay_options, executor);
        expect(bool(replayed_load), "handoff window base restores");
        if (!replayed_load) return;
        auto replayed = std::move(replayed_load.value().session);
        const auto window_start = replayed.completed_tick();
        // Legacy #4334: two conflicts on one tick are refused; the second one used to be dropped without a word.
        auto refusing_load = checkpoint::load_game_checkpoint(saved, identities, replay_options, executor);
        expect(bool(refusing_load), "handoff window base restores again");
        if (!refusing_load) return;
        auto doubled = recording;
        expect(doubled.admissions.size() + doubled.conflicts.size() > 0, "the window records its conflict");
        const auto shared_tick = window_start;
        for (const sim::EntityId extra : {sim::EntityId{900001}, sim::EntityId{900002}}) {
            auto entered = record; entered.id = extra;
            doubled.conflicts.push_back({shared_tick, entered});
        }
        const auto refused_window = refusing_load.value().session.append_recording_window(doubled);
        expect(!refused_window && refused_window.error().message.find("two conflicts on one tick") != std::string::npos,
            "a window with two conflicts on one tick is refused by name");
        const auto appended = replayed.append_recording_window(recording);
        expect(bool(appended), "handoff history window attaches to its base");
        if (!appended) { std::cerr << appended.error().message << '\n'; return; }
        std::vector<std::string> replay_hashes;
        while (replayed.completed_tick() < recording.commands.final_tick_count) {
            replayed.scramble_storage_for_testing(); auto step = replayed.step(executor);
            expect(bool(step), "handoff history replay succeeds");
            if (!step) { std::cerr << step.error().message << '\n'; return; }
            replay_hashes.push_back(step.value().state_hash.get());
        }
        expect(window_start <= hashes.size() && replay_hashes == std::vector<std::string>(hashes.begin() + static_cast<std::ptrdiff_t>(window_start), hashes.end()),
            "arrival -> pending -> child -> result -> resume reproduces every hash after its base");
        if (workers == 1) reference = hashes; else expect(reference == hashes, "handoff corpus equal on 1/2/4/8 workers");
    }
    // WAR-02/03: an automatic branch waiting on its resolver remains automatic,
    // including the non-interactive exceptions to a tactical forcing gate.
    std::string automatic_reference;
    for (const auto workers : std::array<std::size_t, 4>{1, 2, 4, 8}) {
        const platform::ThreadWorkerAdapter executor(workers);
        auto game = campaign::GameSession::create(galaxy).value();
        game.set_conflict_service([&](const auto& snapshot, const auto& event, sim::EntityId next) {
            auto selected = service(snapshot, event, next);
            if (selected && selected.value()) selected.value()->arbitration = {campaign::ConflictRoute::instant_auto, true};
            return selected;
        }, content, {}, eawr::campaign::ScriptRequirement::none);
        expect(bool(game.submit({{0, {1}, 1}, gc::MoveFleet{10, {1, 2}, {}}})), "automatic movement accepted");
        while (!game.pending_conflict() && game.completed_tick() < 20) {
            auto tick = game.step(executor); expect(bool(tick), "automatic admission succeeds");
            if (!tick) return;
        }
        expect(game.pending_conflict() != nullptr, "automatic entry waits for its resolver");
        if (!game.pending_conflict()) return;
        const auto id = game.pending_conflict()->id;
        expect(bool(game.step(executor)), "automatic arbitration succeeds");
        expect(bool(game.submit({{game.completed_tick(), {1}, 2}, gc::BattleChoice{id, true}})), "automatic choice shape is valid");
        auto refused = game.step(executor).value();
        expect(!refused.diagnostics.empty() && game.pending_conflict() && !game.battle()
            && game.galaxy().clock().pause_depth == 1,
            "battle choice cannot redirect a sourced automatic branch while its resolver waits");
        if (workers == 1) automatic_reference = refused.state_hash.get();
        else expect(automatic_reference == refused.state_hash.get(), "automatic choice refusal equal on 1/2/4/8 workers");
    }
    // A synchronized human choice cannot let an external vote decision defeat
    // the sourced story/tutorial tactical forcing gate.
    auto versus = galaxy; versus.seats[1].kind = gc::SeatKind::human; versus.seats[1].human_side_id = 2;
    for (const auto workers : std::array<std::size_t, 4>{1, 2, 4, 8}) {
        const platform::ThreadWorkerAdapter executor(workers);
        auto game = campaign::GameSession::create(versus).value();
        game.set_conflict_service([&](const auto& snapshot, const auto& event, sim::EntityId next) {
            auto selected = service(snapshot, event, next);
            if (selected && selected.value()) selected.value()->arbitration = {campaign::ConflictRoute::pending_tactical, true};
            return selected;
        }, content, {}, eawr::campaign::ScriptRequirement::none);
        game.set_vote_progress([](const auto&, const auto&) {
            return core::Result<std::optional<bool>>::success(false);
        });
        expect(bool(game.submit({{0, {1}, 1}, gc::MoveFleet{10, {1, 2}, {}}})), "forced versus movement accepted");
        while (!game.pending_conflict() && game.completed_tick() < 20) {
            auto tick = game.step(executor);
            expect(bool(tick), "forced versus admission succeeds");
            if (!tick) return;
        }
        expect(game.pending_conflict() != nullptr, "forced versus has pending entry");
        if (!game.pending_conflict()) return;
        const auto id = game.pending_conflict()->id;
        expect(bool(game.step(executor)), "forced versus arbitration succeeds");
        expect(bool(game.submit({{game.completed_tick(), {1}, 2}, gc::BattleChoice{id, true}})), "forced yes vote accepted");
        const auto refused = game.step(executor).value();
        expect(!refused.diagnostics.empty() && game.pending_conflict() && !game.battle(),
            "forced tactical entry refuses an automatic vote result without ending the session");
        game.set_vote_progress([](const auto&, const auto&) { return core::Result<std::optional<bool>>::success(true); });
        expect(bool(game.submit({{game.completed_tick(), {2}, 1}, gc::BattleChoice{id, true}})), "other human yes vote accepted");
        expect(bool(game.step(executor)) && game.battle(), "forced tactical vote result loads the child");
    }
}

// GCMP-04: a battle choice is admitted when its tick executes it, from the agreed session state, never from a
// publication at submission. Two sessions fed the same command stream end byte-equal however early they were
// handed it, and a refused choice is refused on both.
struct ChoiceRun {
    std::vector<std::string> hashes, refusals;
    bool battle{};
};
ChoiceRun feed_choice_stream(const Handoff& handoff, const std::vector<sim::galactic::GameCommand>& stream,
    const bool early, const bool undecided_vote, const std::uint64_t ticks, const std::size_t workers) {
    const platform::ThreadWorkerAdapter executor(workers);
    auto game = campaign::GameSession::create(handoff.galaxy).value();
    game.set_conflict_service(handoff.service, handoff.content, {}, eawr::campaign::ScriptRequirement::none);
    if (undecided_vote) game.set_vote_progress([](const auto&, const auto&) {
        return core::Result<std::optional<bool>>::success(std::optional<bool>{});
    });
    ChoiceRun run;
    std::size_t next = 0;
    if (early) for (const auto& command : stream) expect(bool(game.submit(command)), "an early command is accepted at submission");
    while (game.completed_tick() < ticks) {
        if (!early) while (next < stream.size() && stream[next].key.tick <= game.completed_tick()) {
            expect(bool(game.submit(stream[next])), "a due command is accepted at submission");
            ++next;
        }
        auto step = game.step(executor);
        expect(bool(step), "the admission stream steps");
        if (!step) return run;
        run.hashes.push_back(step.value().state_hash.get());
        for (const auto& response : step.value().battle_choice_responses)
            run.refusals.push_back(std::to_string(response.seat.value) + ":" + response.refusal);
        // A reader polling the pending view between steps changes nothing the next tick decides.
        if (!early) (void)game.pending_conflict_view();
    }
    run.battle = game.battle() != nullptr;
    return run;
}
// #7826 on #7798: a story's FORCE_CLICK_GUI on the pause control never unfreezes a galaxy held by a pending battle prompt.
// At the conflict's own last pause level the toggle is refused (a script's unpause + re-pause dance is a no-op, nothing is
// left behind once the prompt is decided); with a player pause on top the toggle takes that level only, never the prompt's.
void story_toggle_under_pending_battle() {
    namespace gc = sim::galactic;
    namespace st = sim::galactic::story;
    const auto handoff = make_handoff(false);
    const platform::ThreadWorkerAdapter executor(1);
    auto game = campaign::GameSession::create(handoff->galaxy).value();
    game.set_conflict_service(handoff->service, handoff->content, {}, eawr::campaign::ScriptRequirement::none);
    st::EventDef click;
    click.name = "PAUSE_TOGGLE"; click.type = "STORY_CLICK_GUI"; click.params[0] = {"b_go"}; click.perpetual = true;
    click.reward_type = "FORCE_CLICK_GUI"; click.reward_params[0] = {"b_play_pause"};
    st::SubPlotDef plot; plot.name = "P.xml"; plot.owner = 1; plot.active = true; plot.events = {click};
    expect(bool(game.install_story({}, {{1, "p.xml"}}, {plot})), "the pause-toggle plot installs");
    expect(bool(game.submit({{0, {1}, 1}, gc::MoveFleet{10, {1, 2}, {}}})), "the movement is accepted");
    while (!game.pending_conflict() && game.completed_tick() < 20) { if (!game.step(executor)) { expect(false, "the probe steps"); return; } }
    expect(game.pending_conflict() != nullptr, "the probe reaches a pending conflict");
    auto settle = game.step(executor);
    expect(bool(settle) && game.pending_conflict() && game.galaxy().clock().pause_depth == 1, "the pending conflict owns one pause level");
    if (!settle || !game.pending_conflict()) return;
    const auto frame = game.galaxy().clock().galactic_frame;
    std::uint64_t sequence = 10;
    const auto press = [&] {
        ++sequence;
        expect(bool(game.submit({{game.completed_tick(), {1}, sequence}, gc::GuiClick{"b_go"}})), "the story click is accepted");
        return game.step(executor).value();
    };
    for (int round = 0; round < 2; ++round) {
        const auto tick = press();
        expect(tick.story_triggers.size() == 1 && tick.story_triggers.front().outcome.rfind("refused: a pending battle", 0) == 0,
            "a story toggle at the prompt's own pause level is refused");
        expect(game.pending_conflict() && game.galaxy().clock().pause_depth == 1 && game.galaxy().clock().galactic_frame == frame,
            "the prompt keeps the galaxy frozen, with no pause level added or removed");
    }
    expect(bool(game.submit({{game.completed_tick(), {1}, 50}, gc::PauseGalaxy{}})), "a player adds its own pause");
    (void)game.step(executor);
    expect(game.galaxy().clock().pause_depth == 2, "the player pause sits above the prompt's");
    auto resumed = press();
    expect(resumed.story_triggers.size() == 1 && resumed.story_triggers.front().outcome == "applied"
        && game.galaxy().clock().pause_depth == 1 && game.pending_conflict() && game.galaxy().clock().galactic_frame == frame,
        "with a player pause on top the story resume takes only that level; the prompt still freezes the galaxy");
    auto repaused = press();
    expect(repaused.story_triggers.size() == 1 && repaused.story_triggers.front().outcome == "refused: a pending battle keeps the galaxy paused until it is decided"
        && game.galaxy().clock().pause_depth == 1, "the next toggle at the prompt's own level is refused: nothing unpauses the galaxy under the prompt");
}

void battle_choice_admission() {
    namespace gc = sim::galactic;
    const auto handoff = make_handoff(false);
    std::uint64_t ready_tick{};
    sim::EntityId conflict{};
    {
        const platform::ThreadWorkerAdapter executor(1);
        auto game = campaign::GameSession::create(handoff->galaxy).value();
        game.set_conflict_service(handoff->service, handoff->content, {}, eawr::campaign::ScriptRequirement::none);
        expect(bool(game.submit({{0, {1}, 1}, gc::MoveFleet{10, {1, 2}, {}}})), "the admission probe movement is accepted");
        while (!game.pending_conflict() && game.completed_tick() < 20) {
            auto step = game.step(executor);
            expect(bool(step), "the admission probe steps");
            if (!step) return;
        }
        expect(game.pending_conflict() != nullptr, "the admission probe reaches a pending conflict");
        if (!game.pending_conflict()) return;
        conflict = game.pending_conflict()->id;
        expect(bool(game.step(executor)), "the arbitration probe steps");
        ready_tick = game.completed_tick();
    }
    const std::vector<gc::GameCommand> solo{
        {{0, {1}, 1}, gc::MoveFleet{10, {1, 2}, {}}},
        {{ready_tick, {2}, 1}, gc::BattleChoice{conflict, true}},       // the AI side cannot choose
        {{ready_tick, {1}, 2}, gc::BattleChoice{conflict + 1, true}},   // a stale identity
        {{ready_tick + 1, {1}, 3}, gc::BattleChoice{conflict, true}}};  // the human's Begin loads the child
    auto versus = make_handoff(false);
    versus->galaxy.seats[1].kind = gc::SeatKind::human; versus->galaxy.seats[1].human_side_id = 2;
    const std::vector<gc::GameCommand> duel{
        {{0, {1}, 1}, gc::MoveFleet{10, {1, 2}, {}}},
        {{ready_tick, {1}, 2}, gc::BattleChoice{conflict, true}},       // recorded: the opponent has not voted
        {{ready_tick + 1, {1}, 3}, gc::BattleChoice{conflict, false}},  // the same side waits for its opponent
        {{ready_tick + 1, {2}, 1}, gc::BattleChoice{conflict, true}}};  // the opponent votes; the vote stays undecided
    std::vector<std::string> solo_reference, duel_reference;
    for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
        const auto due = feed_choice_stream(*handoff, solo, false, false, ready_tick + 3, workers);
        const auto early = feed_choice_stream(*handoff, solo, true, false, ready_tick + 3, workers);
        expect(!due.hashes.empty() && due.hashes == early.hashes && due.refusals == early.refusals && due.battle == early.battle,
            "a battle choice handed over at the start or when due ends byte-equal");
        const auto refused = std::count_if(due.refusals.begin(), due.refusals.end(), [](const auto& row) { return row.back() != ':'; });
        expect(refused == 2 && due.refusals.size() == 3 && due.refusals.back() == "1:" && due.battle,
            "the AI side and a stale identity are refused on both sessions while the human's choice loads the child");
        const auto duel_due = feed_choice_stream(*versus, duel, false, true, ready_tick + 3, workers);
        const auto duel_early = feed_choice_stream(*versus, duel, true, true, ready_tick + 3, workers);
        expect(!duel_due.hashes.empty() && duel_due.hashes == duel_early.hashes && duel_due.refusals == duel_early.refusals,
            "a two-human vote handed over at the start or when due ends byte-equal");
        const auto waiting = std::count_if(duel_due.refusals.begin(), duel_due.refusals.end(), [](const auto& row) {
            return row.find("waiting for the opponent") != std::string::npos;
        });
        expect(waiting == 1 && !duel_due.battle, "a side that already voted is refused on both sessions while its opponent is undecided");
        if (workers == 1) { solo_reference = due.hashes; duel_reference = duel_due.hashes; }
        else expect(solo_reference == due.hashes && duel_reference == duel_due.hashes, "battle choice admission equal on 1/2/4/8 workers");
    }
}

// DEV-43 (#9634): Retreat at the pending prompt. The rules provider here plays the stock host's part from synthetic data: the
// two fighting sides, the WGT-36 roster of their persistent units, and (when `interdictor`) an enemy unit that blocks.
struct RetreatKit {
    bool interdictor{}, playable{true}, tutorial{true};
    sim::galactic::PlayerId immobile{}; // #10517: this player's units cannot leave (no hyperspace): a retreat can only forfeit
    Fixed factor{};
    sim::EntityId blocker{21};
};
campaign::PendingRetreatPlanner retreat_planner(const RetreatKit& kit) {
    return [&kit](const campaign::ConflictRecord& record) {
        campaign::PendingRetreatRules rules;
        rules.attrition_factor = kit.factor;
        for (const auto player : {record.invader, record.defender}) {
            campaign::PendingRetreatSide side; side.player = player; side.playable = kit.playable; side.tutorial_allowed = kit.tutorial;
            if (kit.interdictor && player != record.defender) side.enemy_source = kit.blocker;
            for (const auto& force : record.forces)
                if (campaign::pending_retreat_left_behind(record, force, player, false) || campaign::pending_retreat_station_of(record, force, player))
                    side.forfeit_assets = true;
            rules.sides.push_back(side);
        }
        std::sort(rules.sides.begin(), rules.sides.end(), [](const auto& a, const auto& b) { return a.player < b.player; });
        for (const auto& force : record.forces) {
            if (force.role == campaign::ForceRole::retained || force.role == campaign::ForceRole::rider || force.carrier) continue;
            tactical::RetreatActor actor; actor.id = force.id; actor.owner = force.owner; actor.live = force.role != campaign::ForceRole::reinforcement;
            actor.locomotion = actor.hyperspace = actor.locomotor_allowed = true; actor.persistent = !force.destroy_after_tactical;
            if (force.owner == kit.immobile) actor.hyperspace = false;
            rules.actors.push_back(actor);
        }
        return core::Result<campaign::PendingRetreatRules>::success(std::move(rules));
    };
}
// The synchronized draw of the retreat attrition, as a battle's own stream derives it: the conflict's child seed advanced by the
// battle's word algorithm.
std::vector<std::uint32_t> retreat_draws(const std::uint64_t session_seed, const sim::EntityId conflict, const std::size_t count) {
    std::uint64_t stream = campaign::child_seed(session_seed, conflict);
    std::vector<std::uint32_t> draws;
    for (std::size_t i = 0; i < count; ++i) {
        stream += 0x9e3779b97f4a7c15ULL;
        auto word = stream;
        word = (word ^ (word >> 30U)) * 0xbf58476d1ce4e5b9ULL;
        word = (word ^ (word >> 27U)) * 0x94d049bb133111ebULL;
        draws.push_back(static_cast<std::uint32_t>((word ^ (word >> 31U)) & 32767U));
    }
    return draws;
}
// Reaches the open prompt of the handoff conflict and returns its identity (zero when it never opens).
sim::EntityId reach_prompt(campaign::GameSession& game, const sim::PartitionExecutor& executor) {
    namespace gc = sim::galactic;
    expect(bool(game.submit({{0, {1}, 1}, gc::MoveFleet{10, {1, 2}, {}}})), "the retreat probe movement is accepted");
    for (int i = 0; i < 30; ++i) {
        const auto view = game.pending_conflict_view(gc::SeatId{1});
        if (view && view->choice_ready) return view->conflict.id;
        if (!game.step(executor)) { expect(false, "the retreat probe reaches its prompt"); return 0; }
    }
    expect(false, "the retreat probe reaches its prompt in time");
    return 0;
}
struct RetreatRun {
    std::string state;
    bool pending{}, battle{};
    std::optional<campaign::BattleResult> result;
    std::vector<std::string> diagnostics;
    std::optional<sim::galactic::PlanetId> destination;
    std::vector<std::string> hashes;
};
// One solo game: the human invader retreats at the open prompt. `expected_destination` is the nearest-eligible selector's answer
// asked before the command (WGM-61/63/198), compared with where the fleet is sent.
RetreatRun run_solo_retreat(const Handoff& handoff, const RetreatKit& kit, const std::size_t workers,
    std::optional<sim::galactic::PlanetId>* expected_destination = nullptr) {
    namespace gc = sim::galactic;
    RetreatRun run;
    const platform::ThreadWorkerAdapter executor(workers);
    auto game = campaign::GameSession::create(handoff.galaxy).value();
    game.set_conflict_service(handoff.service, handoff.content, {}, campaign::ScriptRequirement::none);
    game.set_pending_retreat_planner(campaign::BattleLayer::space, retreat_planner(kit));
    const auto id = reach_prompt(game, executor);
    if (!id) return run;
    if (expected_destination) {
        const auto picked = campaign::retreat_destination(*game.galaxy().snapshot(), 2, 1, false);
        if (picked) *expected_destination = picked.value();
    }
    expect(bool(game.submit({{game.completed_tick(), {1}, 2}, gc::PendingBattleRetreat{id}})), "the retreat command is accepted at submission");
    auto step = game.step(executor);
    expect(bool(step), "the retreat steps");
    if (!step) return run;
    run.hashes.push_back(step.value().state_hash.get());
    for (const auto& note : step.value().diagnostics) run.diagnostics.push_back(note.message);
    for (int i = 0; i < 3; ++i) { auto next = game.step(executor); if (next) run.hashes.push_back(next.value().state_hash.get()); }
    run.pending = game.pending_conflict() != nullptr; run.battle = game.battle() != nullptr;
    if (const auto* latest = game.latest_tactical_result()) run.result = *latest;
    for (const auto& fleet : game.galaxy().snapshot()->fleets())
        if (fleet.id == 10 && fleet.motion.transit && !fleet.motion.transit->path.empty()) run.destination = fleet.motion.transit->path.back();
    run.state = game.state_sha256();
    return run;
}
// The handoff galaxy with a control layer and the neutral player 3; `third_side` adds the playable player 4, who has no fleet.
std::unique_ptr<Handoff> make_control_handoff(const bool third_side) {
    namespace gc = sim::galactic;
    auto handoff = make_handoff(false);
    auto& galaxy = handoff->galaxy;
    for (const gc::PlayerId extra : {3U, 4U}) {
        if (extra == 4 && !third_side) continue;
        galaxy.players.push_back({extra, extra, 0});
        galaxy.movement->players.push_back({extra, whole(1), whole(1), false});
        for (const auto& planet : galaxy.planets) galaxy.movement->access.push_back({extra, planet.id, true, false});
    }
    galaxy.control.emplace(); auto& control = *galaxy.control;
    control.change_seconds = whole(7); control.max_ground_forces = 10;
    control.players = {{1, false, true, 1}, {2, false, true, 2}, {3, true, false, 3}};
    if (third_side) control.players.push_back({4, false, true, 4});
    for (const auto& a : control.players) for (const auto& b : control.players)
        control.relations.push_back({a.player, b.player, a.player == b.player});
    control.types = {{skirmish::type_id("Ship"), 0, false, false}};
    for (const auto& planet : galaxy.planets) {
        gc::ControlPlanet row; row.planet = planet.id; row.type = 100 + planet.id; row.surface_accessible = true;
        control.planets.push_back(row);
    }
    return handoff;
}
// #6819 (GA-18): a retreat at the prompt fights no tactical battle, so a script's stance survives it. Player 3 is the neutral
// faction: a fought battle's return would put the 1 -> 3 alliance back to neutral.
void retreat_keeps_stances_contract() {
    namespace gc = sim::galactic;
    auto handoff = make_control_handoff(false);
    const platform::ThreadWorkerAdapter executor(1);
    auto created = campaign::GameSession::create(handoff->galaxy);
    expect(bool(created), created ? std::string{"the retreat galaxy with control is valid"} : created.error().message);
    if (!created) return;
    auto game = std::move(created).value();
    game.set_conflict_service(handoff->service, handoff->content, {}, campaign::ScriptRequirement::none);
    const RetreatKit kit;
    game.set_pending_retreat_planner(campaign::BattleLayer::space, retreat_planner(kit));
    const auto id = reach_prompt(game, executor);
    if (!id) return;
    auto& world = const_cast<gc::GalacticSession&>(game.galaxy()); // stands in for a story script's Make_Ally
    expect(bool(world.set_player_stance(1, 3, gc::GalacticSession::PlayerStance::ally)), "the stance write is accepted");
    expect(bool(game.submit({{game.completed_tick(), {1}, 2}, gc::PendingBattleRetreat{id}}))
        && bool(game.step(executor)) && !game.pending_conflict() && !game.battle(), "the retreat ends the prompt without a battle");
    const auto& relations = game.galaxy().snapshot()->control()->relations;
    expect(std::any_of(relations.begin(), relations.end(), [](const auto& row) { return row.player == 1 && row.other == 3 && row.allied; }),
        "a retreat at the prompt keeps a script's stance");
}
// #12776: the station of the side that does not retreat stays. The live admission names the planet's starbase (owner and level) and
// binds no battle station: only the entry of a chosen Fight makes that stand-in, so at the prompt `ConflictRecord::station` is zero.
// The retreating side still gives its own station up (WGM-58). Equal on 1/2/4/8 workers.
void prompt_retreat_station_contract() {
    namespace gc = sim::galactic;
    enum class Allied { none, attacker, defender };
    struct Case { const char* label; gc::PlayerId retreats, holder; std::uint32_t level; Allied third; bool named, kept; };
    const Case cases[] = {
        {"the attacker retreats from the defender's level 1 station", 1, 2, 1, Allied::none, true, true},
        {"the attacker retreats from the defender's level 3 station", 1, 2, 3, Allied::none, true, true},
        {"the attacker retreats, the record names no station owner (the defender)", 1, 2, 3, Allied::none, false, true},
        {"the attacker retreats from the station of its own ally", 1, 4, 3, Allied::attacker, true, true},
        {"the attacker retreats from the station of the defender's ally", 1, 4, 3, Allied::defender, true, true},
        {"the defender retreats from the attacker's station", 2, 1, 3, Allied::none, true, true},
        {"the defender retreats and gives its station up", 2, 2, 3, Allied::none, true, false},
        {"the attacker retreats and gives its own station up", 1, 1, 3, Allied::none, true, false}};
    for (const auto& row : cases) {
        const std::string label = std::string(row.label) + ": ";
        auto handoff = make_control_handoff(true);
        auto& galaxy = handoff->galaxy;
        galaxy.seats[1].kind = gc::SeatKind::human; galaxy.seats[1].human_side_id = 2;
        galaxy.control->planets[1].starbase = {row.holder, row.level};
        if (row.third != Allied::none) {
            const gc::PlayerId friendly = row.third == Allied::attacker ? 1 : 2;
            for (auto& relation : galaxy.control->relations)
                if ((relation.player == 4 && relation.other == friendly) || (relation.player == friendly && relation.other == 4)) relation.allied = true;
        }
        const campaign::GameSession::ConflictService service = [&](const auto& snapshot, const auto& event, sim::EntityId next) {
            auto made = handoff->service(snapshot, event, next);
            if (made && made.value()) {
                const auto& starbase = snapshot.control()->planets[1].starbase;
                made.value()->conflict.station_level = starbase.level;
                made.value()->conflict.station_owner = row.named ? starbase.owner : 0;
            }
            return made;
        };
        std::string reference;
        for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
            const RetreatKit kit;
            const platform::ThreadWorkerAdapter executor(workers);
            auto created = campaign::GameSession::create(galaxy);
            expect(bool(created), label + (created ? std::string{"the galaxy is valid"} : created.error().message));
            if (!created) break;
            auto game = std::move(created).value();
            game.set_conflict_service(service, handoff->content, {}, campaign::ScriptRequirement::none);
            game.set_pending_retreat_planner(campaign::BattleLayer::space, retreat_planner(kit));
            game.set_vote_progress([](const auto&, const auto&) { return core::Result<std::optional<bool>>::success(std::optional<bool>{}); });
            const auto id = reach_prompt(game, executor);
            const auto* pending = game.pending_conflict();
            expect(id && pending && !pending->station && pending->station_level == row.level, label + "the prompt knows the level and has no battle station");
            if (!id) break;
            const std::uint64_t sequence = row.retreats == 1 ? 2 : 1;
            expect(bool(game.submit({{game.completed_tick(), {row.retreats}, sequence}, gc::PendingBattleRetreat{id}})), label + "the retreat is submitted");
            const auto step = game.step(executor);
            expect(bool(step) && step.value().diagnostics.empty() && !game.pending_conflict() && !game.battle(), label + "the retreat ends the prompt");
            const auto* result = game.latest_tactical_result();
            expect(result && result->retreat_player == std::optional<gc::PlayerId>{row.retreats}
                && result->station_level == (row.kept ? row.level : 0U), label + "the result states the station's fate");
            const auto& starbase = game.galaxy().snapshot()->control()->planets[1].starbase;
            expect(starbase == (row.kept ? gc::ControlBase{row.holder, row.level} : gc::ControlBase{}),
                label + (row.kept ? "the station stays on the galaxy map" : "the station is gone"));
            if (workers == 1) reference = game.state_sha256();
            else expect(game.state_sha256() == reference, label + "equal on 1/2/4/8 workers");
        }
    }
}
void pending_retreat_contracts() {
    namespace gc = sim::galactic;
    retreat_keeps_stances_contract();
    prompt_retreat_station_contract();
    const auto handoff = make_handoff(false);
    // The blocker: an enemy unit that authors a retreat-preventing source keeps the choice off, and the prompt says which unit.
    {
        RetreatKit kit; kit.interdictor = true;
        const platform::ThreadWorkerAdapter executor(1);
        auto game = campaign::GameSession::create(handoff->galaxy).value();
        game.set_conflict_service(handoff->service, handoff->content, {}, campaign::ScriptRequirement::none);
        game.set_pending_retreat_planner(campaign::BattleLayer::space, retreat_planner(kit));
        const auto id = reach_prompt(game, executor);
        const auto view = game.pending_conflict_view(gc::SeatId{1});
        expect(id && view && !view->retreat.offered && view->retreat.refusal == campaign::PendingRetreatRefusal::enemy_interdict
            && view->retreat.source == kit.blocker, "an enemy retreat-preventing source refuses the choice and names the blocking unit");
        const auto ai_view = game.pending_conflict_view(gc::SeatId{2});
        expect(ai_view && !ai_view->retreat.offered && ai_view->retreat.refusal == campaign::PendingRetreatRefusal::not_a_side,
            "the AI seat is offered no retreat");
        expect(bool(game.submit({{game.completed_tick(), {1}, 2}, gc::PendingBattleRetreat{id}})), "the refused retreat is a valid command shape");
        auto step = game.step(executor);
        expect(bool(step) && !step.value().diagnostics.empty() && game.pending_conflict() && !game.battle()
            && !game.latest_tactical_result(), "the refused retreat changes nothing and reports why");
        expect(bool(step) && step.value().diagnostics.front().message.find("enemy_interdict") != std::string::npos,
            "the refusal diagnostic carries the reason");
    }
    // Each gate of the in-battle rule reaches the prompt: faction, tutorial, and a stale conflict identity.
    for (const auto which : {0, 1, 2}) {
        RetreatKit kit; kit.playable = which != 0; kit.tutorial = which != 1;
        const platform::ThreadWorkerAdapter executor(1);
        auto game = campaign::GameSession::create(handoff->galaxy).value();
        game.set_conflict_service(handoff->service, handoff->content, {}, campaign::ScriptRequirement::none);
        game.set_pending_retreat_planner(campaign::BattleLayer::space, retreat_planner(kit));
        const auto id = reach_prompt(game, executor);
        const auto view = game.pending_conflict_view(gc::SeatId{1});
        const auto expected = which == 0 ? campaign::PendingRetreatRefusal::faction
            : which == 1 ? campaign::PendingRetreatRefusal::tutorial : campaign::PendingRetreatRefusal::none;
        expect(view && view->retreat.refusal == expected && view->retreat.offered == (which == 2), "the faction and tutorial gates reach the prompt");
        expect(bool(game.submit({{game.completed_tick(), {1}, 2}, gc::PendingBattleRetreat{id + 1}})), "a stale retreat identity is a valid command shape");
        auto step = game.step(executor);
        expect(bool(step) && !step.value().diagnostics.empty() && game.pending_conflict(), "a stale retreat identity is refused");
    }
    // No rules provider installed: the layer offers nothing.
    {
        const platform::ThreadWorkerAdapter executor(1);
        auto game = campaign::GameSession::create(handoff->galaxy).value();
        game.set_conflict_service(handoff->service, handoff->content, {}, campaign::ScriptRequirement::none);
        reach_prompt(game, executor);
        const auto view = game.pending_conflict_view(gc::SeatId{1});
        expect(view && !view->retreat.offered && view->retreat.refusal == campaign::PendingRetreatRefusal::unavailable,
            "a layer without retreat rules offers no retreat");
    }
    // No blocker: the human invader withdraws with no battle loaded. Equal on 1/2/4/8 workers; the same outcome as a completed
    // in-battle retreat: the invader's fleet leaves for the nearest eligible planet, the defender holds the planet.
    std::string reference;
    for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
        RetreatKit kit;
        std::optional<gc::PlanetId> expected;
        const auto run = run_solo_retreat(*handoff, kit, workers, &expected);
        expect(!run.pending && !run.battle && run.diagnostics.empty() && run.result, "an eligible retreat ends the prompt without a battle");
        if (!run.result) continue;
        expect(run.result->retreat_player == std::optional<gc::PlayerId>{1} && run.result->winner == 2
            && run.result->forces.size() == 2, "the retreating side is named and its opponent holds the field");
        const auto force = [&](const sim::EntityId id) {
            return std::find_if(run.result->forces.begin(), run.result->forces.end(), [&](const auto& row) { return row.id == id; });
        };
        expect(force(20) != run.result->forces.end() && force(20)->disposition == campaign::ForceDisposition::retreated
            && force(21) != run.result->forces.end() && force(21)->disposition == campaign::ForceDisposition::survived,
            "the retreating ship is reported retreated and the held one survived");
        expect(expected && run.destination == expected, "the fleet withdraws to the nearest eligible planet the selector names");
        if (workers == 1) reference = run.state; else expect(run.state == reference, "the retreat ends in the same state on 1/2/4/8 workers");
    }
    // WGT-36: with a nonzero factor the per-unit draw decides, from the conflict's own stream; the same on every worker count.
    {
        RetreatKit kit; kit.factor = Fixed::from_ratio(1, 2).value();
        const auto probe = run_solo_retreat(*handoff, kit, 1);
        expect(probe.result.has_value(), "a retreat with attrition completes");
        if (probe.result) {
            const auto draw = retreat_draws(handoff->galaxy.seed, probe.result->conflict, 1).front();
            const bool dies = Fixed::from_ratio(draw, 32767).value() < kit.factor;
            const auto row = std::find_if(probe.result->forces.begin(), probe.result->forces.end(), [](const auto& r) { return r.id == 20; });
            expect(row != probe.result->forces.end() && (row->disposition == campaign::ForceDisposition::destroyed) == dies,
                "the retreating ship dies exactly when its synchronized draw is below the attrition factor");
            expect(probe.result->casualties.size() == (dies ? 1U : 0U), "an attrition loss is a recorded casualty");
        }
        for (const std::size_t workers : {std::size_t{2}, std::size_t{4}, std::size_t{8}})
            expect(run_solo_retreat(*handoff, kit, workers).state == probe.state, "retreat attrition equal on 1/2/4/8 workers");
        RetreatKit all; all.factor = Fixed::from_integer(1).value();
        const auto doomed = run_solo_retreat(*handoff, all, 1);
        const auto draw = doomed.result ? retreat_draws(handoff->galaxy.seed, doomed.result->conflict, 1).front() : 0U;
        bool ship_lost{};
        if (doomed.result) for (const auto& row : doomed.result->forces)
            if (row.id == 20) ship_lost = row.disposition == campaign::ForceDisposition::destroyed;
        expect(doomed.result && ship_lost == (draw < 32767),
            "factor one destroys every unit except a draw at the very top");
    }
    // The fight was chosen: the prompt is closed and the retreat command no longer applies.
    {
        const platform::ThreadWorkerAdapter executor(1);
        RetreatKit kit;
        auto game = campaign::GameSession::create(handoff->galaxy).value();
        game.set_conflict_service(handoff->service, handoff->content, {}, campaign::ScriptRequirement::none);
        game.set_pending_retreat_planner(campaign::BattleLayer::space, retreat_planner(kit));
        const auto id = reach_prompt(game, executor);
        expect(bool(game.submit({{game.completed_tick(), {1}, 2}, gc::BattleChoice{id, true}})), "Begin is submitted");
        expect(bool(game.step(executor)) && game.battle(), "Begin enters the battle");
        expect(bool(game.submit({{game.completed_tick(), {1}, 3}, gc::PendingBattleRetreat{id}})), "a late retreat is a valid command shape");
        auto late = game.step(executor);
        expect(bool(late) && !late.value().diagnostics.empty() && game.battle(), "a retreat after Begin is refused and the battle goes on");
    }
    // Two humans (multiplayer): the side that already answered cannot retreat; the other side can, and two peers fed the same
    // command stream end byte-equal on 1/2/4/8 workers. A retreat leaves the galaxy running with no battle and no join to make.
    {
        auto versus = make_handoff(false);
        versus->galaxy.seats[1].kind = gc::SeatKind::human; versus->galaxy.seats[1].human_side_id = 2;
        std::string duel_reference;
        for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
            std::vector<std::string> peers;
            for (int peer = 0; peer < 2; ++peer) {
                RetreatKit kit;
                const platform::ThreadWorkerAdapter executor(workers);
                auto game = campaign::GameSession::create(versus->galaxy).value();
                game.set_conflict_service(versus->service, versus->content, {}, campaign::ScriptRequirement::none);
                game.set_pending_retreat_planner(campaign::BattleLayer::space, retreat_planner(kit));
                game.set_vote_progress([](const auto&, const auto&) { return core::Result<std::optional<bool>>::success(std::optional<bool>{}); });
                const auto id = reach_prompt(game, executor);
                const auto offered = game.pending_conflict_view(gc::SeatId{2});
                expect(offered && offered->retreat.offered, "the defending human is offered the retreat too");
                expect(bool(game.submit({{game.completed_tick(), {1}, 2}, gc::BattleChoice{id, true}})), "the invader votes Begin");
                expect(bool(game.step(executor)), "the vote steps");
                const auto voted = game.pending_conflict_view(gc::SeatId{1});
                expect(voted && !voted->retreat.offered && voted->retreat.refusal == campaign::PendingRetreatRefusal::already_chose,
                    "a side that already answered the prompt cannot retreat");
                expect(bool(game.submit({{game.completed_tick(), {1}, 3}, gc::PendingBattleRetreat{id}})), "the answered side's retreat is a valid shape");
                expect(bool(game.submit({{game.completed_tick(), {2}, 1}, gc::PendingBattleRetreat{id}})), "the defender's retreat is submitted");
                auto step = game.step(executor);
                expect(bool(step) && step.value().diagnostics.size() == 1 && !game.pending_conflict() && !game.battle(),
                    "the defender retreats once, the answered side is refused, no battle is loaded");
                const auto frame = game.galaxy().clock().galactic_frame;
                for (int i = 0; i < 3; ++i) expect(bool(game.step(executor)), "the galaxy steps on after the retreat");
                expect(game.galaxy().clock().galactic_frame > frame && game.galaxy().clock().pause_depth == 0 && !game.battle(),
                    "the pending conflict's pause is released and nobody waits to join a battle");
                if (const auto* latest = game.latest_tactical_result())
                    expect(latest->retreat_player == std::optional<gc::PlayerId>{2} && latest->winner == 1, "the defender is the retreating side");
                else expect(false, "the defender's retreat is recorded as the conflict's result");
                peers.push_back(game.state_sha256());
            }
            expect(peers[0] == peers[1], "two peers fed the same retreat stream end byte-equal");
            if (workers == 1) duel_reference = peers[0]; else expect(peers[0] == duel_reference, "the multiplayer retreat ends equal on 1/2/4/8 workers");
        }
    }
    // DEV-43: a networked game offers the retreat only when the agreed room rule says so (off refuses it with its own reason and changes
    // nothing); a solo game ignores the rule, its prompt follows the local tweak that the viewer applies. The same stream replays from its
    // recording on a fresh session, the rule included, and ends equal on 1/2/4/8 workers.
    {
        std::string rule_reference;
        for (const bool networked : {false, true}) for (const bool rule : {false, true}) {
            for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
                auto room = make_handoff(false);
                room->galaxy.networked_transport = networked;
                room->galaxy.pending_retreat_allowed = rule;
                RetreatKit kit;
                const platform::ThreadWorkerAdapter executor(workers);
                auto game = campaign::GameSession::create(room->galaxy).value();
                game.set_conflict_service(room->service, room->content, {}, campaign::ScriptRequirement::none);
                game.set_pending_retreat_planner(campaign::BattleLayer::space, retreat_planner(kit));
                if (networked) expect(bool(game.configure_multiplayer_votes(30)), "the networked game arms its votes");
                const auto id = reach_prompt(game, executor);
                const bool offered = !networked || rule;
                const auto view = game.pending_conflict_view(gc::SeatId{1});
                const std::string label = std::string(networked ? "networked" : "solo") + (rule ? " rule on" : " rule off");
                expect(id && view && view->retreat.offered == offered
                    && (offered || view->retreat.refusal == campaign::PendingRetreatRefusal::room_off),
                    label + ": the prompt offers the retreat exactly when the room allows it");
                expect(bool(game.submit({{game.completed_tick(), {1}, 2}, gc::PendingBattleRetreat{id}})), label + ": the retreat command is a valid shape");
                auto step = game.step(executor);
                expect(bool(step), label + ": the retreat steps");
                if (!step) continue;
                if (offered) {
                    expect(step.value().diagnostics.empty() && !game.pending_conflict() && !game.battle() && game.latest_tactical_result(),
                        label + ": the retreat withdraws the side without a battle");
                } else {
                    expect(step.value().diagnostics.size() == 1 && step.value().diagnostics.front().message.find("room_off") != std::string::npos
                        && game.pending_conflict() && !game.battle() && !game.latest_tactical_result(),
                        label + ": the refused retreat changes nothing and names the room rule");
                }
                for (int i = 0; i < 3; ++i) expect(bool(game.step(executor)), label + ": the game steps on");
                const auto hash = game.state_sha256();
                if (workers == 1) rule_reference = hash;
                else expect(hash == rule_reference, label + ": ends equal on 1/2/4/8 workers");
                if (workers == 1 && networked && rule) {
                    auto replayed = campaign::GameSession::from_recording(game.recording(), room->content, {}, campaign::ScriptRequirement::none);
                    expect(bool(replayed), label + ": the recording constructs");
                    if (replayed) {
                        expect(replayed.value().galaxy().setup().pending_retreat_allowed, label + ": the recording keeps the rule");
                        replayed.value().set_pending_retreat_planner(campaign::BattleLayer::space, retreat_planner(kit));
                        while (replayed.value().completed_tick() < game.completed_tick()) {
                            if (!replayed.value().step(executor)) { expect(false, label + ": the recording replays"); break; }
                        }
                        expect(replayed.value().state_sha256() == hash, label + ": the retreat replays from its recording to the same state");
                    }
                }
            }
        }
    }
    // #10517: a side with nothing that can leave but something to give up (its deployed ship that cannot hyperspace; the same rule
    // gives up a station) may still retreat: it forfeits those. Solo and networked (the room rule on), 1/2/4/8 workers, and a side
    // with nothing at all in the fight (its only object is an undeployed reserve) still has no retreat.
    {
        std::string forfeit_reference;
        for (const bool networked : {false, true}) for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
            auto room = make_handoff(false);
            room->galaxy.networked_transport = networked; room->galaxy.pending_retreat_allowed = true;
            RetreatKit kit; kit.immobile = 1;
            const platform::ThreadWorkerAdapter executor(workers);
            auto game = campaign::GameSession::create(room->galaxy).value();
            game.set_conflict_service(room->service, room->content, {}, campaign::ScriptRequirement::none);
            game.set_pending_retreat_planner(campaign::BattleLayer::space, retreat_planner(kit));
            if (networked) expect(bool(game.configure_multiplayer_votes(30)), "the networked game arms its votes");
            const auto id = reach_prompt(game, executor);
            const auto view = game.pending_conflict_view(gc::SeatId{1});
            const std::string label = std::string(networked ? "networked" : "solo") + " forfeit";
            expect(id && view && view->retreat.offered, label + ": a side with no mobile unit but an object to give up is offered the retreat");
            expect(bool(game.submit({{game.completed_tick(), {1}, 2}, gc::PendingBattleRetreat{id}})), label + ": the retreat command is a valid shape");
            auto step = game.step(executor);
            expect(bool(step) && step.value().diagnostics.empty() && !game.pending_conflict() && !game.battle() && game.latest_tactical_result(),
                label + ": the forfeit ends the prompt without a battle");
            if (const auto* latest = game.latest_tactical_result()) {
                const auto row = std::find_if(latest->forces.begin(), latest->forces.end(), [](const auto& r) { return r.id == 20; });
                expect(latest->retreat_player == std::optional<gc::PlayerId>{1} && latest->winner == 2 && row != latest->forces.end()
                    && row->disposition == campaign::ForceDisposition::destroyed, label + ": the object is given up and the opponent holds the field");
            }
            for (int i = 0; i < 3; ++i) expect(bool(game.step(executor)), label + ": the game steps on");
            const auto hash = game.state_sha256();
            if (networked) { if (workers == 1) forfeit_reference = hash; else expect(hash == forfeit_reference, label + ": equal on 1/2/4/8 workers"); }
        }
        auto empty = make_handoff(false);
        RetreatKit kit; kit.immobile = 1;
        const platform::ThreadWorkerAdapter executor(1);
        auto game = campaign::GameSession::create(empty->galaxy).value();
        game.set_conflict_service(empty->service, empty->content, {}, campaign::ScriptRequirement::none);
        game.set_pending_retreat_planner(campaign::BattleLayer::space, [&kit](const campaign::ConflictRecord& record) {
            auto held = record; for (auto& force : held.forces) if (force.owner == 1) force.role = campaign::ForceRole::reinforcement;
            return retreat_planner(kit)(held);
        });
        const auto id = reach_prompt(game, executor);
        const auto view = game.pending_conflict_view(gc::SeatId{1});
        expect(id && view && !view->retreat.offered && view->retreat.refusal == campaign::PendingRetreatRefusal::nothing_to_retreat,
            "a side with nothing in the fight has nothing to forfeit");
    }
    // The same stream replays from its recording on a fresh session.
    {
        RetreatKit kit; kit.factor = Fixed::from_ratio(1, 2).value();
        const platform::ThreadWorkerAdapter executor(1);
        auto game = campaign::GameSession::create(handoff->galaxy).value();
        game.set_conflict_service(handoff->service, handoff->content, {}, campaign::ScriptRequirement::none);
        game.set_pending_retreat_planner(campaign::BattleLayer::space, retreat_planner(kit));
        const auto id = reach_prompt(game, executor);
        expect(bool(game.submit({{game.completed_tick(), {1}, 2}, gc::PendingBattleRetreat{id}})), "the retreat is submitted for the replay");
        for (int i = 0; i < 4; ++i) expect(bool(game.step(executor)), "the replay source steps");
        auto replayed = campaign::GameSession::from_recording(game.recording(), handoff->content, {}, campaign::ScriptRequirement::none);
        expect(bool(replayed), "the retreat recording constructs");
        if (replayed) {
            replayed.value().set_pending_retreat_planner(campaign::BattleLayer::space, retreat_planner(kit));
            while (replayed.value().completed_tick() < game.completed_tick()) {
                if (!replayed.value().step(executor)) { expect(false, "the retreat recording replays"); break; }
            }
            expect(replayed.value().state_sha256() == game.state_sha256(), "the retreat replays from its recording to the same state");
        }
    }
}
// DEV-43 (#9634): the prompt vote of a networked room. With the room's retreat rule ON a Begin no longer starts the battle alone:
// every human side decides (Begin, Auto-Resolve or Retreat) or the vote timeout fills the missing votes, a Retreat beats a pending
// Begin, and Fight still trumps Auto-Resolve once everybody decided. With the rule OFF the first Begin starts the battle at once, as
// before. AI sides never vote; a side whose last human left is no longer waited for. Every script ends equal on 1/2/4/8 workers.
enum class Act { fight, auto_resolve, retreat, leave };
struct VoteMove { std::uint32_t seat; Act act; };
struct VoteOutcome {
    bool battle{}, pending{}, retreated{};
    unsigned resolved{};
    std::optional<sim::galactic::PlayerId> retreat_player;
    std::vector<bool> battle_after_tick; // after each scripted tick
    std::string state;
};
VoteOutcome play_vote(const bool rule, const bool two_humans, const bool seat_control, const std::vector<std::vector<VoteMove>>& script,
    const unsigned idle_ticks, const std::size_t workers) {
    namespace gc = sim::galactic;
    VoteOutcome out;
    auto room = make_handoff(false);
    room->galaxy.networked_transport = true;
    room->galaxy.pending_retreat_allowed = rule;
    if (two_humans) { room->galaxy.seats[1].kind = gc::SeatKind::human; room->galaxy.seats[1].human_side_id = 2; }
    if (seat_control) {
        room->galaxy.seat_control.emplace();
        room->galaxy.seat_control->teams.push_back({1, {1}, false});
        room->galaxy.seat_control->teams.push_back({2, {2}, false});
        for (std::uint32_t player = 1; player <= 2; ++player)
            room->galaxy.seat_control->controllers.push_back({player, gc::FactionControl::human, gc::FactionControl::ai, {}, {}});
    }
    RetreatKit kit;
    const platform::ThreadWorkerAdapter executor(workers);
    auto game = campaign::GameSession::create(room->galaxy).value();
    game.set_conflict_service(room->service, room->content, {}, campaign::ScriptRequirement::none);
    game.set_pending_retreat_planner(campaign::BattleLayer::space, retreat_planner(kit));
    expect(bool(game.configure_multiplayer_votes(30)), "the networked game arms its votes");
    game.set_auto_resolve_tags(false, false); // the stock tags; since #10367 a timed-out vote chooses Begin whatever AutoResolveVoteDefaultToTactical says
    game.set_auto_resolver([&out](const auto&, const auto&, const auto&, const auto&) {
        ++out.resolved; return core::Result<std::optional<campaign::AutoResolveOutcomeApplication>>::success({});
    });
    const auto id = reach_prompt(game, executor);
    if (!id) return out;
    std::uint64_t sequence[3]{1, 1, 1};
    for (const auto& tick : script) {
        for (const auto& move : tick) {
            gc::CommandPayload payload = move.act == Act::fight ? gc::CommandPayload{gc::BattleChoice{id, true}}
                : move.act == Act::auto_resolve ? gc::CommandPayload{gc::BattleChoice{id, false}}
                : move.act == Act::retreat ? gc::CommandPayload{gc::PendingBattleRetreat{id}} : gc::CommandPayload{gc::SeatLeave{}};
            expect(bool(game.submit({{game.completed_tick(), {move.seat}, ++sequence[move.seat]}, std::move(payload)})), "the move is a valid command shape");
        }
        expect(bool(game.step(executor)), "the scripted tick steps");
        out.battle_after_tick.push_back(game.battle() != nullptr);
    }
    for (unsigned i = 0; i < idle_ticks && !game.battle(); ++i) expect(bool(game.step(executor)), "the idle tick steps");
    out.battle = game.battle() != nullptr; out.pending = game.pending_conflict() != nullptr;
    if (const auto* latest = game.latest_tactical_result()) { out.retreated = latest->retreat_player.has_value(); out.retreat_player = latest->retreat_player; }
    out.state = game.state_sha256();
    return out;
}
void pending_retreat_vote_contracts() {
    using M = VoteMove;
    struct Case {
        const char* name; bool rule, two_humans, seat_control; std::vector<std::vector<M>> script; unsigned idle;
        bool battle, retreated; unsigned resolved; std::optional<sim::galactic::PlayerId> retreat_player;
        std::optional<bool> battle_after_first; // whether the first scripted tick already started the battle
    };
    const std::vector<Case> cases = {
        // The rule ON: nothing starts until every human side decided.
        {"fight, then the other side retreats", true, true, false, {{{1, Act::fight}}, {{2, Act::retreat}}}, 5, false, true, 0, 2, false},
        {"fight and retreat on the same tick (fighter has the lower seat)", true, true, false, {{{1, Act::fight}, {2, Act::retreat}}}, 5, false, true, 0, 2, std::nullopt},
        {"retreat and fight on the same tick (retreater has the lower seat)", true, true, false, {{{1, Act::retreat}, {2, Act::fight}}}, 5, false, true, 0, 1, std::nullopt},
        {"retreat first, a later fight finds no prompt", true, true, false, {{{2, Act::retreat}}, {{1, Act::fight}}}, 5, false, true, 0, 2, std::nullopt},
        {"fight and auto-resolve: fight trumps once both decided", true, true, false, {{{1, Act::fight}}, {{2, Act::auto_resolve}}}, 5, true, false, 0, std::nullopt, false},
        {"auto-resolve, then the other side retreats", true, true, false, {{{1, Act::auto_resolve}}, {{2, Act::retreat}}}, 5, false, true, 0, 2, std::nullopt},
        {"both auto-resolve", true, true, false, {{{1, Act::auto_resolve}, {2, Act::auto_resolve}}}, 5, false, false, 1, std::nullopt, std::nullopt},
        {"auto-resolve, then the other side fights: fight trumps", true, true, false, {{{1, Act::auto_resolve}}, {{2, Act::fight}}}, 5, true, false, 0, std::nullopt, false},
        {"nobody votes: the timeout fills both sides with the default (Begin, #10367)", true, true, false, {}, 40, true, false, 0, std::nullopt, std::nullopt},
        {"one side auto-resolves, the other stays silent: the timeout fills it with the default (Begin, #10367; one Begin decides)", true, true, false, {{{1, Act::auto_resolve}}}, 40, true, false, 0, std::nullopt, false},
        {"both fight", true, true, false, {{{1, Act::fight}}, {{2, Act::fight}}}, 5, true, false, 0, std::nullopt, false},
        {"a lone fight waits, then the timeout fills the missing vote", true, true, false, {{{1, Act::fight}}}, 40, true, false, 0, std::nullopt, false},
        {"a lone fight still waits before the timeout", true, true, false, {{{1, Act::fight}}}, 10, false, false, 0, std::nullopt, false},
        {"the other side leaves mid-vote: it is no longer waited for", true, true, true, {{{1, Act::fight}}, {{2, Act::leave}}}, 6, true, false, 0, std::nullopt, false},
        {"a human against the AI decides alone: fight starts at once", true, false, false, {{{1, Act::fight}}}, 0, true, false, 0, std::nullopt, true},
        // The rule OFF: the first Begin starts the battle at once, as before.
        {"rule off: the first fight starts the battle at once", false, true, false, {{{1, Act::fight}}}, 0, true, false, 0, std::nullopt, true},
        {"rule off: the retreat finds no prompt after a fight", false, true, false, {{{1, Act::fight}}, {{2, Act::retreat}}}, 0, true, false, 0, std::nullopt, true},
    };
    for (const auto& item : cases) {
        std::string reference;
        for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
            const auto got = play_vote(item.rule, item.two_humans, item.seat_control, item.script, item.idle, workers);
            const std::string label = std::string(item.name) + " (" + std::to_string(workers) + " workers)";
            expect(got.battle == item.battle && got.retreated == item.retreated && (item.resolved ? got.resolved >= item.resolved : got.resolved == 0)
                && got.retreat_player == item.retreat_player, label + ": outcome");
            if (item.battle_after_first && !got.battle_after_tick.empty())
                expect(got.battle_after_tick.front() == *item.battle_after_first, label + ": the battle " + (*item.battle_after_first ? "starts on the first tick" : "does not start on the first tick"));
            if (item.retreated || !item.battle) expect(!got.battle, label + ": no battle");
            if (workers == 1) reference = got.state; else expect(got.state == reference, label + ": equal on 1/2/4/8 workers");
        }
    }
    // Old save / old client: a room without the rule (bit absent) votes exactly as the rule-off cases above, which are the
    // pre-existing contract; the rule ON changes only the recorded setup bit, never the vote map or its checkpoint record.
}
// WAR-01 (#11872): a room with Auto-resolve on "Always" settles every battle at once, without a prompt, whoever fights; a battle a
// campaign gate forces to be fought (WAR-03) keeps its prompt, and a room that asks keeps every prompt. Equal on 1/2/4/8 workers.
void room_auto_resolve_contracts() {
    namespace gc = sim::galactic;
    struct Case { const char* name; bool always, two_humans, forced, settled; };
    for (const auto& item : std::vector<Case>{
            {"always, two human sides", true, true, false, true}, {"always, a human against the AI", true, false, false, true},
            {"always, a forced battle", true, true, true, false}, {"ask, two human sides", false, true, false, false}}) {
        std::string reference;
        for (const std::size_t workers : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
            const std::string label = std::string(item.name) + " (" + std::to_string(workers) + " workers)";
            auto room = make_handoff(false);
            room->galaxy.networked_transport = true;
            room->galaxy.auto_resolve_always = item.always;
            if (item.two_humans) { room->galaxy.seats[1].kind = gc::SeatKind::human; room->galaxy.seats[1].human_side_id = 2; }
            const platform::ThreadWorkerAdapter executor(workers);
            auto game = campaign::GameSession::create(room->galaxy).value();
            game.set_conflict_service([&](const auto& snapshot, const auto& event, sim::EntityId next) {
                auto selected = room->service(snapshot, event, next);
                if (selected && selected.value()) selected.value()->arbitration.forced_tactical = item.forced;
                return selected;
            }, room->content, {}, campaign::ScriptRequirement::none);
            expect(bool(game.configure_multiplayer_votes(30)), label + ": the room arms its votes");
            unsigned resolved = 0;
            game.set_auto_resolver([&](const auto&, const auto&, const auto&, const auto&) {
                ++resolved; return core::Result<std::optional<campaign::AutoResolveOutcomeApplication>>::success({});
            });
            expect(bool(game.submit({{0, {1}, 1}, gc::MoveFleet{10, {1, 2}, {}}})), label + ": the fleet moves");
            bool prompted = false;
            for (int i = 0; i < 20; ++i) {
                expect(bool(game.step(executor)), label + ": the tick steps");
                const auto view = game.pending_conflict_view(gc::SeatId{1});
                prompted = prompted || (view && view->choice_ready);
            }
            expect(prompted != item.settled, label + (item.settled ? ": no prompt is shown" : ": the prompt is shown"));
            expect((resolved > 0) == item.settled, label + (item.settled ? ": the solver takes the battle" : ": the solver waits for the vote"));
            expect(game.battle() == nullptr, label + ": no battle starts by itself");
            if (workers == 1) reference = game.state_sha256(); else expect(game.state_sha256() == reference, label + ": equal on 1/2/4/8 workers");
        }
    }
}
// WR-43 / LC-73: the gate that is shared by space and land. The land default is pinned here: the faction, tutorial and prevention
// gates and the roster decide, no INTERDICT source applies (WIN-03 is a space-battle rule), no unit is unsafe (LC-77) and the
// stock land factor leaves the per-unit draws without a loss. Its specialized overrides stay unverified (U-LC-8).
void pending_retreat_gate_contracts() {
    campaign::PendingRetreatRules rules;
    rules.sides = {{1, true, true, false, false, 0}, {2, true, true, false, false, 0}};
    for (const sim::EntityId id : {5U, 6U, 7U}) {
        tactical::RetreatActor actor; actor.id = id; actor.owner = id == 7 ? 2 : 1; actor.live = true;
        actor.locomotion = actor.hyperspace = actor.locomotor_allowed = actor.persistent = true;
        rules.actors.push_back(actor);
    }
    std::vector<sim::EntityId> roster;
    auto offer = campaign::pending_retreat_gate(rules, 1, &roster);
    expect(offer.offered && roster == std::vector<sim::EntityId>{5, 6}, "the gate offers the retreat and lists the side's own roster in source order");
    offer = campaign::pending_retreat_gate(rules, 3);
    expect(!offer.offered && offer.refusal == campaign::PendingRetreatRefusal::not_a_side, "a player outside the fight has no retreat");
    auto blocked = rules; blocked.sides[0].own_prevention = true;
    expect(campaign::pending_retreat_gate(blocked, 1).refusal == campaign::PendingRetreatRefusal::own_prevention
        && campaign::pending_retreat_gate(blocked, 2).offered,
        "the gate refuses a side by its own flags only (WRP-02/04); the rules provider flags the opposing side too");
    // #9634: a retreat-prevention bearer's source is recorded on the bearer (own) and on every enemy side (named), as the stock
    // provider does; the enemy is refused with the source named and the bearer by its own flag.
    blocked = rules; blocked.sides[0].own_prevention = true; blocked.sides[1].enemy_source = 5;
    offer = campaign::pending_retreat_gate(blocked, 2);
    expect(!offer.offered && offer.refusal == campaign::PendingRetreatRefusal::enemy_interdict && offer.source == 5
        && campaign::pending_retreat_gate(blocked, 1).refusal == campaign::PendingRetreatRefusal::own_prevention,
        "a retreat-prevention source refuses the enemy side with the source named and its bearer by its own flag");
    blocked = rules; blocked.sides[0].enemy_source = 7;
    offer = campaign::pending_retreat_gate(blocked, 1);
    expect(!offer.offered && offer.refusal == campaign::PendingRetreatRefusal::enemy_interdict && offer.source == 7,
        "an enemy source blocks the side and is named (WIN-03)");
    blocked = rules; blocked.sides[1].owns_superweapon = true;
    expect(campaign::pending_retreat_gate(blocked, 2).refusal == campaign::PendingRetreatRefusal::superweapon, "an owned superweapon forbids the retreat");
    blocked = rules; blocked.sides[0].playable = false;
    expect(campaign::pending_retreat_gate(blocked, 1).refusal == campaign::PendingRetreatRefusal::faction, "a non-playable faction may not retreat (WR-87)");
    blocked = rules; blocked.sides[0].tutorial_allowed = false;
    expect(campaign::pending_retreat_gate(blocked, 1).refusal == campaign::PendingRetreatRefusal::tutorial, "the tutorial gate holds");
    blocked = rules; blocked.actors.clear();
    expect(campaign::pending_retreat_gate(blocked, 1).refusal == campaign::PendingRetreatRefusal::nothing_to_retreat, "a side with nothing that can leave has no retreat");
    // The stock factor is zero: every eligible persistent unit still consumes one draw, last to first, and none is lost (WGT-36).
    std::vector<tactical::RetreatActor> actors;
    for (const sim::EntityId id : {5U, 6U, 7U}) {
        tactical::RetreatActor actor; actor.id = id; actor.owner = 1; actor.live = true; actor.persistent = true; actors.push_back(actor);
    }
    std::uint64_t draws{};
    const auto attrition = tactical::retreat_attrition(actors, 1, Fixed{}, {}, [&] { ++draws; return 0U; });
    expect(attrition && attrition.value().destroyed.empty() && attrition.value().draws == 3 && draws == 3,
        "the stock factor of zero loses nothing but still draws once per eligible unit");
}

int export_installed(const std::filesystem::path& root, const std::filesystem::path& out,
    const std::string& map = {}, const bool fondor = false, const bool standalone = false) {
    std::vector<vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, {"base", "GameData"}}) {
        auto mount = vfs::resolve_manifest_mount(id, root / folder / "Data");
        if (!mount) { std::cerr << mount.error().message << '\n'; return 1; }
        mounts.push_back(std::move(mount).value().mount);
    }
    auto filesystem = vfs::Vfs::mount(mounts).value();
    auto catalog = data::load_catalog(filesystem, data::Profile::foc).value();
    scene::VfsAssetCache cache(filesystem);
    units::LoadInput load; load.campaign_scene = standalone;
    if (standalone) for (const auto name : units::pinned_m2_types()) load.types.emplace_back(name);
    load.catalog = &catalog.catalog; load.filesystem = &filesystem;
    load.model = cache.access().model;
    auto fixture = skirmish::m2_fixture(); fixture.victory_condition = tactical::VictoryCondition::all_enemy_units_destroyed;
    if (!map.empty()) fixture.map = map;
    load.space_map = fixture.map;
    auto tables = units::load_unit_tables(load).value();
    if (standalone) {
        // Native preparation supplies the campaign's production type roots. This
        // synthetic installed fixture starts from a smaller fleet, so follow its
        // authored upgrade links before selecting the actual battle closure.
        while (true) {
            std::vector<std::string> additional;
            for (const auto& type : tables.units) {
                const auto& next = type.production.next_upgrade;
                if (!next.empty() && std::find(load.types.begin(), load.types.end(), next) == load.types.end()
                    && std::find(additional.begin(), additional.end(), next) == additional.end()) additional.push_back(next);
            }
            if (additional.empty()) break;
            load.types.insert(load.types.end(), additional.begin(), additional.end());
            auto expanded = units::load_unit_tables(load);
            if (!expanded) { std::cerr << expanded.error().message << '\n'; return 1; }
            tables = std::move(expanded).value();
        }
    }
    auto inputs = skirmish::read_start_inputs(fixture, filesystem, catalog.catalog, tables).value();
    fixture.map_sha256 = inputs.map_sha256;
    std::optional<tactical::ReplayNativeScene> native;
    if (standalone) {
        skirmish::FixtureOptions lobby; lobby.map = fixture.map;
        expect(!skirmish::fixture_from_options(lobby, filesystem, catalog.catalog),
            "legacy campaign map still refuses the ordinary two-slot skirmish lobby");
        load.space_map.clear();
        // Preserve every authored map input, including capture/build-pad types
        // promoted into unit profiles and therefore absent from tables.obstacles.
        for (const auto& placement : inputs.placements) if (!placement.marker
            && std::find(load.obstacles.begin(), load.obstacles.end(), placement.type) == load.obstacles.end())
            load.obstacles.push_back(placement.type);
        native = campaign::native_scene_selection(load, tables);
    }
    if (fondor) {
        fixture.slots.push_back({3, "Underworld", 2, false, {}});
    }
    std::vector<const skirmish::MapPlacement*> markers;
    for (const auto& placement : inputs.placements)
        if (placement.marker && placement.position && placement.orientation_degrees
            && placement.orientation_degrees->x == Fixed{} && placement.orientation_degrees->y == Fixed{}) markers.push_back(&placement);
    if (markers.size() < 2) { std::cerr << "fixture needs two authored yaw-only markers\n"; return 1; }
    campaign::SyntheticCampaign synthetic; synthetic.name = "conflict-entry-test";
    synthetic.galaxy.fleets_per_player = 1; synthetic.galaxy.members_per_fleet = 1;
    if (fondor) synthetic.galaxy.players = 3;
    auto galaxy = campaign::build_synthetic_campaign(synthetic).value();
    galaxy.content_identity = units::content_identity(tables);
    auto session = campaign::GameSession::create(galaxy).value();
    campaign::ConflictRecord record; record.invader = fondor ? 3U : 1U; record.defender = fondor ? 1U : 2U;
    record.planet = galaxy.planets.front().id;
    record.map_identity = fixture.map; record.id = session.galaxy().next_entity_id() + 1;
    if (!standalone) { record.station = record.id - 1; record.station_level = 1; }
    record.seats = {{{record.invader}, record.invader}, {{record.defender}, record.defender}};
    std::sort(record.seats.begin(), record.seats.end(), [](const auto& a, const auto& b) { return a.seat < b.seat; });
    std::vector<campaign::ForcePlacement> placements;
    for (auto& fleet : galaxy.fleets) {
        if (fleet.owner != record.invader && fleet.owner != record.defender) continue;
        const auto type = fleet.owner == 1 ? "Y-Wing_Squadron" : "Tartan_Patrol_Cruiser";
        fleet.members.front().type = skirmish::type_id(type);
        record.forces.push_back({fleet.members.front().id, fleet.members.front().type, fleet.owner, fleet.id});
        placements.push_back({fleet.members.front().id, markers[fleet.owner == record.invader ? 0 : 1]->record});
    }
    if (!standalone) {
        const auto station = std::find_if(tables.units.begin(), tables.units.end(), [&](const auto& type) {
            return type.kind == units::UnitKind::station && type.affiliation == (fondor ? "Rebel" : "Empire");
        });
        if (station == tables.units.end()) return 1;
        record.station_type = skirmish::type_id(station->id);
        record.forces.push_back({record.station, record.station_type, record.defender, 0, campaign::ForceRole::escort});
        placements.push_back({record.station, markers[1]->record});
    }
    std::sort(record.forces.begin(), record.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    if (standalone) {
        // A fleet-only native conflict. Match the live provider's record-driven
        // reachability instead of making unrelated raw prototypes battle actors.
        native->battle_types.clear();
        for (const auto& type : tables.units) if (std::any_of(record.forces.begin(), record.forces.end(),
            [&](const auto& force) { return force.type == skirmish::type_id(type.id); }))
            native->battle_types.push_back(type.id);
        auto selected = campaign::native_scene_tables(tables, *native, inputs.placements);
        if (!selected) { std::cerr << selected.error().message << '\n'; return 1; }
        tables = std::move(selected).value(); inputs.tables = &tables;
        native = campaign::native_scene_selection(load, tables);
        galaxy.content_identity = units::content_identity(tables);
    }
    std::filesystem::create_directories(out);
    for (const auto workers : std::array<std::size_t, 4>{1, 2, 4, 8}) {
        const platform::ThreadWorkerAdapter executor(workers);
        auto built = campaign::build_conflict_entry(record, fixture, inputs, placements, record.id + 1, galaxy.seed);
        if (!built) { std::cerr << built.error().message << '\n'; return 1; }
        if (standalone) {
            built.value().conflict.tactical.native_scene = native;
            auto bound = campaign::space_entry_content(built.value().conflict.tactical, inputs);
            if (!bound) { std::cerr << bound.error().message << '\n'; return 1; }
            built.value().content = std::move(bound).value();
        }
        if (fondor) {
            const auto foreign = std::count_if(built.value().start.removed.begin(), built.value().start.removed.end(),
                [](const auto& row) { return row.faction == "Empire" && row.reason == skirmish::Removal::campaign_branch; });
            const auto survived = std::any_of(built.value().start.units.begin(), built.value().start.units.end(),
                [](const auto& unit) { return unit.role == skirmish::UnitRole::map_object && unit.state.owner == 2; });
            if (foreign == 0 || survived) { std::cerr << "Fondor foreign map placements were not discarded\n"; return 1; }
            std::ofstream report(out / "admission.json");
            report << "{\"map\":\"" << fixture.map << "\",\"foreign_removed\":" << foreign
                << ",\"foreign_survived\":false,\"units\":" << built.value().start.units.size() << "}\n";
        }
        auto game = campaign::GameSession::create(galaxy).value();
        auto staged = game.stage_battle(built.value().conflict, built.value().content, eawr::campaign::ScriptRequirement::none);
        if (!staged) { std::cerr << staged.error().message << '\n'; return 1; }
        auto entered = game.step(executor); if (!entered) return 1;
        std::ostringstream hashes; hashes << "tick,sha256\n";
        for (int tick = 0; tick < 60; ++tick) {
            auto step = game.step(executor);
            if (!step || !step.value().battle) return 1;
            hashes << step.value().battle->completed_tick() << ',' << step.value().battle_state_hash.get() << '\n';
        }
        const auto recording = *game.battle_record();
        const auto replay = tactical::write_replay(recording).value();
        if (standalone) {
            const auto parsed = tactical::parse_replay(replay);
            if (!parsed) { std::cerr << parsed.error().message << '\n'; return 1; }
            auto restored = campaign::load_standalone_space_replay(parsed.value(), filesystem, catalog.catalog);
            if (!restored) { std::cerr << restored.error().message << '\n'; return 1; }
            const auto& scene = restored.value();
            expect(scene.setup == recording.setup && scene.start && scene.start->setup == recording.setup,
                "standalone native loader projects exact sparse actors without rebuilding placement");
            tactical::TacticalContent content;
            content.sensors = scene.content.sensors; content.durability = scene.content.durability;
            content.motion = scene.content.motion; content.combat = scene.content.combat;
            content.abilities = scene.content.abilities; content.fog = scene.content.fog;
            content.map_box = scene.content.map_box; content.victory = scene.victory; content.economy = scene.economy;
            auto child = tactical::TacticalSession::from_replay(parsed.value(), content);
            if (!child) { std::cerr << child.error().message << '\n'; return 1; }
            std::ostringstream reopened; reopened << "tick,sha256\n";
            for (int tick = 0; tick < 60; ++tick) {
                auto stepped = child.value().step(executor);
                if (!stepped) return 1;
                reopened << child.value().completed_tick() << ',' << stepped.value().state_hash.get() << '\n';
            }
            expect(reopened.str() == hashes.str(), "standalone campaign replay reproduces child hashes on 1/2/4/8 workers");
            auto wrong = parsed.value(); wrong.setup.skirmish->map_sha256[0] =
                wrong.setup.skirmish->map_sha256[0] == 'a' ? 'b' : 'a';
            expect(!campaign::load_standalone_space_replay(wrong, filesystem, catalog.catalog), "native replay rejects changed map digest");
            wrong = parsed.value(); wrong.setup.content_identity[0] ^= 1;
            expect(!campaign::load_standalone_space_replay(wrong, filesystem, catalog.catalog), "native replay rejects changed content identity");
        }
        std::ofstream binary(out / ("child-" + std::to_string(workers) + ".eawr-replay"), std::ios::binary);
        binary.write(reinterpret_cast<const char*>(replay.data()), static_cast<std::streamsize>(replay.size()));
        std::ofstream csv(out / ("child-" + std::to_string(workers) + ".csv"), std::ios::binary); csv << hashes.str();
    }
    return galactic_test::failures == 0 ? 0 : 1;
}
}
int main(const int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "--map-admission") {
        campaign_map_admission();
        return galactic_test::failures == 0 ? 0 : 1;
    }
    if (argc == 4 && std::string(argv[1]) == "--standalone-fondor")
        return export_installed(argv[2], argv[3], "data/art/maps/_space_planet_fondor_01.ted", true, true);
    if (argc == 4 && std::string(argv[1]) == "--fondor")
        return export_installed(argv[2], argv[3], "data/art/maps/_space_planet_fondor_01.ted", true);
    if (argc == 2 && std::string(argv[1]) == "--pending-retreat") {
        pending_retreat_gate_contracts(); pending_retreat_contracts(); pending_retreat_vote_contracts(); room_auto_resolve_contracts();
        return galactic_test::failures == 0 ? 0 : 1;
    }
    if (argc == 2 && std::string(argv[1]) == "--handoff") {
        handoff_corpus(); handoff_corpus(true);
        return galactic_test::failures == 0 ? 0 : 1;
    }
    if (argc == 3 || argc == 4) return export_installed(argv[1], argv[2], argc == 4 ? argv[3] : "");
    native_lookup_mesh_admission();
    contracts(); capture_countdown_content(); gc_fighter_squadron_registers_one_squadron(); gc_oversized_squadron_tail_team_is_battle_only(); queued_pending_alerts(); linked_start_pending_alert(); conflict_zoom_hold(campaign::BattleLayer::space); conflict_zoom_hold(campaign::BattleLayer::land); console_move_conflict_prompt(); console_spawn_conflict_prompt(); native_content_selection(); native_rocket_selection(); native_script_lookup_selection(); native_script_lookup_admission(); native_campaign_ability_refusal(); native_story_lookup_admission(); native_story_lookup_cross_map(); native_destruction_survivors(); native_scene_name_spellings(); story_lookup_candidate_filter(); battle_choice_admission(); story_toggle_under_pending_battle();
    return galactic_test::failures == 0 ? 0 : 1;
}
