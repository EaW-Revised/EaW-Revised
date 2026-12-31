#include "../support/result.hpp"
#include "eawr/vfs/vfs.hpp"
#include "space_entry_private.hpp"
#include "galactic_support.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/campaign/space_entry.hpp"
#include "eawr/campaign/standalone_replay.hpp"
#include "eawr/campaign/tactical_return.hpp"
#include "eawr/campaign/space_rules.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/checkpoint/tactical.hpp"
#include "eawr/skirmish/ai.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/galactic/synthetic.hpp"
#include "eawr/sim/tactical/pads.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/sim/tactical/visibility.hpp"

#include <algorithm>
#include <cmath>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

using eawr::testing::take;

namespace space_entry_test {
using galactic_test::expect;
using sim::math::Vec3;
Fixed whole(std::int64_t n) { return Fixed::from_integer(n).value(); }
void check(core::Result<void> result) { eawr::testing::must(std::move(result)); }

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
            type.movement.space_layer = "Corvette"; type.campaign_ship_class="corvette";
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

campaign::SpaceEntryInputs entry_inputs(const units::UnitTables& tables) {
    campaign::SpaceEntryInputs input; input.map = synthetic_inputs(tables);
    input.map.placements = {marker(1, "Attacker Entry Position", -1000),
        marker(2, "Defending Forces Position", 1000), marker(3, "Space Station Position", 1200),
        marker(4, "Attacker Entry Position", 500), marker(5, "Space Station Position", 1400),
        marker(6, "Orbital Special Structure Position", 1600)};
    auto source = marker(7, "Weapon source", 1800); source.special_weapon_source = true;
    input.map.placements.push_back(source);
    input.sides = {{1, "Rebel", whole(2), true}, {2, "Empire", whole(2), false}};
    const auto add = [&](gc::TypeId id, std::string name, std::int64_t pop) {
        campaign::SpaceEntryType type; type.galactic = id; type.tactical = std::move(name); type.population = whole(pop);
        input.types.push_back(type);
    };
    add(1, "Ship", 1); input.types.back().escorts = {"ReserveShip"};
    add(2, "ReserveShip", 2); add(3, "Transport", 0);
    input.types.back().transport = true;
    add(4, "Commander", 0); input.types.back().attach_to_flagship = input.types.back().named_hero = true;
    add(5, "Weapon", 0); input.types.back().special_weapon = true;
    add(6, "Station", 0);
    add(7, "Pad", 0); input.types.back().orbital = true; input.types.back().base_position = "Orbital";
    input.station_type = "Station"; input.station_galactic_type = 6; input.planet_owner = 2;
    input.structures = {{40, 5, 2, {}}, {41, 7, 2, {}}};
    input.riders = {{{24, 4, 1, 10}, "Commander", 23, {}, {}}};
    input.riders.front().force.hero = true;
    return input;
}

units::UnitTables tables_for_entry() {
    auto tables = synthetic_tables();
    for (const auto name : {"Transport", "Commander", "Weapon"}) {
        auto type = tables.units.front(); type.id = name; type.production.population_value = 0;
        if (std::string_view(name)=="Transport") type.campaign_ship_class="transport";
        if (std::string_view(name) == "Commander") type.named_hero = true;
        tables.units.push_back(type);
    }
    // The campaign tactical economy reads these authored constants (WGT-27); synthetic values.
    for (const auto& [tag, value] : {std::pair{"Tactical_Build_Time_Multiplier", 1}, {"Space_Elevated_Vulnerability_Factor", -3},
        {"Space_Elevated_Vulnerability_Duration", 5}, {"Space_Reinforcement_Collision_Check_Distance", 10}}) {
        units::NamedConstant constant; constant.tag = tag; constant.value = whole(value);
        tables.constants.scalars.push_back(constant);
    }
    auto station = std::find_if(tables.units.begin(), tables.units.end(), [](const auto& t) { return t.id == "Station"; });
    station->spawner.emplace(); station->spawner->starting = {{"Squadron", units::no_index, 1}};
    station->spawner->delay_seconds = whole(1);
    station->spawner->reserves = {{"Squadron", units::no_index, -1}};
    units::Hardpoint bay; bay.id = "Bay"; bay.type = units::HardpointType::fighter_bay;
    bay.attachment.position = sim::math::Vec3{}; bay.health = whole(100);
    station->hardpoints.push_back(bay);
    return tables;
}

void rider_bonus(tt::TacticalContent& content) {
    tt::CommandBonusProfile bonus; bonus.type = skirmish::type_id("Commander");
    bonus.bonus.applicable = {skirmish::type_id("Ship")}; bonus.bonus.percentages[0] = Fixed::from_ratio(1, 4).value();
    content.economy.command_bonuses = {bonus};
}

gc::GalacticSetup galaxy_for_entry() {
    gc::GalacticSetup galaxy; galaxy.seed = 17;
    galaxy.content_identity.fill(17); // ADR-017: deliberately different from tactical tables.
    galaxy.players = {{1, 1, 0}, {2, 2, 0}};
    galaxy.seats = {{{1}, 1, gc::SeatKind::human, 0, true, 1}, {{2}, 2, gc::SeatKind::ai, 1, true, 0}};
    galaxy.planets = {{1, {}, 1}, {2, {whole(12), {}, {}}, 2}};
    galaxy.fleets = {{10, 1, 1, {{20, 1}, {21, 2}, {22, 1}, {23, 3}}}, {12, 2, 2, {{30, 1}}}};
    galaxy.rules.maximum_fleet_movement_distance = whole(12);
    galaxy.rules.fiscal_cycle_frames = 1;
    galaxy.fleet_control.emplace();
    galaxy.movement.emplace(); auto& movement = *galaxy.movement; movement.mode_modifier = whole(1);
    for (gc::TypeId id = 1; id <= 6; ++id) {
        galaxy.fleet_control->types.push_back({id, false, true, false});
        movement.types.push_back({id, whole(2), whole(100), 0, true, false, false, false, id == 3});
    }
    movement.players = {{1, whole(1), whole(1), false}, {2, whole(1), whole(1), false}};
    movement.planets = {{1, whole(1), false}, {2, whole(1), false}};
    movement.contents = {{23, {{24, 4}}}};
    for (const auto& p : galaxy.players) for (const auto& planet : galaxy.planets)
        movement.access.push_back({p.player_id, planet.id, true, p.player_id == 1 && planet.id == 2});
    galaxy.fiscal = gc::FiscalSetup{whole(2500), {{1, true, whole(1)}, {2, false, whole(1)}}, {{1, {}}, {2, {}}}};
    galaxy.player_economy = gc::PlayerEconomySetup{{{1, {}, whole(10000), 0, 5}, {2, {}, whole(10000), 0, 5}}};
    galaxy.production.emplace(); galaxy.production->maximum_human_queue = 5;
    galaxy.production->players = {{1, true, false, true, whole(100), {}, {}, {}, {}, {}}, {2, false, true, false, whole(100), {}, {}, {}, {}, {}}};
    for (const auto& planet : galaxy.planets) {
        gc::PlanetProduction production; production.planet = planet.id; production.target_owner = planet.owner;
        if (planet.id == 2) production.objects = {{40, 5, 2, {}, gc::ProductionDomain::space, gc::ProductionKind::structure},
            {41, 7, 2, {}, gc::ProductionDomain::space, gc::ProductionKind::structure}};
        galaxy.production->planets.push_back(production);
    }
    return galaxy;
}

void salvage_contracts() {
    tt::TacticalSetup setup; setup.seed = 17; setup.first_free_entity_id = 100;
    // Player fields are ID, team, faction, flags: owners 1 and 3 are allies; victim faction is 2.
    setup.players = {{1, 1, 1, tt::player_flag_commandable}, {2, 2, 2, tt::player_flag_commandable},
        {3, 1, 3, tt::player_flag_commandable}};
    for (const auto& [id, type, owner] : {std::tuple<sim::EntityId, tt::TypeId, tt::PlayerId>{10, 100, 2},
        {11, 100, 2}, {20, 200, 1}, {30, 201, 3}, {40, 202, 1}}) {
        tt::UnitState unit; unit.entity_id = id; unit.type_id = type; unit.owner = owner; setup.units.push_back(unit);
    }
    setup.campaign.emplace();
    setup.campaign->players = {{1, {}, 0}, {2, whole(50), 0}, {3, whole(50), 0}};
    setup.campaign->players[0].credit_cap = whole(5);
    for (auto& player : setup.campaign->players) if (player.player != 1) player.credit_cap = whole(1000);
    setup.campaign->upgrades = {{200, 20, 1}, {202, 40, 1}, {201, 30, 3}};
    tt::TacticalContent content;
    for (const tt::TypeId type : {100U, 200U, 201U, 202U}) {
        tt::DurabilityProfile profile; profile.type_id = type; profile.max_hull = whole(100);
        content.durability.profiles.push_back(profile);
    }
    content.economy.campaign = true; content.economy.players = setup.campaign->players;
    content.economy.bounty_values = {{100, whole(10)}};
    const auto add = [&](tt::TypeId type, sim::math::Fixed percentage, std::int32_t category, bool allies) {
        tt::UpgradeProfile profile; profile.type = type;
        profile.bounties.push_back({percentage, category, {2}, allies}); content.economy.upgrades.push_back(profile);
    };
    add(200, take(sim::math::Fixed::from_decimal("0.5")), -1, false);
    add(201, whole(2), -1, true);
    add(202, take(sim::math::Fixed::from_decimal("0.25")), -2, false);
    std::string reference;
    for (const unsigned workers : {1U, 2U, 4U, 8U}) {
        const platform::ThreadWorkerAdapter executor(workers);
        auto battle = take(tt::TacticalSession::create(setup, content));
        check(battle.submit({{0, 1, 0}, {10}, tt::DamagePayload{whole(1000)}}));
        static_cast<void>(take(battle.step(executor)));
        expect(battle.ledgers()[0].credits == whole(5) && battle.ledgers()[0].collected_bounty == whole(23)
            && battle.ledgers()[2].credits == whole(70) && battle.ledgers()[2].collected_bounty == whole(20)
            && battle.ledgers()[1].credits == whole(50), "salvage uses category maxima, category sum, allied final-blow recipients and uncapped tally");
        const auto saved = take(battle.save_checkpoint_state());
        auto restored = take(tt::TacticalSession::create(setup, content));
        check(restored.submit({{0, 1, 0}, {10}, tt::DamagePayload{whole(1000)}}));
        check(restored.load_checkpoint_state(saved));
        expect(restored.ledgers()[0].collected_bounty == whole(23), "salvage tally survives checkpoint restore");
        for (auto* session : {&battle, &restored}) {
            check(session->submit({{1, 1, 0}, {30}, tt::DamagePayload{whole(1000)}}));
            check(session->submit({{1, 1, 1}, {11}, tt::DamagePayload{whole(1000)}}));
            static_cast<void>(take(session->step(executor)));
        }
        expect(battle.ledgers()[0].collected_bounty == whole(31) && battle.ledgers()[2].collected_bounty == whole(20),
            "an allied source death pays nothing and removes only that source before the next payout");
        const std::vector<campaign::ReturnedCredits> tallies{{1, whole(31)}, {2, {}}, {3, whole(20)}};
        expect(campaign::collected_salvage(battle.ledgers()) == tallies && campaign::collected_salvage(restored.ledgers()) == tallies,
            "the battle result keeps every player's own salvage, zero included, also after a restore");
        expect(battle.state_sha256() == restored.state_sha256(), "restored salvage continues identically without repeating payments");
        if (reference.empty()) reference = battle.state_sha256();
        else expect(reference == battle.state_sha256(), "salvage is deterministic on 1/2/4/8 workers");
    }
    content.economy.bounty_collection_enabled = false;
    auto disabled = take(tt::TacticalSession::create(setup, content));
    check(disabled.submit({{0, 1, 0}, {10}, tt::DamagePayload{whole(1000)}}));
    static_cast<void>(take(disabled.step(platform::ThreadWorkerAdapter(1))));
    expect(disabled.ledgers()[0].collected_bounty == sim::math::Fixed{}, "disabled collection has no payout or tally");
    content.economy.bounty_collection_enabled = true;
    content.economy.bounty_values.front().second = take(Fixed::from_decimal("0.01"));
    auto minimum = take(tt::TacticalSession::create(setup, content));
    check(minimum.submit({{0, 1, 0}, {10}, tt::DamagePayload{whole(1000)}}));
    static_cast<void>(take(minimum.step(platform::ThreadWorkerAdapter(1))));
    expect(minimum.ledgers()[0].collected_bounty == whole(1) && minimum.ledgers()[2].collected_bounty == whole(1),
        "a positive sub-one tactical payout has minimum one");
    content.economy.bounty_values.front().second = {};
    auto zero = take(tt::TacticalSession::create(setup, content));
    check(zero.submit({{0, 1, 0}, {10}, tt::DamagePayload{whole(1000)}}));
    static_cast<void>(take(zero.step(platform::ThreadWorkerAdapter(1))));
    expect(zero.ledgers()[0].collected_bounty == Fixed{}, "zero victim bounty suppresses even the tactical minimum");
}

void script_manifest_contracts() {
    namespace foc = script::foc;
    namespace auth = script::authoritative;
    foc::AiSetup candidates;
    for (const auto* script_name : {"ObjectScript_VaderTIESquadron", "ObjectScript_MillenniumFalcon", "Sundered_Heart"}) {
        foc::AiType type; type.lua_script = script_name; candidates.content.types.push_back(std::move(type));
    }
    std::map<std::string, std::string> cached;
    for (const auto& path : foc::required_modules(candidates)) cached.emplace(path, "Marker = 17\n");
    for (auto list : {foc::plan_library_modules(), foc::selected_plans()})
        for (const auto& path : list) cached.emplace(path, "Marker = 23\n");

    foc::AiSetup battle;
    foc::AiType companion; companion.lua_script = "objectscript_vadertiesquadron";
    battle.content.types = {companion, companion}; // The reachable type can spawn after entry; no initial actor is needed.
    const auto modules = take(skirmish::select_ai_modules(cached, battle, true));
    const std::string vader = "Data/Scripts/GameObject/OBJECTSCRIPT_VADERTIESQUADRON.lua";
    const std::string state_machine = "Data/Scripts/Library/PGStateMachine.lua";
    expect(modules.contains(vader) && modules.contains(state_machine),
        "SOS-40/45: a reachable companion root and state-machine dependency enter the battle manifest");
    // ML-34: the whole mounted script corpus is admitted (mods may reach any root by data), so the unrelated
    // candidate roots are part of the manifest; repeated and mixed-case spellings still make one copy each.
    expect(modules.contains("Data/Scripts/GameObject/OBJECTSCRIPT_MILLENNIUMFALCON.lua")
        && modules.contains("Data/Scripts/GameObject/SUNDERED_HEART.lua")
        && modules.contains("Data/Scripts/GameObject/HeroPlanAttach.lua"),
        "the mounted candidate object roots and their private dependencies are admitted with the corpus");
    expect(modules.size() == cached.size(),
        "repeated and mixed-case attachment declarations select one copy of each mounted module");
    auth::ModuleManifest manifest;
    for (const auto& [path, bytes] : modules) check(manifest.add(path, bytes));
    auto scheduler = take(auth::ScriptScheduler::create({}, std::move(manifest)));
    check(scheduler.create_instance(1, "data/scripts/gameobject/OBJECTSCRIPT_VADERTIESQUADRON.lua"));
    const auto marker = take(scheduler.read_global(1, "Marker"));
    expect(marker.has_value(), "the selected companion root resolves through canonical manifest lookup");

    const auto plain = take(skirmish::select_ai_modules(cached, {}, true));
    expect(plain.size() == cached.size(), "a plain battle admits the same mounted corpus (ML-34)");
    auto incomplete = cached; incomplete.erase(vader);
    std::vector<core::Diagnostic> load_notes;
    const auto missing_root = skirmish::select_ai_modules(incomplete, battle, true, &load_notes);
    expect(missing_root && !missing_root.value().contains(vader) && load_notes.size() == 1
        && load_notes.front().severity == core::Severity::warning && load_notes.front().logical_path == vader,
        "SOS-46: a missing reachable root emits one warning and omits only its attachment");
    expect(static_cast<bool>(skirmish::select_ai_modules(incomplete, {}, true)), "an unrelated missing root does not refuse a plain battle");
    incomplete = cached; incomplete.erase(state_machine);
    expect(!skirmish::select_ai_modules(incomplete, battle, true), "a missing shared object dependency cannot be silently omitted");
    foc::AiSetup hero_plan; foc::AiType hero; hero.lua_script = "sundered_heart"; hero_plan.content.types.push_back(hero);
    const auto hero_modules = take(skirmish::select_ai_modules(cached, hero_plan));
    expect(hero_modules.contains("Data/Scripts/GameObject/HeroPlanAttach.lua"), "SOS-17: an admitted hero-plan script retains its private dependency");
}

// Owner rule 2026-12-08 (mod script faults are never stricter than retail): a campaign battle whose AI names a freestore no layer
// holds is fought, with that player's freestore unloaded and the fault reported; it is neither refused nor resolved
// automatically. A real read error, and a stock library that is missing, still refuse.
void ai_module_refusal_contracts() {
    namespace foc = script::foc;
    namespace auth = script::authoritative;
    const std::string freestore = "Data/Scripts/FreeStore/ModOnlyFreeStore.lua";
    const std::string library = "Data/Scripts/Library/PGBase.lua";
    foc::AiSetup setup;
    setup.freestore_module = freestore; // an authored freestore the mounted files do not hold
    setup.players = {{1, "REBEL", false, false, {}, true}, {2, "EMPIRE", false, true, {}}};
    const auto refused = [](const std::string& code) { core::Diagnostic row; row.code = code; row.message = "refused"; return row; };
    const auto not_found = std::string(vfs::diagnostic_codes::not_found);
    expect(!campaign::space_entry_ai_module_refusal({{freestore, refused(not_found)}}, setup).has_value(),
        "an absent freestore an AI player names does not refuse the battle entry");
    expect(campaign::space_entry_ai_module_refusal({{freestore, refused("EAWR-VFS-9999")}}, setup).has_value(),
        "a freestore that exists but cannot be read is a host refusal and still refuses");
    expect(campaign::space_entry_ai_module_refusal({{library, refused(not_found)}}, setup).has_value(),
        "an absent stock library still refuses");
    // The entry then prepares the battle from what was read: the freestore is not in the manifest, the library is.
    std::map<std::string, std::string> cached;
    for (const auto& path : foc::required_modules(setup)) if (path != freestore) cached.emplace(path, "Marker = 17\n");
    for (auto list : {foc::plan_library_modules(), foc::selected_plans()})
        for (const auto& path : list) cached.emplace(path, "Marker = 23\n"); // a campaign battle selects with plans, as prepare_ai does
    cached["Data/Scripts/Library/PGAICommands.lua"] = "EnemyContrastTypes = {}; FriendlyContrastTypes = {}; function Base_Definitions() end\n";
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const auto modules = take(skirmish::select_ai_modules(cached, setup, true));
        expect(!modules.contains(freestore), "the absent freestore is left out of the battle's manifest");
        auto prepared = take(foc::prepare_session(setup, modules));
        tt::TacticalSetup initial; initial.seed = 17;
        initial.players = {{1, 1, 1, tt::player_flag_commandable}, {2, 2, 2, tt::player_flag_commandable}};
        initial.units = {{20, 1, 1}, {30, 1, 2, {whole(1000), {}, {}}}};
        tt::TacticalContent content;
        content.motion.rules = {whole(45), whole(100)};
        content.motion.profiles.push_back({1, whole(1), whole(1), whole(1), whole(1), whole(1)});
        tt::DurabilityProfile hull; hull.type_id = 1; hull.max_hull = whole(100); content.durability.profiles.push_back(hull);
        content.victory.condition = tt::VictoryCondition::all_enemy_units_destroyed;
        content.victory.relevant_types = {1}; content.victory.contenders = content.victory.controlled_players = {1, 2};
        auto child = take(auth::ScriptedTacticalSession::create(take(tt::TacticalSession::create(initial, content)), std::move(prepared.scripts)));
        check(prepared.bind(child));
        const platform::ThreadWorkerAdapter executor(workers);
        const auto stepped = take(child.step(executor));
        expect(std::any_of(stepped.scripts.diagnostics.begin(), stepped.scripts.diagnostics.end(), [&](const auto& row) {
            return row.message.find("freestore " + freestore + " not loaded") != std::string::npos;
        }), "the battle starts and its first report names the freestore that did not load");
    }
}

// WGT-121: a marker and an ordinary map object can both carry a distribution.
static void map_spawn_contracts() {
    auto tables = synthetic_tables();
    auto& pad = tables.units.back();
    pad.affiliation = "Absent, Empire, Rebel";
    pad.movement.layer_z_adjust = whole(7);
    auto inputs = synthetic_inputs(tables);
    const auto choices = [](const std::string& text) {
        data::EffectiveObject object;
        data::EffectiveValue field;
        field.value.name = "Map_Load_Spawn_Table";
        field.value.raw_text = text;
        object.values.push_back(std::move(field));
        return skirmish::map_load_spawns(object);
    };
    expect(choices("Pad, 0, Ship, -2, Dangling").empty(), "nonpositive and incomplete pairs leave the source alone");
    auto source = marker(5, "RenamedSource", 321);
    source.owner_index = 2;
    source.position->z = whole(12);
    source.orientation_degrees = Vec3{whole(90), {}, whole(37)};
    source.map_load_spawns = choices("Pad, 1,");
    inputs.placements.push_back(source);
    auto other = marker(6, "OtherSource", 456);
    other.owner_index = 2; other.marker = false;
    other.map_load_spawns = choices("Ship 1");
    inputs.placements.push_back(other);
    auto miss = marker(7, "MissingTarget", 777);
    miss.owner_index = 2; miss.map_load_spawns = choices("Unresolved 1");
    inputs.placements.push_back(miss);
    auto filtered = source; filtered.record = 8; filtered.enable_at_level = 1;
    inputs.placements.push_back(filtered);
    auto ordinary = inputs.placements[3]; ordinary.record = 9; ordinary.position->x = whole(900);
    inputs.placements.push_back(ordinary);
    skirmish::Fixture fixture; fixture.map = inputs.map; fixture.map_sha256 = inputs.map_sha256;
    fixture.slots = {{1, "Rebel", 0, true, {}}, {2, "Empire", 1, false, {}}};
    const auto build = [&] {
        return take(skirmish::build_selected_start(fixture, inputs, {}, true,
            [](const auto& p, const auto&, auto) { return p.enable_at_level == 0; }));
    };
    const auto start = build();
    expect(start.units.size() == 4 && start.units[0].record == 4 && start.units[1].record == 9
        && start.units[2].record == 5 && start.units[3].record == 6, "deferred actors follow all ordinary records in source order");
    expect(start.removed.size() == 4 && start.removed[2].reason == battle::Removal::map_load_spawn
        && start.removed[3].reason == battle::Removal::campaign_branch, "unresolved hits consume the source and branch rejection comes first");
    if (start.units.size() != 4) return;
    const auto& station = start.units[2];
    expect(station.type == "Pad" && station.state.owner == 2 && station.state.position == Vec3{whole(321), {}, whole(19)}
        && station.yaw_degrees == whole(37) && station.state.rotation.x != Fixed{} && !station.dropped_orientation_degrees,
        "the first present affiliation owns the replacement at the source pose with the new type's height");
    expect(start.units[3].type == "Ship" && start.units[3].state.owner == start.units[0].state.owner,
        "without an affiliated player the source owner remains");
    {
        // BHR-07: record 7 drew no object and carries no hint; its marker is gone for the battle scripts too.
        const auto lists = [&](const bool campaign, const std::string& type) {
            auto entered = start;
            if (!entered.setup.skirmish) entered.setup.skirmish.emplace();
            entered.setup.skirmish->campaign_origin = campaign;
            const auto scripts = skirmish::ai_setup(entered, inputs, tables);
            return std::any_of(scripts.map_objects.begin(), scripts.map_objects.end(),
                [&](const auto& object) { return object.type == battle::type_id(type); });
        };
        expect(!lists(true, "MissingTarget"), "a consumed source without a hint is no script object of a campaign battle");
        expect(lists(true, "AttackerPoint"), "a marker without a spawn table stays a script object of a campaign battle");
        expect(lists(false, "MissingTarget"), "outside the campaign a spawn table does not hide its marker");
    }
    inputs.placements[4].map_load_spawns = choices("Pad 0.25, Ship 0.25");
    bool saw_pad = false, saw_ship = false, saw_miss = false;
    for (unsigned seed = 0; seed < 32; ++seed) {
        fixture.seed = seed;
        const auto rolled = build();
        expect(rolled.removed.size() == 4 && !rolled.units.empty() && rolled.units.back().record == 6, "a miss also consumes its source");
        const auto found = std::find_if(rolled.units.begin(), rolled.units.end(), [](const auto& u) { return u.record == 5; });
        if (found == rolled.units.end()) saw_miss = true;
        else if (found->type == "Pad") saw_pad = true;
        else if (found->type == "Ship") saw_ship = true;
    }
    expect(saw_pad && saw_ship && saw_miss, "a partial table can miss or choose either target");
}

