#include "unit_tables_support.hpp"
#include "eawr/skirmish/start.hpp"
#include "../../src/sim/tactical/combat_internal.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace unit_tables_test_support {
// #270 ranking rules (space-targeting R-09) on invented sets; the FoC sets are checked in foc_fleet.
void priority_rules() {
    using eawr::units::attack_priority;
    using eawr::units::hard_point_priority;
    using eawr::units::HardpointType;
    using eawr::units::PriorityMatch;
    using eawr::units::unlisted_priority;
    const auto weight = [](const char* text) { return Fixed::from_decimal(text).value(); };
    const auto candidate = [](const char* id, const std::uint32_t categories, const std::uint32_t properties) {
        eawr::units::UnitType unit;
        unit.id = id;
        unit.category_bits = categories;
        unit.property_bits = properties;
        return unit;
    };
    // Categories: 1 Fighter, 2 Bomber, 4 Corvette, 8 Capital. Properties: 1 SmallShip, 2 NotOpportunityTarget.
    eawr::units::TargetingPrioritySet set;
    set.attack_priorities = {{"Fighter", weight("3.0"), PriorityMatch::category, 1},
                             {"Bomber", weight("2.0"), PriorityMatch::category, 2},
                             {"Hero_Ship", weight("0.5"), PriorityMatch::type, 0},
                             {"Ace_Fighter", weight("6.0"), PriorityMatch::type, 0},
                             {"SmallShip", weight("5.0"), PriorityMatch::property, 1}};
    set.unit_exclusions = {"Asteroid", "Hero_Ship"};
    set.category_exclusion_bits = 8;
    set.property_exclusion_bits = 2;

    const auto score = [&](const eawr::units::UnitType& unit) { return attack_priority(set, unit); };
    expect(score(candidate("X", 1, 0)) == weight("3.0"), "a category entry gives its weight");
    expect(score(candidate("XY", 3, 0)) == weight("2.0"), "several matching categories take the smallest weight");
    expect(score(candidate("Corvette", 4, 0)) == unlisted_priority, "an unlisted category still has a priority");
    expect(unlisted_priority > weight("1000000"), "unlisted ranks after every listed weight");
    expect(score(candidate("hero_ship", 8, 2)) == weight("0.5"),
           "an exact type entry wins over its categories and every exclusion");
    expect(score(candidate("Ace_Fighter", 1, 0)) == weight("6.0"), "an exact type entry wins over a smaller category weight");
    expect(!score(candidate("asteroid", 0, 0)), "a type exclusion gives no priority");
    expect(!score(candidate("Capital", 8, 0)), "a category exclusion gives no priority");
    expect(!score(candidate("Tagged_Fighter", 1, 2)), "a property exclusion gives no priority");
    expect(score(candidate("Small_Capital", 8, 1)) == weight("5.0"), "a listed property overrides a category exclusion");
    expect(score(candidate("Small_Fighter", 1, 1)) == weight("5.0"),
           "the first matching property entry replaces a smaller category score (FoC order rule)");
    set.attack_priorities.push_back({"Fighter", weight("1.0"), PriorityMatch::category, 1});
    expect(score(candidate("Small_Fighter", 1, 1)) == weight("1.0"), "a later category entry takes the minimum again");

    const eawr::units::TargetingPrioritySet empty;
    expect(attack_priority(empty, candidate("X", 1, 0)) == unlisted_priority, "an empty set ranks everything unlisted");

    set.hard_point_priorities = {"Shield_Generator", "engine", "Fighter_Bay"};
    set.hard_point_exclusions = {"Fighter_Bay", "Weapon_Laser"};
    expect(hard_point_priority(set, HardpointType::shield_generator) == weight("1.0") &&
               hard_point_priority(set, HardpointType::engine) == weight("2.0"),
           "hardpoint priority is the 1-based list position, without case");
    expect(hard_point_priority(set, HardpointType::fighter_bay) == weight("3.0"), "a listed hardpoint ignores its exclusion");
    expect(!hard_point_priority(set, HardpointType::weapon_laser), "an excluded hardpoint has no priority");
    expect(hard_point_priority(set, HardpointType::tractor_beam) == unlisted_priority, "an unlisted hardpoint ranks last");
}

// PU-08/09: authored perturbations exercise the loader, compiler, named gates and
// observable payments. This test also compiles against the pre-fix interfaces.
static void income_authoring_contracts() {
    namespace tactical = eawr::sim::tactical;
    const auto whole = [](const int value) { return Fixed::from_integer(value).value(); };
    const auto station_id = eawr::assets::object_type_crc("Skirmish_Test_Base");
    const auto make_xml = [](const std::string& fields, const std::string& bonus) {
        auto xml = units_xml("3600", "Unit_Select_Test");
        const std::string old = "<Income_Stream_Ability Name=\"Test_Income\"><Base_Income_Value>30</Base_Income_Value><Base_Interval_In_Secs>10</Base_Interval_In_Secs></Income_Stream_Ability>";
        const std::string replacement = "<Income_Stream_Ability Name=\"Test_Income\"><Base_Income_Value>90</Base_Income_Value>"
            "<Base_Interval_In_Secs>1</Base_Interval_In_Secs><Split_Income_With_Allies>Yes</Split_Income_With_Allies>"
            + fields + "</Income_Stream_Ability>" + bonus;
        xml.replace(xml.find(old), old.size(), replacement);
        return xml;
    };
    struct Case { const char* fields; const char* bonus; bool dock; const char* owner; const char* ally;
        const char* lock_name{"Income_Dock"}; };
    const auto dock = R"(<Income_Stream_Mod_Ability Name="Income_Dock"><Initially_Enabled>No</Initially_Enabled>
        <Activation_Style>Skirmish_Automatic</Activation_Style><Income_Additive_Value>30</Income_Additive_Value>
        </Income_Stream_Mod_Ability>)";
    const Case cases[]{
        {"", "", false, "1", "1"},
        {"<Initially_Enabled>No</Initially_Enabled>", "", false, "0", "0"},
        {"<Initially_Enabled>No</Initially_Enabled>", "", true, "1", "1", "Test_Income"},
        {"<Activation_Style>Space_Automatic</Activation_Style>", "", false, "1", "1"},
        {"<Activation_Style>Global_Automatic</Activation_Style>", "", false, "1", "1"},
        {"<Activation_Style>Combat_Automatic</Activation_Style>", "", false, "1", "1"},
        {"<Activation_Style>Skirmish_Automatic</Activation_Style>", "", false, "1", "1"},
        {"<Activation_Style>Ground_Automatic</Activation_Style>", "", false, "0", "0"},
        {"<Activation_Style>Galactic_Automatic</Activation_Style>", "", false, "0", "0"},
        {"<Activation_Style>User_Input</Activation_Style>", "", false, "0", "0"},
        {"<Activation_Style>Take_Damage</Activation_Style>", "", false, "0", "0"},
        {"<Activation_Style>Invalid</Activation_Style>", "", false, "0", "0"},
        {"", dock, false, "1", "1"},
        {"", dock, true, "1.33333333", "1.33333333"},
        {"", R"(<Income_Stream_Mod_Ability Name="Income_Dock"><Initially_Enabled>Yes</Initially_Enabled>
            <Income_Additive_Value>30</Income_Additive_Value></Income_Stream_Mod_Ability>)", false, "1.33333333", "1.33333333"},
        {"", R"(<Income_Stream_Mod_Ability Name="Income_Dock"><Initially_Enabled>Yes</Initially_Enabled>
            <Activation_Style>User_Input</Activation_Style><Income_Additive_Value>30</Income_Additive_Value>
            </Income_Stream_Mod_Ability>)", true, "1", "1"},
        {"<Full_Amount_To_Everyone>Yes</Full_Amount_To_Everyone>", "", false, "3", "3"},
        {"<Split_Favors_Owner>Yes</Split_Favors_Owner><Owner_Income_Percentage>0.6</Owner_Income_Percentage>"
            "<Full_Amount_To_Everyone>Yes</Full_Amount_To_Everyone>", "", false, "1.8", "0.4"},
        {"<Split_Favors_Owner>Yes</Split_Favors_Owner>", "", false, "0", "1"},
        {"<Split_Favors_Owner>Yes</Split_Favors_Owner><Owner_Income_Percentage>1</Owner_Income_Percentage>", "", false, "3", "0"},
        {"<Split_Favors_Owner>Yes</Split_Favors_Owner><Owner_Income_Percentage>2</Owner_Income_Percentage>", "", false, "0", "1"},
    };
    TempTree tree;
    for (const auto& row : cases) {
        write_fixture(tree.root, make_xml(row.fields, row.bonus));
        const auto loaded = load(tree.root, models(-40.0F));
        expect(loaded.tables.has_value(), "PU-08 authored income fixture loads");
        if (!loaded.tables) continue;
        eawr::skirmish::SkirmishStart start;
        start.setup.seed = 6236;
        start.setup.players = {{1, 0, 1, 1}, {2, 0, 1, 1}, {3, 0, 1, 1}};
        start.setup.units = {{1, station_id, 1, {}, eawr::sim::math::identity_quat(), {}}};
        auto compiled = eawr::skirmish::economy_rules(start, {}, *loaded.tables);
        auto abilities = eawr::units::ability_table(*loaded.tables);
        expect(compiled && abilities, "PU-08 authored income content compiles");
        if (!compiled || !abilities) continue;
        compiled.value().players = {{1, {}, 100, false, {}}, {2, {}, 100, false, {}}, {3, {}, 100, false, {}}};
        tactical::DurabilityTable health;
        if (row.dock) {
            tactical::DurabilityProfile station;
            station.type_id = station_id;
            station.max_hull = whole(1000);
            tactical::HardpointProfile point;
            point.destroyable = true;
            point.max_health = whole(50);
            point.special_ability_name = row.lock_name;
            station.hardpoints.push_back(point);
            health.profiles.push_back(station);
        }
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto created = tactical::TacticalSession::create(start.setup, {}, health, {}, {}, {}, {}, abilities.value(), compiled.value());
            expect(static_cast<bool>(created), "PU-08 income payment session creates");
            if (!created) continue;
            eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            for (unsigned tick = 1; tick <= 3; ++tick) {
                const auto step = created.value().step(executor);
                expect(static_cast<bool>(step), "PU-08 income payment step succeeds");
                if (!step) break;
                hashes.push_back(step.value().state_sha256);
                for (const auto& account : created.value().ledgers()) {
                    const auto rate = Fixed::from_decimal(account.player == 1 ? row.owner : row.ally).value();
                    const auto difference = account.credits.raw() - rate.raw() * tick;
                    expect(difference >= -6 && difference <= 6, "PU-08/09 authored gates and owner/allied split set the actual balance");
                }
            }
            if (reference.empty()) reference = hashes;
            else expect(hashes == reference, "PU-08/09 authored income hashes equal on 1/2/4/8 workers");
        }
    }
    // An upgrade object's disabled nested modifier must not attach to existing streams.
    for (const auto enabled : {"Yes", "No"}) {
        auto xml = make_xml("", "");
        const std::string source = "<StarBase Name=\"Skirmish_Test_Base\">";
        xml.insert(xml.find(source) + source.size(),
            "<Tactical_Buildable_Objects_Multiplayer>Rebel, Income_Upgrade</Tactical_Buildable_Objects_Multiplayer>");
        const std::string upgrade = std::string(R"(<UpgradeObject Name="Income_Upgrade"><Affiliation>Rebel</Affiliation>
            <Tactical_Health>1</Tactical_Health><Tactical_Build_Cost_Multiplayer>1</Tactical_Build_Cost_Multiplayer>
            <Tactical_Build_Time_Seconds>1</Tactical_Build_Time_Seconds><Tactical_Production_Queue>Tactical_Upgrades</Tactical_Production_Queue>
            <Abilities SubObjectList="Yes"><Income_Stream_Mod_Ability Name="Upgrade_Income"><Target_Stream_Source>Skirmish_Test_Base</Target_Stream_Source>
            <Income_Multiplier>2</Income_Multiplier><Initially_Enabled>)") + enabled
            + "</Initially_Enabled></Income_Stream_Mod_Ability></Abilities></UpgradeObject>";
        xml.insert(xml.find("</Objects>"), upgrade);
        write_fixture(tree.root, xml);
        // Production lists resolve faction tokens through the catalog; without
        // this definition the upgrade is never reached by the source's menu.
        write(tree.root / "XML" / "FactionFiles.xml", "<Faction_Files><File>Income_Factions.xml</File></Faction_Files>");
        write(tree.root / "XML" / "Income_Factions.xml", "<Factions><Faction Name=\"Rebel\" /></Factions>");
        const auto loaded = load(tree.root, models(-40.0F));
        expect(loaded.tables.has_value(), "PU-08 upgrade income authoring loads");
        if (!loaded.tables) continue;
        eawr::skirmish::SkirmishStart start;
        const auto faction = eawr::skirmish::faction_id("Rebel");
        start.setup.players = {{1, 0, faction, 1}};
        start.setup.units = {{1, station_id, 1, {}, eawr::sim::math::identity_quat(), {}}};
        auto compiled = eawr::skirmish::economy_rules(start, {}, *loaded.tables);
        expect(static_cast<bool>(compiled), "PU-08 upgrade income content compiles");
        if (!compiled) continue;
        compiled.value().players = {{1, whole(10), 100, false, {}}};
        const auto upgrade_id = eawr::skirmish::type_id("Income_Upgrade");
        const auto* profile = compiled.value().upgrade(upgrade_id);
        expect(profile && profile->income_modifiers.size() == 1, "PU-08 upgrade retains its authored income modifier");
        if (!profile) continue;
        auto created = tactical::TacticalSession::create(start.setup, {}, {}, {}, {}, {}, {}, {}, compiled.value());
        expect(static_cast<bool>(created), "PU-08 upgrade income session creates");
        if (!created) continue;
        expect(static_cast<bool>(created.value().submit({{0, 1, 0}, {1}, tactical::BuyPayload{upgrade_id}})),
            "PU-08 income upgrade purchase submits");
        Fixed previous;
        for (unsigned tick = 1; tick <= 40; ++tick) {
            const auto step = created.value().step(eawr::sim::InlineExecutor{});
            expect(static_cast<bool>(step), "PU-08 purchased income upgrade steps");
            if (!step) break;
            const auto& account = created.value().ledgers().front();
            if (tick == 40) {
                expect(!account.completed.empty(), "PU-08 authored income upgrade was actually completed");
                expect(account.credits.raw() - previous.raw() == whole(std::string_view(enabled) == "Yes" ? 6 : 3).raw(),
                    "PU-08 only the initially enabled upgrade changes live stream income");
            }
            previous = account.credits;
        }
    }
    // Every newly consumed tag changes identity through real XML loading.
    write_fixture(tree.root, make_xml("", ""));
    const auto baseline = load(tree.root, models(-40.0F));
    if (baseline.tables) for (const auto field : {"<Initially_Enabled>No</Initially_Enabled>",
        "<Activation_Style>User_Input</Activation_Style>", "<Split_Favors_Owner>Yes</Split_Favors_Owner>",
        "<Owner_Income_Percentage>0.6</Owner_Income_Percentage>"}) {
        write_fixture(tree.root, make_xml(field, ""));
        const auto changed = load(tree.root, models(-40.0F));
        expect(changed.tables && eawr::units::content_identity(*changed.tables) != eawr::units::content_identity(*baseline.tables),
            "PU-08/09 income authoring changes replay content identity");
    }
    const auto local_bonus = [](const char* style, const char* enabled = "Yes") {
        return std::string("<Income_Stream_Mod_Ability Name=\"Local_Income\">")
            + "<Initially_Enabled>" + enabled + "</Initially_Enabled>"
            + "<Income_Additive_Value>30</Income_Additive_Value>"
            + "<Activation_Style>" + style + "</Activation_Style>"
            + "</Income_Stream_Mod_Ability>";
    };
    write_fixture(tree.root, make_xml("", local_bonus("Combat_Automatic")));
    const auto automatic = load(tree.root, models(-40.0F));
    write_fixture(tree.root, make_xml("", local_bonus("User_Input")));
    const auto manual = load(tree.root, models(-40.0F));
    write_fixture(tree.root, make_xml("", local_bonus("Combat_Automatic", "No")));
    const auto disabled = load(tree.root, models(-40.0F));
    expect(automatic.tables && manual.tables && disabled.tables, "PU-08 local modifier identity fixtures load");
    if (automatic.tables && manual.tables && disabled.tables) {
        expect(eawr::units::content_identity(*automatic.tables) != eawr::units::content_identity(*manual.tables),
            "PU-08 local modifier activation changes content identity without Target_Stream_Source");
        expect(eawr::units::content_identity(*automatic.tables) != eawr::units::content_identity(*disabled.tables),
            "PU-08 local modifier initial enablement changes content identity without Target_Stream_Source");
    }
}