void nonparticipant_team_contracts() {
    map_spawn_contracts();
    auto tables = tables_for_entry();
    auto modifier = tables.units.front(); modifier.id = "RenamedPlanetModifier";
    modifier.production.upgrade_object = true; modifier.victory_relevant = false;
    modifier.affiliation = "RenamedThird; RenamedFourth";
    tables.units.push_back(modifier);
    auto input = entry_inputs(tables);
    input.structures.clear(); input.station_type.clear(); input.riders.clear(); input.types[0].escorts.clear();
    input.sides.push_back({47, "RenamedThird", {}, true});
    input.sides.push_back({61, "RenamedFourth", {}, false});
    input.sides.push_back({55, "UnusedFaction", {}, false});
    input.map.factions.push_back({"RenamedThird", true, false, false, {}});
    input.map.factions.push_back({"RenamedFourth", true, false, false, {}});
    input.upgrade_players = {{47, "RenamedThird", true, {47,61}, {}, {modifier.id}, {}},
        {61, "RenamedFourth", true, {47,61}, {}, {modifier.id}, {}}};
    for (const auto a : {1U, 2U, 47U, 61U}) for (const auto b : {1U, 2U, 47U, 61U}) {
        const bool allied = a == b || (a >= 47 && b >= 47);
        input.relations.push_back({a, b, allied, !allied});
    }
    campaign::ConflictRecord record; record.id = 90; record.invader = 1; record.defender = 2;
    record.map_identity = input.map.map; record.forces = {{20, 1, 1, 10}, {30, 1, 2, 12}};
    const auto plan = take(campaign::prepare_space_entry(record, input, 100, 17));
    const auto label = [&](gc::PlayerId owner) {
        const auto at = std::find_if(plan.fixture.slots.begin(), plan.fixture.slots.end(), [&](const auto& s) { return s.slot == owner; });
        if (at == plan.fixture.slots.end()) throw std::runtime_error("missing scene owner");
        return at->team;
    };
    expect(label(1) == 0 && label(2) == 1 && label(47) == 2 && label(61) == 2,
        "WGT-123: sparse background owners share their sourced allied relation class, independent of owner arithmetic");
    expect(plan.fixture.slots.size() == 4, "unused galactic factions receive no invented tactical team");
    {
        // WST-120: a playable faction that is neither side still holds the human player in a story battle.
        const auto human_slot = [](const auto& entry, gc::PlayerId owner) {
            return std::any_of(entry.fixture.slots.begin(), entry.fixture.slots.end(),
                [&](const auto& s) { return s.slot == owner && s.human; });
        };
        expect(human_slot(plan, 1) && !human_slot(plan, 47), "WST-120: an ordinary battle keeps the third player out of play");
        auto story = record; story.story_plot = "mission.xml";
        const auto story_entry = take(campaign::prepare_space_entry(story, input, 100, 17));
        expect(human_slot(story_entry, 47), "WST-120: a story battle's third-faction human plays their own faction");
        expect(!human_slot(story_entry, 2) && !human_slot(story_entry, 61), "WST-120: AI players stay AI in a story battle");
        auto story_input = input; story_input.upgrade_players.clear();
        const auto built = take(campaign::build_space_entry(story, story_input, 100, 17));
        const auto commandable = [&](gc::PlayerId owner) {
            return std::any_of(built.start.setup.players.begin(), built.start.setup.players.end(),
                [&](const auto& p) { return p.player_id == owner && p.commandable(); });
        };
        const auto& seats = built.start.setup.skirmish->slots;
        expect(commandable(47) && std::any_of(seats.begin(), seats.end(), [](const auto& s) { return s.player == 47 && s.human; }),
            "WST-120: the built story battle keeps the third-faction human as a commandable player");
        expect(!commandable(61) && std::none_of(seats.begin(), seats.end(), [](const auto& s) { return s.player == 61; }),
            "WST-120: an AI on neither side stays a background owner");
    }
    {
        // TL-24: 1 is a seat. The two background owners start together and all stances match teams.
        auto scene = input;
        scene.upgrade_players.clear();
        for (auto& side : scene.sides) if (side.player == 47) side.human = false;
        for (auto& faction : scene.map.factions) faction.space_unit_cap = 2;
        auto mission = record;
        mission.story_plot = "mission.xml";
        mission.tactical.story.emplace();
        auto entry = take(campaign::build_space_entry(mission, scene, 100, 17));
        campaign::SpaceRuleInputs rules;
        rules.players = {{1,whole(100),0,5,1,{},false,{}},{2,whole(100),0,5,1,{},false,{}}};
        auto ordinary = entry;
        ordinary.conflict.tactical.story.reset();
        check(campaign::apply_space_rules(ordinary, scene.map, rules));
        expect(ordinary.conflict.tactical.campaign->relations.empty(),
            "TL-24: without a story these relations use the short form");
        check(campaign::apply_space_rules(entry, scene.map, rules));
        const auto& setup = entry.conflict.tactical;
        expect(setup.story && setup.campaign->relations.size() == setup.players.size(),
            "TL-24: a story retains the starting rows even when every pair matches teams");
        auto redundant = setup;
        redundant.story.reset();
        expect(!tt::validate_setup(redundant), "TL-24: the same table is redundant outside a story");
        auto rebound = entry.content;
        rebound.combat.campaign_relations.clear();
        const auto verify = [](const tt::TacticalSession& battle, bool moved) {
            const auto players = battle.snapshot()->players();
            const auto* combat = &battle.combat();
            expect(tt::players_allied(players, 1, 47) == moved && tt::players_allied(players, 47, 61) != moved,
                "TL-24: Make_Ally moves 47 from 61's team to 1's team");
            expect(tt::players_allied(players, 1, 47, combat) == moved && tt::players_hostile(players, 47, 1, combat)
                && tt::players_allied(players, 47, 61, combat) && tt::players_allied(players, 61, 47, combat),
                "TL-24: the reverse stance and both directions of the original alliance stay unchanged");
        };
        std::string first;
        for (const unsigned workers : {1U, 2U, 4U, 8U}) {
            const platform::ThreadWorkerAdapter executor(workers);
            auto live = take(tt::TacticalSession::create(setup, entry.content));
            verify(live, false);
            check(live.submit({{0, 1, 0}, {}, tt::ScriptStancePayload{1, 47, true}}));
            static_cast<void>(take(live.step(executor)));
            verify(live, true);
            const auto saved = take(live.save_checkpoint_state());
            const auto recording = take(tt::parse_replay(take(tt::write_replay(live.record()))));
            expect(recording.setup.campaign->relations == setup.campaign->relations,
                "TL-24: extension 10 records the starting rows independently of the stance command");
            auto loaded = take(tt::TacticalSession::from_replay(recording, rebound));
            check(loaded.load_checkpoint_state(saved));
            verify(loaded, true);
            auto playback = take(tt::TacticalSession::from_replay(recording, rebound));
            static_cast<void>(take(playback.step(executor)));
            verify(playback, true);
            if (first.empty()) first = live.state_sha256();
            expect(live.state_sha256() == first && loaded.state_sha256() == first && playback.state_sha256() == first,
                "TL-24: live, restored and replayed story stances agree on 1/2/4/8 workers");

            auto old = recording;
            old.setup.campaign->relations.clear();
            const auto bytes = take(tt::write_replay(old));
            const auto parsed = take(tt::parse_replay(bytes));
            expect(take(tt::write_replay(parsed)) == bytes, "TL-24: an older story keeps its short encoding");
            auto legacy = take(tt::TacticalSession::from_replay(parsed, entry.content));
            static_cast<void>(take(legacy.step(executor)));
            const auto players = legacy.snapshot()->players();
            expect(tt::players_allied(players, 47, 1, &legacy.combat())
                && tt::players_hostile(players, 47, 61, &legacy.combat())
                && tt::players_hostile(players, 61, 47, &legacy.combat()),
                "TL-24: without recorded rows the reverse and unrelated stances follow the changed teams");
        }
    }
    {
        auto raid = input;
        raid.upgrade_players.clear();
        raid.map.factions.push_back({"Hostile", false, false, false, {}});
        raid.map.factions.back().relations.emplace().enemies = {"Rebel", "Empire"};
        raid.map.factions.front().relations.emplace().allies = {"Hostile"};
        const auto built = take(campaign::build_space_entry(record, raid, 100, 17));
        tt::TacticalReplay replay;
        replay.setup = built.conflict.tactical;
        const auto saved = take(tt::parse_replay(take(tt::write_replay(replay))));
        expect(saved.setup.players == replay.setup.players && saved.setup.players.size() == raid.map.factions.size()
            && saved.setup.skirmish->slots.size() == 2, "SSU-11: every campaign faction has a recorded player, only two have seats");
        expect(saved.setup.players.back().faction_id == battle::faction_id("Hostile")
            && !saved.setup.players.back().commandable(), "SSU-11: an unbound faction needs no map object or multiplayer flag");
        const auto hostile = saved.setup.players.back().player_id;
        auto session = take(tt::TacticalSession::from_replay(saved, built.content));
        const auto players = session.snapshot()->players();
        expect(tt::players_hostile(players, hostile, 1, &session.combat()) && tt::players_hostile(players, hostile, 2, &session.combat())
            && tt::players_allied(players, 1, hostile, &session.combat()) && !tt::players_hostile(players, 1, hostile, &session.combat()),
            "SSU-11: the background player and the combatants read their own lists independently");
    }
    {
        auto orbital = input;
        orbital.upgrade_players.clear();
        orbital.structures = {{41, 7, 47, {}}};
        orbital.types.back().every_marker_type = "Station";
        orbital.map.placements.push_back(marker(8, "Station orbit", 2000));
        orbital.map.placements.back().marker_for.push_back({"Station", {}});
        for (auto& faction : orbital.map.factions) faction.space_unit_cap = 2;
        orbital.map.factions[3].relations.emplace().enemies = {"Empire", "Rebel"};
        orbital.map.factions[1].relations.emplace().enemies = {"RenamedThird"};
        for (auto& relation : orbital.relations) {
            if ((relation.player == 47 && relation.other == 2) || (relation.player == 2 && relation.other == 47)) {
                relation.allied = true;
                relation.enemy = false;
            }
            if (relation.player == 47 && relation.other == 1) relation.enemy = false;
        }
        auto entry = take(campaign::build_space_entry(record, orbital, 100, 17));
        campaign::SpaceRuleInputs rules;
        rules.players = {{1,whole(100),0,5,1,{},false,{}},{2,whole(100),0,5,1,{},false,{}}};
        check(campaign::apply_space_rules(entry, orbital.map, rules));
        const auto& setup = entry.conflict.tactical;
        expect(std::any_of(setup.units.begin(), setup.units.end(), [](const auto& unit) {
            return unit.owner == 47 && unit.type_id == battle::type_id("Station");
        }), "SSU-11: the live ally owns its orbital station");
        tt::TacticalReplay recording;
        recording.setup = setup;
        const auto saved = take(tt::parse_replay(take(tt::write_replay(recording))));
        expect(!setup.campaign->relations.empty() && saved.setup.campaign->relations == setup.campaign->relations,
            "SSU-11: campaign extension 10 retains live directed relations");
        const auto verify = [](const tt::TacticalSession& battle) {
            const auto players = battle.snapshot()->players();
            const auto* combat = &battle.combat();
            expect(tt::players_allied(players, 47, 2, combat) && tt::players_allied(players, 2, 47, combat)
                && !tt::players_hostile(players, 47, 2, combat) && !tt::players_hostile(players, 2, 47, combat),
                "SSU-11: the station and defender are allies despite their faction enemies lists");
            expect(!tt::players_allied(players, 47, 1, combat) && !tt::players_hostile(players, 47, 1, combat)
                && tt::players_hostile(players, 1, 47, combat), "SSU-11: live neutrality in one direction overrides the list");
        };
        auto rebound = entry.content;
        rebound.combat.campaign_relations.clear();
        std::string first;
        for (const unsigned workers : {1U, 2U, 4U, 8U}) {
            const platform::ThreadWorkerAdapter executor(workers);
            auto live = take(tt::TacticalSession::create(setup, entry.content));
            auto playback = take(tt::TacticalSession::from_replay(saved, rebound));
            verify(live);
            verify(playback);
            static_cast<void>(take(live.step(executor)));
            static_cast<void>(take(playback.step(executor)));
            verify(playback);
            if (first.empty()) first = live.state_sha256();
            expect(live.state_sha256() == first && playback.state_sha256() == first,
                "SSU-11: live and recorded station relations agree on 1/2/4/8 workers");
        }
        // Construct the pre-512 bytes independently of the writer's empty-table path.
        // This synthetic battle uses the short header and extension 10 ends with the table.
        recording.final_tick_count = 3;
        auto bytes = take(tt::write_replay(recording));
        const auto u16 = [&](std::size_t offset) {
            return std::size_t{bytes.at(offset)} | (std::size_t{bytes.at(offset + 1)} << 8U);
        };
        const auto put16 = [&](std::size_t offset, std::size_t value) {
            bytes.at(offset) = static_cast<std::uint8_t>(value);
            bytes.at(offset + 1) = static_cast<std::uint8_t>(value >> 8U);
        };
        const auto header = u16(10); // after magic and format
        const auto tail = 4U + setup.players.size() * 3U * sizeof(std::uint64_t);
        for (std::size_t tag = tt::replay_header_size + 4; tag + 4 <= header;) {
            const auto length = u16(tag + 2), body = tag + 4, end = body + length;
            if (end > header || end > bytes.size()) break;
            if (u16(tag) == tt::replay_extension_campaign) {
                if (length < tail + 4 || u16(body) < 7U + 512U) break;
                put16(body, u16(body) - 512U);
                put16(tag + 2, length - tail);
                put16(10, header - tail);
                bytes.erase(bytes.begin() + (end - tail), bytes.begin() + end);
                break;
            }
            tag = end;
        }
        expect(u16(10) + tail == header, "SSU-11: the legacy input omits exactly the extension 10 relation tail");
        recording.setup.campaign->relations.clear();
        const auto old = take(tt::parse_replay(bytes));
        expect(old == recording && take(tt::write_replay(old)) == bytes,
            "SSU-11: the old campaign recording loads and rewrites byte for byte without the relation table");

        std::vector<std::string> team_hashes;
        for (const unsigned workers : {1U, 2U, 4U, 8U}) {
            const platform::ThreadWorkerAdapter executor(workers);
            auto legacy = take(tt::TacticalSession::from_replay(old, entry.content));
            auto teams = take(tt::TacticalSession::create(recording.setup, rebound));
            expect(legacy.combat().campaign_relations.empty()
                && tt::players_hostile(legacy.snapshot()->players(), 47, 1, &legacy.combat()),
                "SSU-11: a recording without the optional table uses teams even with newer content");
            for (std::uint64_t tick = 0; tick < recording.final_tick_count; ++tick) {
                const auto expected = take(teams.step(executor)).state_sha256;
                const auto actual = take(legacy.step(executor)).state_sha256;
                if (workers == 1) team_hashes.push_back(expected);
                expect(!expected.empty() && expected == team_hashes.at(tick) && actual == expected,
                    "SSU-11: every legacy tick matches team-only hashes on 1/2/4/8 workers");
            }
        }
    }
    auto mapped = input; mapped.upgrade_players.clear();
    skirmish::MapPlacement structure; structure.record = 8; structure.type = "Pad"; structure.element = "SpaceStructure";
    structure.owner_index = 3; structure.position = sim::math::Vec3{}; structure.orientation_degrees = sim::math::Vec3{};
    structure.branched_discardable = false; mapped.map.placements.push_back(structure);
    const auto mapped_entry = take(campaign::build_space_entry(record, mapped, 100, 17));
    expect(std::any_of(mapped_entry.start.units.begin(), mapped_entry.start.units.end(), [](const auto& u) {
        return u.record == 8 && u.state.owner == 47;
    }), "WGT-123/WGT-121: admitted nonparticipant map structure retains its source owner instead of disappearing");
    {
        // WGT-127: the presentation start projected from the saved record names the map record of every map object the
        // battle carries, as the entry's own start does, so the view draws it once (as a map object or a placed unit; the
        // view treats both alike).
        const auto map_objects = [](const auto& start) {
            std::vector<std::pair<sim::EntityId, std::uint32_t>> rows;
            for (const auto& unit : start.units)
                if (unit.role == skirmish::UnitRole::map_object || unit.role == skirmish::UnitRole::placed)
                    rows.emplace_back(unit.state.entity_id, unit.record);
            std::sort(rows.begin(), rows.end());
            return rows;
        };
        const auto projected = take(campaign::space_entry_presentation_start(mapped_entry.conflict, mapped.map));
        expect(!map_objects(mapped_entry.start).empty() && map_objects(projected) == map_objects(mapped_entry.start),
            "WGT-127: a carried map object keeps its map record in the projected presentation start");
        // #12688: a refused scene names which of its three identities differs.
        const auto refusal = [&](const auto& change) {
            auto altered = mapped_entry.conflict; change(altered.tactical);
            const auto refused = campaign::space_entry_presentation_start(altered, mapped.map);
            return refused ? std::string{} : refused.error().message;
        };
        expect(refusal([](auto& setup) { setup.content_identity[0] ^= 1U; }).find("differs: unit tables ") != std::string::npos
            && refusal([](auto& setup) { setup.skirmish->map += "x"; }).find("differs: map '") != std::string::npos
            && refusal([](auto& setup) { setup.skirmish->map_sha256 += "0"; }).find("differs: map hash ") != std::string::npos,
            "a scene refused for its identity says whether the map, the map hash or the unit tables differ");
    }
    auto filtered = mapped; filtered.map.factions[3].can_control_planets = true;
    filtered.map.placements.back().branched_discardable = true;
    const auto filtered_plan = take(campaign::prepare_space_entry(record, filtered, 100, 17));
    expect(filtered_plan.fixture.slots.size() == 2, "a rejected map structure does not create a background side");
    auto phantom = input; phantom.upgrade_players.clear();
    phantom.map.factions.push_back({"RenamedScenery", false, true, false, {}});
    auto unbound_structure = structure; unbound_structure.record = 9;
    unbound_structure.owner_index = static_cast<std::int32_t>(phantom.map.factions.size() - 1);
    unbound_structure.branched_discardable = true; phantom.map.placements.push_back(unbound_structure);
    const auto phantom_entry = take(campaign::build_space_entry(record, phantom, 100, 17));
    expect(std::any_of(phantom_entry.start.units.begin(), phantom_entry.start.units.end(), [](const auto& u) {
        return u.record == 9;
    }), "an unbound nonplayable map owner stays on the shared phantom-owner path without refusing entry");
    {
        auto crowded = phantom;
        auto& factions = crowded.map.factions;
        const auto scenery = factions.back();
        factions.pop_back();
        for (std::size_t i = 0; i < tt::max_players; ++i)
            factions.push_back({"Extra_" + std::to_string(i), false, true, false, {}});
        crowded.map.placements.back().owner_index = static_cast<std::int32_t>(factions.size());
        factions.push_back(scenery);
        const auto entry = take(campaign::build_space_entry(record, crowded, 100, 17));
        const auto& roster = entry.conflict.tactical.players;
        const auto represented = [&](const auto& faction) {
            return std::any_of(roster.begin(), roster.end(), [&](const auto& p) {
                return p.faction_id == battle::faction_id(faction.name);
            });
        };
        expect(roster.size() == tt::max_players && represented(scenery)
            && std::all_of(factions.begin(), factions.begin() + tt::max_players - 1, represented)
            && !represented(factions[tt::max_players - 1]),
            "SSU-11: seats and the last faction's map object have priority, then data order up to the player limit");
    }
    phantom.map.factions.back().playable = true;
    const auto unbound_playable = take(campaign::build_space_entry(record, phantom, 100, 17));
    expect(std::none_of(unbound_playable.start.units.begin(), unbound_playable.start.units.end(), [](const auto& u) {
        return u.record == 9;
    }), "an unbound playable map owner retains the shared removal path without refusing entry");
    auto legacy_pair = input; legacy_pair.upgrade_players.clear();
    for (auto& relation : legacy_pair.relations) if (relation.player == 2 && relation.other == 1) relation.enemy = false;
    expect(static_cast<bool>(campaign::prepare_space_entry(record, legacy_pair, 100, 17)),
        "an already-admitted asymmetric combatant pair retains the existing opposing-side contract");
    auto bound_scenery = phantom; bound_scenery.map.factions.back().playable = false;
    bound_scenery.sides.push_back({77,"RenamedScenery",{},false});
    for (const auto a : {1U,2U,77U}) for (const auto b : {1U,2U,77U}) if (a == 77 || b == 77)
        bound_scenery.relations.push_back({a,b,a==b,a!=b && !(a==77 && b==2)});
    const auto legacy_map = take(campaign::build_space_entry(record, bound_scenery, 100, 17));
    expect(std::any_of(legacy_map.start.units.begin(), legacy_map.start.units.end(), [](const auto& u) { return u.record == 9; })
        && std::none_of(legacy_map.conflict.tactical.players.begin(), legacy_map.conflict.tactical.players.end(), [](const auto& p) { return p.player_id == 77; }),
        "unrepresentable map-only NPCs retain the legacy phantom path instead of blocking a stock scene");
    const_cast<units::UnitType*>(tables.find(modifier.id))->affiliation += "; RenamedScenery";
    bound_scenery.upgrade_players.push_back({77,"RenamedScenery",false,{77},{},{modifier.id},{}});
    const auto required_scenery = campaign::prepare_space_entry(record, bound_scenery, 100, 17);
    expect(static_cast<bool>(required_scenery),
        "WGT-123: a required modifier owner can keep a one-way neutral relation outside the team labels");
    auto shuffled = input; std::reverse(shuffled.sides.begin(), shuffled.sides.end());
    std::reverse(shuffled.relations.begin(), shuffled.relations.end());
    const auto shuffled_plan = take(campaign::prepare_space_entry(record, shuffled, 100, 17));
    expect(std::equal(plan.fixture.slots.begin(), plan.fixture.slots.end(), shuffled_plan.fixture.slots.begin(), shuffled_plan.fixture.slots.end(),
        [](const auto& a, const auto& b) { return a.slot == b.slot && a.team == b.team; }),
        "relation labels are stable under provider traversal permutations");
    for (const auto invalid : {0U, 1U, 2U}) {
        auto unsupported = input;
        if (invalid == 0) unsupported.relations.clear();
        if (invalid == 1) unsupported.relations.pop_back();
        if (invalid == 2) unsupported.relations.push_back(unsupported.relations.front());
        const auto refused = campaign::prepare_space_entry(record, unsupported, 100, 17);
        expect(!refused && refused.error().message.find("WGT-123 relationship seam") != std::string::npos,
            "incomplete or duplicate relationships refuse at the named seam");
    }
    std::vector<std::string> reference;
    for (const unsigned workers : {1U, 2U, 4U, 8U}) {
        const platform::ThreadWorkerAdapter executor(workers);
        const auto entry = take(campaign::build_space_entry(record, input, 100, 17));
        expect(std::all_of(entry.conflict.tactical.players.begin(), entry.conflict.tactical.players.end(), [](const auto& p) {
            return p.commandable() == (p.player_id == 1 || p.player_id == 2);
        }), "nonparticipant human metadata never creates a commandable seat");
        auto content = entry.content; content.fog.reset();
        content.victory.countdown_frames = 0;
        auto battle = take(tt::TacticalSession::create(entry.conflict.tactical, content));
        const auto players = battle.snapshot()->players();
        expect(tt::players_allied(players, 47, 61) && !tt::players_hostile(players, 47, 61)
            && tt::players_hostile(players, 1, 47) && tt::players_hostile(players, 2, 47),
            "target acquisition sees third-party allies and their hostility to both combatants");
        expect(content.victory.contenders == std::vector<tt::PlayerId>{1,2}, "modifier owners are excluded from victory contenders");
        check(battle.submit({{0, 1, 0}, {30}, tt::DamagePayload{whole(1000)}}));
        std::vector<std::string> hashes;
        for (unsigned tick = 0; tick < 3; ++tick) hashes.push_back(take(battle.step(executor)).state_hash.get());
        expect(battle.outcome() && battle.outcome()->winner == 1 && battle.outcome()->winner_team == 0,
            "live nonparticipant modifiers do not prevent the surviving combatant's victory");
        if (reference.empty()) reference = hashes;
        else expect(reference == hashes, "nonparticipant relationships and victory are deterministic on 1/2/4/8 workers");
    }
    auto allied = input;
    for (auto& relation : allied.relations) {
        relation.allied = relation.player == relation.other || (relation.player != 2 && relation.other != 2);
        relation.enemy = !relation.allied;
    }
    const auto allied_plan = take(campaign::prepare_space_entry(record, allied, 100, 17));
    expect(std::all_of(allied_plan.fixture.slots.begin(), allied_plan.fixture.slots.end(), [](const auto& s) {
        return s.team == (s.slot == 2 ? 1U : 0U);
    }), "a third-party class allied with the invader coalesces into team zero");
    auto neutral = input;
    neutral.map.factions[3].neutral = true;
    for (auto& relation : neutral.relations) if (relation.player == 47 || relation.other == 47) {
        relation.allied = relation.player == relation.other; relation.enemy = false;
    }
    const auto neutral_plan = take(campaign::prepare_space_entry(record, neutral, 100, 17));
    std::vector<tt::SnapshotPlayer> neutral_players;
    for (const auto& slot : neutral_plan.fixture.slots) neutral_players.push_back({slot.slot, slot.team, slot.slot == 47, false});
    expect(!tt::players_allied(neutral_players, 1, 47) && !tt::players_hostile(neutral_players, 1, 47)
        && !tt::players_allied(neutral_players, 47, 61) && !tt::players_hostile(neutral_players, 47, 61),
        "a faction-neutral modifier remains neutral to both combatants and other scene owners");
}

// WGT-08: the population split walks its type buckets in the original's hash-table order.
void population_bucket_order_contract() {
    const auto crcs = [](std::initializer_list<const char*> names) {
        std::vector<std::uint32_t> keys;
        for (const auto* name : names) keys.push_back(static_cast<std::uint32_t>(skirmish::type_id(name)));
        return keys;
    };
    using Order = std::vector<std::size_t>;
    // Four keys in four buckets of eight: the order the fleet lists them.
    expect(campaign::population_bucket_order(crcs({"Tyber_Zann_Team_No_Peacebringer", "Vengeance_Frigate", "Crusader_Gunship",
        "Interceptor4_Frigate"})) == Order{0, 1, 2, 3}, "keys in separate buckets walk in first-listed order");
    // Test_Type_C and Test_Type_E share bucket 0; E's key is the lower as a signed value, so it walks first. D, F and G share
    // bucket 4, in ascending signed order (D's key is negative).
    const auto eight = crcs({"Test_Type_A", "Test_Type_B", "Test_Type_C", "Test_Type_D", "Test_Type_E", "Test_Type_F",
        "Test_Type_G", "Test_Type_H"});
    expect(campaign::population_bucket_order(eight) == Order{0, 1, 4, 2, 3, 5, 6, 7},
        "a key joins the keys of its bucket in ascending signed order");
    // The ninth key grows the table to 64 buckets. Test_Type_J falls in bucket 0 of eight, with C and E, but in a bucket of
    // its own of 64, so it walks last.
    const auto ten = crcs({"Test_Type_A", "Test_Type_B", "Test_Type_C", "Test_Type_D", "Test_Type_E", "Test_Type_F",
        "Test_Type_G", "Test_Type_H", "Test_Type_I", "Test_Type_J"});
    expect(campaign::population_bucket_order(ten) == Order{0, 1, 4, 2, 3, 5, 6, 7, 8, 9},
        "a grown table keeps the walk and places later keys by the larger table");
    auto repeated = crcs({"Test_Type_A", "Test_Type_B", "Test_Type_A"});
    expect(campaign::population_bucket_order(repeated) == Order{0, 2, 1}, "a repeated key walks with its first listing");

    // Retail bench 2026-12-07, Underworld M09 (Carida): Tyber's company, three Vengeances, four Crusaders and three
    // Interceptor IVs at cap 25 start with every Vengeance and two Interceptors. The Interceptor's galactic identifier is
    // the lowest here, so an identifier-ordered walk would give the last room to an Interceptor instead.
    auto tables = tables_for_entry(); tables.campaign_scene = true;
    auto input = entry_inputs(tables); input.structures.clear(); input.station_type.clear(); input.riders.clear();
    input.types.front().escorts.clear();
    const auto add = [&](gc::TypeId id, std::string name, std::int64_t pop) {
        campaign::SpaceEntryType type; type.galactic = id; type.tactical = std::move(name); type.population = whole(pop);
        input.types.push_back(type);
    };
    add(8, "Interceptor4_Frigate", 3); add(9, "Vengeance_Frigate", 3); add(10, "Crusader_Gunship", 2);
    add(11, "Tyber_Zann_Team_No_Peacebringer", 1);
    input.sides.front().cap = whole(25);
    campaign::ConflictRecord record; record.id = 91; record.invader = 1; record.defender = 2; record.map_identity = input.map.map;
    record.forces = {{50, 11, 1, 10}, {51, 9, 1, 10}, {52, 9, 1, 10}, {53, 9, 1, 10}, {54, 10, 1, 10}, {55, 10, 1, 10},
        {56, 10, 1, 10}, {57, 10, 1, 10}, {58, 8, 1, 10}, {59, 8, 1, 10}, {60, 8, 1, 10}, {70, 1, 2, 12}};
    input.roster_order = {50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 70};
    const auto plan = take(campaign::prepare_space_entry(record, input, 100, 17));
    std::vector<sim::EntityId> deployed;
    for (const auto& force : plan.conflict.forces)
        if (force.owner == 1 && force.role == campaign::ForceRole::deployed) deployed.push_back(force.id);
    std::sort(deployed.begin(), deployed.end());
    expect(deployed == std::vector<sim::EntityId>{50, 51, 52, 53, 54, 55, 56, 57, 59, 60},
        "the company, every Vengeance, every Crusader and two Interceptors start (the last room goes to the Vengeances)");
    expect(plan.reserve_order == std::vector<sim::EntityId>{58}, "the first-listed Interceptor waits as the reinforcement");
}

// WGT-17/18: the defender's facing is its first defender marker's yaw; the invader's is the chosen attacker marker's
// (nearest the first defender marker), and only when the invader brings a starting force. No marker sets none.
void reinforcement_facing_contract() {
    auto tables = tables_for_entry(); tables.campaign_scene = true;
    auto base = entry_inputs(tables); base.structures.clear(); base.station_type.clear(); base.riders.clear();
    base.types.front().escorts.clear();
    base.map.placements[0].orientation_degrees->z = whole(30);   // attacker, x -1000
    base.map.placements[1].orientation_degrees->z = whole(125);  // first defender, x 1000
    base.map.placements[3].orientation_degrees->z = whole(100);  // attacker nearest the first defender, x 500
    auto second = marker(8, "Defending Forces Position", 1100); second.orientation_degrees->z = whole(40);
    base.map.placements.push_back(second);
    campaign::ConflictRecord record; record.id = 90; record.invader = 1; record.defender = 2; record.map_identity = base.map.map;
    record.forces = {{20,1,1,10},{30,1,2,12}};
    const auto facing = [](const campaign::SpaceEntryPlan& plan, const gc::PlayerId owner) -> std::optional<Fixed> {
        for (const auto& [who, yaw] : plan.reinforcement_facing) if (who == owner) return yaw;
        return std::nullopt;
    };
    auto plan = take(campaign::prepare_space_entry(record, base, 100, 17));
    expect(facing(plan, 2) == whole(125), "WGT-17: the defender faces its first defender marker, not a later one");
    expect(facing(plan, 1) == whole(100), "WGT-18: the invader faces the attacker marker nearest the first defender marker");
    auto empty_invader = record; empty_invader.forces = {{30,1,2,12}};
    plan = take(campaign::prepare_space_entry(empty_invader, base, 100, 17));
    expect(facing(plan, 2) == whole(125) && !facing(plan, 1), "WGT-18: an invader without a starting force keeps its facing");
    auto no_defender_marker = base;
    std::erase_if(no_defender_marker.map.placements, [](const auto& p) { return p.type == "Defending Forces Position"; });
    plan = take(campaign::prepare_space_entry(record, no_defender_marker, 100, 17));
    expect(!facing(plan, 2) && facing(plan, 1) == whole(30),
        "WGT-53: no defender marker sets no defender facing; the invader takes the first attacker marker");
}

void reserve_order_contract() {
    reinforcement_facing_contract();
    auto tables = tables_for_entry(); tables.campaign_scene = true;
    units::NamedConstant credit_cap; credit_cap.tag = "Credit_Cap_Per_Planet"; credit_cap.value = whole(10000);
    tables.constants.scalars.push_back(credit_cap);
    const_cast<units::UnitType*>(tables.find("Ship"))->production.population_value = 1;
    const_cast<units::UnitType*>(tables.find("ReserveShip"))->production.population_value = 2;
    auto input = entry_inputs(tables); input.structures.clear(); input.station_type.clear(); input.riders.clear();
    input.types.front().escorts.clear();
    for (auto& faction : input.map.factions) faction.space_unit_cap = 2;
    // WR-90 (#8368): two attacker markers; the retreat heading follows the FIRST listed one (record 1, yaw 30 -> -150),
    // not the one nearest the first defender (record 4, yaw 100) that the entry placement picks.
    input.map.placements[0].orientation_degrees->z = whole(30);
    input.map.placements[3].orientation_degrees->z = whole(100);
    campaign::ConflictRecord record; record.id = 90; record.invader = 1; record.defender = 2; record.map_identity = input.map.map;
    record.forces = {{20,1,1,10},{21,2,1,10},{22,1,1,10},{25,1,1,10},{26,2,1,10},{27,1,1,10},{30,1,2,12}};
    input.roster_order = {22,21,20,26,27,25,30};
    const auto plan = take(campaign::prepare_space_entry(record, input, 100, 17));
    const std::vector<sim::EntityId> expected{22,20,21,26};
    expect(plan.reserve_order == expected, "positive-cost deployment removes bucket backs; reserves walk source leftovers forward by type");
    auto entry = take(campaign::build_space_entry(record, input, 100, 17));
    campaign::SpaceRuleInputs rules; rules.players = {{1,whole(100),0,5,1,{},false,{}},{2,whole(100),0,5,1,{},true,{}}};
    rules.reserve_order = plan.reserve_order;
    check(campaign::apply_space_rules(entry, input.map, rules));
    auto setup = entry.conflict.tactical;
    expect(setup.campaign->reserves.front().id == 20, "reserve manifest remains canonical for identity lookups");
    expect(setup.campaign->retreat_heading && *setup.campaign->retreat_heading == whole(-150),
        "WR-90: the retreat heading is the first listed attacker marker's yaw plus 180, not the nearest-to-defender marker's");
    auto unordered = setup; unordered.campaign->reserve_order.clear();
    auto default_session = take(tt::TacticalSession::create(unordered, entry.content));
    expect(default_session.ledgers().front().pool_tokens == std::vector<std::uint64_t>({20,21,22,26}), "omitted order preserves the default ascending-ID pool");
    for (const auto& invalid : {std::vector<sim::EntityId>{22,20,21}, {22,20,21,21}, {22,20,21,99}}) {
        auto bad = setup; bad.campaign->reserve_order = invalid;
        expect(!tt::validate_setup(bad), "reserve order rejects omitted, repeated and unknown identities");
    }
    std::vector<std::string> reference;
    std::vector<std::uint8_t> replay_reference;
    for (const auto workers : {1U,2U,4U,8U}) {
        const platform::ThreadWorkerAdapter executor(workers);
        tt::TacticalReplay replay; replay.setup = setup;
        const auto bytes = take(tt::write_replay(replay));
        expect(take(tt::parse_replay(bytes)) == replay, "campaign source pool order survives replay encoding");
        auto session = take(tt::TacticalSession::from_replay(replay, entry.content));
        expect(session.ledgers().front().pool_tokens == expected, "tactical ledger consumes recorded source order");
        check(session.stage_remove(25)); check(session.stage_remove(27));
        (void)take(session.step(executor));
        const auto identity = checkpoint::tactical_identities(setup.content_identity);
        const auto saved = take(checkpoint::save_tactical_checkpoint(session, session.pending_commands(), checkpoint::default_seats(setup), identity));
        checkpoint::TacticalSessionFactory factory = [&](const tt::TacticalReplay& source) { return tt::TacticalSession::from_replay(source, entry.content); };
        auto restored = take(checkpoint::load_tactical_checkpoint(saved, identity, factory, executor));
        expect(restored.session.ledgers().front().pool_tokens == expected, "fresh checkpoint preserves source order without rebuilding the fleet");
        const tt::PlayerCommand reinforce{{1,1,0},{},tt::ReinforcePayload{skirmish::type_id("Ship"),{whole(-5000),{},{}},session.ledgers().front().pool_tokens.front(),{}}};
        check(session.submit(reinforce)); check(restored.session.submit(reinforce));
        std::vector<std::string> hashes;
        for (unsigned tick = 0; tick < 3; ++tick) {
            const auto step = take(session.step(executor)); hashes.push_back(step.state_sha256);
            expect(take(restored.session.step(executor)).state_sha256 == step.state_sha256, "save/load reinforcement continuation matches exactly");
        }
        expect(session.ledgers().front().pool_tokens == std::vector<std::uint64_t>({20,21,26}), "first published reinforcement token consumes source-first identity 22 instead of lowest ID 20");
        if (workers == 1) { reference = hashes; replay_reference = bytes; }
        else expect(reference == hashes && replay_reference == bytes, "reserve-order replay and continuation agree on 1/2/4/8 workers");
    }
}