// SHC-01: a concrete XML spelling does not bypass the shared space shield consumers.
static void shield_class_consumers() {
    namespace t = eawr::sim::tactical;
    namespace d = t::detail;
    const auto q = [](const int value) { return Fixed::from_integer(value).value(); };
    const auto source_id = eawr::assets::object_type_crc("Shield_Command");
    const auto target_id = eawr::assets::object_type_crc("Shield_Target");
    for (const std::string spelling : {"SpaceUnit", "UniqueUnit", "TransportUnit", "SpaceBuildable",
        "SpecialStructure", "DummyStructure", "Template", "GenericHeroUnit", "HeroUnit", "SpaceHero",
        "Space_Indigenous_Unit", "Space_Unit", "UnderConstructionShip", "SpaceFauna", "Freighter",
        "Props_Wave", "SpaceProp", "Mission_Object", "MiscObject", "Dummy"}) {
        for (const bool override_values : {false, true}) {
            TempTree tree;
            auto xml = units_xml("3600", "Unit_Select_Test");
            const auto points = override_values ? 240 : 100;
            const auto refresh = override_values ? 19 : 7;
            const auto radius = override_values ? 170 : 80;
            const auto armor = override_values ? "Shield_Capital" : "Shield_Frigate";
            const auto amount = override_values ? "0.5" : "0.25";
            const std::string fields = "<Shield_Points>" + std::to_string(points) + "</Shield_Points>"
                "<Shield_Refresh_Rate>" + std::to_string(refresh) + "</Shield_Refresh_Rate>"
                "<Shield_Armor_Type>" + armor + "</Shield_Armor_Type>"
                "<Passive_Missile_Shield_Radius>" + std::to_string(radius) + "</Passive_Missile_Shield_Radius>";
            const auto concrete = spelling == "Template" ? std::string{"SpaceUnit"} : spelling;
            const std::string definitions =
                "<Template Name=\"Shield_Base\"><Variant_Of_Existing_Type>Test_Frigate</Variant_Of_Existing_Type>"
                "<SpaceBehavior>SHIELDED, SIMPLE_SPACE_LOCOMOTOR, REVEAL</SpaceBehavior>"
                + (spelling == "Template" ? fields : std::string{
                    "<Shield_Points>100</Shield_Points><Shield_Refresh_Rate>7</Shield_Refresh_Rate>"
                    "<Shield_Armor_Type>Shield_Frigate</Shield_Armor_Type>"
                    "<Passive_Missile_Shield_Radius>80</Passive_Missile_Shield_Radius>"}) + "</Template>"
                "<" + concrete + " Name=\"Shield_Target\"><Variant_Of_Existing_Type>Shield_Base</Variant_Of_Existing_Type>"
                + (override_values && spelling != "Template" ? fields : "") + "</" + concrete + ">"
                "<" + concrete + " Name=\"Shield_Command\"><Variant_Of_Existing_Type>Test_Fighter</Variant_Of_Existing_Type>"
                "<Abilities SubObjectList=\"Yes\"><Combat_Bonus_Ability Name=\"Shield_Bonus\">"
                "<Activation_Style>Space_Automatic</Activation_Style><Applicable_Unit_Types>Shield_Target</Applicable_Unit_Types>"
                "<Shield_Bonus_Percentage>" + amount + "</Shield_Bonus_Percentage>"
                "</Combat_Bonus_Ability></Abilities></" + concrete + ">";
            xml.insert(xml.rfind("</Objects>"), definitions);
            write_fixture(tree.root, xml);
            const auto loaded = load(tree.root, models(-40.0F), "Normal_Default", t::BattleDomain::space,
                {"Shield_Target", "Shield_Command"});
            expect(loaded.tables.has_value(), "SHC-01: cross-class shield XML loads");
            if (!loaded.tables) continue;
            const auto health = eawr::units::durability_table(*loaded.tables);
            const auto combat = eawr::units::combat_table(*loaded.tables);
            expect(health && health.value().damage && combat, "SHC-01: authored shields bind live profiles");
            if (!health || !health.value().damage || !combat) continue;
            const auto* target = health.value().find(target_id);
            const auto* defender = combat.value().find(target_id);
            const auto types = eawr::units::damage_type_index(*loaded.tables);
            expect(target && target->max_shields == q(points) && target->shield_refresh == q(refresh)
                && target->shield_armor_type == types.armor(armor), "SHC-01: inherited and overridden shield values reach durability");
            if (!target || !defender) continue;
            t::DurabilityState state;
            state.hull = target->max_hull;
            state.shields = q(points);
            // The state mirrors the profile's hardpoint list: apply_hit and recharge refuse a mismatch.
            for (const auto& hardpoint : target->hardpoints) state.hardpoints.push_back(hardpoint.max_health);
            state.disabled.assign(target->hardpoints.size(), false);
            t::Hit hit;
            hit.amount = q(40); hit.projectile = true; hit.damage_type = types.damage("Damage_Fighter");
            hit.allow_diminishing_firepower = false;
            const auto damaged = t::apply_hit(*target, *health.value().damage, state, hit, 0);
            const auto absorbed = override_values ? 40 : 10;
            expect(damaged && state.shields == q(points - absorbed), "SHC-01: shield armor changes actual absorption");
            const auto recharged = t::recharge_shields(*target, *health.value().damage, state, 90);
            expect(recharged && state.shields == q(std::min(points, points - absorbed + refresh)),
                "SHC-01: authored refresh changes actual shield recovery");
            eawr::skirmish::SkirmishStart start;
            start.setup.players = {{1, 1, 1, t::player_flag_commandable}};
            start.setup.units = {{1, source_id, 1, {}, eawr::sim::math::identity_quat(), {}},
                {2, target_id, 1, {}, eawr::sim::math::identity_quat(), {}}};
            const auto economy = eawr::skirmish::economy_rules(start, {}, *loaded.tables);
            expect(static_cast<bool>(economy), "SHC-01: cross-class shield command compiles");
            if (!economy) continue;
            std::vector<std::string> reference;
            for (const auto workers : {1U, 2U, 4U, 8U}) {
                const eawr::platform::ThreadWorkerAdapter executor(workers);
                auto session = t::TacticalSession::create(start.setup, {}, health.value(), {}, {}, combat.value(), {}, {}, economy.value());
                expect(static_cast<bool>(session), "SHC-01: shield command session creates");
                if (!session) continue;
                const auto step = session.value().step(executor);
                const auto current = session.value().durability_state(2);
                expect(step && current && current->shields == q(override_values ? 360 : 125),
                    "SHC-01: authored shield bonus changes the live recipient's shields");
                if (step) {
                    const std::vector<std::string> hashes{step.value().state_sha256};
                    if (reference.empty()) reference = hashes;
                    else expect(hashes == reference, "SHC-01: live shield bonus is equal on 1/2/4/8 workers");
                }
                d::CombatWorld world;
                world.units.resize(1);
                world.units.front().id = 1;
                world.units.front().owner = 1;
                world.units.front().profile = defender;
                const std::vector<d::ProjectileDefenceAbilityInput> inputs(1);
                const auto prepared = d::prepare_projectile_defences(world, inputs, executor);
                const auto& sources = world.projectile_defences.sources;
                expect(prepared && sources.size() == 1 && sources.front().passive_shield
                    && sources.front().radius() == q(radius), "SHC-01: authored passive radius reaches the live defence registry");
            }
        }
    }
}