void ground_passenger_contracts() {
    auto tables = tables_for_entry(); tables.campaign_scene = true;
    units::NamedConstant credit_cap; credit_cap.tag = "Credit_Cap_Per_Planet";
    credit_cap.value = whole(10000); tables.constants.scalars.push_back(credit_cap);
    auto input = entry_inputs(tables);
    for (auto& faction : input.map.factions) faction.space_unit_cap = 2;
    input.structures.clear(); input.station_type.clear(); input.riders.clear(); input.types[0].escorts.clear();
    campaign::SpaceEntryType company; company.galactic = 8; company.tactical = "RenamedSurfaceCompany";
    campaign::SpaceEntryType member; member.galactic = 9; member.tactical = "RenamedSurfaceMember";
    input.types.push_back(company); input.types.push_back(member);
    tt::CarriedObject nested; nested.entity_id = 25; nested.type_id = skirmish::type_id(member.tactical);
    campaign::ConflictForce nested_force{25, 9, 1, 10}; nested_force.carrier = 24; nested_force.tactical_type = nested.type_id;
    input.riders = {{{24, 8, 1, 10}, company.tactical, 23, {nested}, {nested_force}},
        {{28, 9, 1, 10}, member.tactical, 26, {}, {}}, {{29, 9, 1, 10}, member.tactical, 27, {}, {}}};
    campaign::ConflictRecord record; record.id = 90; record.planet = 1; record.invader = 1; record.defender = 2;
    record.map_identity = input.map.map;
    record.forces = {{20, 1, 1, 10}, {23, 3, 1, 10}, {26, 3, 1, 10}, {27, 3, 1, 10}, {30, 1, 2, 12}};
    auto galaxy_setup = galaxy_for_entry(); galaxy_setup.fleets.front().members = {{20, 1}, {23, 3}, {26, 3}, {27, 3}};
    galaxy_setup.movement->contents = {{23, {{24, 8}}}, {24, {{25, 9}}}, {26, {{28, 9}}}, {27, {{29, 9}}}};
    for (const auto id : {8U, 9U}) {
        galaxy_setup.fleet_control->types.push_back({id, false, true, false});
        galaxy_setup.movement->types.push_back({id, whole(1), {}, 0, true, false, id == 8});
    }
    std::vector<std::string> reference;
    std::vector<std::uint8_t> reference_replay;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const platform::ThreadWorkerAdapter executor(workers);
        // WGT-07/122: ordering selects outer transports before riders attach.
        auto combined_record = record;
        combined_record.forces.push_back({32, 3, 1, 10});
        auto combined_input = input;
        combined_input.roster_order = {20, 23, 26, 32, 27, 30};
        combined_input.riders.push_back({{33, 9, 1, 10}, member.tactical, 32, {}, {}});
        const auto combined_plan = take(campaign::prepare_space_entry(combined_record, combined_input, 100, 17));
        auto bare_input = combined_input;
        std::erase_if(bare_input.riders, [](const auto& rider) { return rider.transport == 27 || rider.transport == 32; });
        const auto bare_plan = take(campaign::prepare_space_entry(combined_record, bare_input, 100, 17));
        expect(combined_plan.reserve_order == std::vector<sim::EntityId>{32, 27}
            && combined_plan.reserve_order == bare_plan.reserve_order,
            "ground riders leave outer transport leftover order unchanged");
        for (const auto& outer : bare_plan.conflict.forces) {
            const auto attached = std::find_if(combined_plan.conflict.forces.begin(), combined_plan.conflict.forces.end(),
                [&](const auto& force) { return force.id == outer.id; });
            expect(attached != combined_plan.conflict.forces.end() && attached->role == outer.role,
                "ground riders leave outer transport deployment unchanged");
        }
        combined_record.tactical.controllers = tt::BattleControllerPolicy{
            {{{1}, 1, sim::SeatKind::human, true}, {{2}, 1, sim::SeatKind::human, true},
                {{3}, 2, sim::SeatKind::ai, true}},
            {{1, tt::FactionController::humans}, {2, tt::FactionController::ai}}};
        auto combined = take(campaign::build_space_entry(combined_record, combined_input, 100, 17));
        const auto initial_carrier = std::find_if(combined.start.units.begin(), combined.start.units.end(),
            [](const auto& unit) { return unit.state.entity_id == 23; });
        const auto carried_before = initial_carrier == combined.start.units.end()
            ? std::vector<tt::CarriedObject>{} : initial_carrier->state.contained;
        campaign::SpaceRuleInputs combined_rules; combined_rules.reserve_order = combined_plan.reserve_order;
        for (const auto owner : {1U, 2U}) {
            campaign::SpaceRulePlayer player; player.player = owner; player.max_tech = 5; combined_rules.players.push_back(player);
        }
        for (const auto carrier : {27U, 32U}) {
            tt::UnitState outer; outer.entity_id = carrier;
            tt::CarriedObject rider; rider.entity_id = carrier == 32 ? 33 : 29;
            rider.type_id = skirmish::type_id(member.tactical);
            expect(tt::contain_object(outer, rider, false), "combined reserve rider attaches to its carrier");
            combined_rules.reserve_attachments.push_back({carrier, outer.contained});
        }
        check(campaign::apply_space_rules(combined, combined_input.map, combined_rules));
        const auto deployed_carrier = std::find_if(combined.start.units.begin(), combined.start.units.end(),
            [](const auto& unit) { return unit.state.entity_id == 23; });
        expect(deployed_carrier != combined.start.units.end() && deployed_carrier->state.contained == carried_before
            && !carried_before.empty() && deployed_carrier->state.controller_seat.value != 0,
            "co-op binding preserves deployed passenger trees while publishing a mobile controller");
        auto combined_battle = take(tt::TacticalSession::create(combined.conflict.tactical, combined.content));
        expect(combined_battle.ledgers().front().pool_tokens == std::vector<std::uint64_t>{32, 27},
            "only outer transports receive ordered reserve tokens on 1/2/4/8 workers");
        expect(combined.conflict.tactical.campaign->reserves.back().contained.front().entity_id == 33,
            "the ordered outer transport retains its ground rider identity");
        auto entry = take(campaign::build_space_entry(record, input, 100, 17));
        campaign::SpaceRuleInputs rules;
        for (const auto owner : {1U, 2U}) {
            campaign::SpaceRulePlayer player; player.player = owner; player.max_tech = 5; rules.players.push_back(player);
        }
        tt::UnitState reserve; reserve.entity_id = 27;
        tt::CarriedObject passenger; passenger.entity_id = 29; passenger.type_id = skirmish::type_id(member.tactical);
        expect(tt::contain_object(reserve, passenger, false), "identity-only reserve passenger attaches");
        rules.reserve_attachments.push_back({27, reserve.contained});
        check(campaign::apply_space_rules(entry, input.map, rules));
        const auto& content = entry.content;
        {
            // A hero whose transport is a reserve (not first wave) arrives as its unique ship, never as the transport (#8173).
            auto unique_record = record; unique_record.forces.push_back({34, 3, 1, 10});
            auto unique_input = input;
            unique_input.riders.push_back({{37, 4, 1, 10}, "Commander", 34, {}, {}});
            unique_input.riders.back().force.hero = true;
            unique_input.types[3].unique_space_unit = "ReserveShip";
            auto unique_entry = take(campaign::build_space_entry(unique_record, unique_input, 100, 17));
            campaign::SpaceRuleInputs unique_rules;
            for (const auto owner : {1U, 2U}) {
                campaign::SpaceRulePlayer player; player.player = owner; player.max_tech = 5; unique_rules.players.push_back(player);
            }
            for (const auto& [carrier, rider_id, rider_type] : {std::tuple{27U, 29U, skirmish::type_id(member.tactical)},
                     std::tuple{34U, 37U, skirmish::type_id("Commander")}}) {
                tt::UnitState outer; outer.entity_id = carrier;
                tt::CarriedObject rider; rider.entity_id = rider_id; rider.type_id = rider_type;
                expect(tt::contain_object(outer, rider, false), "unique-arrival reserve rider attaches to its carrier");
                unique_rules.reserve_attachments.push_back({carrier, outer.contained});
            }
            check(campaign::apply_space_rules(unique_entry, unique_input.map, unique_rules));
            const auto& reserves = unique_entry.conflict.tactical.campaign->reserves;
            const auto hero_reserve = std::find_if(reserves.begin(), reserves.end(), [](const auto& r) { return r.id == 34; });
            expect(hero_reserve != reserves.end() && hero_reserve->type == skirmish::type_id("ReserveShip")
                && hero_reserve->contained.size() == 1 && hero_reserve->contained.front().entity_id == 37,
                "a reserve transport carrying a unique-ship hero arrives as that ship and keeps the hero aboard");
            const auto plain_reserve = std::find_if(reserves.begin(), reserves.end(), [](const auto& r) { return r.id == 27; });
            expect(plain_reserve != reserves.end() && plain_reserve->type == skirmish::type_id("Transport"),
                "a reserve transport without a unique ship still arrives as the transport");
        }
        expect(entry.conflict.tactical.campaign->reserves.size() == 1
            && entry.conflict.tactical.campaign->reserves.front().id == 27,
            "WGT-122: transports use a count allowance independently of ship population");
        const auto host = std::find_if(entry.conflict.tactical.units.begin(), entry.conflict.tactical.units.end(), [](const auto& u) { return u.entity_id == 23; });
        expect(host != entry.conflict.tactical.units.end() && host->type_id == skirmish::type_id("Transport")
            && host->contained.front().entity_id == 24 && host->contained.front().members.front().entity_id == 25,
            "WGT-122: renamed ground types stay contained without a spatial profile");
        auto standalone = record; standalone.forces.push_back({31, 8, 2, 12});
        expect(!campaign::build_space_entry(standalone, input, 100, 17), "unprepared standalone ground object still refuses");
        auto battle = take(tt::TacticalSession::create(entry.conflict.tactical, content));
        check(battle.submit({{0, 1, 0}, {23}, tt::DamagePayload{whole(1000)}}));
        const auto identity = checkpoint::tactical_identities(entry.conflict.tactical.content_identity);
        const auto bytes = take(checkpoint::save_tactical_checkpoint(battle, battle.pending_commands(), checkpoint::default_seats(entry.conflict.tactical), identity));
        const checkpoint::TacticalSessionFactory factory = [&](const auto& replay) { return tt::TacticalSession::from_replay(replay, content); };
        auto restored = take(checkpoint::load_tactical_checkpoint(bytes, identity, factory, executor));
        std::vector<std::string> hashes;
        for (unsigned tick = 0; tick < 3; ++tick) {
            const auto stepped = take(battle.step(executor)); hashes.push_back(stepped.state_sha256);
            expect(take(restored.session.step(executor)).state_sha256 == stepped.state_sha256,
                "ground passenger save/load continues with identical loss state");
        }
        const auto replay = take(tt::write_replay(battle.record()));
        auto replayed = take(tt::TacticalSession::from_replay(take(tt::parse_replay(replay)), content));
        for (unsigned tick = 0; tick < 3; ++tick) (void)take(replayed.step(executor));
        expect(replayed.state_sha256() == battle.state_sha256(), "ground passenger replay retains nested identities");
        auto galaxy = take(gc::GalacticSession::create(galaxy_setup));
        campaign::BattleResult result; result.conflict = 90; result.winner = 2; result.retreat_player = 1;
        for (const auto& force : entry.conflict.forces) result.forces.push_back({force.id,
            force.id == 23 ? campaign::ForceDisposition::destroyed : campaign::ForceDisposition::retreated});
        const auto returning = take(campaign::plan_tactical_return(entry.conflict, result, *galaxy.snapshot()));
        expect(returning.destroyed == std::vector<sim::EntityId>{23, 24, 25}
            && returning.retreat_fleets == std::vector<gc::FleetId>{10},
            "transport losses close over ground constituents while surviving and reserve companies retreat");
        expect(!campaign::tactical_force_alive(entry.conflict.forces[2], battle.units()),
            "destroyed ground passenger is absent from the live contained tree");
        result.retreat_player.reset();
        campaign::TacticalReturnState state;
        check(campaign::apply_tactical_return(galaxy, entry.conflict,
            take(campaign::plan_tactical_return(entry.conflict, result, *galaxy.snapshot())), state, executor));
        const auto after = galaxy.snapshot();
        expect(after->movement() && after->movement()->contents == std::vector<gc::MovementContents>{
            {26, {{28, 9}}}, {27, {{29, 9}}}},
            "return removes destroyed company constituents and keeps deployed/reserve company identities");
        if (workers == 1) { reference = hashes; reference_replay = replay; }
        else expect(reference == hashes && reference_replay == replay, "ground company hashes and replay bytes equal on 1/2/4/8 workers");
    }
}

void admitted_station_cycle(const bool persistent) {
    const auto tables = tables_for_entry(); auto input = entry_inputs(tables); const auto galaxy = galaxy_for_entry();
    for (auto& placement : input.map.placements) if (placement.type == "Space Station Position")
        placement.orientation_degrees = Vec3{whole(13), whole(27), whole(49)};
    const campaign::GameSession::ContentResolver content = [&](const auto& record) {
        auto bound = campaign::space_entry_content(record.tactical, input.map);
        if (bound) rider_bonus(bound.value());
        return bound;
    };
    const campaign::GameSession::ConflictService admission = [&](const auto& snapshot, const auto& event, sim::EntityId next) {
        campaign::ConflictRecord record; record.id = next; record.planet = event.value;
        record.invader = 1; record.defender = 2; record.map_identity = input.map.map; record.station_level = 2;
        record.tactical.first_free_entity_id = next + 1; record.tactical.content_identity = galaxy.content_identity;
        record.seats = {{{1}, 1}, {{2}, 2}};
        for (const auto& fleet : snapshot.fleets()) if (fleet.orbit == event.value)
            for (const auto& member : fleet.members) record.forces.push_back({member.id, member.type, fleet.owner, fleet.id});
        if (persistent) {
            record.station = 39; record.station_type = 6;
            record.forces.push_back({39, 6, 2, 0, campaign::ForceRole::escort});
        }
        std::sort(record.forces.begin(), record.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        return core::Result<std::optional<campaign::RecordedAdmission>>::success(campaign::RecordedAdmission{
            snapshot.completed_tick(), std::move(record), {campaign::ConflictRoute::pending_tactical, false, campaign::OverrunLoser::defender}});
    };
    std::vector<std::string> reference;
    std::vector<std::uint8_t> reference_replay;
    for (const auto workers : std::array<std::size_t, 4>{1, 2, 4, 8}) {
        const platform::ThreadWorkerAdapter executor(workers);
        auto game = take(campaign::GameSession::create(galaxy));
        game.set_conflict_service(admission, content, {}, eawr::campaign::ScriptRequirement::none);
        game.set_entry_resolver([&](const auto& record, const auto&, auto next) {
            auto built = campaign::build_space_entry(record, input, next, galaxy.seed);
            if (!built) return core::Result<campaign::ResolvedConflictEntry>::failure(built.error());
            rider_bonus(built.value().content);
            return core::Result<campaign::ResolvedConflictEntry>::success({built.value().conflict, built.value().content});
        });
        check(game.submit({{0, {1}, 1}, gc::MoveFleet{10, {1, 2}, {}}}));
        std::vector<std::string> hashes;
        while (!game.pending_conflict() && game.completed_tick() < 20) hashes.push_back(take(game.step(executor)).state_hash.get());
        expect(game.pending_conflict() != nullptr, "live movement admits an unresolved over-cap conflict");
        if (!game.pending_conflict()) return;
        const auto admitted = *game.pending_conflict();
        expect(!admitted.tactical.skirmish, "admission has no synthetic tactical setup");
        hashes.push_back(take(game.step(executor)).state_hash.get());
        check(game.submit({{game.completed_tick(), {1}, 2}, gc::BattleChoice{admitted.id, true}}));
        hashes.push_back(take(game.step(executor)).state_hash.get());
        expect(game.battle() && game.conflict(), "real entry resolver stages the prepared child");
        if (!game.battle()) return;
        const auto resolved = *game.conflict();
        const auto hash_before_presentation = game.state_sha256();
        const auto visual = take(campaign::space_entry_presentation_start(resolved, input.map));
        const auto fresh_visual = take(campaign::space_entry_presentation_start(resolved, input.map));
        expect(visual.setup == resolved.tactical && fresh_visual.setup == visual.setup
            && visual.markers.empty() && visual.units.size() == resolved.tactical.units.size(),
            "fresh-provider visual projection uses exact actors on a campaign map without lobby metadata");
        expect(std::equal(visual.units.begin(), visual.units.end(), resolved.tactical.units.begin(),
            [](const auto& row, const auto& actor) { return row.state == actor; })
            && visual.players.front().faction == "Rebel" && visual.players.front().human,
            "projected visual actors and faction bindings preserve sparse native identities");
        expect(game.state_sha256() == hash_before_presentation,
            "visual projection leaves parent and retained child state hashes unchanged");
        expect(resolved.map_identity == input.map.map && resolved.station_level == 2,
            "planet-bound map and current station level survive entry");
        const auto force = [&](sim::EntityId id) -> const campaign::ConflictForce& {
            return *std::find_if(resolved.forces.begin(), resolved.forces.end(), [id](const auto& f) { return f.id == id; });
        };
        expect(force(21).role == campaign::ForceRole::reinforcement && force(21).type == 2
            && force(21).tactical_type == skirmish::type_id("ReserveShip"), "over-cap reserve keeps its GC identity and explicit tactical binding");
        expect(force(23).role == campaign::ForceRole::retained && force(24).role == campaign::ForceRole::rider
            && force(24).carrier == 20, "empty transport survives without spawning; strict flagship tie carries persistent rider");
        expect(std::count_if(resolved.forces.begin(), resolved.forces.end(), [](const auto& f) { return f.type == 2 && f.role == campaign::ForceRole::escort && f.destroy_after_tactical && !f.parent; }) == 3,
            "each initial ship creates a child-only escort discarded on return");
        // WU-37 (#9433): the start marks the escort objects it creates, and only those; the mark survives the replay header.
        {
            std::size_t marked_escorts = 0, marked_other = 0;
            for (const auto& unit : resolved.tactical.units) {
                const auto owner = std::find_if(resolved.forces.begin(), resolved.forces.end(), [&](const auto& f) { return f.id == unit.entity_id; });
                const bool escort = owner != resolved.forces.end() && owner->type == 2 && owner->role == campaign::ForceRole::escort
                    && owner->destroy_after_tactical && !owner->parent;
                if (unit.garrison_unit) (escort ? marked_escorts : marked_other)++;
            }
            expect(marked_escorts == 3 && marked_other == 0, "WU-37 escort objects are marked garrison units and no other starting unit is");
            eawr::sim::tactical::TacticalReplay recording; recording.setup = resolved.tactical;
            const auto bytes = eawr::sim::tactical::write_replay(recording);
            const auto parsed = eawr::sim::tactical::parse_replay(bytes ? bytes.value() : std::vector<std::uint8_t>{});
            expect(bytes && parsed && std::equal(parsed.value().setup.units.begin(), parsed.value().setup.units.end(),
                resolved.tactical.units.begin(), [](const auto& l, const auto& r) { return l.garrison_unit == r.garrison_unit; }),
                "WU-37 initial escort marks round-trip through the replay header");
        }
        expect(resolved.structure_markers == std::vector<std::pair<sim::EntityId, std::uint32_t>>{{41, 6}},
            "orbital structure remembers its authored marker by persistent structure identity");
        const auto station = std::find_if(resolved.tactical.units.begin(), resolved.tactical.units.end(), [&](const auto& u) { return u.entity_id == resolved.station; });
        expect(station != resolved.tactical.units.end() && station->owner == 2 && station->garrison_enabled,
            "current station is defender-owned with authored garrison enabled");
        expect(!persistent || resolved.station == 39, "tilted persistent station retains its identity through live admission");
        const auto spawner = std::find_if(game.battle()->motion().squadrons.spawners.begin(), game.battle()->motion().squadrons.spawners.end(), [](const auto& p) { return p.type_id == skirmish::type_id("Station"); });
        expect(spawner != game.battle()->motion().squadrons.spawners.end() && spawner->entries.front().reserve == -1,
            "campaign station uses its authored unlimited garrison reserve");
        expect(resolved.tactical.first_free_entity_id && *resolved.tactical.first_free_entity_id > resolved.station,
            "shared frontier covers station, defences and battle-only identities");
        expect(std::any_of(resolved.tactical.units.begin(), resolved.tactical.units.end(), [](const auto& u) {
            return u.type_id == skirmish::type_id("Weapon") && u.owner == 2 && u.position.x == whole(1800);
        }), "planetary weapon uses first authored source and planet owner");
        const auto carrier = std::find_if(resolved.tactical.units.begin(), resolved.tactical.units.end(), [](const auto& u) { return u.entity_id == 20; });
        expect(carrier != resolved.tactical.units.end() && carrier->contained.size() == 1
            && carrier->contained[0].entity_id == 24 && carrier->contained[0].parent == 20,
            "rider is contained, outside the spatial roster, with exact parent identity");
        const auto save = take(checkpoint::save_game_checkpoint(game, checkpoint::game_identities(galaxy)));
        checkpoint::GameLoadOptions load; load.script_requirement = eawr::campaign::ScriptRequirement::none; load.content = content;
        auto restored = take(checkpoint::load_game_checkpoint(save, checkpoint::game_identities(galaxy), load, executor));
        expect(restored.session.state_sha256() == game.state_sha256(),
            "fresh checkpoint restores permanent orbital roles and retained source links");
        for (int tick = 0; tick < 40; ++tick) hashes.push_back(take(game.step(executor)).state_hash.get());
        const auto live = game.battle()->snapshot();
        expect(std::any_of(live->instances().begin(), live->instances().end(), [](const auto& u) {
            return u.type_id == skirmish::type_id("Craft") && u.owner == 2;
        }), "defender station launches authored garrison craft through the shared launch service");
        expect(std::any_of(live->instances().begin(), live->instances().end(), [](const auto& u) {
            return u.entity_id == 22 && u.durability && u.durability->max_hull == whole(125);
        }), "synthetic initial contained rider registers the existing Combat_Bonus_Ability consumer");
        auto replay = *game.battle_record(); const auto bytes = take(tt::write_replay(replay));
        expect(take(tt::parse_replay(bytes)) == replay, "exported child replay retains initial carrier tree and sparse IDs");
        auto replayed = take(tt::TacticalSession::from_replay(replay, take(content(resolved))));
        for (std::uint64_t tick = 0; tick < replay.final_tick_count; ++tick) (void)take(replayed.step(executor));
        expect(replayed.state_sha256() == game.battle()->state_sha256(), "ordinary child replay reproduces live child state");
        const auto recording = game.recording();
        expect(recording.conflicts.size() == 1 && recording.conflicts.front().conflict == resolved,
            "history stores resolved entry, not the unresolved admission manifest");
        auto parent_replay = take(campaign::GameSession::from_recording(recording, content, {}, eawr::campaign::ScriptRequirement::none));
        for (std::uint64_t tick = 0; tick < recording.commands.final_tick_count; ++tick) (void)take(parent_replay.step(executor));
        expect(parent_replay.state_sha256() == game.state_sha256(),
            "parent recording consumes the resolved selection without re-running entry placement");
        if (workers == 1) { reference = hashes; reference_replay = bytes; }
        else { expect(reference == hashes, "admitted entry and child equal on 1/2/4/8 workers"); expect(reference_replay == bytes, "exported child bytes equal on 1/2/4/8 workers"); }
    }
}

void admitted_cycle() {
    admitted_station_cycle(false);
    admitted_station_cycle(true);
}

// OA-01/02/05 (#10057): which campaign entries carry an opening arrival, and for whom.
void opening_arrival_gate_contract() {
    auto tables = tables_for_entry();
    for (auto& type : tables.units) if (type.id == "Ship" || type.id == "ReserveShip") type.campaign_ship_class = "Frigate";
    auto input = entry_inputs(tables); input.riders.clear();
    campaign::ConflictRecord record; record.id = 90; record.invader = 1; record.defender = 2; record.map_identity = input.map.map;
    record.forces = {{20,1,1,10},{21,2,1,10},{22,1,1,10},{30,1,2,12}};
    const auto build = [&](const campaign::ConflictRecord& conflict, const campaign::SpaceEntryInputs& inputs) {
        return take(campaign::build_space_entry(conflict, inputs, 100, 17));
    };
    expect(!build(record, input).conflict.tactical.opening_arrival, "OA-02: no arrival without In_Game_Cinematics");
    input.in_game_cinematics = true;
    const auto entry = build(record, input);
    const auto& opening = entry.conflict.tactical.opening_arrival;
    expect(opening && !opening->units.empty() && !opening->held, "OA-01: an ordinary campaign battle carries the arrival");
    if (!opening) return;
    expect(std::is_sorted(opening->units.begin(), opening->units.end()), "OA-01: the arriving list is ascending");
    for (const auto& unit : entry.conflict.tactical.units) {
        const bool listed = std::binary_search(opening->units.begin(), opening->units.end(), unit.entity_id);
        expect(!listed || unit.owner == record.invader, "OA-01: the defender never arrives");
        if (unit.owner == record.invader && (unit.entity_id == 20 || unit.entity_id == 22))
            expect(listed, "OA-01: every classed ship of the invader arrives");
    }
    auto corruption = record; corruption.corruption_mission = true;
    expect(!build(corruption, input).conflict.tactical.opening_arrival, "OA-02: a corruption mission has no arrival");
    auto linked = record; linked.story_plot = "mission.xml"; linked.linked_mission_options = {1, 0, 0, 0, 0, 0, 1, 1};
    expect(!build(linked, input).conflict.tactical.opening_arrival, "OA-02: linked cinematic mode 0 starts in place");
    linked.linked_mission_options[2] = 1;
    const auto normal = build(linked, input).conflict.tactical.opening_arrival;
    expect(normal && !normal->held, "OA-02: linked mode 1 arrives");
    linked.linked_mission_options[2] = 2;
    const auto held = build(linked, input).conflict.tactical.opening_arrival;
    expect(held && held->held, "OA-05: linked mode 2 holds the arrival");
}

// SK #7886: a mod's station add-on slots. Each add-on type has its own marker (a "Marker_For_Specific_Object_Type" list),
// every one authored at the station marker's own pose, and the add-on's model carries its offset (a rotated bone), so an
// add-on is attached by sharing the station pose. The map has no generic orbital marker.
void station_addon_slot_contract() {
    auto tables = tables_for_entry();
    const auto pad = *std::find_if(tables.units.begin(), tables.units.end(), [](const auto& t) { return t.id == "Pad"; });
    for (const auto* name : {"Yard1", "Yard2", "Yard3"}) {
        auto yard = pad; yard.id = name; yard.movement.layer_z_adjust = whole(-50);
        tables.units.push_back(yard);
    }
    auto input = entry_inputs(tables);
    const Vec3 station_position{whole(-2268), whole(1013), whole(-39)};
    const Vec3 station_facing{whole(2), {}, {}};
    auto slot = [&](std::uint32_t record, const char* name) {
        auto p = marker(record, name, 0); p.position = station_position; p.orientation_degrees = station_facing; return p;
    };
    input.map.placements = {marker(1, "Attacker Entry Position", -1000), marker(2, "Defending Forces Position", 1000),
        slot(3, "Space Station Position"), slot(4, "Yard 3 Marker"), slot(5, "Yard 2 Marker"), slot(6, "Yard 1 Marker")};
    for (std::uint32_t i = 4; i <= 6; ++i) {
        const auto number = 7 - i; // markers are listed 3, 2, 1 in the map, like the mod's own map
        input.map.placements[i - 1].marker_for.push_back({"Yard" + std::to_string(number), {}});
    }
    input.types.erase(std::remove_if(input.types.begin(), input.types.end(), [](const auto& t) { return t.galactic == 7; }), input.types.end());
    input.structures.clear();
    for (gc::TypeId i = 1; i <= 3; ++i) {
        campaign::SpaceEntryType type; type.galactic = 20 + i; type.tactical = "Yard" + std::to_string(i);
        type.orbital = true; type.base_position = "Orbital";
        input.types.push_back(type);
        input.structures.push_back({40 + i, 20 + i, 2, {}});
    }
    campaign::ConflictRecord record; record.id = 90; record.invader = 1; record.defender = 2;
    record.station_level = 2; record.map_identity = input.map.map;
    record.forces = {{20, 1, 1, 10}, {21, 2, 1, 10}, {22, 1, 1, 10}, {23, 3, 1, 10}, {30, 1, 2, 12}};
    const auto plan = take(campaign::prepare_space_entry(record, input, 100, 17));
    expect(plan.structure_markers == std::vector<std::pair<sim::EntityId, std::uint32_t>>{{41, 6}, {42, 5}, {43, 4}},
        "station add-ons: every slot takes the marker that names its own type");
    const auto entry = take(campaign::build_space_entry(record, input, 100, 17));
    const auto station = std::find_if(entry.start.units.begin(), entry.start.units.end(), [&](const auto& u) {
        return u.state.entity_id == entry.conflict.station; });
    expect(station != entry.start.units.end(), "station add-ons: the station is in the scene");
    for (const sim::EntityId parent : {41U, 42U, 43U}) {
        const auto force = std::find_if(entry.conflict.forces.begin(), entry.conflict.forces.end(), [&](const auto& f) { return f.parent == parent; });
        expect(force != entry.conflict.forces.end(), "station add-ons: each slot is created");
        if (force == entry.conflict.forces.end() || station == entry.start.units.end()) continue;
        const auto unit = std::find_if(entry.start.units.begin(), entry.start.units.end(), [&](const auto& u) { return u.state.entity_id == force->id; });
        expect(unit != entry.start.units.end(), "station add-ons: each slot enters the scene");
        if (unit == entry.start.units.end()) continue;
        expect(unit->state.position.x == station->state.position.x && unit->state.position.y == station->state.position.y
            && unit->state.position.x == station_position.x && unit->state.position.y == station_position.y,
            "station add-ons: every add-on sits on the station's own marker position");
        expect(unit->state.rotation == station->state.rotation,
            "station add-ons: every add-on keeps the station's facing, so a model's own offset attaches it");
    }
}

void preparation_contracts() {
    {   // CGS-22: only a missing variant base or an undefined name is skippable; other resolve failures still refuse prepare.
        core::Diagnostic missing_base; missing_base.code = std::string(data::diagnostic_codes::variant_missing_base);
        expect(campaign::stock_name_skippable(missing_base), "CGS-22: an absent variant base is skipped with a load note");
        core::Diagnostic undefined_name; undefined_name.code = std::string(data::diagnostic_codes::object_not_found);
        expect(campaign::stock_name_skippable(undefined_name), "CGS-22: a name defined in no loaded object file is a null reference too");
        for (const auto code : {"EAWR-XML-0009", "EAWR-XML-0010", "EAWR-XML-0011", "EAWR-VFS-0002"}) {
            core::Diagnostic other; other.code = code;
            expect(!campaign::stock_name_skippable(other), "CGS-22 negative control: any other resolve failure still fails prepare");
        }
    }
    {   // #11248 (CGS-28): a campaign with a map per planet is prepared up to the planet limit; each limit names itself, its
        // count and its bound.
        expect(static_cast<bool>(campaign::space_entry_preparation_limit(200, 5000)), "200 space maps are within the limit");
        expect(static_cast<bool>(campaign::space_entry_preparation_limit(campaign::campaign_max_planets, gc::galactic_max_objects)),
            "a campaign at its planet limit, each planet with its own map, is within the limit");
        const auto maps = campaign::space_entry_preparation_limit(campaign::space_entry_max_maps + 1, 0);
        expect(!maps && maps.error().message.find("4097 space maps") != std::string::npos
            && maps.error().message.find("limit of 4096") != std::string::npos, "the map limit names its count and bound");
        const auto types = campaign::space_entry_preparation_limit(0, gc::galactic_max_objects + 1);
        expect(!types && types.error().message.find("1000001 object types") != std::string::npos
            && types.error().message.find("limit of 1000000") != std::string::npos, "the type limit names its count and bound");
    }
    const auto tables = tables_for_entry(); auto input = entry_inputs(tables);
    campaign::ConflictRecord record; record.id = 90; record.invader = 1; record.defender = 2;
    record.station_level = 2; record.map_identity = input.map.map;
    record.forces = {{20, 1, 1, 10}, {21, 2, 1, 10}, {22, 1, 1, 10}, {23, 3, 1, 10}, {30, 1, 2, 12}};
    auto flagged = input; flagged.pathfinders = {20, 30};
    flagged.roster_order = {20, 22, 21, 23, 30};
    auto pathfinder_record = record; pathfinder_record.forces.push_back({31, 1, 2, 12});
    const auto pathfinder = take(campaign::prepare_space_entry(pathfinder_record, flagged, 100, 17));
    const auto role = [](const auto& plan, const sim::EntityId id) {
        return std::find_if(plan.conflict.forces.begin(), plan.conflict.forces.end(), [id](const auto& f) { return f.id == id; })->role;
    };
    expect(role(pathfinder, 20) == campaign::ForceRole::deployed
        && role(pathfinder, 21) == campaign::ForceRole::reinforcement
        && role(pathfinder, 22) == campaign::ForceRole::reinforcement
        && role(pathfinder, 30) == campaign::ForceRole::deployed
        && role(pathfinder, 31) == campaign::ForceRole::deployed,
        "WGT-06/40: explicit invader pathfinder starts alone and defender flag does not constrain its split");
    auto superweapon = flagged; superweapon.types[1].superweapon = true;
    superweapon.map.placements.push_back(marker(99, "Death_Star_Position", 0));
    const auto with_super = take(campaign::prepare_space_entry(record, superweapon, 100, 17));
    expect(role(with_super, 20) == campaign::ForceRole::deployed && role(with_super, 21) == campaign::ForceRole::deployed,
        "pathfinder selection preserves always-initial superweapons");
    auto preferred = flagged; preferred.preferred_pathfinder_type = 2;
    const auto preferred_plan = take(campaign::prepare_space_entry(record, preferred, 100, 17));
    expect(role(preferred_plan, 21) == campaign::ForceRole::deployed && role(preferred_plan, 20) == campaign::ForceRole::reinforcement,
        "story preferred type remains separate from the ordinary flag");
    auto disabled = flagged; disabled.use_pathfinder = false;
    expect(take(campaign::prepare_space_entry(record, disabled, 100, 17)).conflict
        == take(campaign::prepare_space_entry(record, input, 100, 17)).conflict, "disabled flags retain the population split");
    auto missing_flag = input; missing_flag.pathfinders = {999};
    expect(take(campaign::prepare_space_entry(record, missing_flag, 100, 17)).conflict
        == take(campaign::prepare_space_entry(record, input, 100, 17)).conflict, "missing pathfinder falls back to population split");
    auto prepared = take(campaign::prepare_space_entry(record, input, 100, 17));
    expect(prepared.marker_draws == 1, "multiple station markers consume one synchronized draw");
    // WGT-09: complete three-axis station markers are valid, for new and persistent stations.
    auto tilted_tables = tables;
    std::find_if(tilted_tables.units.begin(), tilted_tables.units.end(), [](const auto& t) {
        return t.id == "Station";
    })->movement.layer_z_adjust = whole(17);
    const std::array<Vec3, 4> angles{{{whole(90), {}, {}}, {{}, whole(90), {}},
        {whole(90), whole(90), {}}, {{}, whole(90), whole(90)}}};
    const std::array<Vec3, 4> up{{{{}, whole(-1), {}}, {whole(1), {}, {}},
        {{}, whole(-1), {}}, {{}, whole(1), {}}}};
    const std::array<Vec3, 4> forward{{{{}, {}, whole(1)}, {{}, whole(1), {}},
        {whole(1), {}, {}}, {whole(-1), {}, {}}}};
    const auto near = [](Vec3 a, Vec3 b) {
        const auto close = [](Fixed x, Fixed y) {
            const auto d = take(sim::math::subtract(x, y));
            return d > Fixed::from_ratio(-1, 1000).value() && d < Fixed::from_ratio(1, 1000).value();
        };
        return close(a.x, b.x) && close(a.y, b.y) && close(a.z, b.z);
    };
    for (const bool persistent : {false, true}) for (std::size_t axis = 0; axis < angles.size(); ++axis) {
        auto tilted = entry_inputs(tilted_tables);
        for (auto& p : tilted.map.placements) if (p.type == "Space Station Position") {
            p.orientation_degrees = angles[axis]; p.position->z = whole(23);
        }
        auto station_record = record;
        if (persistent) {
            station_record.station = 35; station_record.station_type = 6;
            station_record.forces.push_back({35, 6, 2, 0, campaign::ForceRole::escort});
        }
        const auto plan = take(campaign::prepare_space_entry(station_record, tilted, 100, 17));
        expect(plan.marker_draws == prepared.marker_draws, "station tilt does not change random marker selection");
        const auto entry = take(campaign::build_space_entry(station_record, tilted, 100, 17));
        const auto station = std::find_if(entry.start.units.begin(), entry.start.units.end(), [&](const auto& u) {
            return u.state.entity_id == entry.conflict.station;
        });
        expect(station != entry.start.units.end(), "tilted station is created");
        if (station == entry.start.units.end()) continue;
        const auto frame = take(sim::math::to_matrix(station->state.rotation, {}));
        expect(near(take(sim::math::transform_vector(frame, {{}, {}, whole(1)})), up[axis])
            && near(take(sim::math::transform_vector(frame, {{}, whole(1), {}})), forward[axis]),
            "station retains authored roll, pitch and yaw in placement order");
        expect(station->state.position.z == whole(40) && station->state.owner == 2 && station->state.garrison_enabled,
            "tilt retains station height, defender ownership and garrison; marker type height is not copied");
        expect(tilted.map.placements[2].orientation_degrees == angles[axis], "station placement leaves source facts immutable");
    }
    for (const bool missing_position : {false, true}) {
        auto absent = input;
        for (auto& p : absent.map.placements) if (p.type == "Space Station Position") {
            if (missing_position) p.position.reset(); else p.orientation_degrees.reset();
        }
        expect(static_cast<bool>(campaign::build_space_entry(record, absent, 100, 17)), "incomplete station pose does not abort entry");
    }
    {
        // WGT-57 (interim): the entry of a destroyed planet builds on the authored map and drops only the planet
        // backdrop (a SpaceProp, so not a unit), whose record the start reports as removed; an intact planet's entry keeps it.
        auto planet_input = input;
        skirmish::MapPlacement planet; planet.record = 20; planet.type = "Pad"; planet.element = "SpaceProp";
        planet.owner_index = 2; planet.position = Vec3{whole(900), {}, {}}; planet.orientation_degrees = Vec3{};
        planet.tactical_super_weapon_target = true; planet.death_by_tsw_replacements = {"Rubble_A", "", "Rubble_B"};
        planet_input.map.placements.push_back(planet);
        const auto intact = take(campaign::build_space_entry(record, planet_input, 100, 17));
        planet_input.map.destroyed_planet_backdrop = true;
        const auto ruined = take(campaign::build_space_entry(record, planet_input, 100, 17));
        const auto dropped = [](const auto& entry) {
            return std::count_if(entry.start.removed.begin(), entry.start.removed.end(), [](const auto& row) {
                return row.record == 20U && row.reason == skirmish::Removal::destroyed_planet; });
        };
        expect(dropped(intact) == 0 && dropped(ruined) == 1, "WGT-57: only a destroyed planet's entry reports the backdrop as removed");
        expect(ruined.start.units.size() == intact.start.units.size(), "WGT-57: the backdrop is no simulation object, so no unit changes");
        // b2: the destroyed planet's remains are presentation props at the backdrop's pose; the intact entry has none.
        expect(intact.start.props.empty() && ruined.start.props.size() == 2 && ruined.start.props[0].type == "Rubble_A"
            && ruined.start.props[1].type == "Rubble_B" && ruined.start.props[0].record == eawr::battle::replacement_prop_record_base
            && ruined.start.props[1].record == eawr::battle::replacement_prop_record_base + 1U
            && ruined.start.props[0].position == *planet.position && ruined.start.props[0].replaces == planet.record,
            "WGT-57: a destroyed planet's replacement props stand at its pose, numbered apart from map records and ships");
        // The props are presentation only: the same entry without any replacement list has the same conflict record (the saved
        // and hashed part), the same units and the same removal; only `props` differs.
        auto bare_input = planet_input;
        for (auto& placement : bare_input.map.placements) if (placement.record == 20U) placement.death_by_tsw_replacements.clear();
        const auto bare = take(campaign::build_space_entry(record, bare_input, 100, 17));
        expect(bare.start.props.empty() && bare.conflict == ruined.conflict && bare.start.units.size() == ruined.start.units.size()
            && bare.start.removed.size() == ruined.start.removed.size(),
            "WGT-57: replacement props do not enter the conflict record or the start's units");
        // Builder determinism (no save or reload happens here): building the same entry twice gives the same removal and props.
        const auto rebuilt = take(campaign::build_space_entry(record, planet_input, 100, 17));
        expect(rebuilt.start.removed.size() == ruined.start.removed.size() && rebuilt.start.props == ruined.start.props
            && rebuilt.start.units.size() == ruined.start.units.size(),
            "WGT-57: building a destroyed-planet entry twice from the same inputs gives the same removal and props");
    }
    for (const auto& orbital_angles : {Vec3{whole(2), {}, whole(30)}, Vec3{{}, whole(11), whole(45)}}) {
        auto tilted = input;
        auto& orbital = tilted.map.placements[5];
        orbital.marker_for.push_back({"Pad", {}});
        orbital.orientation_degrees = orbital_angles;
        const auto orbital_position = *orbital.position;
        auto other = marker(8, "other orbital", 2000); other.marker_for.push_back({"Pad", {}});
        tilted.map.placements.push_back(other);
        const auto plan = take(campaign::prepare_space_entry(record, tilted, 100, 17));
        expect(plan.structure_markers == std::vector<std::pair<sim::EntityId, std::uint32_t>>{{41, 6}},
            "first matching tilted orbital remains selected among candidates");
        const auto entry = take(campaign::build_space_entry(record, tilted, 100, 17));
        const auto force = std::find_if(entry.conflict.forces.begin(), entry.conflict.forces.end(), [](const auto& f) { return f.parent == 41; });
        expect(force != entry.conflict.forces.end(), "tilted orbital is created");
        if (force != entry.conflict.forces.end()) {
            const auto unit = std::find_if(entry.start.units.begin(), entry.start.units.end(), [&](const auto& u) { return u.state.entity_id == force->id; });
            expect(unit != entry.start.units.end(), "tilted orbital enters the scene");
            if (unit != entry.start.units.end()) {
                const auto pose = std::find_if(plan.fixed_poses.begin(), plan.fixed_poses.end(), [&](const auto& p) { return p.first == force->id; });
                expect(pose != plan.fixed_poses.end() && pose->second.orientation_degrees == orbital_angles
                    && unit->state.position == orbital_position, "orbital retains authored position and full facing");
                const auto frame = take(sim::math::to_matrix(unit->state.rotation, {}));
                expect(!near(take(sim::math::transform_vector(frame, {{}, {}, whole(1)})), Vec3{{}, {}, whole(1)}),
                    "orbital construction retains tilt");
            }
        }
    }
    for (const bool missing_position : {false, true}) {
        auto invalid = input;
        if (missing_position) invalid.map.placements[5].position.reset();
        else invalid.map.placements[5].orientation_degrees.reset();
        const auto entry = take(campaign::build_space_entry(record, invalid, 100, 17));
        expect(std::none_of(entry.conflict.forces.begin(), entry.conflict.forces.end(), [](const auto& f) { return f.parent == 41; }),
            "incomplete orbital pose skips the structure without aborting");
    }
    // A tilted force marker is a complete pose, not a missing one: the same forces deploy at the same markers.
    for (const auto* name : {"Attacker Entry Position", "Defending Forces Position"}) {
        for (const auto& angles_xy : {Vec3{whole(2), {}, whole(30)}, Vec3{{}, whole(11), whole(45)}}) {
            auto tilted_force = input;
            for (auto& p : tilted_force.map.placements) if (p.type == name) p.orientation_degrees = angles_xy;
            const auto plan = take(campaign::prepare_space_entry(record, tilted_force, 100, 17));
            expect(plan.conflict == prepared.conflict && plan.marker_draws == prepared.marker_draws
                && plan.placements.size() == prepared.placements.size(),
                "tilted force markers deploy the same forces as level markers");
            bool same_markers = plan.placements.size() == prepared.placements.size();
            for (std::size_t i = 0; same_markers && i < plan.placements.size(); ++i)
                same_markers = plan.placements[i].force == prepared.placements[i].force
                    && plan.placements[i].marker == prepared.placements[i].marker;
            expect(same_markers, "tilted force markers are selected like level markers");
            expect(static_cast<bool>(campaign::build_space_entry(record, tilted_force, 100, 17)), "tilted force marker does not abort entry");
        }
    }
    {
        auto tilted_all = input;
        for (auto& p : tilted_all.map.placements) if (p.type == "Attacker Entry Position" || p.type == "Defending Forces Position")
            p.orientation_degrees = Vec3{whole(2), whole(3), {}};
        const auto plan = take(campaign::prepare_space_entry(record, tilted_all, 100, 17));
        expect(plan.conflict == prepared.conflict && std::any_of(plan.conflict.forces.begin(), plan.conflict.forces.end(), [](const auto& f) {
            return f.role == campaign::ForceRole::deployed; }), "all-tilted attacker and defender markers still deploy both sides");
    }
    // Death Star marker: tilt is kept, a missing or incomplete marker leaves the superweapon at its side's own marker (WGT-20).
    {
        auto tilted_ds = superweapon;
        for (auto& p : tilted_ds.map.placements) if (p.type == "Death_Star_Position") p.orientation_degrees = Vec3{whole(2), whole(5), {}};
        const auto tilted_plan = take(campaign::prepare_space_entry(record, tilted_ds, 100, 17));
        expect(role(tilted_plan, 21) == campaign::ForceRole::deployed && tilted_plan.conflict.superweapon == 21,
            "tilted Death Star marker still deploys the superweapon");
        auto no_ds = flagged; no_ds.types[1].superweapon = true;
        const auto none_plan = take(campaign::prepare_space_entry(record, no_ds, 100, 17));
        const auto placed_at = [](const auto& plan, const sim::EntityId id) {
            return std::find_if(plan.placements.begin(), plan.placements.end(), [id](const auto& p) { return p.force == id; })->marker;
        };
        expect(role(none_plan, 21) == campaign::ForceRole::deployed && none_plan.conflict.superweapon == 21
                && placed_at(none_plan, 21) == placed_at(none_plan, 20),
            "WGT-20: without a Death Star marker the superweapon starts at its side's marker");
        expect(placed_at(tilted_plan, 21) == 99, "WGT-20: a Death Star marker takes the superweapon");
        auto partial_ds = superweapon;
        for (auto& p : partial_ds.map.placements) if (p.type == "Death_Star_Position") p.orientation_degrees.reset();
        const auto partial_plan = take(campaign::prepare_space_entry(record, partial_ds, 100, 17));
        expect(role(partial_plan, 21) == campaign::ForceRole::deployed && placed_at(partial_plan, 21) == placed_at(partial_plan, 20),
            "an incomplete Death Star marker leaves the superweapon at its side's marker");
    }
    for (const auto* name : {"Attacker Entry Position", "Defending Forces Position", "Weapon source"}) {
        auto invalid = input;
        for (auto& p : invalid.map.placements) if (p.type == name) p.position.reset();
        expect(static_cast<bool>(campaign::build_space_entry(record, invalid, 100, 17)),
            "incomplete entry or weapon marker does not abort the battle");
    }
    expect(std::all_of(prepared.placements.begin(), prepared.placements.end(), [](const auto& p) {
        return p.force != 20 && p.force != 22 ? true : p.marker == 4;
    }), "closest attacker marker wins with authored list tie order");
    auto repeat = take(campaign::prepare_space_entry(record, input, 100, 17));
    expect(prepared.conflict == repeat.conflict && prepared.first_free == repeat.first_free, "preparation is deterministic and side-effect free");
    auto remembered = input;
    remembered.map.placements.push_back(marker(8, "Orbital Special Structure Position", 2000));
    remembered.structures.back().remembered_marker = 8;
    expect(take(campaign::prepare_space_entry(record, remembered, 100, 17)).conflict.structure_markers
        == std::vector<std::pair<sim::EntityId, std::uint32_t>>{{41, 8}}, "remembered orbital marker precedes free fallback markers");
    auto unique = input; unique.types[3].unique_space_unit = "ReserveShip";
    const auto shipped = take(campaign::build_space_entry(record, unique, 100, 17));
    const auto passenger = std::find_if(shipped.conflict.forces.begin(), shipped.conflict.forces.end(), [](const auto& f) { return f.id == 24; });
    expect(passenger->carrier >= 100 && passenger->role == campaign::ForceRole::rider,
        "unique passenger ship allocates only its container and preserves the original rider identity");
    const auto passenger_ship = std::find_if(shipped.conflict.forces.begin(), shipped.conflict.forces.end(), [&](const auto& f) { return f.id == passenger->carrier; });
    expect(passenger_ship->role == campaign::ForceRole::escort && passenger_ship->destroy_after_tactical && passenger_ship->parent == 0,
        "unique passenger ship keeps a temporary role without claiming a persistent fleet member");
    auto nested = input;
    tt::CarriedObject member; member.entity_id = 25; member.type_id = skirmish::type_id("Commander"); member.generic_hero = true;
    nested.riders.front().members = {member};
    campaign::ConflictForce member_force{25, 4, 1, 10}; member_force.carrier = 24; member_force.tactical_type = member.type_id;
    nested.riders.front().member_forces = {member_force};
    const auto tree = take(campaign::build_space_entry(record, nested, 100, 17));
    const auto carrier = std::find_if(tree.start.units.begin(), tree.start.units.end(), [](const auto& u) { return u.state.entity_id == 20; });
    expect(carrier->state.contained.front().members.front().entity_id == 25
        && carrier->state.contained.front().members.front().parent == 24,
        "nested passengers retain their identities and immediate parent");
    auto empty = input; empty.riders.clear();
    const auto empty_plan = take(campaign::prepare_space_entry(record, empty, 100, 17));
    expect(std::find_if(empty_plan.conflict.forces.begin(), empty_plan.conflict.forces.end(), [](const auto& f) { return f.id == 23; })->role
        == campaign::ForceRole::retained, "empty transport is retained without a tactical object or reserve");
    auto barred = input; barred.types[1].space_allowed = false;
    const auto barred_plan = take(campaign::prepare_space_entry(record, barred, 100, 17));
    expect(std::find_if(barred_plan.conflict.forces.begin(), barred_plan.conflict.forces.end(), [](const auto& f) { return f.id == 21; })->role
        == campaign::ForceRole::retained, "units barred from space do not enter the reserve pool");
    input.map.placements.erase(input.map.placements.begin() + 4);
    expect(take(campaign::prepare_space_entry(record, input, 100, 17)).marker_draws == 0, "single station marker consumes no draw");
    auto missing = input; std::erase_if(missing.map.placements, [](const auto& p) { return p.type == "Attacker Entry Position"; });
    const auto no_attack = take(campaign::build_space_entry(record, missing, 100, 17));
    expect(std::none_of(no_attack.start.units.begin(), no_attack.start.units.end(), [](const auto& u) { return u.state.owner == 1; })
        && std::none_of(no_attack.start.markers.begin(), no_attack.start.markers.end(), [](const auto& m) { return m.player == 1; }),
        "WGT-52: absent attacker markers skip initial objects and their facing update");
    {
        // An attacker marker whose distance to the first defender cannot be computed is skipped; entry is refused
        // only when no attacker marker has a computable distance (never a silent retain of the whole side).
        const auto huge = Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
        auto far_one = input;
        for (auto& p : far_one.map.placements) if (p.record == 1) p.position = sim::math::Vec3{Fixed::from_raw(-huge.raw()), {}, {}};
        const auto far_plan = take(campaign::prepare_space_entry(record, far_one, 100, 17));
        expect(std::any_of(far_plan.placements.begin(), far_plan.placements.end(), [](const auto& p) { return p.marker == 4; })
            && std::none_of(far_plan.placements.begin(), far_plan.placements.end(), [](const auto& p) { return p.marker == 1; }),
            "an attacker marker with an overflowing distance is skipped in favour of a computable one");
        auto far_all = far_one;
        for (auto& p : far_all.map.placements) if (p.record == 4) p.position = sim::math::Vec3{Fixed::from_raw(-huge.raw()), {}, {}};
        expect(!campaign::prepare_space_entry(record, far_all, 100, 17),
            "no computable attacker distance refuses entry instead of silently retaining the invaders");
    }
    auto no_defender = input;
    std::erase_if(no_defender.map.placements, [](const auto& p) { return p.type == "Defending Forces Position"; });
    const auto no_defence = take(campaign::prepare_space_entry(record, no_defender, 100, 17));
    expect(std::none_of(no_defence.placements.begin(), no_defence.placements.end(), [](const auto& p) { return p.force == 30; })
        && std::all_of(no_defence.placements.begin(), no_defence.placements.end(), [](const auto& p) {
            return p.force != 20 && p.force != 22 ? true : p.marker == 1;
        }) && std::count_if(no_defence.map.placements.begin(), no_defence.map.placements.end(), [](const auto& p) {
            return p.type == "Attacker Entry Position" && (p.record == 1 || p.record == 4);
        }) == 2,
        "WGT-53: absent defenders skip their fleet and preserve the whole authored attacker sequence");
    auto no_station = input;
    std::erase_if(no_station.map.placements, [](const auto& p) { return p.type == "Space Station Position"; });
    const auto station_skip = take(campaign::build_space_entry(record, no_station, 100, 17));
    expect(station_skip.conflict.station == 0 && take(campaign::prepare_space_entry(record, no_station, 100, 17)).marker_draws == 0,
        "WGT-52: absent station markers skip the station without a random draw");
    auto no_source = input;
    std::erase_if(no_source.map.placements, [](const auto& p) { return p.special_weapon_source; });
    const auto origin = take(campaign::prepare_space_entry(record, no_source, 100, 17));
    expect(std::any_of(origin.fixed_poses.begin(), origin.fixed_poses.end(), [](const auto& p) {
        return p.second.type == "campaign weapon source" && p.second.position == sim::math::Vec3{}
            && p.second.orientation_degrees == sim::math::Vec3{};
    }), "WGT-54: an eligible planetary weapon without a source uses zero position and facing");
    auto wrong = record; wrong.forces[0].type = 999;
    expect(!campaign::prepare_space_entry(wrong, input, 100, 17), "unbound GC type refuses rather than treating numeric IDs as tactical IDs");
    auto no_orbit = input; std::erase_if(no_orbit.map.placements, [](const auto& p) { return p.type == "Orbital Special Structure Position"; });
    auto skipped = take(campaign::prepare_space_entry(record, no_orbit, 100, 17));
    expect(std::none_of(skipped.conflict.forces.begin(), skipped.conflict.forces.end(), [](const auto& f) { return f.type == 5; }),
        "WGT-11 structure gate includes planetary weapons");
}

void controller_entry_contracts() {
    auto tables = tables_for_entry();
    tables.campaign_scene = true;
    units::NamedConstant credit_cap; credit_cap.tag = "Credit_Cap_Per_Planet"; credit_cap.value = whole(10000);
    tables.constants.scalars.push_back(credit_cap);
    auto input = entry_inputs(tables);
    for (auto& faction : input.map.factions) faction.space_unit_cap = 3;
    input.types[0].escorts.clear();
    input.sides[0].cap = whole(3);
    input.sides[1].human = true;
    input.riders.front().transport = 23;
    for (auto& type : tables.units) {
        if (type.id == "Ship") type.production.population_value = 1;
        if (type.id == "ReserveShip") type.production.population_value = 2;
    }
    campaign::ConflictRecord record;
    record.id = 90; record.planet = 2; record.invader = 1; record.defender = 2;
    record.map_identity = input.map.map; record.station_level = 1;
    record.forces = {{20, 1, 1, 10}, {21, 1, 1, 10}, {22, 2, 1, 10}, {23, 3, 1, 10}, {30, 1, 2, 12}};
    campaign::SpaceRuleInputs rules;
    rules.players = {{1,whole(100),0,5,1,{},false,{}},{2,whole(100),0,5,1,{},false,{}}};
    auto baseline = take(campaign::build_space_entry(record, input, 100, 17));
    check(campaign::apply_space_rules(baseline, input.map, rules));
    expect(std::any_of(baseline.conflict.forces.begin(), baseline.conflict.forces.end(), [](const auto& force) {
        return force.role == campaign::ForceRole::reinforcement;
    }), "controller entry fixture includes over-cap reserves");
    for (const auto humans : {2U, 3U, 4U}) {
        auto controlled = record;
        controlled.tactical.controllers.emplace();
        for (const auto player : {1U, 2U}) {
            controlled.tactical.controllers->factions.push_back({player, tt::FactionController::humans});
            for (std::uint32_t seat = 1; seat <= humans; ++seat)
                controlled.tactical.controllers->seats.push_back({{(player - 1) * humans + seat}, player, sim::SeatKind::human, true});
        }
        auto entry = take(campaign::build_space_entry(controlled, input, 100, 17));
        expect(!entry.start.setup.controllers && !entry.start.setup.campaign,
            "scene preparation defers controller policy until loaded campaign rules are bound");
        check(campaign::apply_space_rules(entry, input.map, rules));
        expect(entry.conflict.forces == baseline.conflict.forces
            && entry.start.setup.campaign->reserves == baseline.start.setup.campaign->reserves,
            "co-op changes neither over-cap selection nor transport/hero/reserve identity");
        for (const auto& unit : entry.start.setup.units) {
            if (unit.owner != 1 && unit.owner != 2) continue;
            const auto view = std::find_if(entry.start.units.begin(), entry.start.units.end(), [&](const auto& row) {
                return row.state.entity_id == unit.entity_id;
            });
            expect(view != entry.start.units.end() && view->state == unit,
                "final remapped scene and replay setup publish the same controllers");
            if (unit.type_id == skirmish::type_id("Pad") || unit.entity_id == entry.conflict.station)
                expect(unit.control == tt::UnitControl::shared_structure && unit.controller_seat.value == 0,
                    "data-defined orbital building and station stay shared");
            if (unit.control == tt::UnitControl::mobile)
                expect(unit.controller_seat.value != 0, "every deployed mobile root and member has a controller");
        }
        entry.conflict.tactical.controllers.reset();
        for (auto& unit : entry.conflict.tactical.units) { unit.control = tt::UnitControl::none; unit.controller_seat = {}; }
        expect(entry.conflict.tactical == baseline.conflict.tactical,
            "removing temporary controller metadata yields byte-identical campaign entry state");
    }
}

// WGT-84, WBP-18/19/27/32 (#12262): what a space battle finishes on a build pad is a record of the planet, and the pad at that
// place shows it again in the next battle there. The pad looks up its own X and Y; no other pad is tried and no owner changes.
struct PadScene {
    units::UnitTables tables;
    campaign::SpaceEntryInputs input;
    campaign::ConflictRecord record;
    campaign::SpaceRuleInputs rules;
    tt::TypeId satellite{skirmish::type_id("Satellite")}, site{skirmish::type_id("SatelliteSite")}, pad{skirmish::type_id("Pad")};
    tt::TypeId mine{skirmish::type_id("Mine")}, mine_site{skirmish::type_id("MineSite")};

    // `sideways`: the pads' attachment lies beside their own place, not only above it.
    explicit PadScene(const bool sideways = false) {
        tables = tables_for_entry();
        tables.campaign_scene = true;
        tables.ai_credit_multiplier = whole(1); tables.pad_ai_build_multiplier = whole(1);
        units::NamedConstant credit_cap; credit_cap.tag = "Credit_Cap_Per_Planet"; credit_cap.value = whole(10000);
        tables.constants.scalars.push_back(credit_cap);
        auto& pad_type = type("Pad");
        pad_type.production.buildable_campaign = {{"Rebel", {"SatelliteSite", "MineSite"}}, {"Empire", {"SatelliteSite", "MineSite"}}};
        pad_type.build_attachment.position = sideways ? Vec3{whole(3), whole(5), whole(7)} : Vec3{{}, {}, whole(7)};
        units::UnitType building; building.id = "SatelliteSite"; building.kind = units::UnitKind::station; building.hull = whole(100);
        building.under_construction = true; building.constructed_type = "Satellite";
        building.production.build_time_seconds = whole(1); building.production.build_cost_campaign = whole(10);
        units::UnitType finished; finished.id = "Satellite"; finished.kind = units::UnitKind::station; finished.hull = whole(80);
        finished.tactical_sale = true;
        tables.units.push_back(building); tables.units.push_back(finished);
        building.id = "MineSite"; building.constructed_type = "Mine"; finished.id = "Mine";
        tables.units.push_back(building); tables.units.push_back(finished);
        input = entry_inputs(tables);
        for (auto& faction : input.map.factions) faction.space_unit_cap = 9;
        input.riders.clear(); input.types[0].escorts.clear(); input.structures.clear();
        for (auto& side : input.sides) side.cap = whole(9);
        place(8, 3000, 0); place(9, 500, 0); place(10, 1000, 1); // the first is out of everybody's reach
        record.id = 90; record.planet = 2; record.invader = 1; record.defender = 2;
        record.map_identity = input.map.map; record.station_level = 1;
        record.forces = {{20, 1, 1, 10}, {30, 1, 2, 12}};
        rules.players = {{1, whole(100), 0, 5, 1, {}, false, {}}, {2, whole(100), 0, 5, 1, {}, false, {}}};
    }
    PadScene(const PadScene& other) : tables(other.tables), input(other.input), record(other.record), rules(other.rules) {
        input.map.tables = &tables;
    }
    PadScene& operator=(const PadScene&) = delete;

    units::UnitType& type(const std::string_view name) {
        return *std::find_if(tables.units.begin(), tables.units.end(), [&](const auto& row) { return row.id == name; });
    }
    void place(const std::uint32_t ordinal, const std::int64_t x, const std::int8_t level) {
        skirmish::MapPlacement row; row.record = ordinal; row.type = "Pad"; row.element = "SpaceStructure"; row.owner_index = 2;
        row.position = Vec3{whole(x), {}, {}}; row.orientation_degrees = Vec3{{}, {}, whole(90)}; row.enable_at_level = level;
        input.map.placements.push_back(row);
    }
    [[nodiscard]] campaign::ConflictEntry enter(const std::vector<gc::TacticalBuiltStructure>& rows, const campaign::ConflictRecord& conflict,
        const sim::EntityId first_free = 100, const std::uint64_t session_seed = 17) const {
        auto scene = input; scene.built_structures = rows;
        auto entry = take(campaign::build_space_entry(conflict, scene, first_free, session_seed));
        check(campaign::apply_space_rules(entry, input.map, rules));
        return entry;
    }
    [[nodiscard]] campaign::ConflictEntry enter(const std::vector<gc::TacticalBuiltStructure>& rows) const { return enter(rows, record); }
    [[nodiscard]] core::Result<tt::TacticalContent> content(const tt::TacticalSetup& setup) const {
        auto bound = campaign::space_entry_content(setup, input.map);
        if (!bound) return bound;
        if (auto ruled = campaign::bind_space_rules(setup, input.map, bound.value()); !ruled)
            return core::Result<tt::TacticalContent>::failure(ruled.error());
        return bound;
    }
    [[nodiscard]] std::vector<tt::UnitState> pads(const tt::TacticalSetup& setup) const { return of(setup, pad); }
    [[nodiscard]] std::vector<tt::UnitState> satellites(const tt::TacticalSetup& setup) const { return of(setup, satellite); }
    [[nodiscard]] campaign::TacticalBuiltChanges changes(const tt::TacticalSession& battle, const std::span<const tt::StandingPadChild> before,
        const std::span<const std::pair<sim::EntityId, sim::tactical::PlayerId>> gone) const {
        return campaign::tactical_built_changes(tables, input.map.placements, battle, before, gone);
    }

private:
    [[nodiscard]] static std::vector<tt::UnitState> of(const tt::TacticalSetup& setup, const tt::TypeId wanted) {
        std::vector<tt::UnitState> rows;
        for (const auto& unit : setup.units) if (unit.type_id == wanted) rows.push_back(unit);
        return rows;
    }
};

const tt::UnitState* live_unit(const std::vector<tt::UnitState>& units, const sim::EntityId id) {
    const auto found = std::find_if(units.begin(), units.end(), [&](const auto& unit) { return unit.entity_id == id; });
    return found == units.end() ? nullptr : &*found;
}

// A galaxy that keeps planet records: two human sides whose fleets orbit the first planet, and a neutral player.
gc::GalacticSetup pad_galaxy() {
    auto setup = gc::synthetic_galaxy({7, 2, 2, 1, 1, false});
    for (auto& fleet : setup.fleets) fleet.orbit = setup.planets.front().id;
    setup.players.push_back({3, 3, 0});
    setup.control.emplace(); auto& control = *setup.control;
    control.change_seconds = whole(7); control.max_ground_forces = 10;
    for (const auto& player : setup.players) {
        control.players.push_back({player.player_id, player.player_id == 3, player.player_id != 3, player.faction_id});
        for (const auto& other : setup.players)
            control.relations.push_back({player.player_id, other.player_id, player.player_id == other.player_id});
    }
    for (const auto& fleet : setup.fleets) for (const auto& member : fleet.members)
        if (std::none_of(control.types.begin(), control.types.end(), [&](const auto& row) { return row.type == member.type; }))
            control.types.push_back({member.type, 1, false, false});
    for (const auto& route : setup.routes) control.routes.push_back({route.id, whole(1)});
    for (const auto& planet : setup.planets) {
        gc::ControlPlanet row; row.planet = planet.id; row.type = planet.id + 100;
        row.ground_base = {planet.owner, 1}; row.special_control = {whole(1)};
        control.planets.push_back(std::move(row));
    }
    return setup;
}

// The planet's records beside a battle, written step by step as the campaign does it.
struct PadRecords {
    const PadScene& scene;
    gc::GalacticSession galaxy{take(gc::GalacticSession::create(pad_galaxy()))};
    gc::PlanetId planet{galaxy.snapshot()->control()->planets.front().planet};
    std::vector<std::string> hashes;

    explicit PadRecords(const PadScene& value, const std::vector<gc::TacticalBuiltStructure>& known = {}) : scene(value) {
        for (const auto& row : known) check(galaxy.add_tactical_built_structure(planet, row, row.owner));
    }
    [[nodiscard]] std::vector<gc::TacticalBuiltStructure> rows() const { return galaxy.snapshot()->control()->planets.front().built_structures; }
    void write(const tt::TacticalSession& battle, const std::vector<tt::StandingPadChild>& before,
        const std::vector<std::pair<sim::EntityId, sim::tactical::PlayerId>>& gone) {
        const auto changes = scene.changes(battle, before, gone);
        for (const auto& row : changes.removed) check(galaxy.remove_tactical_built_structure(planet, row.type, row.position));
        for (const auto& row : changes.built) check(galaxy.add_tactical_built_structure(planet, row, row.owner));
    }
    void step(tt::TacticalSession& battle, const sim::PartitionExecutor& executor) {
        const auto before = battle.pad_children();
        const auto ticked = take(battle.step(executor));
        write(battle, before, ticked.deaths);
        hashes.push_back(ticked.state_hash.get());
    }
};

// WGT-84: every order of finishing, selling, killing and despawning on one pad. A place holds one record; while it does, a new
// child gets none. A sale and a death remove the record of the child's type at that place; a despawn removes nothing.
// A: a satellite is finished; B: a mine; s: sold; k: killed; d: despawned by a script; c: the battle is saved and loaded;
// p: the pad is killed; q: the pad is despawned; z: the child is sold and its pad despawned in one step.
void pad_child_order_contracts() {
    const PadScene scene;
    const auto fresh = scene.enter({});
    const auto fresh_pads = scene.pads(fresh.conflict.tactical);
    const auto place = take(tt::pad_attachment_position(*fresh.content.economy.pads.point(scene.pad), fresh_pads[2].position, fresh_pads[2].rotation));
    const gc::TacticalBuiltStructure attackers{scene.satellite, place, 0, 1}, defenders{scene.satellite, place, 0, 2};
    struct Case { std::string_view name; std::vector<gc::TacticalBuiltStructure> known; std::string_view order; std::vector<std::pair<tt::TypeId, std::uint32_t>> left; };
    const auto A = scene.satellite, B = scene.mine;
    const std::vector<Case> cases{
        {"finished and kept", {}, "A", {{A, 2}}},
        {"finished, then despawned", {}, "Ad", {{A, 2}}},
        {"finished, saved, then despawned", {}, "Acd", {{A, 2}}},
        {"finished, then sold", {}, "As", {}},
        {"finished, then killed", {}, "Ak", {}},
        {"finished, sold, finished", {}, "AsB", {{B, 2}}},
        {"finished, killed, finished", {}, "AkB", {{B, 2}}},
        {"finished, despawned, finished", {}, "AdB", {{A, 2}}},
        {"finished, despawned, saved, finished", {}, "AdcB", {{A, 2}}},
        {"a refused child of another type is sold", {}, "AdBs", {{A, 2}}},
        {"a refused child of another type is killed", {}, "AdBk", {{A, 2}}},
        {"a refused child of the same type is killed", {}, "AdAk", {}},
        {"a refused child of the same type is sold, then a mine", {}, "AdAsB", {{B, 2}}},
        {"sold, then the next one is despawned and replaced", {}, "AsBdA", {{B, 2}}},
        {"the pad dies with its child", {}, "Ap", {}},
        {"the pad is despawned with its child", {}, "Aq", {{A, 2}}},
        {"sold in the step that despawns the pad", {}, "Az", {}},
        {"the defender replaces the attacker's despawned satellite", {attackers}, "dB", {{A, 1}}},
        {"the attacker's restored satellite is killed", {attackers}, "k", {}},
        {"the attacker's restored satellite is killed and replaced", {attackers}, "kB", {{B, 2}}},
        {"the restored satellite is saved with the battle, then despawned", {attackers}, "cd", {{A, 1}}},
        {"the pad of a restored satellite dies", {attackers}, "p", {}},
        {"a restored satellite is sold and replaced twice", {defenders}, "sBdA", {{B, 2}}},
        {"another type's record at the place", {{B, place, 0, 1}}, "dA", {{B, 1}}},
    };
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (const auto& row : cases) {
            const std::string name(row.name);
            PadRecords records(scene, row.known);
            const auto entry = scene.enter(records.rows());
            const auto& setup = entry.conflict.tactical;
            const auto pad = scene.pads(setup)[2].entity_id; // beside the defender's ship
            std::optional<tt::TacticalSession> battle(take(tt::TacticalSession::create(setup, entry.content)));
            std::uint64_t sequence{};
            const auto order = [&](const std::uint32_t player, const sim::EntityId unit, tt::CommandPayload payload) {
                check(battle->submit({{battle->completed_tick(), player, ++sequence}, {unit}, std::move(payload)}));
            };
            const auto child = [&] { const auto at = battle->pads().find(pad); return at == battle->pads().end() ? sim::EntityId{} : at->second.constructed; };
            for (const char act : row.order) {
                if (act == 'A' || act == 'B') {
                    const auto held = [&] { const auto unit = battle->unit_state(pad); return unit && unit->owner == 2; };
                    for (int tick = 0; tick < 200 && !held(); ++tick) records.step(*battle, executor);
                    expect(held(), name + ": the defender holds the pad");
                    const auto known = records.rows();
                    order(2, pad, tt::PadBuildPayload{act == 'A' ? scene.site : scene.mine_site});
                    records.step(*battle, executor);
                    expect(records.rows() == known && !child(), name + ": a construction under way writes nothing");
                    for (int tick = 0; tick < 60 && !child(); ++tick) records.step(*battle, executor);
                    expect(child() != 0 && battle->unit_state(child())->type_id == (act == 'A' ? A : B), name + ": the construction is finished");
                    if (!child()) return;
                } else if (act == 'c') {
                    const checkpoint::TacticalSessionFactory factory = [&](const tt::TacticalReplay& recorded) {
                        auto content = scene.content(recorded.setup);
                        if (!content) return core::Result<tt::TacticalSession>::failure(content.error());
                        return tt::TacticalSession::from_replay(recorded, content.value());
                    };
                    const auto identity = checkpoint::tactical_identities(setup.content_identity);
                    const auto saved = take(checkpoint::save_tactical_checkpoint(*battle, {}, checkpoint::default_seats(setup), identity));
                    battle.emplace(std::move(take(checkpoint::load_tactical_checkpoint(saved, identity, factory, executor)).session));
                } else {
                    const auto target = act == 'p' || act == 'q' ? pad : child();
                    const auto owner = battle->unit_state(target)->owner;
                    const auto standing = child();
                    if (act == 'z') { order(owner, target, tt::PadSellPayload{}); order(2, pad, tt::ScriptDespawnPayload{}); }
                    else if (act == 's') order(owner, target, tt::PadSellPayload{});
                    else if (act == 'd' || act == 'q') order(2, target, tt::ScriptDespawnPayload{});
                    else order(owner == 1 ? 2 : 1, target, tt::DamagePayload{whole(100000)});
                    for (int tick = 0; tick < 3; ++tick) records.step(*battle, executor);
                    expect(!battle->unit_state(target) && !battle->unit_state(standing), name + ": the child is gone");
                }
            }
            std::vector<std::pair<tt::TypeId, std::uint32_t>> left;
            for (const auto& kept : records.rows()) left.emplace_back(kept.type, kept.owner);
            expect(left == row.left, name + ": the planet's records");
            // The next battle there shows exactly what the records say.
            const auto next = scene.enter(records.rows());
            const auto again = take(tt::TacticalSession::create(next.conflict.tactical, next.content));
            const auto shown = again.pad_children();
            expect(shown.size() == left.size() && (left.empty() || (shown.front().child.type_id == left.front().first && shown.front().child.owner == left.front().second)),
                name + ": the next battle shows that record and nothing else");
            hashes.insert(hashes.end(), records.hashes.begin(), records.hashes.end());
        }
        if (reference.empty()) reference = hashes; else expect(reference == hashes, "the orders on one pad agree on 1/2/4/8 workers");
    }
}