static void unique_shield_leech_consumer() {
    namespace t = eawr::sim::tactical;
    const auto q = [](const int value) { return Fixed::from_integer(value).value(); };
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    xml.insert(xml.rfind("</Objects>"), R"(
      <UniqueUnit Name="Leech_Source"><Variant_Of_Existing_Type>Test_Frigate</Variant_Of_Existing_Type>
        <Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability><Type>LEECH_SHIELDS</Type>
          <Recharge_Seconds>5</Recharge_Seconds><GUI_Activated_Ability_Name>Named_Leech</GUI_Activated_Ability_Name>
        </Unit_Ability></Unit_Abilities_Data>
        <Abilities SubObjectList="Yes"><Leech_Shields_Ability Name="Named_Leech">
          <Activation_Style>User_Input</Activation_Style><Activation_Min_Range>1</Activation_Min_Range>
          <Activation_Max_Range>500</Activation_Max_Range><Applicable_Unit_Types>Leech_Target</Applicable_Unit_Types>
          <Applicable_Unit_Categories>Frigate</Applicable_Unit_Categories><Duration_In_Secs>2.1</Duration_In_Secs>
          <Shield_Damage_Per_Second>90</Shield_Damage_Per_Second><Damage_Multiplier>0.5</Damage_Multiplier>
          <Beam_Bone_Name>Root</Beam_Bone_Name><Beam_Color>10,20,30,40</Beam_Color><Beam_Frames>7</Beam_Frames>
          <Beam_Width>2</Beam_Width><Beam_Texture_Name>leech.tga</Beam_Texture_Name>
          <Beam_Effect_Name>Leech_Lightning</Beam_Effect_Name><Leech_Effect>Leech_Particle</Leech_Effect>
        </Leech_Shields_Ability></Abilities>
      </UniqueUnit>
      <UniqueUnit Name="Leech_Target"><Variant_Of_Existing_Type>Test_Frigate</Variant_Of_Existing_Type>
        <SpaceBehavior>SHIELDED, SIMPLE_SPACE_LOCOMOTOR, REVEAL</SpaceBehavior>
        <Shield_Points>100</Shield_Points><Shield_Refresh_Rate>0</Shield_Refresh_Rate>
      </UniqueUnit>)");
    write_fixture(tree.root, xml);
    // WHD-01: LEECH_SHIELDS needs a surviving special-weapon hardpoint on the source type; the fixture's first
    // hardpoint becomes one so the activation is admitted.
    std::string points{hardpoints_xml};
    const std::string laser = "HARD_POINT_WEAPON_LASER";
    points.replace(points.find(laser), laser.size(), "HARD_POINT_WEAPON_SPECIAL");
    write(tree.root / "XML" / "eawr_hardpoints.xml", points);
    const auto loaded = load(tree.root, models(-40.0F), "Normal_Default", t::BattleDomain::space,
        {"Leech_Source", "Leech_Target"});
    if (!loaded.tables) return;
    const auto source_id = eawr::assets::object_type_crc("Leech_Source");
    const auto target_id = eawr::assets::object_type_crc("Leech_Target");
    const auto abilities = eawr::units::ability_table(*loaded.tables, std::vector<t::PlayerId>{1, 2});
    const auto health = eawr::units::durability_table(*loaded.tables);
    auto combat = eawr::units::combat_table(*loaded.tables);
    expect(abilities && health && combat, "SHC-01 WLS-01: UniqueUnit leech XML binds all runtime tables");
    if (!abilities || !health || !combat) return;
    const auto* holder = abilities.value().find(source_id);
    const auto handler = holder ? std::find_if(holder->special.begin(), holder->special.end(), [](const auto& row) {
        return row.kind == t::SpecialAbilityKind::leech_shields;
    }) : std::vector<t::SpecialAbilityProfile>::const_iterator{};
    expect(holder && handler != holder->special.end(), "SHC-01: UniqueUnit binds its named shield-leech handler");
    if (!holder || handler == holder->special.end()) return;
    expect(handler->beam_min_range == q(1) && handler->beam_max_range == q(500)
        && handler->damage_per_frame == q(3) && handler->leech_damage_bonus == Fixed::from_ratio(1, 2).value()
        && handler->leech_duration_frames == 62 && handler->filter.applicable_categories != 0
        && handler->leech_colour == std::array<std::uint8_t, 4>{10, 20, 30, 40}
        && handler->beam_owner_bone == "Root" && handler->leech_beam_frames == 7 && handler->leech_beam_width == q(2)
        && handler->leech_texture == "leech.tga" && handler->leech_lightning == "Leech_Lightning"
        && handler->leech_effect == "Leech_Particle", "SHC-01: UniqueUnit retains authored drain, filters and presentation fields");
    for (auto& profile : combat.value().profiles) profile.weapons.clear();
    std::vector<t::SensorProfile> sensors{{source_id, q(1000)}, {target_id, q(1000)}};
    std::sort(sensors.begin(), sensors.end(), [](const auto& a, const auto& b) { return a.type_id < b.type_id; });
    t::TacticalSetup setup;
    setup.players = {{1, 1, 1, t::player_flag_commandable}, {2, 2, 2, t::player_flag_commandable}};
    setup.units = {{1, source_id, 1, {}, eawr::sim::math::identity_quat(), {}},
        {2, target_id, 2, point(raw(100), 0, 0), eawr::sim::math::identity_quat(), {}}};
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto session = t::TacticalSession::create(setup, sensors, health.value(), {}, {}, combat.value(), {}, abilities.value());
        expect(static_cast<bool>(session), "SHC-01: UniqueUnit shield-leech session creates");
        if (!session) continue;
        expect(static_cast<bool>(session.value().submit({{0, 1, 0}, {1},
            t::AbilityPayload{t::AbilityKind::leech_shields, t::AbilityAction::activate, 2}})),
            "SHC-01: UniqueUnit targeted shield-leech command submits");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (int tick = 0; tick < 3; ++tick) {
            const auto step = session.value().step(executor);
            expect(static_cast<bool>(step), "SHC-01: UniqueUnit shield drain steps");
            if (step) hashes.push_back(step.value().state_sha256);
        }
        const auto state = session.value().durability_state(2);
        expect(state && state->shields < q(100), "SHC-01: UniqueUnit named handler drains the live enemy shield");
        if (reference.empty()) reference = hashes;
        else expect(hashes == reference, "SHC-01: UniqueUnit shield leech is equal on 1/2/4/8 workers");
    }
}