// The scripted side of a scene: every pad runs `lua`.
std::pair<script::foc::AiSetup, std::map<std::string, std::string>> pad_scripts(const PadScene& scene, const tt::TacticalSetup& battle, const std::string& lua) {
    namespace foc = script::foc;
    foc::AiSetup setup;
    setup.seed = battle.seed;
    for (const auto& player : battle.players) {
        const auto faction = std::find_if(scene.input.map.factions.begin(), scene.input.map.factions.end(),
            [&](const auto& row) { return skirmish::faction_id(row.name) == player.faction_id; });
        setup.players.push_back({player.player_id, faction->name, faction->neutral, false, {}});
    }
    for (const auto& type : scene.tables.units) {
        foc::AiType row; row.type_id = skirmish::type_id(type.id); row.name = core::to_upper(type.id);
        if (type.id == "Pad") row.lua_script = "OBJ_PAD";
        setup.content.types.push_back(std::move(row));
    }
    std::map<std::string, std::string> modules;
    for (const auto& path : foc::required_modules(setup)) modules.insert_or_assign(path, "");
    for (auto list : {foc::plan_library_modules(), foc::selected_plans()}) for (const auto& path : list) modules.insert_or_assign(path, "");
    modules["Data/Scripts/Library/PGAICommands.lua"] = "function Base_Definitions() EnemyContrastTypes={}; FriendlyContrastTypes={} end";
    modules["Data/Scripts/GameObject/OBJ_PAD.lua"] = lua;
    return {std::move(setup), std::move(modules)};
}

// Battle one through a GameSession whose pad script takes the attacker's satellite away, with a campaign save between finishing
// and despawning; then a save after the battle, and battle two from the loaded campaign's records.
void pad_child_campaign_contracts() {
    namespace foc = script::foc;
    PadScene scene;
    auto setup = pad_galaxy();
    // Every campaign has accounts; the battle's credits go back to them.
    setup.player_economy.emplace();
    for (const auto& player : setup.players) setup.player_economy->players.push_back({player.player_id, whole(100), whole(10000), 0, 5});
    for (const auto& fleet : setup.fleets) for (const auto& member : fleet.members)
        if (std::none_of(scene.input.types.begin(), scene.input.types.end(), [&](const auto& row) { return row.galactic == member.type; })) {
            auto bound = scene.input.types.front(); bound.galactic = member.type;
            scene.input.types.push_back(bound);
        }
    campaign::ConflictRecord record;
    record.id = take(gc::GalacticSession::create(setup)).next_entity_id();
    record.planet = setup.planets.front().id; record.invader = 1; record.defender = 2;
    record.map_identity = scene.input.map.map; record.station_level = 1;
    record.tactical.content_identity = setup.content_identity; record.tactical.first_free_entity_id = record.id + 1;
    for (const auto& fleet : setup.fleets) record.forces.push_back({fleet.members.front().id, fleet.members.front().type, fleet.owner, fleet.id});
    std::sort(record.forces.begin(), record.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    for (const auto& seat : setup.seats) record.seats.push_back({seat.seat_id, seat.player});
    // It counts from the start of the construction, so the satellite stands for some time before it goes.
    const std::string lua = "function Base_Definitions() ServiceRate=0; LastService=0; waited=0 end\n"
        "function main()\n  while true do\n    if waited >= 0 then\n      local child = Object.Get_Build_Pad_Contents()\n"
        "      if child ~= nil then waited = waited + 1 end\n"
        "      if waited > 90 then\n        waited = -1\n"
        "        if child.Get_Owner().Get_Faction_Name() == \"REBEL\" then child.Despawn() end\n      end\n"
        "    end\n    coroutine.yield(true)\n  end\nend\n";
    const auto configure = [&](campaign::GameSession& game) {
        campaign::GameSession::ConflictLayerServices services;
        const auto bind = std::make_shared<campaign::GameSession::ChildConfigurator>();
        services.admission = [](const auto&, const auto&, auto) { return core::Result<std::optional<campaign::RecordedAdmission>>::success({}); };
        services.content = [&scene](const auto& conflict) { return scene.content(conflict.tactical); };
        // The entry draws from the campaign's own seed, as the live campaign's does: the battle's scripts are built with it, and
        // a load builds them again from the seed the campaign gave the battle.
        services.entry = [&scene, seed = setup.seed](const auto& conflict, const auto& snapshot, auto next) {
            const auto planet = std::find_if(snapshot.control()->planets.begin(), snapshot.control()->planets.end(),
                [&](const auto& row) { return row.planet == conflict.planet; });
            auto built = scene.enter(planet->built_structures, conflict, next, seed);
            return core::Result<campaign::ResolvedConflictEntry>::success({built.conflict, built.content});
        };
        services.built = [&scene](const auto&, const auto& battle, const auto before, const auto gone) {
            return core::Result<campaign::TacticalBuiltChanges>::success(scene.changes(battle, before, gone));
        };
        services.scripts = [&scene, &lua, bind](const auto& conflict) {
            const auto [ai, modules] = pad_scripts(scene, conflict.tactical, lua);
            auto prepared = foc::prepare_session(ai, modules);
            if (!prepared) return core::Result<script::authoritative::ScriptScheduler>::failure(prepared.error());
            *bind = std::move(prepared.value().bind);
            return core::Result<script::authoritative::ScriptScheduler>::success(std::move(prepared.value().scripts));
        };
        services.configure = [bind](script::authoritative::ScriptedTacticalSession& child) { return (*bind)(child); };
        return game.install_conflict_layer(campaign::BattleLayer::space, std::move(services));
    };
    const auto identities = checkpoint::game_identities(setup);
    checkpoint::GameLoadOptions options;
    options.content = [&](const auto& conflict) { return scene.content(conflict.tactical); };
    options.configure_session = configure;
    const auto rows = [](const campaign::GameSession& owner) { return owner.galaxy().snapshot()->control()->planets.front().built_structures; };
    std::string reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const platform::ThreadWorkerAdapter executor(workers);
        auto game = take(campaign::GameSession::create(setup));
        check(configure(game));
        check(game.queue_conflict(record, {campaign::ConflictRoute::tactical, false}));
        for (int tick = 0; tick < 4 && !game.battle(); ++tick) (void)take(game.step(executor));
        expect(game.battle() && game.conflict(), "the campaign enters its first battle at the planet");
        if (!game.battle()) return;
        const auto first = game.conflict()->tactical;
        const auto pads = scene.pads(first);
        const auto owner_of = [&](const sim::EntityId id) { const auto unit = game.battle()->unit_state(id); return unit ? unit->owner : 0U; };
        for (int tick = 0; tick < 200 && (owner_of(pads[1].entity_id) != 1 || owner_of(pads[2].entity_id) != 2); ++tick) (void)take(game.step(executor));
        std::map<std::uint32_t, std::uint64_t> sequences;
        std::vector<campaign::GameSession*> owners{&game};
        const auto order = [&](const std::uint32_t player, std::vector<sim::EntityId> units, tt::CommandPayload payload) {
            const tt::PlayerCommand command{{0, player, ++sequences[player]}, std::move(units), std::move(payload)};
            for (auto* owner : owners)
                check(owner->submit({{owner->completed_tick(), {player}, sequences[player]}, gc::TacticalLayerCommand{owner->conflict()->id,
                    tt::command_body_opcode(command), take(tt::encode_command_body(command, first))}}));
        };
        const auto on = [](const campaign::GameSession& owner, const tt::UnitState& pad) { return owner.battle()->pads().at(pad.entity_id).constructed; };
        order(1, {pads[1].entity_id}, tt::PadBuildPayload{scene.site});
        order(2, {pads[2].entity_id}, tt::PadBuildPayload{scene.site});
        for (int tick = 0; tick < 60 && !(on(game, pads[1]) && on(game, pads[2])); ++tick) (void)take(game.step(executor));
        expect(on(game, pads[1]) && on(game, pads[2]), "both sides finish a satellite in the campaign's battle");
        if (!on(game, pads[1]) || !on(game, pads[2])) return;
        std::vector<gc::TacticalBuiltStructure> expected;
        std::vector<sim::EntityId> children{on(game, pads[1]), on(game, pads[2])};
        std::sort(children.begin(), children.end());
        for (const auto id : children) {
            const auto child = *game.battle()->unit_state(id);
            expected.push_back({scene.satellite, child.position, child.owner == 2 ? 1U : 0U, child.owner});
        }
        expect(rows(game) == expected, "a satellite is on the planet's record from the moment it is finished, with place, enable level and owner");
        // Saved between finishing and despawning; the loaded campaign goes on beside the first one.
        auto loaded = take(checkpoint::load_game_checkpoint(take(checkpoint::save_game_checkpoint(game, identities)), identities, options, executor));
        expect(loaded.session.battle() && rows(loaded.session) == expected && loaded.session.state_sha256() == game.state_sha256(),
            "a campaign saved inside the battle keeps the records");
        owners.push_back(&loaded.session);
        const auto step_both = [&] {
            const auto one = take(game.step(executor)).state_hash.get();
            expect(take(loaded.session.step(executor)).state_hash.get() == one, "the loaded battle goes on the same way");
        };
        for (int tick = 0; tick < 200 && on(game, pads[1]); ++tick) step_both();
        expect(!on(game, pads[1]) && on(game, pads[2]) && rows(game) == expected && rows(loaded.session) == expected,
            "the script's despawn leaves the attacker's record, also after the load");
        // The defender sells and builds a mine: that place's record goes and comes.
        order(2, {on(game, pads[2])}, tt::PadSellPayload{});
        for (int tick = 0; tick < 3; ++tick) step_both();
        std::erase_if(expected, [](const auto& row) { return row.owner == 2; });
        expect(!on(game, pads[2]) && rows(game) == expected && rows(loaded.session) == expected, "a sale removes the record at once");
        order(2, {pads[2].entity_id}, tt::PadBuildPayload{scene.mine_site});
        for (int tick = 0; tick < 60 && !on(game, pads[2]); ++tick) step_both();
        expect(on(game, pads[2]) != 0, "the defender's mine is finished");
        if (!on(game, pads[2])) return;
        expected.push_back({scene.mine, game.battle()->unit_state(on(game, pads[2]))->position, 1, 2});
        expect(rows(game) == expected, "the next child of an empty place is recorded");
        order(2, {}, tt::QuitPayload{});
        for (int tick = 0; tick < 10 && game.battle(); ++tick) step_both();
        expect(!game.battle() && !loaded.session.battle(), "the campaign's first battle returns");
        expect(rows(game) == expected && rows(loaded.session) == expected, "an ordinary space return keeps the rows of both sides, whoever won");
        // A recording repeats the battle and must not write the records a second time.
        const auto recording = game.recording();
        auto replay = take(campaign::GameSession::from_recording(recording, options.content, {}, campaign::ScriptRequirement::required, configure));
        while (replay.completed_tick() < recording.commands.final_tick_count) (void)take(replay.step(executor));
        expect(rows(replay) == expected && replay.state_sha256() == game.state_sha256(), "the campaign's replay ends with the same records");
        const auto after = take(checkpoint::load_game_checkpoint(take(checkpoint::save_game_checkpoint(game, identities)), identities, options, executor));
        expect(rows(after.session) == expected && after.session.galaxy().state_sha256() == game.galaxy().state_sha256(),
            "the planet's records survive a campaign save and load");
        const auto second = scene.enter(rows(after.session));
        const auto stood = scene.pads(second.conflict.tactical);
        const auto battle = take(tt::TacticalSession::create(second.conflict.tactical, second.content));
        const auto shown = battle.pad_children();
        expect(shown.size() == 2 && shown[0].pad == stood[1].entity_id && shown[0].child.type_id == scene.satellite && shown[0].child.owner == 1
            && shown[1].pad == stood[2].entity_id && shown[1].child.type_id == scene.mine && shown[1].child.owner == 2,
            "the battle after the load shows the attacker's satellite again and the defender's mine, each on its pad");
        if (reference.empty()) reference = game.galaxy().state_sha256();
        else expect(reference == game.galaxy().state_sha256(), "the campaign's records agree on 1/2/4/8 workers");
    }
}

// WBP-42: the pad's own script reads the restored child at its first question. It keeps the defender's and removes the attacker's.
void pad_child_script_contracts(const PadScene& scene, const std::vector<gc::TacticalBuiltStructure>& rows) {
    namespace foc = script::foc;
    const auto entry = scene.enter(rows);
    const auto [setup, modules] = pad_scripts(scene, entry.conflict.tactical,
        "function Base_Definitions() ServiceRate=0; LastService=0; asked=false end\n"
        "function main()\n  while true do\n    if not asked then\n      asked = true\n"
        "      local child = Object.Get_Build_Pad_Contents()\n"
        "      if child ~= nil and child.Get_Owner().Get_Faction_Name() ~= \"EMPIRE\" then child.Despawn() end\n"
        "    end\n    coroutine.yield(true)\n  end\nend\n");
    std::string reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const platform::ThreadWorkerAdapter executor(workers);
        auto battle = take(foc::create_session(take(tt::TacticalSession::create(entry.conflict.tactical, entry.content)), setup, modules));
        PadRecords records(scene, rows);
        std::string hash;
        for (int tick = 0; tick < 20; ++tick) {
            const auto before = battle.world().pad_children();
            const auto stepped = take(battle.step(executor));
            records.write(battle.world(), before, stepped.world.deaths);
            for (const auto& note : stepped.scripts.diagnostics) expect(false, "the pad script runs without an error: " + note.message);
            hash = stepped.world.state_hash.get();
        }
        const auto pads = scene.pads(entry.conflict.tactical);
        const auto units = battle.world().units();
        const auto* kept = live_unit(units, battle.world().pads().at(pads[2].entity_id).constructed);
        expect(battle.world().pads().at(pads[1].entity_id).constructed == 0 && kept && kept->owner == 2
            && std::count_if(units.begin(), units.end(), [&](const auto& unit) { return unit.type_id == scene.satellite; }) == 1,
            "a pad script sees the restored child at once, keeps the defender's and removes the attacker's");
        expect(records.rows() == rows, "a despawn by script is neither a sale nor a death, so the record stays");
        if (reference.empty()) reference = hash; else expect(reference == hash, "the pad script agrees on 1/2/4/8 workers");
    }
}

void pad_child_contracts() {
    const PadScene scene;
    const auto first = scene.enter({});
    const auto pads = scene.pads(first.conflict.tactical);
    expect(pads.size() == 3 && scene.satellites(first.conflict.tactical).empty(), "a planet without records starts its battle with three empty pads");
    if (pads.size() != 3) return;
    const auto neutral = pads[0].owner;
    expect(neutral != 1 && neutral != 2 && pads[1].owner == neutral && pads[2].owner == neutral, "the map's three pads are neutral");
    std::vector<std::string> reference;
    std::vector<gc::TacticalBuiltStructure> kept_rows;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const platform::ThreadWorkerAdapter executor(workers);
        PadRecords records(scene);
        const auto& hashes = records.hashes;
        const auto step = [&](tt::TacticalSession& battle) { records.step(battle, executor); };
        // Battle one: each side takes the pad beside its ship, the second and the third, and builds there.
        auto battle = take(tt::TacticalSession::create(first.conflict.tactical, first.content));
        const auto owner_of = [&](const sim::EntityId id) { const auto units = battle.units(); const auto* unit = live_unit(units, id); return unit ? unit->owner : 0U; };
        for (int tick = 0; tick < 200 && (owner_of(pads[1].entity_id) != 1 || owner_of(pads[2].entity_id) != 2); ++tick) step(battle);
        expect(owner_of(pads[1].entity_id) == 1 && owner_of(pads[2].entity_id) == 2, "each side holds the pad beside its ship");
        const auto now = battle.snapshot()->completed_tick();
        check(battle.submit({{now, 1, 1}, {pads[1].entity_id}, tt::PadBuildPayload{scene.site}}));
        check(battle.submit({{now, 2, 1}, {pads[2].entity_id}, tt::PadBuildPayload{scene.site}}));
        step(battle);
        expect(battle.pads().at(pads[1].entity_id).under_construction != 0
            && records.rows().empty(), "a construction under way is no record");
        for (int tick = 0; tick < 60; ++tick) step(battle);
        const auto made = records.rows();
        expect(made.size() == 2, "both finished satellites become records");
        if (made.size() != 2) return;
        const auto finished = battle.units();
        const auto* finished_one = live_unit(finished, battle.pads().at(pads[1].entity_id).constructed);
        expect(finished_one && std::count(made.begin(), made.end(),
            gc::TacticalBuiltStructure{scene.satellite, finished_one->position, 0, 1}) == 1
            && std::any_of(made.begin(), made.end(), [&](const auto& row) { return row.owner == 2 && row.enable_level == 1; }),
            "a record holds the satellite's type and place, its pad's enable level and its owner");
        const auto rows = [&] { return records.rows(); };
        if (kept_rows.empty()) kept_rows = rows();
        // Battle two.
        const auto second = scene.enter(rows());
        const auto& setup = second.conflict.tactical;
        const auto stood = scene.pads(setup);
        expect(second.start.setup == setup && setup.campaign->upgrades.empty(), "a pad's child is no purchased upgrade");
        expect(stood[0].owner == neutral && stood[1].owner == neutral && stood[2].owner == neutral, "all three pads stay neutral");
        auto again = take(tt::TacticalSession::create(setup, second.content));
        const auto units = again.units();
        const auto* one = live_unit(units, again.pads().at(stood[1].entity_id).constructed);
        const auto* two = live_unit(units, again.pads().at(stood[2].entity_id).constructed);
        expect(again.pads().at(stood[0].entity_id).constructed == 0 && one && two && one->owner == 1 && two->owner == 2
            && one->type_id == scene.satellite && two->type_id == scene.satellite && scene.satellites(setup).size() == 2,
            "the first pad is empty and the other two hold their own satellite, each for its owner");
        if (!one || !two) return;
        // Two heights: 0.1 above the attachment when finished in the battle, at the attachment when restored.
        const auto socket = take(tt::pad_attachment_position(*second.content.economy.pads.point(scene.pad), stood[1].position, stood[1].rotation));
        expect(one->position == socket && one->rotation == stood[1].rotation, "a restored satellite stands exactly at the attachment, with the pad's facing");
        expect(finished_one && finished_one->position == Vec3{socket.x, socket.y, take(sim::math::add(socket.z, Fixed::from_raw(Fixed::scale / 10)))},
            "a satellite finished in the battle stands 0.1 above the attachment");
        const auto child_one = one->entity_id, child_two = two->entity_id;
        const auto replay = take(tt::parse_replay(take(tt::write_replay(again.record()))));
        expect(replay.setup == setup && take(tt::TacticalSession::from_replay(replay, take(scene.content(setup)))).pads() == again.pads(),
            "the replay header alone gives the same links");
        // A save inside the battle continues with the saved pads: one satellite is sold before it, so the entry step must not run again.
        for (int tick = 0; tick < 5; ++tick) step(again);
        expect(rows() == made, "untouched satellites change no record");
        check(again.submit({{again.snapshot()->completed_tick(), 1, 1}, {child_one}, tt::PadSellPayload{}}));
        step(again);
        const auto after_sale = again.units();
        expect(!live_unit(after_sale, child_one) && again.pads().at(stood[1].entity_id).constructed == 0, "a restored satellite can be sold");
        const checkpoint::TacticalSessionFactory factory = [&](const tt::TacticalReplay& recorded) {
            auto content = scene.content(recorded.setup);
            if (!content) return core::Result<tt::TacticalSession>::failure(content.error());
            return tt::TacticalSession::from_replay(recorded, content.value());
        };
        const auto identity = checkpoint::tactical_identities(setup.content_identity);
        const auto saved = take(checkpoint::save_tactical_checkpoint(again, {}, checkpoint::default_seats(setup), identity));
        auto restored = take(checkpoint::load_tactical_checkpoint(saved, identity, factory, executor));
        expect(restored.session.pads() == again.pads(), "a loaded battle takes its pads from the save");
        for (int tick = 0; tick < 40; ++tick) {
            step(again);
            expect(take(restored.session.step(executor)).state_hash.get() == hashes.back(), "a battle saved with restored satellites goes on the same way");
        }
        expect(rows().size() == 1 && rows().front().owner == 2, "a sold satellite's record goes although the restored one stood 0.1 lower");
        check(again.submit({{again.snapshot()->completed_tick(), 1, 2}, {child_two}, tt::DamagePayload{whole(1000)}}));
        for (int tick = 0; tick < 5; ++tick) step(again);
        expect(rows().empty(), "a destroyed satellite's record goes too");
        expect(scene.satellites(scene.enter(rows()).conflict.tactical).empty(), "a sold and a destroyed satellite are gone from the battle after that");
        if (reference.empty()) reference = hashes; else expect(reference == hashes, "kept satellites agree on 1/2/4/8 workers");
    }
    const auto count = [](const PadScene& changed, const std::vector<gc::TacticalBuiltStructure>& rows) {
        return changed.satellites(changed.enter(rows).conflict.tactical).size();
    };
    const auto silent = [](const PadScene& changed, const std::vector<gc::TacticalBuiltStructure>& rows) {
        const auto entry = changed.enter(rows);
        auto battle = take(tt::TacticalSession::create(entry.conflict.tactical, entry.content));
        PadRecords records(changed, rows);
        for (int tick = 0; tick < 5; ++tick) records.step(battle, sim::InlineExecutor{});
        return records.rows() == rows;
    };
    {
        PadScene missing(scene); std::erase_if(missing.input.map.placements, [](const auto& row) { return row.record == 9 || row.record == 10; });
        expect(count(missing, kept_rows) == 0 && silent(missing, kept_rows), "without the pad nothing appears on another one, and the records stay");
        PadScene moved(scene);
        for (auto& row : moved.input.map.placements) if (row.record == 9) row.position->x = whole(501);
        const auto entry = moved.enter(kept_rows);
        expect(moved.satellites(entry.conflict.tactical).size() == 1 && moved.satellites(entry.conflict.tactical).front().owner == 2 && silent(moved, kept_rows),
            "a moved pad finds no record, the pad that stayed finds its own, and both records stay");
        PadScene raised(scene);
        for (auto& row : raised.input.map.placements) if (row.record == 9) row.position->z = whole(40);
        expect(count(raised, kept_rows) == 2, "the lookup ignores the height");
    }
    {
        PadScene list(scene); list.type("Pad").production.buildable_campaign.clear();
        expect(count(list, kept_rows) == 2, "a pad whose build list no longer offers the satellite still shows it");
        PadScene plain(scene); auto& pad = plain.type("Pad");
        pad.capture_point = false; pad.capture_radius.reset(); pad.capture_seconds.reset();
        const auto entry = plain.enter(kept_rows);
        const auto battle = take(tt::TacticalSession::create(entry.conflict.tactical, entry.content));
        expect(std::count_if(battle.pads().begin(), battle.pads().end(), [](const auto& row) { return row.second.constructed != 0; }) == 2,
            "a pad without capture behaviour gets its satellite too");
        PadScene broken(scene); broken.type("Pad").capture_seconds.reset();
        expect(count(broken, kept_rows) == 0 && silent(broken, kept_rows), "a pad with incomplete capture data refuses no battle, and the records stay");
    }
    {
        // The record holds the satellite's place and the lookup uses the pad's, so an attachment beside the pad finds nothing.
        const PadScene sideways(true);
        const auto entry = sideways.enter({});
        const auto places = sideways.pads(entry.conflict.tactical);
        const auto socket = take(tt::pad_attachment_position(*entry.content.economy.pads.point(sideways.pad), places[1].position, places[1].rotation));
        const std::vector<gc::TacticalBuiltStructure> rows{{sideways.satellite, socket, 0, 1}};
        expect(socket.x != places[1].position.x && count(sideways, rows) == 0 && silent(sideways, rows),
            "a pad whose attachment lies beside it does not find its own satellite, as in the original");
    }
    {
        // A record of a third side. Its number 3 is the map's own neutral player here, which must not be taken for it.
        const std::vector<gc::TacticalBuiltStructure> rows{{scene.satellite, kept_rows.front().position, 0, 3}};
        PadScene third(scene);
        third.input.sides.push_back({3, "Hutts", {}, false});
        third.input.map.factions.push_back({"Hutts", true, false, false, {}});
        const auto conflicting = [](const gc::PlayerId a, const gc::PlayerId b) { return (a == 3) != (b == 3); };
        for (const auto a : {1U, 2U, 3U}) for (const auto b : {1U, 2U, 3U}) // neither friend nor foe: no battle can hold it
            third.input.relations.push_back({a, b, a == b, a != b && !conflicting(a, b)});
        expect(third.enter(rows).conflict.tactical.units == first.conflict.tactical.units && silent(third, rows),
            "a third side without a place in the battle changes nothing, and its record waits");
        PadScene hostile(third); hostile.input.relations.clear();
        for (const auto a : {1U, 2U, 3U}) for (const auto b : {1U, 2U, 3U}) hostile.input.relations.push_back({a, b, a == b, a != b});
        const auto joined = hostile.enter(rows);
        const auto stood = hostile.satellites(joined.conflict.tactical);
        expect(stood.size() == 1 && stood.front().owner == 3 && tt::TacticalSession::create(joined.conflict.tactical, joined.content),
            "a third side whose relations fit has its satellite back");
    }
    pad_child_script_contracts(scene, kept_rows);
    pad_child_order_contracts();
    pad_child_campaign_contracts();
}

void scene_contracts() {
    controller_entry_contracts();
    pad_child_contracts();
    {
        // WCB-01/02, WAD-35: nested projectile references survive the GC table reduction,
        // even when neither projectile is referenced by an ordinary weapon or ability row.
        units::UnitTables source; source.campaign_scene = true;
        for (unsigned index = 0; index < 8; ++index) {
            units::Projectile projectile; projectile.id = "Projectile_" + std::to_string(index);
            projectile.damage = whole(static_cast<std::int64_t>(index + 1));
            projectile.max_speed = whole(12);
            source.projectiles.push_back(projectile);
        }
        units::UnitType hero; hero.id = "Cluster_Hero"; hero.named_hero = true;
        hero.kind = units::UnitKind::ship;
        hero.cluster_bomb.emplace(); hero.cluster_bomb->name = "Ring";
        hero.cluster_bomb->bomb_type = source.projectiles[5].id;
        hero.cluster_bomb->style = tt::SpecialActivationStyle::user_input;
        hero.cluster_bomb->projectile_index = 5; hero.cluster_bomb->count = 6;
        units::Ability ability; ability.type = "CLUSTER_BOMB"; ability.gui_activated_ability_name = "Ring";
        hero.abilities.push_back(ability);
        hero.weapon.emplace(); hero.weapon->projectile_index = 3; hero.weapon->charged_projectile_index = 6;
        units::Hardpoint hp; hp.id = "Charged_Gun"; hp.weapon.emplace();
        hp.weapon->projectile_index = 3; hp.weapon->charged_projectile_index = 7;
        hp.weapon->projectile = source.projectiles[3].id;
        hp.weapon->charged_projectile = source.projectiles[7].id;
        hero.hardpoints.push_back(hp); source.units.push_back(hero);
        auto unused = hero; unused.id = "Unreachable_Hero"; source.units.push_back(unused);
        tt::ReplayNativeScene scene; scene.battle_types = {hero.id};
        const auto reduced = take(campaign::native_scene_tables(source, scene, {}));
        expect(reduced.units.size() == 1 && reduced.projectiles.size() == 4,
            "GC reduction collects cluster-bomb and charged hardpoint projectiles without unrelated rows");
        const auto& kept = reduced.units.front();
        expect(kept.cluster_bomb->projectile_index == 1
            && kept.weapon->projectile_index == 0 && kept.weapon->charged_projectile_index == 2
            && kept.hardpoints.front().weapon->projectile_index == 0
            && kept.hardpoints.front().weapon->charged_projectile_index == 3,
            "GC reduction remaps all nested projectile indices into the reduced table");
        const auto full_abilities = take(units::ability_table(source));
        const auto reduced_abilities = take(units::ability_table(reduced));
        const auto* full_profile = full_abilities.find(skirmish::type_id(hero.id));
        const auto* reduced_profile = reduced_abilities.find(skirmish::type_id(hero.id));
        expect(full_profile && reduced_profile && *full_profile == *reduced_profile,
            "cluster-bomb profile remains identical after GC reduction and passes the WHE-61 guard");
        expect(source.units.front().cluster_bomb->projectile_index == 5
            && source.units.front().hardpoints.front().weapon->charged_projectile_index == 7,
            "GC reduction leaves the source table indices unchanged");
        source.units.front().cluster_bomb->projectile_index = units::no_index;
        source.units.front().weapon->charged_projectile_index = units::no_index;
        source.units.front().hardpoints.front().weapon->charged_projectile_index = units::no_index;
        const auto unresolved = take(campaign::native_scene_tables(source, scene, {}));
        expect(unresolved.projectiles.size() == 1
            && unresolved.units.front().cluster_bomb->projectile_index == units::no_index
            && unresolved.units.front().weapon->charged_projectile_index == units::no_index
            && unresolved.units.front().hardpoints.front().weapon->charged_projectile_index == units::no_index,
            "unresolved nested projectile references keep the no-index sentinel during GC reduction");
    }
    auto tables = tables_for_entry(); auto input = entry_inputs(tables);
    campaign::ConflictRecord record; record.id = 90; record.planet = 2; record.invader = 1; record.defender = 2;
    record.map_identity = input.map.map; record.station_level = 1;
    record.forces = {{20, 1, 1, 10}, {21, 3, 1, 10}, {22, 3, 1, 10}, {30, 1, 2, 12}};
    input.types[0].escorts.clear(); input.riders.clear();
    input.map.placements.push_back(marker(8, "Shared specific", 2100));
    input.map.placements.back().marker_for.push_back({"Pad", {}});
    auto expansion = input.types.back(); expansion.galactic = 8; expansion.every_marker_type = "Pad";
    input.types.push_back(expansion);
    input.structures = {{41, 7, 2, 8}, {42, 8, 2, {}}};
    const auto plan = take(campaign::prepare_space_entry(record, input, 100, 17));
    const auto expanded = std::find_if(plan.conflict.forces.begin(), plan.conflict.forces.end(), [](const auto& f) { return f.parent == 42; });
    const auto ordinary = std::find_if(plan.conflict.forces.begin(), plan.conflict.forces.end(), [](const auto& f) { return f.parent == 41; });
    expect(expanded != plan.conflict.forces.end() && ordinary != plan.conflict.forces.end()
        && expanded->role == campaign::ForceRole::orbital && !expanded->destroy_after_tactical,
        "WGT-115: permanent every-marker copies retain source identities");
    const auto marker_of = [&](const auto& p, sim::EntityId id) { return std::find_if(p.placements.begin(), p.placements.end(), [id](const auto& v) { return v.force == id; })->marker; };
    expect(marker_of(plan, expanded->id) == 8 && marker_of(plan, ordinary->id) == 6,
        "every-marker expansion consumes shared specific markers before remembered placement");
    const auto first_ship = std::find_if(plan.placements.begin(), plan.placements.end(), [](const auto& p) { return p.force == 20; });
    expect(plan.placements.front().force == plan.conflict.station && first_ship->creation_order > 2,
        "station and permanent structures precede ordinary initial forces");
    auto transport_input = input;
    transport_input.structures.clear(); transport_input.station_type.clear(); record.station_level = 0;
    std::erase_if(transport_input.map.placements, [](const auto& p) { return p.type == "Defending Forces Position"; });
    transport_input.riders = {{{24, 4, 1, 10}, "Commander", 21, {}, {}}, {{25, 4, 1, 10}, "Commander", 21, {}, {}}, {{26, 4, 1, 10}, "Commander", 22, {}, {}}};
    transport_input.types[3].attach_to_flagship = false;
    const auto stowed = take(campaign::prepare_space_entry(record, transport_input, 100, 17));
    expect(marker_of(stowed, 21) == 1 && marker_of(stowed, 22) == 4 && marker_of(stowed, 20) == 1,
        "WGT-114: multiple stowed passengers advance once per transport, then wrap");
    {
        // A passenger whose transport is not in the conflict (27), or is held by another owner (28), is left out
        // with a note; the entry still starts and the other passengers and every marker are unchanged.
        auto orphaned = transport_input;
        orphaned.riders.push_back({{27, 4, 1, 10}, "Commander", 99, {}, {}});
        orphaned.riders.push_back({{28, 4, 1, 10}, "Commander", 30, {}, {}});
        const auto kept = take(campaign::prepare_space_entry(record, orphaned, 100, 17));
        const auto in_plan = [&](sim::EntityId id) {
            return std::any_of(kept.conflict.forces.begin(), kept.conflict.forces.end(), [id](const auto& f) { return f.id == id; });
        };
        expect(kept.notes.size() == 2 && !in_plan(27) && !in_plan(28) && in_plan(24) && in_plan(26),
            "an orphan passenger is left out with a note instead of refusing the entry");
        expect(marker_of(kept, 21) == 1 && marker_of(kept, 22) == 4 && marker_of(kept, 20) == 1
            && kept.conflict.forces.size() == stowed.conflict.forces.size() && kept.riders.size() == stowed.riders.size()
            && stowed.notes.empty(), "leaving an orphan passenger out changes no other force, rider or marker");
    }
    transport_input.types[3].attach_to_flagship = true;
    const auto deferred = take(campaign::prepare_space_entry(record, transport_input, 100, 17));
    expect(marker_of(deferred, 20) == 1 && deferred.riders.front().force.carrier == 20,
        "all-deferred flagship passengers retain the same marker cursor");
    {
        // WGT-119: a type with no durability profile (no positive Tactical_Health) rates zero as a flagship. The entry
        // starts with a note; it is not refused. It never becomes the flagship, and every other rating stands.
        auto absent_rating = transport_input; absent_rating.types[0].purchase_type = skirmish::type_id("Unbound_Source_Profile");
        auto unrated = campaign::prepare_space_entry(record, absent_rating, 100, 17);
        expect(static_cast<bool>(unrated), "a flagship source with no durability profile does not refuse admission (WGT-119)");
        expect(unrated && unrated.value().notes.size() == 1 && unrated.value().notes.front().find("no durability profile") != std::string::npos,
            "the missing durability profile is reported once, as a note");
        expect(stowed.notes.empty(), "an entry whose flagship sources all have profiles raises no note");
    }
    {
        // #6076: a type with the Tactical_Health tag absent rates by the retail default hull (100, scaled like any hull),
        // not zero. An authored non-positive hull adds nothing; its shields alone rate.
        units::UnitType bare; bare.id = "Bare_Hull"; bare.kind = units::UnitKind::ship;
        const auto defaulted = campaign::flagship_rating_source(bare);
        expect(defaulted.hull && *defaulted.hull == whole(100), "an absent Tactical_Health rates by the default hull of 100");
        expect(!bare.hull, "the default is applied to the rating copy, never to the loaded type");
        units::UnitType authored = bare; authored.hull = whole(40);
        expect(*campaign::flagship_rating_source(authored).hull == whole(40), "an authored hull is kept");
        units::UnitType hollow = bare; hollow.hull = Fixed{}; hollow.shielded = true; hollow.shield_points = whole(25);
        expect(campaign::flagship_shield_rating(hollow) == whole(25), "a non-positive hull rates by its shields alone");
        hollow.shielded = false;
        expect(campaign::flagship_shield_rating(hollow) == Fixed{}, "a non-positive hull without shields rates zero");
    }
    {
        // #6076 through the entry: a type with no Tactical_Health rates by the default hull and so wins the combat
        // flagship over a type with a lower rating. The rating comes from the helper and the durability table, as the
        // stock entry computes it (the synthetic tables author a health multiplier of 1).
        auto bare = *tables.find("Ship"); bare.hull.reset(); bare.shielded = false; bare.shield_points.reset();
        units::UnitTables rated_tables; rated_tables.constants = tables.constants;
        rated_tables.units.push_back(campaign::flagship_rating_source(bare));
        const auto durability = take(units::durability_table(rated_tables));
        const auto* profile = durability.find(skirmish::type_id("Ship"));
        expect(profile && profile->max_hull == whole(100), "the defaulted hull enters the durability table as a hull of 100");
        auto defaulted = transport_input; defaulted.types[0].source_flagship_rating = profile->max_hull;
        campaign::SpaceEntryType weak = defaulted.types[0]; weak.galactic = 11; weak.source_flagship_rating = whole(10);
        defaulted.types.push_back(weak);
        auto roster = record; roster.forces.insert(roster.forces.begin() + 3, {23, 11, 1, 10}); // ids stay ascending
        const auto won = take(campaign::prepare_space_entry(roster, defaulted, 100, 17));
        expect(!won.riders.empty() && won.riders.front().force.carrier == 20,
            "a defaulted-hull type is the combat flagship over a lower-rated type");
    }
    {
        // WGT-119: a fighter squadron is a fleet container on the galaxy and never rates, whatever its health. With only
        // squadrons and transports there is no flagship and a flagship passenger stays in its transport; a weaker ship
        // beside the squadrons carries it.
        auto squadrons = transport_input; squadrons.types[0].squadron = true; squadrons.types[0].source_flagship_rating = whole(500);
        const auto alone = take(campaign::prepare_space_entry(record, squadrons, 100, 17));
        expect(!alone.riders.empty() && alone.riders.front().force.carrier == 21,
            "WGT-119: a side of squadrons and transports has no flagship; the passenger stays in its transport");
        campaign::SpaceEntryType frigate = transport_input.types[0]; frigate.galactic = 11; frigate.source_flagship_rating = whole(10);
        squadrons.types.push_back(frigate);
        auto roster = record; roster.forces.insert(roster.forces.begin() + 3, {23, 11, 1, 10});
        const auto beside = take(campaign::prepare_space_entry(roster, squadrons, 100, 17));
        expect(!beside.riders.empty() && beside.riders.front().force.carrier == 23,
            "WGT-119: a lower-rated ship beside the squadrons is the flagship and carries the passenger");
    }
    {
        // A negative authored population reads as zero with a note; it does not refuse the entry.
        auto negative = transport_input; negative.types[0].population = Fixed::from_raw(-Fixed::scale);
        auto admitted = campaign::prepare_space_entry(record, negative, 100, 17);
        expect(static_cast<bool>(admitted), "a negative population does not refuse admission");
        expect(admitted && std::any_of(admitted.value().notes.begin(), admitted.value().notes.end(),
            [](const auto& note) { return note.find("negative population") != std::string::npos; }), "a negative population is reported as a note");
    }
    transport_input.types[0].source_flagship_rating = Fixed{};
    const auto zero = take(campaign::prepare_space_entry(record, transport_input, 100, 17));
    expect(zero.riders.front().force.carrier == 21 && marker_of(zero, 22) == 4,
        "WGT-119: zero source rating selects no flagship despite positive deployed hull");
    // Three independent upgrade families, operating on the scene before ordinary ships.
    units::UnitType upgrade; upgrade.id = "Upgrade"; upgrade.affiliation = "Rebel, Empire";
    upgrade.production.upgrade_object = true; upgrade.production.next_upgrade = "Upgrade2";
    tables.units.push_back(upgrade); upgrade.id = "Upgrade2"; upgrade.production.next_upgrade.clear(); tables.units.push_back(upgrade);
    auto* station = const_cast<units::UnitType*>(tables.find("Station"));
    station->production.buildable_campaign = {{"Rebel", {"Upgrade"}}};
    input = entry_inputs(tables); input.riders.clear(); input.types[0].escorts.clear();
    input.sides.push_back({3, "Rebel", {}, false});
    input.upgrade_players = {{1, "Rebel", true, {1,2}, {"Upgrade"}, {}, {}}, {2, "Empire", true, {1,2}, {}, {}, {}},
        {3, "Rebel", true, {3}, {}, {"Upgrade2", "Upgrade2"}, {}}};
    for (const auto a : {1U,2U,3U}) for (const auto b : {1U,2U,3U}) input.relations.push_back({a,b,a==b,a!=b});
    record.station_level = 1; record.upgrades = {{skirmish::type_id("Upgrade"), 20, 1}};
    const auto up_plan = take(campaign::prepare_space_entry(record, input, 100, 17));
    expect(std::all_of(up_plan.conflict.forces.begin(), up_plan.conflict.forces.end(), [&](const auto& force) {
        return force.id < up_plan.first_free && force.parent < up_plan.first_free && force.carrier < up_plan.first_free;
    }) && std::all_of(up_plan.placements.begin(), up_plan.placements.end(), [&](const auto& p) { return p.force < up_plan.first_free; }),
        "modifier-bearing scene reserves every force, parent, carrier and placement below plan.first_free");
    auto entry = take(campaign::build_space_entry(record, input, 100, 17));
    {
        // A completed purchase goes through the parent return and a checkpoint before the next scene.
        auto parent = take(gc::GalacticSession::create(galaxy_for_entry()));
        auto returned_conflict = entry.conflict;
        returned_conflict.tactical.campaign.emplace();
        campaign::TacticalReturnPlan plan;
        plan.result.upgrades.push_back({skirmish::type_id("Upgrade"), returned_conflict.station, 1});
        campaign::TacticalReturnState state;
        check(campaign::apply_tactical_return(parent, returned_conflict, plan, state, sim::InlineExecutor{}));
        const auto loaded = take(campaign::decode_tactical_return_state(campaign::encode_tactical_return_state(state)));
        auto next = record;
        next.upgrades.clear();
        for (const auto& row : loaded.upgrades) next.upgrades.push_back(row.upgrade);
        const auto reentered = take(campaign::build_space_entry(next, input, 100, 17));
        expect(next.upgrades.size() == 1 && next.upgrades.front().holder != next.planet
            && std::any_of(reentered.scene_upgrades.begin(), reentered.scene_upgrades.end(), [&](const auto& row) {
                return row.owner == 1 && row.type == skirmish::type_id("Upgrade") && row.holder == reentered.conflict.station;
            }), "purchased upgrade survives parent checkpoint and reattaches to the next station");
    }
    // WGT-14/WGCH-163: rows with no upgrade object in this layer are skipped, never a reason to refuse the battle.
    auto unbound_record = record;
    const campaign::ReturnedUpgrade galactic_only_a{skirmish::type_id("Galactic_Only_Upgrade"), up_plan.conflict.planet, 1},
        galactic_only_b{skirmish::type_id("Galactic_Only_Upgrade"), up_plan.conflict.planet, 2},
        not_an_upgrade{skirmish::type_id("Ship"), up_plan.conflict.planet, 1},
        nonparticipant{skirmish::type_id("Galactic_Only_Upgrade"), up_plan.conflict.planet, 3}; // owner is neither invader nor defender
    unbound_record.upgrades.push_back(galactic_only_a);
    unbound_record.upgrades.push_back(not_an_upgrade);
    unbound_record.upgrades.push_back(galactic_only_b);
    unbound_record.upgrades.push_back(nonparticipant);
    const auto unbound_entry = take(campaign::build_space_entry(unbound_record, input, 100, 17));
    expect(unbound_entry.scene_upgrades == entry.scene_upgrades,
        "galactic-only and non-upgrade retained rows leave the admitted scene upgrades unchanged");
    expect(campaign::space_entry_unbound_upgrades(unbound_record, tables)
        == std::vector<campaign::ReturnedUpgrade>{galactic_only_a, not_an_upgrade, galactic_only_b, nonparticipant}
        && campaign::space_entry_unbound_upgrades(record, tables).empty(),
        "the return keeps exactly the rows entry did not instantiate");
    auto absent_owner = input; absent_owner.upgrade_players.erase(absent_owner.upgrade_players.begin());
    auto absent_entry = entry;
    expect(!campaign::space_entry_upgrades(record, absent_owner, up_plan, absent_entry.start), "missing retained owner is refused");
    auto missing_binding = entry; std::erase_if(missing_binding.start.setup.players, [](const auto& p) { return p.player_id == 3; });
    expect(!campaign::space_entry_upgrades(record, input, up_plan, missing_binding.start), "planet modifier needs a sourced player/team binding");
    const auto& upgrades = entry.scene_upgrades;
    expect(std::count_if(upgrades.begin(), upgrades.end(), [&](const auto& u) { return u.owner == 1 && u.holder == up_plan.conflict.station; }) == 1,
        "WGT-116: playable allied station uses upgrade-owner faction list before ordinary ships exist");
    expect(std::count_if(upgrades.begin(), upgrades.end(), [](const auto& u) { return u.owner == 3; }) == 2,
        "WGT-118: nonparticipant planet lists preserve duplicate higher-level entries");
    auto independent = input; independent.upgrade_players.front().allies = {1};
    auto origin_entry = take(campaign::build_space_entry(record, independent, 100, 17));
    const auto& origin_upgrades = origin_entry.scene_upgrades;
    expect(std::any_of(origin_upgrades.begin(), origin_upgrades.end(), [&](const auto& u) {
        const auto at = std::find_if(origin_entry.start.units.begin(), origin_entry.start.units.end(), [&](const auto& actor) { return actor.state.entity_id == u.holder; });
        return u.owner == 1 && at != origin_entry.start.units.end() && at->state.type_id == u.type && at->state.position == sim::math::Vec3{};
    }), "WGT-117: no holder still creates galaxy upgrade at zero pose");
    auto wrong_level = independent; wrong_level.upgrade_players.front().nonfirst_galaxy = {"Upgrade"};
    auto wrong_entry = take(campaign::build_space_entry(record, wrong_level, 100, 17));
    const auto& wrong_upgrades = wrong_entry.scene_upgrades;
    expect(std::none_of(wrong_upgrades.begin(), wrong_upgrades.end(), [](const auto& u) { return u.owner == 1; }),
        "first-level admission rejects an explicitly qualified later-level galaxy declaration");
    auto force_only_tables = tables;
    auto* empty_station = const_cast<units::UnitType*>(force_only_tables.find("Station")); empty_station->production.buildable_campaign.clear();
    auto* late_ship = const_cast<units::UnitType*>(force_only_tables.find("Ship")); late_ship->production.buildable_campaign = {{"Rebel", {"Upgrade"}}};
    auto force_only = input; force_only.map.tables = &force_only_tables; force_only.upgrade_players.front().galaxy.clear();
    force_only.upgrade_players.back().planet.clear();
    const auto before_forces = take(campaign::build_space_entry(record, force_only, 100, 17));
    expect(before_forces.scene_upgrades.empty(), "WGT-113: retained home lookup happens before initial ships, even when a later ship has the eligible list");
    // Shared-parent death commits only one permanent identity and survives another entry.
    auto galaxy = take(gc::GalacticSession::create(galaxy_for_entry()));
    campaign::ConflictRecord orbital; orbital.id = 90; orbital.planet = 2; orbital.invader = 1; orbital.defender = 2;
    orbital.forces = {{100, 7, 2, 41, campaign::ForceRole::orbital}, {101, 7, 2, 41, campaign::ForceRole::orbital}};
    campaign::BattleResult outcome; outcome.conflict = 90; outcome.winner = 1;
    outcome.forces = {{100, campaign::ForceDisposition::destroyed}, {101, campaign::ForceDisposition::destroyed}};
    const auto returning = take(campaign::plan_tactical_return(orbital, outcome, *galaxy.snapshot()));
    expect(returning.destroyed == std::vector<sim::EntityId>{41}, "duplicate tactical orbital deaths reconcile one parent source");
    campaign::TacticalReturnState state; check(campaign::apply_tactical_return(galaxy, orbital, returning, state, sim::InlineExecutor{}));
    expect(galaxy.snapshot()->production()->planets.back().objects.size() == 1
        && galaxy.snapshot()->production()->planets.back().objects.front().id == 40,
        "return removes the permanent orbital source, leaving unrelated structures for second entry");
}

void orbital_owner_admission() {
    auto galaxy=galaxy_for_entry(); galaxy.players.push_back({3,3,0});
    galaxy.seats.push_back({{3},3,gc::SeatKind::ai,1,true,0});
    galaxy.movement->players.push_back({3,whole(1),whole(1),false});
    for(const auto& planet:galaxy.planets) galaxy.movement->access.push_back({3,planet.id,true,false});
    galaxy.fiscal->players.push_back({3,false,whole(1)});
    galaxy.player_economy->players.push_back({3,{},whole(10000),0,5});
    galaxy.production->players.push_back({3,false,true,false,whole(100),{},{},{},{}, {}});
    galaxy.production->planets.back().objects.back().owner=3;
    const auto tables=tables_for_entry(); auto input=entry_inputs(tables);
    input.sides.push_back({3,"Neutral",{},false}); input.types.back().every_marker_type="Pad";
    for (const auto a : {1U,2U,3U}) for (const auto b : {1U,2U,3U})
        input.relations.push_back({a,b,a==b,a!=b && a!=3 && b!=3});
    input.map.placements.push_back(marker(8,"Owner-specific",2000)); input.map.placements.back().marker_for.push_back({"Pad",{}});
    for(auto& structure:input.structures) if(structure.id==41) structure.owner=3;
    campaign::ConflictRecord record; record.id=90; record.planet=2; record.invader=1; record.defender=2;
    record.map_identity=input.map.map; record.station_level=1; record.seats={{{1},1},{{2},2}};
    record.forces={{20,1,1,10},{21,2,1,10},{22,1,1,10},{23,3,1,10},{30,1,2,12}};
    auto entry=take(campaign::build_space_entry(record,input,100,17));
    expect(entry.conflict.tactical.skirmish->slots.size()==2 && entry.conflict.tactical.players.size()>=3,
        "nonparticipant owner bindings are retained without becoming recorded commandable seats");
    expect(std::any_of(entry.conflict.forces.begin(),entry.conflict.forces.end(),[](const auto& force){return force.role==campaign::ForceRole::orbital && force.owner==3 && force.parent==41;}),
        "every-marker orbital copy retains its nonparticipant source owner");
    campaign::GameSession::ConflictService unused=[](const auto&,const auto&,sim::EntityId){return core::Result<std::optional<campaign::RecordedAdmission>>::success(std::nullopt);};
    campaign::GameSession::ContentResolver resolver=[&](const auto& conflict){return campaign::space_entry_content(conflict.tactical,input.map);};
    auto game=take(campaign::GameSession::create(galaxy)); game.set_conflict_service(unused,resolver, {}, eawr::campaign::ScriptRequirement::none);
    check(game.queue_conflict(entry.conflict,{campaign::ConflictRoute::pending_tactical,false,campaign::OverrunLoser::defender}));
    auto staged=take(campaign::GameSession::create(galaxy)); check(staged.stage_battle(entry.conflict,entry.content, eawr::campaign::ScriptRequirement::none));
    auto unknown=entry.conflict; for(auto& force:unknown.forces) if(force.role==campaign::ForceRole::orbital) force.owner=4;
    auto refused=take(campaign::GameSession::create(galaxy)); refused.set_conflict_service(unused,resolver, {}, eawr::campaign::ScriptRequirement::none);
    expect(!refused.queue_conflict(unknown,{campaign::ConflictRoute::pending_tactical,false,campaign::OverrunLoser::defender}),"unknown nonparticipant orbital owner is refused");
}

void formation_contracts() {
    auto tables = tables_for_entry();
    const_cast<units::UnitType*>(tables.find("Ship"))->campaign_ship_class = "capital";
    for (const auto count : {1U,2U,3U,4U,5U,6U,7U,10U,17U,26U}) {
        auto input = entry_inputs(tables); input.sides[0].cap = whole(count);
        input.structures.clear(); input.station_type.clear(); input.riders.clear(); input.types[0].escorts.clear();
        input.map.placements[3].position->x = whole(-3000);
        campaign::ConflictRecord record; record.id=90; record.invader=1; record.defender=2; record.map_identity=input.map.map;
        for (unsigned i=0;i<count;++i) record.forces.push_back({20+i,1,1,10});
        record.forces.push_back({60,1,2,12});
        const auto plan = take(campaign::prepare_space_entry(record,input,100,17));
        auto scene = take(campaign::build_space_entry(record,input,100,17)).start;
        auto other = scene;
        auto absent = take(campaign::form_space_entry(scene,input,plan,std::nullopt));
        auto target = take(campaign::form_space_entry(other,input,plan,sim::math::Vec3{whole(9999),whole(-8888),{}}));
        expect(!absent.attacker_cinematic_admitted && target.attacker_cinematic_admitted, "target presence admits intro only");
        for (std::size_t i=0;i<scene.units.size();++i) expect(scene.units[i].state == other.units[i].state, "target coordinates leave every formed pose unchanged");
        const auto position = [&](sim::EntityId id) { return std::find_if(scene.units.begin(),scene.units.end(),[id](const auto& u){return u.state.entity_id==id;})->state.position; };
        // WGT-07: the split takes the last-listed force first, so registration (WGT-19/45) runs 22, 21, 20.
        if (count==3) expect(position(22)==sim::math::Vec3{whole(-999),whole(1),{}} && position(20)==sim::math::Vec3{whole(-1001),{},{}}, "three-object remainder table and yaw-plus-270 central grid");
        if (count==4) expect(position(21)==sim::math::Vec3{whole(-1001),{},{}}, "equal adjacent rows apply sourced lateral-shift toggle");
    }
    auto* capital=const_cast<units::UnitType*>(tables.find("Ship"));
    capital->collision=units::CollisionBounds{{whole(-2),whole(-4),whole(-1)},{whole(2),whole(4),whole(1)}};
    {
        auto input=entry_inputs(tables); input.structures.clear(); input.station_type.clear(); input.riders.clear(); input.types[0].escorts.clear(); input.sides[0].cap=whole(3);
        campaign::ConflictRecord record; record.id=90; record.invader=1; record.defender=2; record.map_identity=input.map.map; record.forces={{20,1,1,10},{21,1,1,10},{22,1,1,10},{60,1,2,12}};
        const auto plan=take(campaign::prepare_space_entry(record,input,100,17)); auto scene=take(campaign::build_space_entry(record,input,100,17)).start;
        // Registration order is 22, 21, 20 (WGT-07): the first row holds 22 and 21.
        const auto separation=[&](){return sim::math::subtract(std::find_if(scene.units.begin(),scene.units.end(),[](const auto& u){return u.state.entity_id==22;})->state.position.y,std::find_if(scene.units.begin(),scene.units.end(),[](const auto& u){return u.state.entity_id==21;})->state.position.y).value();};
        expect(separation()==whole(8),"unrotated collision-model width controls central spacing");
        for(auto& unit:scene.units) if(unit.state.entity_id>=20 && unit.state.entity_id<=22) unit.state.rotation=take(tt::yaw_rotation(whole(90)));
        (void)take(campaign::form_space_entry(scene,input,plan,std::nullopt));
        // A 90 degree pose leaves a few raw units of cosine residue in the fixed-point frame.
        expect(std::abs(separation().raw()-whole(4).raw())<32,"formation reads current-pose collision bounds, without using movement footprint overrides");
    }
    capital->collision.reset();
    auto* squad = const_cast<units::UnitType*>(tables.find("Squadron"));
    squad->members[0].offset = sim::math::Vec3{whole(10),{}, {}}; squad->members[1].offset = sim::math::Vec3{whole(-10),{}, {}};
    auto* craft = const_cast<units::UnitType*>(tables.find("Craft")); craft->campaign_ship_class="fighter"; craft->movement.space_layer="Fighter"; craft->movement.layer_z_adjust=whole(7);
    auto input=entry_inputs(tables); input.structures.clear(); input.station_type.clear(); input.riders.clear(); input.types[0].escorts.clear();
    input.map.placements[3].position->x=whole(-3000);
    campaign::SpaceEntryType team; team.galactic=8; team.tactical="Squadron"; team.population=whole(1); team.squadron=true; team.source_flagship_rating=Fixed{}; input.types.push_back(team);
    campaign::ConflictRecord record; record.id=90; record.invader=1; record.defender=2; record.map_identity=input.map.map;
    record.forces={{20,1,1,10},{21,8,1,10},{60,1,2,12}};
    auto entry=take(campaign::build_space_entry(record,input,100,17));
    const auto company = std::find_if(entry.start.units.begin(),entry.start.units.end(),[](const auto& u){return u.state.entity_id==21;});
    const auto team_binding=std::find_if(entry.start.setup.squadrons.begin(),entry.start.setup.squadrons.end(),[](const auto& b){return b.container==21;});
    const auto child=std::find_if(entry.start.units.begin(),entry.start.units.end(),[&](const auto& u){return u.state.entity_id==team_binding->members.front();});
    expect(child->state.position.x==sim::math::add(company->state.position.x,whole(10)).value() && child->state.position.z==whole(7), "team leader class, authored member offsets and original craft height survive lead placement");
}