void content_identity() {
    shield_class_consumers();
    unique_shield_leech_consumer();
    income_authoring_contracts();
    // Duplicate names are a known catalog seam (legacy #3741), not a retail overlay rule.
    // Pin today's deterministic winner position until separate indexed entries are supported.
    {
        TempTree tree;
        write_fixture(tree.root, units_xml("3600", "Unit_Select_Test"));
        write(tree.root / "XML" / "GameObjectFiles.xml",
            "<Game_Object_Files><File>eawr_units.xml</File><File>later.xml</File></Game_Object_Files>");
        write(tree.root / "XML" / "later.xml",
            "<Objects><SpaceUnit Name=\"Test_Frigate\"><Tactical_Health>7200</Tactical_Health></SpaceUnit></Objects>");
        const auto loaded = load(tree.root, models(-40.0F));
        expect(loaded.tables.has_value(), "PL-20: later-file duplicate fixture loads");
        if (loaded.tables) {
            const auto* duplicate = loaded.tables->find("Test_Frigate");
            // #3741: the first registration answers lookups, so the frigate keeps its place before the squadron.
            const auto* earlier = loaded.tables->find("Test_Squadron");
            expect(duplicate && earlier && duplicate->table_order < earlier->table_order,
                "PL-20: duplicate names answer with the first registration, which precedes the squadron (PL-20)");
            expect(std::count_if(loaded.tables->units.begin(), loaded.tables->units.end(),
                [](const auto& unit) { return unit.id == "Test_Frigate"; }) == 1,
                "PL-20: duplicate fixture exposes the existing single-winner catalog seam");
        }
    }
    TempTree tree;
    write_fixture(tree.root, units_xml("3600", "Unit_Select_Test"));
    const auto first = load(tree.root, models(-40.0F));
    const auto second = load(tree.root, models(-40.0F));
    if (!first.tables || !second.tables) return;
    const auto identity = eawr::units::content_identity(*first.tables);
    {
        auto reveal = *first.tables;
        auto& bonuses = reveal.units.front().production.battlefield_bonuses;
        expect(bonuses.empty(), "WBR-01: ordinary fixture has no reveal extension");
        expect(eawr::units::canonical_encoding(reveal) == eawr::units::canonical_encoding(*first.tables),
            "WBR-01: absent reveal source preserves the complete encoding");
        eawr::units::BattlefieldBonus bonus; bonus.name = "Mod_Reveal"; bonus.category = 7;
        bonus.reveal_delta = Fixed::from_raw(raw(1) / 2); bonus.all_allies = true;
        bonuses.push_back(bonus);
        const auto extended = eawr::units::content_identity(reveal);
        expect(extended != identity, "WBR-01: actual skirmish reveal contribution enters identity");
        for (unsigned field = 0; field != 5; ++field) {
            auto changed = reveal; auto& row = changed.units.front().production.battlefield_bonuses.front();
            if (field == 0) row.reveal_delta = Fixed::from_raw(raw(1) / 4);
            if (field == 1) row.category = 8;
            if (field == 2) row.all_allies = false;
            if (field == 3) row.enabled = !row.enabled;
            if (field == 4) row.name = "Other_Reveal";
            expect(eawr::units::content_identity(changed) != extended, "WBR-01: each admitted reveal field is identity-bound");
        }
        // WBR-02..04: the other ledger fields are identity-bound through their own extension, and a closure that
        // authors none of them keeps the reveal-only encoding.
        for (unsigned field = 0; field != 4; ++field) {
            auto changed = reveal; auto& row = changed.units.front().production.battlefield_bonuses.front();
            if (field == 0) row.stealth_delta = Fixed::from_raw(raw(1) / 2);
            if (field == 1) row.capture_delta = Fixed::from_raw(-raw(1) / 2);
            if (field == 2) row.special_weapons = true;
            if (field == 3) row.reverse = true;
            expect(eawr::units::content_identity(changed) != extended, "WBR-02..04: each ledger field is identity-bound");
        }
        reveal.units.front().production.battlefield_bonuses.clear();
        expect(eawr::units::content_identity(reveal) == identity, "WBR-01: clearing the only contribution removes its marker");
    }
    expect(identity == eawr::units::content_identity(*second.tables), "identity is stable across loads");
    {
        auto pads = *first.tables;
        pads.domain = eawr::sim::tactical::BattleDomain::land;
        for (auto& unit : pads.units) { unit.capture_point = false; unit.build_pad = false; }
        expect(!pads.units.empty(), "pad-only identity fixture has a unit");
        if (!pads.units.empty()) {
            pads.units.front().build_pad = true;
            pads.pad_ai_build_multiplier = Fixed{};
            auto changed_pad = pads;
            changed_pad.pad_ai_build_multiplier = Fixed::from_raw(Fixed::scale);
            expect(eawr::units::content_identity(pads) != eawr::units::content_identity(changed_pad),
                "PADS-v1 binds land build pads without capture points");
            auto changed_prebuilt = pads;
            changed_prebuilt.units.front().respects_prebuilt_base = false;
            expect(eawr::units::content_identity(pads) != eawr::units::content_identity(changed_prebuilt),
                "land pad identity binds the prebuilt-respect flag");
            pads.domain = eawr::sim::tactical::BattleDomain::space;
            changed_pad.domain = pads.domain;
            expect(eawr::units::content_identity(pads) == eawr::units::content_identity(changed_pad),
                "a space build pad without capture does not enable PADS-v1");
            pads.campaign_scene = true;
            pads.units.front().capture_radius.reset();
            pads.units.front().capture_seconds.reset();
            const auto prior = eawr::units::content_identity(pads);
            pads.units.front().capture_radius = Fixed::from_raw(200 * Fixed::scale);
            pads.units.front().capture_seconds = Fixed::from_raw(2 * Fixed::scale);
            expect(eawr::units::content_identity(pads) == prior, "LC-92: campaign pad proximity preserves the old PADS-v1 slots");
        }
    }
    // LC-68: the bombardment card's two fields belong to a land table's identity and never to a space table's.
    for (const auto domain : {eawr::sim::tactical::BattleDomain::space, eawr::sim::tactical::BattleDomain::land}) {
        const bool land = domain == eawr::sim::tactical::BattleDomain::land;
        auto plain = *first.tables;
        plain.domain = domain;
        eawr::units::BattlefieldBonus bonus;
        bonus.name = "Test_Orbit";
        plain.units.front().production.battlefield_bonuses.push_back(bonus);
        auto consumed = plain;
        consumed.units.front().consume_after_bombard = true;
        auto term = plain;
        term.units.front().production.battlefield_bonuses.front().planetary_bombardment = true;
        for (const auto* card : {&consumed, &term})
            expect((eawr::units::canonical_encoding(*card) != eawr::units::canonical_encoding(plain)) == land
                    && (eawr::units::content_identity(*card) != eawr::units::content_identity(plain)) == land,
                land ? "LC-68: a land table's identity includes the bombardment card"
                     : "LC-68: a space table's identity is unchanged by the bombardment card");
    }
    // PL-20: table_order is the object's place in the authored files, whatever its name hashes to.
    {
        const auto xml = units_xml("3600", "Unit_Select_Test");
        std::vector<std::pair<std::size_t, std::uint64_t>> placed;
        for (const auto& unit : first.tables->units) {
            const auto at = xml.find("Name=\"" + unit.id + "\"");
            if (at != std::string::npos) placed.emplace_back(at, unit.table_order);
        }
        std::sort(placed.begin(), placed.end());
        expect(placed.size() > 2, "PL-20: the fixture's types have document positions");
        expect(std::is_sorted(placed.begin(), placed.end(), [](const auto& a, const auto& b) { return a.second < b.second; })
                && std::adjacent_find(placed.begin(), placed.end(), [](const auto& a, const auto& b) { return a.second == b.second; }) == placed.end(),
            "PL-20: table_order follows the authored document order");
    }

    const auto moved = load(tree.root, models(-41.0F));
    if (moved.tables) expect(identity != eawr::units::content_identity(*moved.tables), "a moved bone changes the identity");

    write_fixture(tree.root, units_xml("3600", "Unit_Select_Other"));
    const auto unread = load(tree.root, models(-40.0F));
    if (unread.tables) expect(identity == eawr::units::content_identity(*unread.tables), "unread tags do not change it");

    write_fixture(tree.root, units_xml("3601", "Unit_Select_Test"));
    const auto changed = load(tree.root, models(-40.0F));
    if (changed.tables) expect(identity != eawr::units::content_identity(*changed.tables), "a changed value changes it");

    eawr::sim::Replay replay;
    replay.tick_numerator = 1;
    replay.tick_denominator = 30;
    replay.content_identity = identity;
    auto bytes = eawr::sim::write_replay(replay);
    expect(static_cast<bool>(bytes), "replay with the unit identity writes");
    if (!bytes) return;
    auto parsed = eawr::sim::parse_replay(bytes.value());
    expect(parsed && parsed.value().content_identity == identity, "the replay header carries the unit identity");

    auto modifier_xml = units_xml("3600", "Unit_Select_Test");
    const std::string fighter_tag = "<SpaceUnit Name=\"Test_Fighter\">";
    const auto fighter_offset = modifier_xml.find(fighter_tag);
    expect(fighter_offset != std::string::npos, "income modifier fixture finds a loaded space type");
    if (fighter_offset == std::string::npos) return;
    const std::string modifier_tags = R"(
      <Previous_Upgrade_Level_Type>Test_Base</Previous_Upgrade_Level_Type>
      <Next_Upgrade_Level_Type> Test_Next_Upgrade </Next_Upgrade_Level_Type>
      <Abilities SubObjectList="Yes"><Income_Stream_Mod_Ability Name="Fixture_Income_Mod">
        <Target_Stream_Source>Skirmish_Test_Base</Target_Stream_Source>
        <Activation_Style>Space_Automatic</Activation_Style>
        <Affects_All_Allied_Sources>Yes</Affects_All_Allied_Sources>
        <Stacking_Category>7</Stacking_Category><Income_Multiplier>1.2</Income_Multiplier>
        <Income_Additive_Value>3</Income_Additive_Value><Interval_Multiplier>0.5</Interval_Multiplier>
        <Reverse_Application_Logic>Yes</Reverse_Application_Logic>
      </Income_Stream_Mod_Ability></Abilities>)";
    modifier_xml.insert(fighter_offset + fighter_tag.size(), modifier_tags);
    write_fixture(tree.root, modifier_xml);
    const auto modifier_loaded = load(tree.root, models(-40.0F));
    expect(modifier_loaded.tables.has_value(), "WBP-25 modifier fields parse through validated unit loading");
    if (!modifier_loaded.tables) return;
    const auto* fighter = modifier_loaded.tables->find("Test_Fighter");
    expect(fighter && fighter->production.income_bonuses.size() == 1, "one authored modifier loads");
    if (!fighter || fighter->production.income_bonuses.size() != 1) return;
    const auto& bonus = fighter->production.income_bonuses.front();
    expect(bonus.name == "Fixture_Income_Mod" && bonus.target_source == "Skirmish_Test_Base"
        && bonus.activation_style == "Space_Automatic" && bonus.all_allied_sources && bonus.reverse
        && bonus.stacking_category == 7 && bonus.multiplier == Fixed::from_decimal("1.2").value()
        && bonus.additive == Fixed::from_integer(3).value()
        && bonus.interval_multiplier == Fixed::from_decimal("0.5").value(), "WBP-25 all modifier fields retain their authored values");
    expect(fighter->production.removes_previous == "Test_Base", "WBP-24 previous upgrade destruction defaults to true");
    expect(fighter->production.next_upgrade == "Test_Next_Upgrade", "WPR-63: authored menu successor is trimmed");
    auto menu_only = *modifier_loaded.tables;
    menu_only.units[static_cast<std::size_t>(fighter - modifier_loaded.tables->units.data())].production.next_upgrade.clear();
    expect(eawr::units::content_identity(menu_only) == eawr::units::content_identity(*modifier_loaded.tables),
        "WPR-63: menu successor metadata is outside replay content identity");
    const auto modifier_identity = eawr::units::content_identity(*modifier_loaded.tables);
    const auto fighter_index = static_cast<std::size_t>(fighter - modifier_loaded.tables->units.data());
    for (int field = 0; field < 5; ++field) {
        auto variant = *modifier_loaded.tables;
        auto& changed_bonus = variant.units[fighter_index].production.income_bonuses.front();
        switch (field) {
        case 0: changed_bonus.interval_multiplier = Fixed::from_integer(2).value(); break;
        case 1: changed_bonus.activation_style = "Ground_Automatic"; break;
        case 2: changed_bonus.stacking_category = 8; break;
        case 3: changed_bonus.all_allied_sources = false; break;
        default: changed_bonus.reverse = false; break;
        }
        expect(eawr::units::content_identity(variant) != modifier_identity, "each new runtime modifier field binds content identity");
    }
    modifier_xml.insert(fighter_offset + fighter_tag.size(), "<Destroy_Previous_Upgrade_Level>No</Destroy_Previous_Upgrade_Level>");
    write_fixture(tree.root, modifier_xml);
    const auto retained = load(tree.root, models(-40.0F));
    expect(retained.tables && retained.tables->find("Test_Fighter")->production.removes_previous.empty(),
        "WBP-24 explicit false preserves the previous upgrade level");
    modifier_xml.insert(fighter_offset + fighter_tag.size(),
        "<Tactical_Destruction_Decrements_Tech_Level>Yes</Tactical_Destruction_Decrements_Tech_Level>");
    write_fixture(tree.root, modifier_xml);
    const auto lossy = load(tree.root, models(-40.0F));
    expect(lossy.tables && retained.tables && lossy.tables->find("Test_Fighter")->production.loss_lowers_tech
        && !retained.tables->find("Test_Fighter")->production.loss_lowers_tech
        && eawr::units::content_identity(*lossy.tables) != eawr::units::content_identity(*retained.tables),
        "WPR-87: the authored tech loss loads and binds content identity");
    auto command_xml = units_xml("3600", "Unit_Select_Test");
    command_xml.insert(command_xml.find(fighter_tag) + fighter_tag.size(), R"(
      <Unique_Space_Unit>Test_Frigate</Unique_Space_Unit>
      <Unique_Ground_Unit>Test_Fighter</Unique_Ground_Unit>
      <Abilities SubObjectList="Yes"><Combat_Bonus_Ability Name="Fixture_Command">
        <Activation_Style>Space_Automatic</Activation_Style>
        <Specific_Faction>Empire</Specific_Faction><Stacking_Category>3</Stacking_Category>
        <Applicable_Unit_Types>Test_Frigate</Applicable_Unit_Types>
        <Excluded_Unit_Types>Test_Fighter</Excluded_Unit_Types>
        <Health_Bonus_Percentage>-0.25</Health_Bonus_Percentage>
      </Combat_Bonus_Ability></Abilities>)");
    write_fixture(tree.root, command_xml);
    const auto command = load(tree.root, models(-40.0F));
    expect(command.tables.has_value(), "WHE-53 command source fields load");
    if (!command.tables) return;
    const auto* source = command.tables->find("Test_Fighter");
    expect(source && source->production.combat_bonuses.size() == 1, "one passive command bonus loads");
    if (!source || source->production.combat_bonuses.size() != 1) return;
    const auto& passive = source->production.combat_bonuses.front();
    expect(passive.enabled && passive.specific_faction == "Empire" && passive.stacking_category == 3
        && passive.percentages[0] == Fixed::from_decimal("-0.25").value()
        && passive.excluded_containers == std::vector<eawr::sim::tactical::TypeId>{eawr::assets::object_type_crc("Test_Frigate"),
            eawr::assets::object_type_crc("Test_Fighter")}
        && passive.filter.excluded_types == std::vector<eawr::sim::tactical::TypeId>{eawr::assets::object_type_crc("Test_Fighter")},
        "WHE-13/14/55 faction, default enablement, container and signed percentage retain authored values");
    const auto command_identity = eawr::units::content_identity(*command.tables);
    const auto source_index = static_cast<std::size_t>(source - command.tables->units.data());
    for (unsigned field = 0; field < 4; ++field) {
        auto variant = *command.tables;
        auto& value = variant.units[source_index].production.combat_bonuses.front();
        if (field == 0) value.specific_faction = "Rebel";
        else if (field == 1) value.enabled = false;
        else if (field == 2) value.excluded_containers.clear();
        else value.filter.excluded_types.clear();
        expect(eawr::units::content_identity(variant) != command_identity, "command eligibility binds content identity");
    }
    eawr::skirmish::SkirmishStart command_start;
    command_start.setup.players = {{1, 0, 1, 1}};
    const auto compiled = eawr::skirmish::economy_rules(command_start, {}, *command.tables);
    expect(compiled && compiled.value().command_bonuses.size() == 1
        && compiled.value().command_bonuses.front().bonus.applicable.empty()
        && compiled.value().command_bonuses.front().specific_faction == eawr::assets::object_type_crc("Empire"),
        "WHE-13: unique container exclusion wins even over an explicitly allowed type");
    auto allowed_tables = *command.tables;
    auto& allowed = allowed_tables.units[source_index].production.combat_bonuses.front();
    allowed.excluded_containers.clear();
    allowed.filter.excluded_types.push_back(eawr::assets::object_type_crc("Test_Frigate"));
    std::sort(allowed.filter.excluded_types.begin(), allowed.filter.excluded_types.end());
    const auto exact = eawr::skirmish::economy_rules(command_start, {}, allowed_tables);
    expect(exact && exact.value().command_bonuses.front().bonus.applicable
        == std::vector<eawr::sim::tactical::TypeId>{eawr::assets::object_type_crc("Test_Frigate")},
        "WHE-14: exact allowed type bypasses ordinary exclusions");
    allowed.filter.applicable_types.clear();
    allowed.filter.applicable_categories = allowed_tables.find("Test_Frigate")->category_bits;
    const auto excluded = eawr::skirmish::economy_rules(command_start, {}, allowed_tables);
    expect(excluded && !std::binary_search(excluded.value().command_bonuses.front().bonus.applicable.begin(),
        excluded.value().command_bonuses.front().bonus.applicable.end(), eawr::assets::object_type_crc("Test_Frigate")),
        "WHE-14: category match retains exact type exclusions");
    allowed.enabled = false;
    const auto disabled = eawr::skirmish::economy_rules(command_start, {}, allowed_tables);
    expect(disabled && disabled.value().command_bonuses.empty(), "WHE-11: disabled passive source never registers");

    // ABG-05: XML must reach the existing creation-self gate, not just the parsed row.
    namespace tactical = eawr::sim::tactical;
    std::optional<std::array<std::uint8_t, 32>> default_self_identity;
    for (const std::string field : {"", "<Apply_Special_Ability_To_Self_On_Creation>No</Apply_Special_Ability_To_Self_On_Creation>",
             "<Apply_Special_Ability_To_Self_On_Creation>Yes</Apply_Special_Ability_To_Self_On_Creation>"}) {
        const bool self = field.find("Yes") != std::string::npos;
        auto self_xml = units_xml("3600", "Unit_Select_Test");
        self_xml.insert(self_xml.find(fighter_tag) + fighter_tag.size(),
            "<Abilities SubObjectList=\"Yes\"><Combat_Bonus_Ability Name=\"Fixture_Self\">"
            "<Activation_Style>Space_Automatic</Activation_Style>" + field
            + "<Applicable_Unit_Types>Test_Fighter,Test_Frigate</Applicable_Unit_Types>"
              "<Health_Bonus_Percentage>-0.25</Health_Bonus_Percentage></Combat_Bonus_Ability></Abilities>");
        write_fixture(tree.root, self_xml);
        const auto loaded_self = load(tree.root, models(-40.0F));
        expect(loaded_self.tables.has_value(), "ABG-05: authored creation-self fixture loads");
        if (!loaded_self.tables) continue;
        const auto self_identity = eawr::units::content_identity(*loaded_self.tables);
        if (!default_self_identity) default_self_identity = self_identity;
        expect((self_identity != *default_self_identity) == self,
            "ABG-05: true changes identity; omitted and explicit false are equivalent");
        const auto source_type = eawr::assets::object_type_crc("Test_Fighter");
        const auto target_type = eawr::assets::object_type_crc("Test_Frigate");
        eawr::skirmish::SkirmishStart start;
        start.setup.seed = 7644;
        start.setup.players = {{1, 0, 1, 1}};
        start.setup.units = {{1, source_type, 1, {}, eawr::sim::math::identity_quat(), {}},
            {2, target_type, 1, {}, eawr::sim::math::identity_quat(), {}}};
        auto rules = eawr::skirmish::economy_rules(start, {}, *loaded_self.tables);
        expect(rules && rules.value().command_bonuses.size() == 1
            && rules.value().command_bonuses.front().apply_to_self == self,
            "ABG-05: authored flag reaches the creation-notification profile");
        if (!rules) continue;
        rules.value().players = {{1, {}, 100, false, {}}};
        tactical::DurabilityTable health;
        for (const auto type : {source_type, target_type}) {
            tactical::DurabilityProfile profile;
            profile.type_id = type;
            profile.max_hull = Fixed::from_raw(raw(100));
            health.profiles.push_back(profile);
        }
        std::sort(health.profiles.begin(), health.profiles.end(), [](const auto& a, const auto& b) { return a.type_id < b.type_id; });
        std::vector<std::string> self_reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            auto created = tactical::TacticalSession::create(start.setup, {}, health, {}, {}, {}, {}, {}, rules.value());
            expect(static_cast<bool>(created), "ABG-05: creation-self session creates");
            if (!created) continue;
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            std::vector<std::string> hashes;
            for (unsigned tick = 0; tick < 3; ++tick) {
                const auto stepped = created.value().step(executor);
                expect(static_cast<bool>(stepped), "ABG-05: creation-self step succeeds");
                if (!stepped) break;
                hashes.push_back(stepped.value().state_sha256);
                const auto source_health = created.value().durability_state(1), target_health = created.value().durability_state(2);
                expect(source_health && source_health->hull == Fixed::from_raw(raw(self ? 75 : 100)),
                    "ABG-05: only authored true applies the command bonus to its source hull");
                expect(target_health && target_health->hull == Fixed::from_raw(raw(75)),
                    "ABG-05: every flag variant keeps the ordinary recipient bonus");
            }
            if (workers == 1) self_reference = hashes;
            else expect(hashes == self_reference, "ABG-05: creation-self hashes equal on 1/2/4/8 workers");
        }
    }
}