void team_origin_contract() {
    auto tables=tables_for_entry(); auto* squad=const_cast<units::UnitType*>(tables.find("Squadron"));
    for(auto& member:squad->members) member.offset=sim::math::Vec3{whole(5),{},{}};
    const_cast<units::UnitType*>(tables.find("Craft"))->campaign_ship_class="fighter";
    auto input=entry_inputs(tables); input.structures.clear(); input.station_type.clear(); input.riders.clear(); input.types[0].escorts.clear(); input.sides[0].cap=whole(3);
    input.map.placements[3].position->x=whole(-3000); // keep the attacker on the first entry marker, as the formation contract does
    campaign::SpaceEntryType team; team.galactic=8; team.tactical="Squadron"; team.population=whole(1); team.squadron=true; team.source_flagship_rating=Fixed{}; input.types.push_back(team);
    campaign::ConflictRecord record; record.id=90; record.invader=1; record.defender=2; record.map_identity=input.map.map; record.forces={{20,8,1,10},{21,8,1,10},{22,8,1,10},{60,1,2,12}};
    const auto entry=take(campaign::build_space_entry(record,input,100,17));
    const auto position=[&](sim::EntityId id){return std::find_if(entry.start.units.begin(),entry.start.units.end(),[id](const auto& unit){return unit.state.entity_id==id;})->state.position;};
    expect(position(22).x==whole(-997) && position(20).x==whole(-1003),"origin-inclusive team union gives half-extent 3 for two members at offset 5 with half-extent 1");
    tt::SensorProfile sensor; sensor.type_id=1; sensor.reveal_range=Fixed::from_raw(std::numeric_limits<std::int64_t>::max());
    const std::array<tt::Player,1> players={tt::Player{1,1,1,1}};
    const std::array<tt::SensorProfile,1> sensors={sensor}; const std::array<std::pair<tt::PlayerId,Fixed>,1> multipliers={std::pair{1U,whole(2)}};
    expect(!tt::SensorField::build(players,{},sensors,{},multipliers),"overflowing reveal modifiers refuse sensor-field construction rather than dropping revelation");
}

void formation_stage_contracts() {
    auto tables=tables_for_entry();
    for(const auto& [name,ship_class]:{std::pair{"Fighter","fighter"},{"Super","super"}}) {auto type=*tables.find("Ship"); type.id=name; type.campaign_ship_class=ship_class; tables.units.push_back(type);}
    // WGT-21: a transport left empty is removed, so each fixture transport carries one stay-aboard passenger.
    const auto make=[&](std::vector<campaign::ConflictForce> forces,std::vector<sim::EntityId> carriers={}) {
        auto input=entry_inputs(tables); input.structures.clear(); input.station_type.clear(); input.riders.clear(); input.types[0].escorts.clear(); input.sides[0].cap=whole(30);
        std::erase_if(input.map.placements,[](const auto& marker){return marker.record==4;});
        campaign::SpaceEntryType fighter; fighter.galactic=8; fighter.tactical="Fighter"; fighter.population=whole(1); input.types.push_back(fighter);
        auto super=fighter; super.galactic=9; super.tactical="Super"; input.types.push_back(super);
        campaign::SpaceEntryType cargo; cargo.galactic=10; cargo.tactical="Commander"; cargo.population=whole(0); input.types.push_back(cargo);
        for(std::size_t i=0;i<carriers.size();++i) input.riders.push_back({{static_cast<sim::EntityId>(24+i),10,1,10},"Commander",carriers[i],{},{}});
        campaign::ConflictRecord record; record.id=90; record.invader=1; record.defender=2; record.map_identity=input.map.map; record.forces=std::move(forces); record.forces.push_back({70,1,2,12});
        return take(campaign::build_space_entry(record,input,100,17));
    };
    const auto position=[](const auto& scene,sim::EntityId id){return std::find_if(scene.start.units.begin(),scene.start.units.end(),[id](const auto& unit){return unit.state.entity_id==id;})->state.position;};
    auto transports=make({{20,3,1,10},{21,3,1,10},{22,3,1,10}},{20,21,22});
    expect(position(transports,20)==sim::math::Vec3{whole(-999),whole(1),{}} && position(transports,22)==sim::math::Vec3{whole(-1001),{},{}},"transport-only fleet uses the central grid");
    auto rear=make({{20,1,1,10},{21,3,1,10},{22,3,1,10},{23,3,1,10}},{21,22,23});
    expect(position(rear,21)==sim::math::Vec3{whole(-1201),whole(11),{}} && position(rear,22)==sim::math::Vec3{whole(-1201),whole(-11),{}} && position(rear,23)==sim::math::Vec3{whole(-1223),{},{}},"rear grid applies sourced column/row gap and footprint setback");
    auto supers=make({{20,9,1,10},{21,9,1,10}});
    expect(position(supers,20)==sim::math::Vec3{whole(-1000),{},{}} && position(supers,21)==position(supers,20),"super class has its separate zero-spacing grid");
    const auto close=[](Fixed value,std::string_view expected){return std::abs(value.raw()-Fixed::from_decimal(expected).value().raw())<32;};
    const_cast<units::UnitType*>(tables.find("Ship"))->campaign_ship_class="capital";
    auto screened=make({{20,1,1,10},{21,2,1,10},{22,8,1,10}});
    expect(close(sim::math::add(position(screened,21).x,whole(1000)).value(),"2.82842712474619") && close(sim::math::add(position(screened,22).x,whole(1000)).value(),"5.65685424949238"),"capital core screens medium class and leads the later fighter class");
    const_cast<units::UnitType*>(tables.find("Ship"))->campaign_ship_class="corvette";
    auto led=make({{20,1,1,10},{21,8,1,10}});
    expect(close(sim::math::add(position(led,21).x,whole(1000)).value(),"2.82842712474619"),"corvette core preserves the intentional empty screen bucket and leads fighters");
    {
        // EGT-S3-Q01 (debug build): a Ship_Class word outside the table leaves the class unset and form-up gives it no bucket.
        // The entry still starts; the object keeps the pose it was created with, the fleet's other buckets lay out as if it
        // were absent, and the entry says so once.
        const_cast<units::UnitType*>(tables.find("Ship"))->campaign_ship_class="Gunship";
        const auto unclassed=make({{20,1,1,10},{22,8,1,10}});
        const auto alone=make({{22,8,1,10}});
        const_cast<units::UnitType*>(tables.find("Ship"))->campaign_ship_class="corvette";
        const auto corvette=make({{20,1,1,10},{22,8,1,10}});
        // The defender's lone ship (70) shares the unknown word, so `alone` carries that one note too.
        expect(corvette.notes.empty(), "a valid Ship_Class word raises no form-up note");
        expect(unclassed.notes.size()==1 && unclassed.notes.front().find("Gunship")!=std::string::npos,
            "an unknown Ship_Class word is reported once instead of refusing the entry");
        expect(position(unclassed,22)==position(alone,22), "the other buckets lay out as if the unclassed ship were absent");
        expect(position(unclassed,22)!=position(corvette,22), "an unknown Ship_Class does not form up as a corvette");
        expect(std::any_of(unclassed.start.units.begin(),unclassed.start.units.end(),[](const auto& u){return u.state.entity_id==20;}),
            "the unclassed ship is still in the battle at its creation pose");
        {
            // #6075: an invader fleet whose every object is unclassed still plays the prebattle cinematic (the debug
            // build's formation pass runs it over all registered members, WGT-23); target presence still decides.
            const_cast<units::UnitType*>(tables.find("Ship"))->campaign_ship_class="Gunship";
            auto input=entry_inputs(tables); input.structures.clear(); input.station_type.clear(); input.riders.clear(); input.types[0].escorts.clear(); input.sides[0].cap=whole(30);
            std::erase_if(input.map.placements,[](const auto& marker){return marker.record==4;});
            campaign::ConflictRecord record; record.id=90; record.invader=1; record.defender=2; record.map_identity=input.map.map;
            record.forces={{20,1,1,10},{21,1,1,10},{70,1,2,12}};
            const auto plan=take(campaign::prepare_space_entry(record,input,100,17));
            auto scene=take(campaign::build_space_entry(record,input,100,17)).start;
            auto other=scene;
            const auto target=take(campaign::form_space_entry(scene,input,plan,sim::math::Vec3{whole(9999),whole(-8888),{}}));
            const auto absent=take(campaign::form_space_entry(other,input,plan,std::nullopt));
            expect(target.attacker_cinematic_admitted && !absent.attacker_cinematic_admitted,
                "an all-unclassed invader fleet admits the prebattle intro on target presence alone");
            const_cast<units::UnitType*>(tables.find("Ship"))->campaign_ship_class="corvette";
        }
        // The land words share the space values: infantry forms up as a fighter, tank as a frigate, walker as a capital.
        for(const auto& [word,expected] : {std::pair{"infantry","fighter"},{"tank","frigate"},{"walker","capital"},{"artillery","transport"}}) {
            const_cast<units::UnitType*>(tables.find("Ship"))->campaign_ship_class=word;
            const auto aliased=make({{20,1,1,10},{22,8,1,10}});
            const_cast<units::UnitType*>(tables.find("Ship"))->campaign_ship_class=expected;
            const auto named=make({{20,1,1,10},{22,8,1,10}});
            expect(aliased.notes.empty() && position(aliased,20)==position(named,20) && position(aliased,22)==position(named,22),
                std::string("Ship_Class ")+word+" forms up like "+expected);
        }
    }
}

// WGT-20: any type of the Super category takes the superweapon path, a mod's hero capital ship as well as a Death Star. On a map
// without a Death Star marker it fights from its side's own marker; before, it was left out and the battle was empty.
void super_category_without_marker_contracts() {
    auto tables=tables_for_entry(); tables.campaign_scene=true;
    const_cast<units::UnitType*>(tables.find("Ship"))->campaign_ship_class="capital";
    auto city=*tables.find("Ship"); city.id="City"; tables.units.push_back(city);
    struct Battle { campaign::SpaceEntryPlan plan; campaign::ConflictEntry entry; campaign::SpaceFormationResult formed; };
    enum class Hero { none, own_ship, transport }; // a passenger whose own ship, or whose transport, has the Super category
    const auto make=[&](std::vector<campaign::ConflictForce> forces,const bool marked=false,const Hero hero=Hero::none,const bool super=true) {
        auto input=entry_inputs(tables); input.structures.clear(); input.station_type.clear(); input.types[0].escorts.clear();
        if (hero==Hero::none) input.riders.clear();
        if (hero==Hero::own_ship) { input.types[3].attach_to_flagship=false; input.types[3].unique_space_unit="City"; }
        if (hero==Hero::transport) { input.types[2].superweapon=super; input.types[3].attach_to_flagship=false; }
        for (auto& side : input.sides) side.cap=whole(30);
        std::erase_if(input.map.placements,[](const auto& marker){return marker.record==4;});
        if (marked) input.map.placements.push_back(marker(99,"Death_Star_Position",300));
        campaign::SpaceEntryType type; type.galactic=8; type.tactical="City"; type.population=whole(25); type.superweapon=super;
        input.types.push_back(type);
        campaign::ConflictRecord record; record.id=90; record.invader=1; record.defender=2; record.map_identity=input.map.map;
        record.forces=std::move(forces);
        Battle battle{take(campaign::prepare_space_entry(record,input,100,17)),take(campaign::build_space_entry(record,input,100,17)),{}};
        auto scene=battle.entry.start;
        battle.formed=take(campaign::form_space_entry(scene,input,battle.plan,sim::math::Vec3{}));
        return battle;
    };
    const auto unit=[](const Battle& battle,const sim::EntityId id) -> const tt::UnitState* {
        const auto& units=battle.entry.conflict.tactical.units;
        const auto at=std::find_if(units.begin(),units.end(),[id](const auto& row){return row.entity_id==id;});
        return at==units.end()?nullptr:&*at;
    };
    const auto near_marker=[](const tt::UnitState* state,const std::int64_t x) {
        return state && state->position.x>whole(x-100) && state->position.x<whole(x+100);
    };
    const auto alone=make({{20,8,1,10},{60,8,2,12}});
    expect(near_marker(unit(alone,20),-1000), "WGT-20: an attacker of one Super-category ship is in the battle at the attacker's marker");
    expect(near_marker(unit(alone,60),1000), "WGT-20: a defender of one Super-category ship is in the battle at the defender's marker");
    expect(alone.formed.arriving.empty() && !alone.formed.attacker_cinematic_admitted,
        "WGT-20: a superweapon is no form-up member, so it neither arrives by hyperspace nor opens the attack cinematic");
    const auto fleet=make({{20,8,1,10},{21,8,1,10},{22,1,1,10},{60,1,2,12}});
    const auto plain=make({{22,1,1,10},{60,1,2,12}});
    expect(near_marker(unit(fleet,20),-1000) && near_marker(unit(fleet,21),-1000), "WGT-20: every superweapon of a side is in the battle");
    expect(unit(fleet,22)->position==unit(plain,22)->position, "WGT-20: superweapons take no place in the fleet's formation");
    expect(fleet.formed.arriving==std::vector<sim::EntityId>{22}, "WGT-20: only the formed ships arrive");
    const auto marked=make({{20,8,1,10},{60,1,2,12}},true);
    expect(near_marker(unit(marked,20),300) && marked.plan.conflict.superweapon==20, "WGT-20: with a Death Star marker the superweapon stands on it");
    // WGT-21: the hero's own ship and a hero's transport go through the transport branch, whatever their category, also on a map
    // with a Death Star marker.
    for (const auto hero : {Hero::own_ship,Hero::transport}) for (const bool with_marker : {false,true}) {
        const auto super=make({{23,3,1,10},{60,1,2,12}},with_marker,hero), ordinary=make({{23,3,1,10},{60,1,2,12}},with_marker,hero,false);
        expect(super.plan.conflict.superweapon==0, "WGT-21: a hero's ship or transport is not the conflict's superweapon");
        expect(super.entry.conflict.tactical.units.size()==ordinary.entry.conflict.tactical.units.size(),
            "WGT-21: a hero's ship or transport of the Super category is in the battle like any other");
        if (hero==Hero::own_ship) expect(!super.formed.arriving.empty() && super.formed.arriving==ordinary.formed.arriving
                && super.entry.conflict.tactical.units==ordinary.entry.conflict.tactical.units,
            "WGT-21: a hero's own ship forms up and arrives whatever its category");
        else expect(near_marker(unit(super,23),-1000), "WGT-21: a hero's transport stays at its side's marker");
    }
    // An empty transport is taken out of the battle (WGT-21); its category must not refuse the entry.
    const auto empty=make({{20,8,1,10},{23,3,1,10},{25,3,1,10},{60,1,2,12}},false,Hero::transport);
    expect(near_marker(unit(empty,20),-1000) && !unit(empty,25), "WGT-21: an empty transport of the Super category leaves the battle startable");
}

void mixed_class_contracts() {
    // WGT-45: same movement layer, different authored classes, and asymmetric mixes.
    for (const std::string kinds:{"FFBB","FFBBBBB","FFFFFBB"}) {
        auto tables=tables_for_entry();
        for(const auto name:{"Fighter","Bomber"}) { auto type=*tables.find("Ship"); type.id=name; type.campaign_ship_class="capital"; tables.units.push_back(type); }
        auto input=entry_inputs(tables); input.structures.clear(); input.station_type.clear(); input.riders.clear(); input.types[0].escorts.clear(); input.sides[0].cap=whole(kinds.size());
        campaign::SpaceEntryType fighter; fighter.galactic=8; fighter.tactical="Fighter"; fighter.population=whole(1); input.types.push_back(fighter);
        auto bomber=fighter; bomber.galactic=9; bomber.tactical="Bomber"; input.types.push_back(bomber);
        campaign::ConflictRecord record; record.id=90; record.invader=1; record.defender=2; record.map_identity=input.map.map;
        for(std::size_t i=0;i<kinds.size();++i) record.forces.push_back({20+i,kinds[i]=='F'?8U:9U,1,10});
        record.forces.push_back({60,1,2,12});
        const auto plan=take(campaign::prepare_space_entry(record,input,100,17));
        const auto central=take(campaign::build_space_entry(record,input,100,17));
        const_cast<units::UnitType*>(tables.find("Fighter"))->campaign_ship_class="fighter";
        const_cast<units::UnitType*>(tables.find("Bomber"))->campaign_ship_class="bomber";
        const auto mixed=take(campaign::build_space_entry(record,input,100,17));
        const auto position=[](const auto& scene,sim::EntityId id){return std::find_if(scene.start.units.begin(),scene.start.units.end(),[id](const auto& unit){return unit.state.entity_id==id;})->state.position;};
        // Registration order is the plan's creation order (WGT-07/19); the capital-class scene places it row by row.
        auto ranked=plan.placements; std::stable_sort(ranked.begin(),ranked.end(),[](const auto& a,const auto& b){return a.creation_order<b.creation_order;});
        std::vector<sim::EntityId> registered,fighters,bombers,expected;
        for(const auto& placement:ranked) if(placement.force>=20 && placement.force<20+kinds.size()) {
            registered.push_back(placement.force); (kinds[placement.force-20]=='F'?fighters:bombers).push_back(placement.force);
        }
        // WGT-45 balanced interleave over the registered kinds.
        std::size_t f{},b{};
        const auto pairs=[&](std::size_t count){for(std::size_t i=0;i<count;++i){expected.push_back(bombers[b++]);expected.push_back(fighters[f++]);}};
        if(bombers.size()>fighters.size()){
            for(const auto leading=(bombers.size()-fighters.size())/2;b<leading;) expected.push_back(bombers[b++]);
            pairs(fighters.size());
            while(b<bombers.size()) expected.push_back(bombers[b++]);
        } else {
            pairs(bombers.size()/2);
            for(std::size_t i=0;i<fighters.size()-bombers.size();++i) expected.push_back(fighters[f++]);
            pairs(bombers.size()-b);
        }
        expect(expected.size()==kinds.size() && registered.size()==kinds.size(),"every mixed-class force is registered once");
        for(std::size_t rank=0;rank<expected.size() && rank<registered.size();++rank) expect(position(mixed,expected[rank])==position(central,registered[rank]),"mixed class balanced interleave preserves within-kind registration order");
    }
}

void garrison_contracts() {
    auto tables=tables_for_entry(); tables.campaign_scene=true;
    auto second=*tables.find("Squadron"); second.id="OtherSquadron"; tables.units.push_back(second);
    auto* station=const_cast<units::UnitType*>(tables.find("Station"));
    station->spawner->campaign_starting[0]={{"Squadron",units::no_index,1}};
    station->spawner->campaign_starting[2]={{"Squadron",units::no_index,5}};
    station->spawner->campaign_reserves[0]={{"Squadron",units::no_index,-1}};
    station->spawner->campaign_reserves[3]={{"OtherSquadron",units::no_index,9}};
    auto input=entry_inputs(tables); input.riders.clear(); input.types[0].escorts.clear();
    campaign::ConflictRecord record; record.id=90; record.invader=1; record.defender=2; record.map_identity=input.map.map; record.forces={{20,1,1,10},{30,1,2,12}};
    auto entry=take(campaign::build_space_entry(record,input,100,17)); auto setup=entry.conflict.tactical;
    setup.campaign.emplace(); setup.campaign->players={{1,{},30,false,{},0,5},{2,{},30,true,{},3,5}};
    for(auto& player:setup.campaign->players) player.credit_cap=whole(1000000);
    auto content=take(campaign::space_entry_content(setup,input.map));
    const auto* low=content.motion.squadrons.find_spawner(skirmish::type_id("Station"),1);
    const auto* high=content.motion.squadrons.find_spawner(skirmish::type_id("Station"),2);
    expect(low && high && low->entries.size()==1 && low->entries.front().starting==1 && low->entries.front().reserve==-1, "owner Tech0 keeps the authored unlimited reserve sentinel");
    expect(high && high->entries.size()==1 && high->entries.front().starting==5 && high->entries.front().reserve==0, "Tech3 chooses independent complete starting/reserve tiers; reserve-only type makes no spawn row and no lower per-type fallback");
    units::SpawnPolicy policy{units::SpawnPolicy::Mode::campaign, {{1, 0}, {2, 3}}};
    const auto direct = take(units::motion_table(tables, policy));
    expect(direct.squadrons.spawners == content.motion.squadrons.spawners
        && direct.squadrons.campaign_spawners == content.motion.squadrons.campaign_spawners,
        "the public motion policy output supplies exactly the campaign arrival roster");
    auto sparse = tables;
    auto* sparse_station = const_cast<units::UnitType*>(sparse.find("Station"));
    sparse_station->spawner->campaign_starting[0].clear();
    const auto empty_tier = take(units::motion_table(sparse, policy));
    const auto* empty = empty_tier.squadrons.find_spawner(skirmish::type_id("Station"), 1);
    expect(empty && empty->entries.empty(), "an unauthored lower tier overrides the populated base with an empty roster");
    setup.campaign->players.front().start_tech=6; setup.campaign->players.front().max_tech=6;
    // #10793: the original has no tier above the last, so a higher owner tech reads down from it instead of being refused.
    const auto above = take(campaign::space_entry_content(setup,input.map));
    const auto* top = above.motion.squadrons.find_spawner(skirmish::type_id("Station"), 1);
    expect(top && top->entries == high->entries, "#10793: owner tech 6 reads the highest authored tiers");
    auto legacy=tables; legacy.campaign_scene=false; legacy.campaign_ability_locks={{1,"Commander","Defense",false}};
    auto unchanged=legacy; unchanged.campaign_ability_locks.clear(); unchanged.units.back().campaign_ship_class="super"; unchanged.units.back().production.battlefield_bonuses={{"x",0,whole(1),{},true,true}};
    expect(units::canonical_encoding(legacy)==units::canonical_encoding(unchanged),"ordinary skirmish content encoding excludes every opt-in campaign extension");
}

// the console's spawn in a campaign battle. A battle's tables are the closure its own forces and menus reach, so a type of
// another tech level is not among them and a debug creation of it is refused; a battle that permits debug commands also binds
// the campaign's other types as lookup-only content, and the same creation is accepted, on every worker count.
void debug_spawn_types_contracts() {
    auto raw = tables_for_entry(); raw.campaign_scene = true;
    auto far = *raw.find("Ship"); far.id = "HighTechShip"; raw.units.push_back(far);
    tt::ReplayNativeScene scene; scene.battle_types = {"Station", "Ship"};
    const auto plain = take(campaign::native_scene_tables(raw, scene, {}));
    const auto debug = take(campaign::native_scene_tables(raw, scene, {}, false, true));
    expect(plain.find("HighTechShip") == nullptr && plain.script_named.empty(), "a battle's tables hold only what its own forces reach");
    expect(debug.find("HighTechShip") != nullptr && debug.is_script_named("HighTechShip") && !debug.is_script_named("Ship")
        && !debug.is_script_named("Station"), "a debug-permitted battle also binds the other types, as lookup-only content");
    expect(units::content_identity(plain) != units::content_identity(debug), "the content identity tells the two table sets apart");

    auto input = entry_inputs(raw); input.riders.clear(); input.types[0].escorts.clear();
    campaign::ConflictRecord record; record.id = 90; record.invader = 1; record.defender = 2; record.map_identity = input.map.map;
    record.forces = {{20, 1, 1, 10}, {30, 1, 2, 12}};
    auto entry = take(campaign::build_space_entry(record, input, 100, 17)); auto setup = entry.conflict.tactical;
    setup.campaign.emplace(); setup.campaign->players = {{1, {}, 30, false, {}, 0, 5}, {2, {}, 30, true, {}, 3, 5}};
    for (auto& player : setup.campaign->players) player.credit_cap = whole(1000000);
    setup.debug_permitted = true;
    const auto far_type = skirmish::type_id("HighTechShip");
    constexpr std::uint64_t reference = tt::script_creation_namespace | (9ULL << tt::script_reference_member_bits);
    std::string reference_hash;
    for (const bool with_debug_types : {false, true}) for (const unsigned workers : {1U, 2U, 4U, 8U}) {
        const auto& tables = with_debug_types ? debug : plain;
        auto selected = input.map; selected.tables = &tables;
        setup.content_identity = units::content_identity(tables);
        auto content = take(campaign::space_entry_content(setup, selected));
        check(campaign::bind_space_rules(setup, selected, content)); // the campaign economy: its footprints come from the battle tables
        auto battle = take(tt::TacticalSession::create(setup, content));
        tt::PlayerCommand spawn{{0, 1, 0}, {}, tt::ScriptCreateObjectPayload{far_type, 2, sim::math::Vec3{whole(900), whole(900), Fixed{}}, reference}};
        spawn.debug = true;
        check(battle.submit(spawn));
        static_cast<void>(take(battle.step(platform::ThreadWorkerAdapter(workers))));
        const auto made = battle.script_references().size();
        if (!with_debug_types) {
            expect(made == 0, "a type outside the battle's tables is refused by the debug creation");
            continue;
        }
        const bool owner_in_battle = std::any_of(setup.players.begin(), setup.players.end(), [](const auto& row) { return row.player_id == 2; });
        expect(made == 1, "a type of another tech level is accepted by the debug creation once the battle binds the debug types (owner in battle "
            + std::to_string(owner_in_battle) + ", footprint " + std::to_string(content.economy.footprint_of(far_type) != nullptr)
            + ", disabled " + std::to_string(content.economy.disabled_types.contains(far_type)) + ", space " + std::to_string(setup.domain == tt::BattleDomain::space) + ")");
        if (reference_hash.empty()) reference_hash = battle.state_sha256();
        else expect(reference_hash == battle.state_sha256(), "the debug creation is deterministic on 1/2/4/8 workers");
    }
}

// The debug console's spawn types leave out every type that cannot build content, whatever the reason, and a strict load drops an
// unresolved Death_Projectiles name like the tolerant one (Remake 4.0 + CWH: the stock Vengeance_Catastrophic_Failure stopped a campaign).
void debug_types_admission_contracts() {
    const auto refuse = [](std::string code, std::string message) { core::Diagnostic diagnostic; diagnostic.code = std::move(code); diagnostic.message = std::move(message); return diagnostic; };
    const auto bad = [&refuse](const std::vector<std::string>& set) -> std::optional<core::Diagnostic> {
        for (const auto& name : set) if (name == "bad_a" || name == "bad_b") return refuse("EAWR-TEST-0001", "refused " + name);
        return std::nullopt;
    };
    std::vector<std::string> names;
    for (int index = 0; index < 40; ++index) names.push_back("type_" + std::string(index < 10 ? "0" : "") + std::to_string(index));
    names.insert(names.begin() + 7, "bad_a"); names.insert(names.begin() + 30, "bad_b");
    std::sort(names.begin(), names.end());
    std::vector<core::LoadNote> notes;
    const auto kept = campaign::admit_by_halves(names, bad, 160, &notes);
    expect(kept.size() == 40 && std::none_of(kept.begin(), kept.end(), [](const auto& name) { return name.starts_with("bad_"); }),
        "the types that cannot build content are left out, every other type is kept");
    expect(std::is_sorted(kept.begin(), kept.end()), "the admitted types keep their order on every peer");
    expect(notes.size() == 2 && notes.front().code == "EAWR-LOAD-0452", "each left-out type has one note");
    expect(campaign::admit_by_halves(names, bad, 3, &notes).empty(), "more refused types than the budget isolates offer no debug types");
    std::vector<std::string> clean{"a", "b", "c"};
    int calls = 0;
    const auto kept_clean = campaign::admit_by_halves(clean, [&](const auto&) { ++calls; return std::optional<core::Diagnostic>{}; }, 160, nullptr);
    expect(kept_clean == clean && calls == 1, "a clean set costs one check");
    const auto joint = campaign::admit_by_halves(clean, [&refuse](const std::vector<std::string>& set) {
        return set.size() > 1 ? std::optional<core::Diagnostic>(refuse("EAWR-TEST-0002", "only alone")) : std::nullopt; }, 160, nullptr);
    expect(joint.empty(), "types that bind alone but are refused together offer no debug types");
    auto tables = tables_for_entry();
    auto* ship = const_cast<units::UnitType*>(tables.find("Ship"));
    const auto before = take(units::combat_table(tables, units::ContentErrors::strict));
    ship->death_projectile_indices = {units::no_index};
    core::LoadNoteBuffer dropped;
    const auto strict = take(units::combat_table(tables, units::ContentErrors::strict, nullptr, &dropped));
    core::LoadNoteCollector collected; collected.merge(dropped);
    const auto notes_out = collected.snapshot();
    expect(std::any_of(notes_out.begin(), notes_out.end(), [](const auto& note) { return note.code == "EAWR-LOAD-0453" && note.object == "Ship"; }),
        "the dropped Death_Projectiles entry has a load note naming the type");
    const auto* profile = strict.find(skirmish::type_id("Ship"));
    expect(profile && profile->death_projectiles.empty() && before.profiles.size() == strict.profiles.size(),
        "a strict load drops an unresolved Death_Projectiles name and keeps the type");
}

// #5527: a spawn entry naming a FIGHTER_LOCOMOTOR type that is no Squadron (kind craft, like BFC's
// Raider_Corvette) is one single ship, not a squadron: it takes the free-spot launch (WSL-16), so two of them
// leave the bay side by side instead of on the same point. A real Squadron entry stays a squadron entry.
void craft_spawn_entry_is_single_ship() {
    auto tables = tables_for_entry();
    auto raider = *tables.find("Craft"); raider.id = "Raider";
    tables.units.push_back(raider);
    auto* station = const_cast<units::UnitType*>(tables.find("Station"));
    station->spawner->starting = {{"Squadron", units::no_index, 1}, {"Raider", units::no_index, 2}};
    station->spawner->reserves = {};
    const auto motion = take(units::motion_table(tables));
    const auto* profile = motion.squadrons.find_spawner(skirmish::type_id("Station"), 2);
    expect(profile != nullptr && profile->entries.size() == 2 && !profile->entries[0].ship
        && profile->entries[1].ship && profile->entries[1].squadron == skirmish::type_id("Raider")
        && profile->entries[1].starting == 2 && !profile->entries[1].arrival,
        "#5527: a non-Squadron craft spawn entry is one single ship launched by the free-spot search");
}

// #5527: a craft-kind entry without a CraftProfile (no Max_Speed/turn rate, so it cannot fly) has no solo
// squadron either; it stays skipped as before instead of becoming a flightless ship row.
void craft_without_profile_stays_skipped() {
    auto tables = tables_for_entry();
    auto ghost = *tables.find("Craft"); ghost.id = "Ghost";
    ghost.movement.max_speed.reset(); ghost.movement.max_rate_of_turn.reset();
    tables.units.push_back(ghost);
    auto* station = const_cast<units::UnitType*>(tables.find("Station"));
    station->spawner->starting = {{"Squadron", units::no_index, 1}, {"Ghost", units::no_index, 2}};
    station->spawner->reserves = {};
    const auto motion = take(units::motion_table(tables));
    const auto* profile = motion.squadrons.find_spawner(skirmish::type_id("Station"), 2);
    expect(profile != nullptr && profile->entries.size() == 1 && !profile->entries[0].ship
        && profile->entries[0].squadron == skirmish::type_id("Squadron"),
        "#5527: a craft entry without a CraftProfile makes no spawn row");
}