void hunt_tables() {
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    const std::string_view craft = "<SpaceUnit Name=\"Test_Fighter\">";
    const auto position = xml.find(craft);
    expect(position != std::string::npos, "hunt fixture has a craft");
    if (position == std::string::npos) return;
    xml.insert(position + craft.size(), R"(<Is_Force_Sensitive>Yes</Is_Force_Sensitive>
      <Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability><Type>HUNT</Type></Unit_Ability></Unit_Abilities_Data>)");
    write_fixture(tree.root, xml);
    const auto loaded = load(tree.root, models(-40.0F));
    expect(loaded.tables.has_value(), "Hunt data fixture loads");
    if (!loaded.tables) return;
    const auto compiled = eawr::units::ability_table(*loaded.tables);
    expect(static_cast<bool>(compiled), "Hunt ability table validates");
    if (!compiled) return;
    const auto* profile = compiled.value().find(eawr::assets::object_type_crc("Test_Fighter"));
    expect(profile && profile->force_sensitive && profile->hunt_reveal_range == Fixed::from_raw(raw(500))
        && profile->abilities.size() == 1
        && profile->abilities[0].kind == eawr::sim::tactical::AbilityKind::hunt
        && profile->abilities[0].expiration_frames == 0 && profile->abilities[0].recharge_frames == 0
        && !profile->abilities[0].supports_autofire,
        "WAB-50/54: craft Hunt binds its flag and untimed manual switch");
    expect(!compiled.value().find(eawr::assets::object_type_crc("Test_Squadron")),
        "AB-15: the squadron's authored Hunt does not replace its craft holders");
    auto changed = *loaded.tables;
    for (auto& unit : changed.units) if (unit.id == "Test_Fighter") unit.force_sensitive = false;
    expect(eawr::units::content_identity(changed) != eawr::units::content_identity(*loaded.tables),
        "WAB-54: force-sensitive Hunt decisions bind replay content identity");
}