// #3956 / WSL-16, WSL-16a, WGT-10: a campaign station also launches a ship type (no squadron members) as one
// single ship: starting count 1, a lost ship is replaced from the unlimited reserve. Skirmish tables retain the
// entry and its authored reserves (#6206). The ship's own Hyperspace tag decides how it enters: with it down the reinforcement arrival lane, without
// it straight from the bay; the squadron entry always leaves the hangar. Level 2 places the "Station" row with a Tartan-like ship;
// level 4 places its own "Station4" row (a different authored station type, as in the retail level-4 station)
// with an Acclamator-like ship; the rule is the same.
void station_ship_spawn_scenario(const std::string& ship_name, const bool hyperspace, const std::uint32_t level) {
    const auto ship_type = skirmish::type_id(ship_name);
    const std::string station_name = level == 4 ? "Station4" : "Station";
    const auto build = [&](const bool campaign_policy) {
        auto tables = tables_for_entry(); tables.campaign_scene = true;
        if (level == 4) { auto clone = *tables.find("Station"); clone.id = station_name; tables.units.push_back(clone); }
        if (ship_name != "Ship") { auto clone = *tables.find("Ship"); clone.id = ship_name; tables.units.push_back(clone); }
        const_cast<units::UnitType*>(tables.find(ship_name))->campaign_hyperspace = hyperspace;
        auto* station = const_cast<units::UnitType*>(tables.find(station_name));
        station->spawner->starting = {{"Squadron", units::no_index, 1}, {ship_name, units::no_index, 1}};
        station->spawner->reserves = {{"Squadron", units::no_index, -1}, {ship_name, units::no_index, -1}};
        auto input = entry_inputs(tables); input.riders.clear(); input.types[0].escorts.clear();
        if (level == 4) {
            campaign::SpaceEntryType type; type.galactic = 8; type.tactical = station_name; type.population = whole(0);
            input.types.push_back(type); input.station_type = station_name; input.station_galactic_type = 8;
        }
        campaign::ConflictRecord record; record.id = 90; record.invader = 1; record.defender = 2;
        record.map_identity = input.map.map; record.station_level = level; record.forces = {{20, 1, 1, 10}, {30, 1, 2, 12}};
        auto result = take(campaign::build_space_entry(record, input, 100, 17));
        const auto generic = take(campaign::conflict_entry_content(result.conflict.tactical, input.map));
        const auto* generic_station = generic.motion.squadrons.find_spawner(skirmish::type_id(station_name), 2);
        expect(generic_station && generic_station->entries.size() == 2
            && generic_station->entries[1].ship && generic_station->entries[1].arrival == hyperspace
            && generic_station->entries[0].reserve == 0 && generic_station->entries[1].reserve == 0,
            "generic campaign conflict content retains single ships and zero reserves");
        if (!campaign_policy) {
            result.content.motion = take(skirmish::session_content(tables)).motion;
            // A ship-only beacon must retain its spawner even without any SquadronProfile entry.
            station->spawner->starting = {{ship_name, units::no_index, 3}};
            station->spawner->delay_seconds = whole(2);
            const auto beacon_motion = take(units::motion_table(tables));
            const auto* beacon = beacon_motion.squadrons.find_spawner(skirmish::type_id(station_name), 2);
            expect(beacon && beacon->entries.size() == 1 && beacon->entries[0].ship
                && beacon->entries[0].starting == 3 && beacon->delay_frames == 60,
                "WSL-16a: skirmish retains a ship-only spawner and converts its authored two-second delay");
        }
        return result;
    };
    const auto skirmish_like = build(false);
    const auto* skirmish_station = skirmish_like.content.motion.squadrons.find_spawner(skirmish::type_id(station_name), 2);
    expect(skirmish_station && skirmish_station->entries.size() == 2 && !skirmish_station->entries[0].ship
        && skirmish_station->entries[0].reserve == -1 && skirmish_station->entries[1].ship
        && skirmish_station->entries[1].arrival == hyperspace && skirmish_station->entries[1].reserve == -1,
        "WSL-16a: skirmish profiles retain ordinary ship entries and authored unlimited reserves (#6206)");
    const auto entry = build(true);
    const auto* profile = entry.content.motion.squadrons.find_spawner(skirmish::type_id(station_name), 2);
    expect(entry.conflict.station_level == level && profile != nullptr && profile->entries.size() == 2 && !profile->entries[0].ship && !profile->entries[0].arrival
        && profile->entries[1].ship && profile->entries[1].arrival == hyperspace
        && profile->entries[1].squadron == ship_type && profile->entries[1].starting == 1 && profile->entries[1].reserve == -1,
        ship_name + ": level " + std::to_string(level) + " campaign station keeps its ship row (starting count, unlimited reserve) and the arrival follows the Hyperspace tag");
    std::vector<std::string> reference;
    for (const auto workers : std::array<std::size_t, 4>{1, 2, 4, 8}) {
        const platform::ThreadWorkerAdapter executor(workers);
        auto battle = take(tt::TacticalSession::create(entry.conflict.tactical, entry.content));
        std::vector<std::string> hashes;
        const auto garrison_ships = [&]() {
            std::vector<sim::EntityId> ids;
            for (const auto& unit : battle.snapshot()->instances())
                if (unit.type_id == ship_type && unit.owner == 2 && unit.garrison_unit) ids.push_back(unit.entity_id);
            return ids;
        };
        // Only the station's ship may arrive by hyperspace: never its squadron craft or container.
        const auto arriving_ships = [&]() {
            std::size_t count = 0;
            for (const auto& unit : battle.snapshot()->instances()) {
                if (!unit.arrival || unit.owner != 2) continue;
                expect(unit.type_id == ship_type, ship_name + ": only the station ship arrives by hyperspace");
                ++count;
            }
            return count;
        };
        bool seen_arriving = false;
        for (unsigned tick = 0; tick < 120; ++tick) {
            hashes.push_back(take(battle.step(executor)).state_sha256);
            seen_arriving = seen_arriving || arriving_ships() != 0;
        }
        const auto first = garrison_ships();
        expect(first.size() == 1, ship_name + ": the station launches its starting ship once and holds the cap (found " + std::to_string(first.size()) + ")");
        expect(seen_arriving == hyperspace, ship_name + ": the station ship arrives by hyperspace exactly when its Hyperspace tag says so");
        expect(std::any_of(battle.snapshot()->instances().begin(), battle.snapshot()->instances().end(),
            [](const auto& unit) { return unit.type_id == skirmish::type_id("Craft") && unit.owner == 2 && !unit.arrival; }),
            ship_name + ": the station still launches its squadron from the hangar beside the ship");
        if (first.size() != 1) return;
        for (unsigned tick = 0; tick < 160; ++tick) hashes.push_back(take(battle.step(executor)).state_sha256);
        expect(arriving_ships() == 0, ship_name + ": the arrival ends and the ship is an ordinary garrison unit");
        // WU-37/39a (#6931): the mark is latched at birth, so the single ship keeps it after its hyperspace arrival
        // ends; the viewer draws its bracket flag from it.
        expect(garrison_ships() == first, ship_name + ": the station ship stays marked after its arrival ends");
        check(battle.submit({{battle.completed_tick(), 1, 77}, {first.front()}, tt::DamagePayload{whole(100000)}}));
        seen_arriving = false;
        for (unsigned tick = 0; tick < 200; ++tick) {
            hashes.push_back(take(battle.step(executor)).state_sha256);
            seen_arriving = seen_arriving || arriving_ships() != 0;
        }
        const auto again = garrison_ships();
        expect(again.size() == 1 && again.front() != first.front(),
            ship_name + ": a lost station ship is replaced from the unlimited reserve (found " + std::to_string(again.size()) + ")");
        expect(seen_arriving == hyperspace, ship_name + ": the replacement enters the same way as the first ship");
        if (workers == 1) reference = hashes;
        else expect(reference == hashes, ship_name + ": station ship launch and replacement equal on 1/2/4/8 workers");
    }
}

// WSL-16: a blocked spot means no spawn and the slot is returned; the spawn happens once the spot clears. The
// ship's reserve is finite (starting 1, reserve 0), so a slot that leaked on a blocked attempt would never launch.
void station_ship_blocked_contract() {
    auto tables = tables_for_entry(); tables.campaign_scene = true;
    auto patrol = *tables.find("Ship"); patrol.id = "Tartan"; patrol.campaign_hyperspace = false; tables.units.push_back(patrol);
    auto* station = const_cast<units::UnitType*>(tables.find("Station"));
    station->spawner->starting = {{"Tartan", units::no_index, 1}};
    station->spawner->reserves = {{"Tartan", units::no_index, 0}};
    auto input = entry_inputs(tables); input.riders.clear(); input.types[0].escorts.clear();
    campaign::ConflictRecord record; record.id = 90; record.invader = 1; record.defender = 2;
    record.map_identity = input.map.map; record.station_level = 2; record.forces = {{20, 1, 1, 10}, {30, 1, 2, 12}};
    auto entry = take(campaign::build_space_entry(record, input, 100, 17));
    // The campaign content carries no placement boxes of its own: the two opening "Ship" units get one wide enough
    // to cover the bay end and every ring spot, the station ship a small one.
    const auto box = [](const std::int64_t half) { return tt::FootprintProfile{0, tt::PlacementBox{whole(-half), whole(-half), whole(half), whole(half)}, {}}; };
    auto wide = box(5000); wide.type = skirmish::type_id("Ship");
    auto small = box(5); small.type = skirmish::type_id("Tartan");
    entry.content.economy.footprints = {wide, small};
    std::sort(entry.content.economy.footprints.begin(), entry.content.economy.footprints.end(), [](const auto& a, const auto& b) { return a.type < b.type; });
    entry.content.victory = {};
    const platform::ThreadWorkerAdapter executor(1);
    auto battle = take(tt::TacticalSession::create(entry.conflict.tactical, entry.content));
    const auto patrols = [&]() {
        std::size_t count = 0;
        for (const auto& unit : battle.snapshot()->instances())
            if (unit.type_id == skirmish::type_id("Tartan") && unit.owner == 2 && unit.garrison_unit) ++count;
        return count;
    };
    for (unsigned tick = 0; tick < 400; ++tick) take(battle.step(executor));
    expect(patrols() == 0, "no free spot beside the bay: the station ship is not created");
    std::vector<sim::EntityId> blockers;
    for (const auto& unit : battle.snapshot()->instances()) if (unit.type_id == skirmish::type_id("Ship")) blockers.push_back(unit.entity_id);
    expect(blockers.size() == 2, "both opening ships are live blockers");
    for (const auto id : blockers) check(battle.submit({{battle.completed_tick(), 1, 77 + id}, {id}, tt::DamagePayload{whole(100000)}}));
    for (unsigned tick = 0; tick < 400; ++tick) take(battle.step(executor));
    expect(patrols() == 1, "once the spot clears the station ship spawns from the returned slot (found " + std::to_string(patrols()) + ")");
}

void station_ship_spawn_contracts() {
    craft_spawn_entry_is_single_ship();
    craft_without_profile_stays_skipped();
    station_ship_spawn_scenario("Tartan", true, 2);        // level-2 station: a Hyperspace=Yes ship hyperspaces in
    station_ship_spawn_scenario("Acclamator", true, 4);    // level-4 station row: a Hyperspace=Yes ship, same rule
    station_ship_spawn_scenario("Tartan", false, 2);       // a modded Hyperspace=no flips it to the bay launch
    station_ship_spawn_scenario("Acclamator", false, 4);
    station_ship_blocked_contract();
}

void commander_contracts() {
    std::vector<std::string> reference;
    for (const auto workers : {1U,2U,4U,8U}) for (const auto scenario : {0U,1U,2U,3U,4U,5U,6U,7U,8U,9U}) {
        auto tables=tables_for_entry(); tables.campaign_scene=true;
        units::NamedConstant cap; cap.tag="Credit_Cap_Per_Planet"; cap.value=whole(10000); tables.constants.scalars.push_back(cap);
        auto* commander=const_cast<units::UnitType*>(tables.find("Commander"));
        commander->production.battlefield_bonuses={{"Defense",0,Fixed::from_ratio(1,4).value(),{},false,true},{"Reveal",0,{},Fixed::from_ratio(1,2).value(),true,true}, {"Disabled",0,whole(1),whole(1),true,false}};
        if(scenario==1) tables.campaign_ability_locks={{1,"Commander","Defense",false}};
        if(scenario==4) { commander->production.battlefield_bonuses[0].category=7; commander->production.battlefield_bonuses[1].category=7; }
        if(scenario==5) { commander->production.battlefield_bonuses[0].enabled=false; tables.campaign_ability_locks={{1,"Commander","Defense",true}}; }
        auto input=entry_inputs(tables); input.structures.clear(); input.station_type.clear(); input.types[0].escorts.clear();
        // WGT-21/49/50: an authored officer's name is not a dispatch key.
        commander->id = "Mod_Officer";
        input.types[3].tactical = "Mod_Officer";
        for (auto& rider : input.riders) if (rider.force.type == 4) rider.tactical = "Mod_Officer";
        for (auto& lock : tables.campaign_ability_locks) lock.type = "Mod_Officer";
        if (scenario == 8) commander->production.battlefield_bonuses.push_back(
            {"OtherCategory",8,Fixed::from_ratio(1,8).value(),Fixed::from_ratio(1,4).value(),false,true});
        input.sides.push_back({3,"Rebel",{},false}); input.upgrade_players={{1,"Rebel",true,{1,3},{},{},{}},{2,"Empire",true,{2},{},{},{}},{3,"Rebel",true,{1,3},{},{},{}}};
        // This fixture adds an allied ship after entry. Declare its scene owner
        // through a harmless modifier instead of relying on an unused side.
        units::UnitType ally_binding; ally_binding.id="CommanderAllyBinding";
        ally_binding.affiliation="Rebel"; ally_binding.production.upgrade_object=true;
        tables.units.push_back(ally_binding); input.upgrade_players.back().planet={ally_binding.id};
        for (const auto a : {1U,2U,3U}) for (const auto b : {1U,2U,3U}) {
            const bool allied=a==b || (a!=2 && b!=2); input.relations.push_back({a,b,allied,!allied});
        }
        for(auto& faction:input.map.factions) faction.space_unit_cap=30;
        campaign::ConflictRecord record; record.id=90; record.invader=1; record.defender=2; record.map_identity=input.map.map;
        record.forces={{20,1,1,10},{22,1,1,10},{23,3,1,10},{30,2,2,12}};
        if(scenario==3 || scenario==4 || scenario==9) input.riders.push_back({{26,4,1,10},"Mod_Officer",23,{}, {}});
        auto entry=take(campaign::build_space_entry(record,input,100,17));
        if (scenario == 9) {
            auto& host = *std::find_if(entry.start.setup.units.begin(), entry.start.setup.units.end(), [](const auto& unit) { return unit.entity_id == 20; });
            auto& other = *std::find_if(entry.start.setup.units.begin(), entry.start.setup.units.end(), [](const auto& unit) { return unit.entity_id == 22; });
            other.contained.push_back(host.contained.back()); host.contained.pop_back();
            other.contained.back().parent = 22;
        }
        for(auto& unit:entry.start.setup.units) {
            unit.position={unit.entity_id==20?whole(5000):unit.entity_id==22?whole(scenario==6?2000:300):Fixed{}, {},{}}; unit.rotation=sim::math::identity_quat();
        }
        entry.start.setup.units.push_back({25,skirmish::type_id("Ship"),3,{scenario==6?whole(300):whole(800),{},{}},sim::math::identity_quat(),{}});
        std::sort(entry.start.setup.units.begin(),entry.start.setup.units.end(),[](const auto&a,const auto&b){return a.entity_id<b.entity_id;});
        entry.conflict.tactical=entry.start.setup;
        campaign::SpaceRuleInputs rules; rules.players={{1,whole(100),0,5,1,{},false,{}},{2,whole(100),0,5,1,{},true,{}}};
        check(campaign::apply_space_rules(entry,input.map,rules));
        auto& content=entry.content; content.victory={}; content.motion.squadrons={};
        tt::SensorProfile own_sensor; own_sensor.type_id=skirmish::type_id("Ship"); own_sensor.reveal_range=whole(100);
        tt::SensorProfile enemy_sensor; enemy_sensor.type_id=skirmish::type_id("ReserveShip"); enemy_sensor.reveal_range=whole(700);
        content.sensors={own_sensor,enemy_sensor};
        std::sort(content.sensors.begin(),content.sensors.end(),[](const auto&a,const auto&b){return a.type_id<b.type_id;});
        tt::CombatProfile shooter; shooter.type_id=skirmish::type_id("ReserveShip"); shooter.max_attack_distance=whole(700);
        tt::WeaponProfile weapon; weapon.range=whole(700); weapon.pulse_count=1; weapon.cone_width=whole(175); weapon.cone_height=whole(160);
        weapon.opportunity_when_idle=true; weapon.opportunity_when_targeting=true; weapon.shot=tt::ShotProfile{whole(10),0,whole(25),whole(700),true,true,{}}; shooter.weapons={weapon};
        tt::CombatProfile target; target.type_id=skirmish::type_id("Ship"); target.collision=tt::CollisionBox{{whole(-10),whole(-10),whole(-10)},{whole(10),whole(10),whole(10)}};
        content.combat.profiles={shooter,target}; std::sort(content.combat.profiles.begin(),content.combat.profiles.end(),[](const auto&a,const auto&b){return a.type_id<b.type_id;});
        if (scenario==2 || scenario==7) {
            tt::FogRules fog; fog.map_left=whole(-1000); fog.map_top=whole(1000); fog.cell_size=whole(100);
            fog.cells_wide=64; fog.cells_tall=32; fog.service_period=1; fog.ramp_down_step=238; content.fog=fog;
        }
        if (scenario == 2) {
            auto negative = content;
            auto& profiles = negative.economy.command_bonuses;
            const auto reveal = std::find_if(profiles.begin(), profiles.end(), [](const auto& profile) {
                return profile.battlefield && profile.reveal_delta != Fixed{};
            });
            expect(reveal != profiles.end(), "REVIEW F3: campaign reveal profile exists");
            if (reveal != profiles.end()) {
                reveal->reveal_delta = Fixed::from_ratio(-3, 4).value();
                auto other = *reveal; other.slot += 1000; other.bonus.stacking_category = 123;
                profiles.push_back(other);
                std::sort(profiles.begin(), profiles.end(), [](const auto& a, const auto& b) {
                    return std::pair{a.type, a.slot} < std::pair{b.type, b.slot};
                });
                auto live_negative = tt::TacticalSession::create(entry.conflict.tactical, negative);
                auto fresh_negative = tt::TacticalSession::create(entry.conflict.tactical, negative);
                expect(live_negative && fresh_negative, "REVIEW F3: valid negative-aggregate GC sessions create");
                if (live_negative && fresh_negative) {
                    const auto saved = live_negative.value().save_checkpoint_state();
                    expect(static_cast<bool>(saved), "REVIEW F3: valid negative-aggregate GC checkpoint saves");
                    if (saved) {
                        const auto loaded = fresh_negative.value().load_checkpoint_state(saved.value());
                        expect(static_cast<bool>(loaded), "REVIEW F3: negative-aggregate GC checkpoint must load");
                        if (loaded) {
                            platform::ThreadWorkerAdapter negative_executor(workers);
                            (void)take(live_negative.value().step(negative_executor));
                            (void)take(fresh_negative.value().step(negative_executor));
                            expect(live_negative.value().state_sha256() == fresh_negative.value().state_sha256(),
                                "WBR-01: negative GC checkpoint continuation preserves the complete signed ledger and fog");
                        }
                    }
                }
            }
        }
        auto session=take(tt::TacticalSession::create(entry.conflict.tactical,content)); platform::ThreadWorkerAdapter executor(workers);
        const auto reveal=[&](tt::TacticalSession& live,sim::EntityId id){auto view=live.snapshot();return std::find_if(view->instances().begin(),view->instances().end(),[id](const auto&u){return u.entity_id==id;})->reveal_range;};
        const auto initial_reveal=whole(scenario==8?175:150);
        expect(reveal(session,22)==initial_reveal && reveal(session,25)==whole(150),"limbo rider reveal applies to owner and playable ally, disabled handler contributes nothing");
        if (scenario==2 || scenario==7) expect(session.fog_cells()->values(0)[10*64+15]==255,"stationary ship initially holds the bonus-only fog cell");
        const sim::EntityId victim=scenario==6?25:22;
        check(session.submit({{0,2,0},{30},tt::AttackPayload{victim}})); check(session.submit({{1,2,1},{30},tt::StopPayload{}}));
        if(scenario==2 || scenario==9) check(session.submit({{2,1,0},{20},tt::DamagePayload{whole(1000)}}));
        (void)take(session.step(executor));
        if (scenario==7) check(session.stage_remove(20));
        const auto identity=checkpoint::tactical_identities(entry.conflict.tactical.content_identity);
        auto bytes=take(checkpoint::save_tactical_checkpoint(session,session.pending_commands(),checkpoint::default_seats(entry.conflict.tactical),identity));
        checkpoint::TacticalSessionFactory factory=[&](const tt::TacticalReplay& replay){return tt::TacticalSession::from_replay(replay,content);};
        auto restored=take(checkpoint::load_tactical_checkpoint(bytes,identity,factory,executor));
        std::vector<std::string> hashes;
        for(unsigned frame=1;frame<30;++frame){auto step=take(session.step(executor)); hashes.push_back(step.state_sha256); expect(take(restored.session.step(executor)).state_sha256==step.state_sha256,"fresh checkpoint preserves player modifiers and queued carrier death");}
        const auto amount=scenario==8?Fixed::from_ratio(25,4).value()
            :(scenario==0 || scenario==3 || scenario==4 || scenario==5 || scenario==9)?Fixed::from_ratio(15,2).value():whole(10);
        expect(session.durability_state(victim)->hull==sim::math::subtract(whole(100),amount).value(),"player defence qualifies unrelated recipient type; explicit lock and carrier death remove the source before impact");
        if(scenario==2 || scenario==7) {
            expect(reveal(session,22)==whole(100) && reveal(session,25)==whole(100),"carrier death removes both rider player-ledger effects, including allied reveal");
            expect(session.fog_cells()->values(0)[10*64+15]==0,"range-change event releases stationary bonus-only fog cells, including after staged removal and fresh checkpoint");
        }
        if (scenario == 9) expect(reveal(session,22)==whole(150) && reveal(session,25)==whole(150),
            "removing one same-category source preserves the surviving commander's defence and allied reveal");
        if(workers==1) reference.insert(reference.end(),hashes.begin(),hashes.end());
        else expect(std::equal(hashes.begin(),hashes.end(),reference.begin()+static_cast<std::ptrdiff_t>(scenario*hashes.size())),"commander continuation is identical on 1/2/4/8 workers");
    }
    for (const auto enabled : {false, true}) {
        auto tables = tables_for_entry(); tables.campaign_scene = true;
        units::NamedConstant cap; cap.tag = "Credit_Cap_Per_Planet"; cap.value = whole(10000); tables.constants.scalars.push_back(cap);
        auto* commander = const_cast<units::UnitType*>(tables.find("Commander"));
        commander->production.retreat_prevention = {{"Custom_Retreat", enabled}};
        auto input = entry_inputs(tables); input.structures.clear(); input.station_type.clear(); input.types[0].escorts.clear();
        for (auto& faction : input.map.factions) faction.space_unit_cap = 30;
        campaign::ConflictRecord record; record.id = 90; record.invader = 1; record.defender = 2; record.map_identity = input.map.map;
        record.forces = {{20, 1, 1, 10}, {22, 1, 1, 10}, {23, 3, 1, 10}, {30, 2, 2, 12}};
        auto entry = take(campaign::build_space_entry(record, input, 100, 17));
        campaign::SpaceRuleInputs rules; rules.players = {{1, whole(100), 0, 5, 1, {}, false, {}}, {2, whole(100), 0, 5, 1, {}, true, {}}};
        check(campaign::apply_space_rules(entry, input.map, rules));
        entry.content.victory = {};
        entry.content.retreat.emplace(); entry.content.retreat->rules.campaign = true;
        entry.content.retreat->rules.players = {{1, 1, true}, {2, 1, true}};
        auto session = take(tt::TacticalSession::create(entry.conflict.tactical, entry.content));
        const auto views = session.retreat_views();
        const auto refusal = [&](tt::PlayerId player) {
            return std::find_if(views.begin(), views.end(), [&](const auto& row) { return row.player == player; })->refusal;
        };
        expect(refusal(1) == (enabled ? tt::RetreatRefusal::prevention : tt::RetreatRefusal::none)
            && refusal(2) == tt::RetreatRefusal::none,
            "WRP-02: authored rider enabled state controls its own player's retreat gate");
    }
}

void ai_retreat_completion() {
    namespace auth = script::authoritative;
    std::vector<std::string> reference;
    std::vector<std::uint8_t> reference_replay;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        tt::TacticalSetup initial; initial.seed = 17;
        initial.players = {{1, 1, 1, tt::player_flag_commandable}, {2, 2, 2, tt::player_flag_commandable}};
        initial.cinematic_seats = {{1, true}, {2, false}};
        initial.units = {{20, 1, 1}, {30, 1, 2, {whole(1000), {}, {}}}};
        tt::TacticalContent content;
        content.motion.rules = {whole(45), whole(100)};
        content.motion.profiles.push_back({1, whole(1), whole(1), whole(1), whole(1), whole(1)});
        tt::DurabilityProfile hull; hull.type_id = 1; hull.max_hull = whole(100); content.durability.profiles.push_back(hull);
        content.victory.condition = tt::VictoryCondition::all_enemy_units_destroyed;
        content.victory.relevant_types = {1}; content.victory.contenders = content.victory.controlled_players = {1, 2};
        content.retreat.emplace(); content.retreat->rules.campaign = true;
        content.retreat->rules.players = {{1, 2, true}, {2, 2, true}};
        content.retreat->actors = {{20, 1, true, true, true, true}, {30, 2, true, true, true, true}};
        script::foc::AiSetup ai; ai.seed = initial.seed; ai.perception.campaign_game = true;
        ai.players = {{1, "REBEL", false, false, {}, true}, {2, "EMPIRE", false, true, {}}};
        ai.freestore_module = "AI.LUA";
        ai.campaign_can_retreat = [](const auto& snapshot, const auto player) {
            return std::any_of(snapshot.retreat_views().begin(), snapshot.retreat_views().end(), [&](const auto& view) {
                return view.player == player && view.state.phase == tt::RetreatPhase::idle && view.refusal == tt::RetreatRefusal::none;
            });
        };
        ai.campaign_retreat_order = [](const tt::PlayerId player) {
            return core::Result<auth::TacticalOrder>::success({player, {}, tt::RetreatPayload{tt::RetreatAction::start}});
        };
        auto prepared = take(script::foc::prepare_session(ai, {{"AI.LUA",
            "function Base_Definitions() ServiceRate = 1000; UnitServiceRate = 1000 end\n"
            "function main() coroutine.yield(true) end\nfunction On_Unit_Service(unit) end\n"},
            {"Data/Scripts/Library/PGAICommands.lua", "EnemyContrastTypes = {}; FriendlyContrastTypes = {}; function Base_Definitions() end\n"}}));
        auto child = take(auth::ScriptedTacticalSession::create(take(tt::TacticalSession::create(initial, content)), std::move(prepared.scripts)));
        check(prepared.bind(child));
        const platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        const std::array start{tt::retreat_command({0, 2, 1}, tt::RetreatAction::start)};
        for (std::uint32_t tick = 0; tick < 240; ++tick) {
            const auto stepped = take(child.step(executor, tick == 0 ? std::span<const tt::PlayerCommand>(start) : std::span<const tt::PlayerCommand>{}));
            expect(stepped.scripts.diagnostics.empty(), "AI withdrawal service has no script diagnostics");
            hashes.push_back(stepped.state_sha256);
            if (child.world().outcome() && child.completed_tick() > child.world().outcome()->end_tick) break;
        }
        expect(child.world().retreat_state().phase == tt::RetreatPhase::escaped, "AI retreat reaches escaped without a viewer");
        expect(child.world().outcome() && child.world().outcome()->winner == 1
            && child.completed_tick() > child.world().outcome()->end_tick, "AI escape ends the battle for the enemy winner");
        const auto replay = child.record();
        expect(std::none_of(replay.commands.begin(), replay.commands.end(), [](const auto& command) {
            return std::holds_alternative<tt::RetreatCinematicPayload>(command.payload);
        }), "disabled AI cinematics complete escape with zero playback commands");
        const auto bytes = take(tt::write_replay(replay));
        auto replayed = take(tt::TacticalSession::from_replay(take(tt::parse_replay(bytes)), content));
        for (std::uint64_t tick = 0; tick < replay.final_tick_count; ++tick) (void)take(replayed.step(executor));
        expect(replayed.state_sha256() == child.world().state_sha256(), "recorded AI retreat and completion replay exactly");
        if (workers == 1) { reference = hashes; reference_replay = bytes; }
        else expect(reference == hashes && reference_replay == bytes, "AI retreat hashes and replay bytes equal on 1/2/4/8 workers");
    }
}
// #8171 / D10: the agreed multiplayer difficulty entry is turned into a LEVEL once, and each AI slot then reads that level
// from its own player type. No entry name has to match across player types.
void mp_ai_difficulty_contracts() {
    using campaign::MpAgreedLevel;
    using campaign::MpAiDifficulty;
    using campaign::MpLevelEntries;
    const MpLevelEntries stock{"Easy_Default", "Normal_Default", "Hard_Default"};
    const MpLevelEntries skirmish{"Easy_Skirmish", "Medium_Skirmish", "Hard_Skirmish"}; // a skirmish-style player type
    const MpLevelEntries minor{"Easy_Minor", "Normal_Minor", "Hard_Minor"};
    const MpLevelEntries story{"Easy_Story", "", "Hard_Story"};
    const MpLevelEntries none{};
    const std::array types{stock, skirmish, minor, story};
    const auto level = [&](const std::string_view agreed, const MpLevelEntries& campaign_entries) {
        return campaign::agreed_mp_level(agreed, campaign_entries, types);
    };
    // The lobby agrees Normal_Default for every room; it is the stock Normal name, so the level is Normal.
    expect(level("Normal_Default", stock).level == tt::AiLevel::normal && !level("Normal_Default", stock).assumed,
        "the campaign's own lobby entries turn the agreed name into its level");
    expect(level("normal_default", none).level == tt::AiLevel::normal && !level("normal_default", none).assumed,
        "without campaign entries any player type that authors the name gives its level, in any case");
    expect(level("Easy_Minor", stock).level == tt::AiLevel::easy && level("Hard_Story", stock).level == tt::AiLevel::hard,
        "a name only a differently named player type authors still maps to its level");
    expect(level("Hard_Default", none).level == tt::AiLevel::hard, "the stock name of a level is the level");
    expect(campaign::agreed_mp_level("Easy_Default", none, {}).level == tt::AiLevel::easy,
        "with no player types at all the stock names still read as their level");
    // A name two player types map to different levels is not a match; unknown names are Normal, never a refusal.
    const MpLevelEntries clash{"Shared", "", ""}, clash_other{"", "", "Shared"};
    const std::array clashing{clash, clash_other};
    const auto ambiguous = campaign::agreed_mp_level("Shared", none, clashing);
    expect(ambiguous.level == tt::AiLevel::normal && ambiguous.assumed, "a name that two types map to different levels is assumed Normal");
    const auto unknown = level("Nothing_Authors_This", none);
    expect(unknown.level == tt::AiLevel::normal && unknown.assumed, "an unknown agreed name is assumed Normal, not refused");
    expect(campaign::agreed_mp_level("", none, {}).assumed, "an empty agreed name is assumed Normal");

    // The same agreed level reaches each faction's own entry name.
    for (const auto agreed : {tt::AiLevel::easy, tt::AiLevel::normal, tt::AiLevel::hard}) {
        const std::size_t at = agreed == tt::AiLevel::easy ? 0U : agreed == tt::AiLevel::normal ? 1U : 2U;
        for (const auto* entries : {&stock, &skirmish, &minor}) {
            const auto chosen = campaign::choose_mp_ai_difficulty(*entries, agreed);
            expect(chosen.level == agreed && chosen.adjustment == (*entries)[at] && chosen.source == MpAiDifficulty::Source::level_entry,
                "each player type runs its own entry for the agreed level, whatever its entry names are");
        }
    }
    const auto no_normal = campaign::choose_mp_ai_difficulty(story, tt::AiLevel::normal);
    expect(no_normal.source == MpAiDifficulty::Source::engine_default && no_normal.adjustment.empty()
        && no_normal.level == tt::AiLevel::normal, "a type with neither the level nor a Normal entry runs the engine default");
    const auto fallback = campaign::choose_mp_ai_difficulty(MpLevelEntries{"", "Only_Normal", ""}, tt::AiLevel::hard);
    expect(fallback.source == MpAiDifficulty::Source::normal_entry && fallback.adjustment == "Only_Normal"
        && fallback.level == tt::AiLevel::normal, "a type with no entry for the level uses its Normal entry");
    const auto empty_type = campaign::choose_mp_ai_difficulty(none, tt::AiLevel::hard);
    expect(empty_type.source == MpAiDifficulty::Source::engine_default && empty_type.adjustment.empty()
        && empty_type.level == tt::AiLevel::hard, "a type that authors no entries runs the engine default at the agreed level");
}
} // namespace space_entry_test