void bind_frame_errors() {
    // W-07: a model's slightly skewed frame must not discard its weapon or its unit.
    TempTree tree;
    write_fixture(tree.root, units_xml("3600", "Unit_Select_Test"));
    auto assets = models(-40.0F);
    assets.at("data/art/models/test_frigate.alo").bones[1].relative_transform[2] = 0.002F;
    const auto loaded = load(tree.root, assets);
    expect(loaded.tables.has_value(), "W-07: nonorthogonal model frame loads");
    if (loaded.tables) {
        const auto combat = eawr::units::combat_table(*loaded.tables);
        expect(static_cast<bool>(combat), "W-07: nonorthogonal model frame binds without a loader refusal");
        const auto* ship = combat ? combat.value().find(eawr::assets::object_type_crc("Test_Frigate")) : nullptr;
        expect(ship && !ship->weapons.empty() && ship->weapons.front().fire_axes,
            "W-07: the skewed weapon remains present with its fire frame");
        if (ship && !ship->weapons.empty() && ship->weapons.front().fire_axes) {
            const auto& axes = *ship->weapons.front().fire_axes;
            const auto product = eawr::sim::math::dot(axes[1], axes[2]);
            expect(product && (product.value().raw() < -eawr::sim::tactical::frame_tolerance_raw
                    || product.value().raw() > eawr::sim::tactical::frame_tolerance_raw),
                "W-07: binding preserves skew rather than orthogonalizing the authored frame");
        }
        expect(std::any_of(loaded.tables->notes.begin(), loaded.tables->notes.end(), [](const auto& row) {
            return row.field == "Fire_Bone_A" && row.reason == "W-07: nonorthogonal bone axes retained";
        }), "W-07: the retained fire frame has a counted data diagnostic");
    }
    auto cycle = model("data/art/models/cycle.alo", {bone("A", 1, {0, 0, 0}), bone("B", 0, {0, 0, 0})});
    expect(!eawr::units::bind_frames(cycle), "a bone cycle fails");
    auto huge = model("data/art/models/huge.alo", {bone("A", -1, {std::numeric_limits<float>::infinity(), 0, 0})});
    expect(!eawr::units::bind_frames(huge), "a non-finite bone fails");
    auto chain = model("data/art/models/chain.alo", {bone("A", -1, {1, 0, 0}, true), bone("B", 0, {1, 0, 0}, true)});
    const auto frames = eawr::units::bind_frames(chain);
    expect(frames && frames.value().size() == 2 && frames.value()[1].rows[0][3].raw() == raw(1) &&
               frames.value()[1].rows[1][3].raw() == raw(1) && frames.value()[1].rows[0][0].raw() == -Fixed::scale,
           "frames compose root to bone");

    // GDR-30: two files of the game's Jedi cruiser that differ by rounding give the same frames. Any other model keeps its values.
    const auto framed = [](const float turn, const float place, const char* path, const eawr::vfs::AssetOrigin origin, const char* layer) {
        auto ship = model(path, {bone("A", -1, {place, 0, 0}), bone("B", 0, {1, 0, 0})});
        ship.bones[0].relative_transform[1] = turn;
        ship.source.origin = origin;
        ship.source.layer_id = layer;
        auto built = eawr::units::bind_frames(ship);
        expect(static_cast<bool>(built), "GDR-30: the frames build");
        return built ? std::move(built).value() : std::vector<eawr::sim::math::Mat3x4>{};
    };
    const auto archive = eawr::vfs::AssetOrigin::archive;
    const auto* cruiser = "data/art/models/nv_jedicruiser.alo";
    const auto first = framed(0.258819F, -35.0120F, cruiser, archive, "base");
    expect(first == framed(0.258829F, -35.0121F, cruiser, archive, "base"), "GDR-30: both files give the same frames");
    expect(!first.empty() && first[0].rows[0][1].raw() == 2120 * (Fixed::scale / 8192) && first[0].rows[0][3].raw() == -17926 * (Fixed::scale / 512),
        "GDR-30: directions go to 1/8192 and positions to 1/512");
    for (const auto& [path, origin, layer] : {std::tuple{"data/art/models/other.alo", archive, "base"},
             std::tuple{cruiser, archive, "some_mod"}, std::tuple{cruiser, eawr::vfs::AssetOrigin::loose, "base"}})
        expect(framed(0.258819F, -35.0120F, path, origin, layer) != framed(0.258829F, -35.0121F, path, origin, layer),
            "GDR-30: another model, a mod's and a loose file keep their own values");
}

// #71 collision footprint: each axis of the union box starts from its own bounds, so an X-wide
// mesh keeps its narrow Y (PR #343 review).


} // namespace unit_tables_test_support
