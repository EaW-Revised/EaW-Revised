#include "unit_tables_support.hpp"
#include "eawr/skirmish/start.hpp"
#include "eawr/units/note_source.hpp"
#include "../../src/sim/tactical/combat_internal.hpp"
#include "../../src/sim/tactical/blast_internal.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace unit_tables_test_support {

void check_movie_object() {
    for (const bool disabled : {false, true}) {
        TempTree tree;
        auto xml = units_xml("200", "Select_Test");
        const auto tag = xml.find("<SpaceUnit Name=\"Test_Frigate\">");
        if (tag == std::string::npos) { expect(false, "battlecam fixture has its ship"); return; }
        if (disabled) xml.insert(xml.find('>', tag) + 1,
            "<Movie_Object>No</Movie_Object><Glory_Cinematics>first.tec, second.tec</Glory_Cinematics>");
        write_fixture(tree.root, xml);
        auto loaded = load(tree.root, models(0.0F));
        expect(loaded.tables.has_value(), "battlecam type fixture loads");
        if (!loaded.tables) continue;
        const auto* ship = loaded.tables->find("Test_Frigate");
        expect(ship && ship->movie_object == !disabled, "Movie_Object defaults true and honors authored false");
        expect(ship && (disabled ? ship->glory_cinematics == std::vector<std::string>{"first.tec", "second.tec"}
                                 : ship->glory_cinematics.empty()), "glory list retains empty and modified authored lists");
        auto changed = *loaded.tables;
        auto* edited = const_cast<eawr::units::UnitType*>(changed.find("Test_Frigate"));
        if (edited) {
            edited->movie_object = !edited->movie_object;
            expect(eawr::units::content_identity(changed) == eawr::units::content_identity(*loaded.tables),
                "presentation eligibility does not alter simulation content identity");
        }
    }
}

void space_population() {
    // The inherited zero and negative sentinel are distinct from a positive override.
    for (const auto override_text : {std::string_view{""}, std::string_view{"3"},
        std::string_view{"0"}, std::string_view{"-1"}}) {
        TempTree tree;
        auto xml = units_xml("200", "Select_Test");
        const auto tag = xml.find("<SpaceUnit Name=\"Test_Frigate\">");
        expect(tag != std::string::npos, "population fixture has its ship");
        if (tag == std::string::npos) return;
        const auto insert = xml.find('>', tag) + 1;
        const auto override_tag = override_text.empty() ? std::string{}
            : "<Space_Override_Population_Value>" + std::string(override_text) + "</Space_Override_Population_Value>";
        xml.insert(insert, "<Variant_Of_Existing_Type>Population_Base</Variant_Of_Existing_Type>"
            "<Tactical_Build_Cost_Multiplayer>10</Tactical_Build_Cost_Multiplayer>"
            "<Tactical_Build_Time_Seconds>1</Tactical_Build_Time_Seconds>"
            "<Tactical_Production_Queue>Tactical_Units</Tactical_Production_Queue>");
        xml.insert(xml.find('>') + 1, "<SpaceUnit Name=\"Population_Base\"><Population_Value>2</Population_Value>"
            + override_tag + "</SpaceUnit>");
        const auto base = xml.find("<StarBase Name=\"Test_Base\">");
        xml.insert(xml.find('>', base) + 1,
            "<Tactical_Buildable_Objects_Multiplayer>Rebel, Test_Frigate</Tactical_Buildable_Objects_Multiplayer>");
        write_fixture(tree.root, xml);
        write(tree.root / "XML" / "FactionFiles.xml", "<Faction_Files><File>population_factions.xml</File></Faction_Files>");
        write(tree.root / "XML" / "population_factions.xml", "<Factions><Faction Name=\"Rebel\" /></Factions>");
        auto loaded = load(tree.root, models(0.0F));
        expect(loaded.tables.has_value(), "space population XML loads");
        if (!loaded.tables) continue;
        const auto* ship = loaded.tables->find("Test_Frigate");
        expect(ship != nullptr, "space population ship exists");
        if (!ship) continue;
        const auto expected = override_text == "3" ? 3U : override_text == "0" ? 0U : 2U;
        expect(ship->production.population_value == 2U
            && eawr::units::population_in_space(ship->production.population_value,
                ship->production.space_override_population_value) == expected,
            "space override preserves base and honors positive, zero, absent and negative sentinel");
        eawr::skirmish::SkirmishStart start;
        start.setup.players = {{1, 0, 1, 1}};
        const auto economy = eawr::skirmish::economy_rules(start, {}, *loaded.tables);
        expect(static_cast<bool>(economy), "space population skirmish economy binds");
        bool found{};
        if (economy) for (const auto& menu : economy.value().menus) {
            if (const auto* option = menu.find(eawr::skirmish::type_id("Test_Frigate"))) {
                found = true;
                expect(option->population == expected, "skirmish build/arrival cost uses the effective space population");
            }
        }
        expect(found, "space population fixture exposes its skirmish build option");
        auto changed = *loaded.tables;
        auto* mutable_ship = const_cast<eawr::units::UnitType*>(changed.find("Test_Frigate"));
        mutable_ship->production.space_override_population_value = expected + 1;
        expect(eawr::units::content_identity(changed) != eawr::units::content_identity(*loaded.tables),
            "effective space population participates in tactical content identity");
    }
    expect(eawr::units::population_in_space(std::optional<Fixed>{Fixed::from_integer(2).value()},
        std::optional<Fixed>{Fixed::from_integer(-1).value()}) == Fixed::from_integer(2).value(),
        "shared GC getter retains base for a negative space override");
}

void ship_suitability_content() {
    // TCFA-18 / WTA-29: the ordinary body class spelling does not gate this mask.
    for (const std::string_view body_class : {"SpaceUnit", "Template", "SpecialStructure", "SecondaryStructure"}) {
        for (const bool override_mask : {false, true}) {
            TempTree tree;
            auto xml = units_xml("3600", "Unit_Select_Test");
            const auto begin = xml.find("<SpaceUnit Name=\"Test_Frigate\">");
            const auto end = xml.find("</SpaceUnit>", begin) + std::string_view{"</SpaceUnit>"}.size();
            auto parent = xml.substr(begin, end - begin);
            parent.replace(parent.find("Test_Frigate"), std::string_view{"Test_Frigate"}.size(), "Restriction_Base");
            parent.insert(parent.find("</SpaceUnit>"), "<Attack_Category_Restrictions>Fighter</Attack_Category_Restrictions>");
            const auto tag = std::string(body_class);
            const auto variant = "<" + tag + " Name=\"Test_Frigate\">"
                "<Variant_Of_Existing_Type>Restriction_Base</Variant_Of_Existing_Type>"
                + std::string(override_mask ? "<Attack_Category_Restrictions>Frigate</Attack_Category_Restrictions>" : "")
                + "</" + tag + ">";
            xml.replace(begin, end - begin, parent + variant);
            write_fixture(tree.root, xml);
            const auto loaded = load(tree.root, models(-40.0F));
            expect(loaded.tables.has_value(), "TCFA-18: inherited body restriction XML loads");
            if (!loaded.tables) continue;
            const auto combat = eawr::units::combat_table(*loaded.tables);
            expect(static_cast<bool>(combat), "TCFA-18: inherited restriction binds combat");
            if (!combat) continue;
            const auto* bound = combat.value().find(eawr::assets::object_type_crc("Test_Frigate"));
            const auto* attacker = combat.value().find(eawr::assets::object_type_crc("Test_Fighter"));
            expect(bound && attacker, "TCFA-18: source and attacker retain ordinary combat profiles");
            if (!bound || !attacker) continue;
            auto profile = *bound;
            expect(profile.attack_category_restrictions == (override_mask ? 16U : 1U),
                "TCFA-18: inherited mask and child override reach the consumer unchanged");
            profile.priority_set.reset();
            eawr::sim::tactical::CombatState state;
            state.weapons.resize(profile.weapons.size());
            using namespace eawr::sim::tactical;
            const std::vector<Player> players{{1, 1, 1, player_flag_commandable}, {2, 2, 2, player_flag_commandable}};
            const std::vector<SnapshotPlayer> relations{{1, 1, false}, {2, 2, false}};
            detail::CombatUnit source;
            source.id = 1; source.type_id = profile.type_id;
            source.owner = source.team = 1; source.profile = &profile; source.combat = &state;
            detail::CombatUnit target;
            target.id = 2; target.type_id = attacker->type_id;
            target.owner = target.team = 2; target.profile = attacker; target.visible_to = 1;
            target.position.x = Fixed::from_raw(raw(10));
            detail::CombatWorld world;
            world.players = players; world.relationships = relations; world.table = &combat.value();
            world.units = {source, target};
            const auto response = detail::retaliate_combat(world, world.units[0], world.units[1], {}, {});
            expect(response && response.value().attack_target == (override_mask ? 2U : 0U),
                "TCFA-18: the authored category mask refuses retaliation and its override admits the same attacker");
        }
    }
    {
        // Raw identity/picking/capability inputs stay in model order and model space;
        // combat consumers share the same scaled, turned tree built from those inputs.
        eawr::units::UnitTables tables;
        eawr::units::UnitType type;
        type.id = "Shared_Collision_Target";
        type.scale_factor = Fixed::from_raw(raw(2) + raw(1) / 2);
        // point() accepts raw fixed values; these fixtures use whole model-space units.
        type.collision = eawr::units::CollisionBounds{point(raw(-3), raw(-4), raw(-5)), point(raw(6), raw(7), raw(8))};
        type.collision_meshes = {{"hull", eawr::units::no_index,
            eawr::units::IndexedCollisionTriangles{
                {point(raw(1), raw(2), raw(3)), point(raw(4), raw(2), raw(3)), point(raw(1), raw(5), raw(3))}, {{0, 1, 2}}}},
            {"shield", 0, eawr::units::IndexedCollisionTriangles{
                {point(raw(-1), raw(-2), raw(-3)), point(raw(-4), raw(-2), raw(-3)), point(raw(-1), raw(-5), raw(-3))}, {{0, 1, 2}}}}};
        tables.units.push_back(type);
        const auto identity = eawr::units::content_identity(tables);
        const auto converted = eawr::units::combat_table(tables);
        expect(static_cast<bool>(converted), "DG-36: shared collision fixture binds");
        if (converted) {
            auto retained = converted.value();
            const auto& original = converted.value().profiles[0];
            const auto& copy = retained.profiles[0];
            expect(original.meshes.size() == type.collision_meshes.size(), "DG-36: all raw meshes survive binding");
            // Hand-computed 2.5 scale and quarter turn: (1,2,3), (4,2,3), (1,5,3).
            const eawr::sim::tactical::CollisionTriangle literal{
                {Fixed::from_raw(raw(-5)), Fixed::from_raw(raw(5) / 2), Fixed::from_raw(raw(15) / 2)},
                {Fixed::from_raw(raw(-5)), Fixed::from_raw(raw(10)), Fixed::from_raw(raw(15) / 2)},
                {Fixed::from_raw(raw(-25) / 2), Fixed::from_raw(raw(5) / 2), Fixed::from_raw(raw(15) / 2)}};
            expect(original.meshes[0].triangles[0] == literal && copy.meshes[0].triangles[0] == literal,
                "DG-36: both placed owners match literal expected fixed-point corners");
            for (std::size_t mesh = 0; mesh < original.meshes.size(); ++mesh) {
                std::vector<eawr::sim::tactical::CollisionTriangle> expected;
                for (const auto& raw_triangle : type.collision_meshes[mesh].triangles) {
                    std::array<Vec3, 3> placed{};
                    for (std::size_t corner = 0; corner < 3; ++corner) {
                        const auto& p = raw_triangle[corner];
                        const auto scale = *type.scale_factor;
                        placed[corner] = {Fixed::from_raw(-eawr::sim::math::multiply(p.y, scale).value().raw()),
                            eawr::sim::math::multiply(p.x, scale).value(), eawr::sim::math::multiply(p.z, scale).value()};
                    }
                    expected.push_back({placed[0], placed[1], placed[2]});
                }
                const auto reference = eawr::sim::tactical::collision_mesh(std::move(expected),
                    eawr::sim::tactical::no_hardpoint, mesh == 0 ? eawr::sim::tactical::no_hardpoint : 0, mesh == 1);
                expect(original.meshes[mesh] == reference && copy.meshes[mesh] == reference,
                    "DG-36: copied consumers retain exact scaled/turned triangles, tree and routing");
                expect(copy.meshes[mesh].triangles.data() == original.meshes[mesh].triangles.data()
                    && copy.meshes[mesh].nodes.data() == original.meshes[mesh].nodes.data(),
                    "DG-36: placed collision buffers have one allocation across content copies");
            }
        }
        expect(tables.units[0].collision_meshes == type.collision_meshes
            && eawr::units::content_identity(tables) == identity,
            "DG-36: binding/copying preserves raw geometry and its exact content identity");
    }
    {
        // DG-36: types that use one shape at one scale share its placed triangles and tree; everything a type owns itself
        // stays its own, and every type gets exactly what it gets when its table holds no other type.
        const auto shape = [&](const std::int64_t shift) {
            return eawr::units::IndexedCollisionTriangles{{point(raw(1 + shift), raw(2), raw(3)), point(raw(4), raw(2), raw(3)),
                point(raw(1), raw(5), raw(3)), point(raw(2), raw(-6), raw(7))}, {{0, 1, 2}, {0, 2, 3}}};
        };
        const auto hull = shape(0), shield = shape(-3);
        const auto type = [&](const char* id, const std::int64_t scale, const bool visible, const bool swapped) {
            eawr::units::UnitType made;
            made.id = id;
            made.scale_factor = Fixed::from_raw(raw(scale));
            made.collision = eawr::units::CollisionBounds{point(raw(-3), raw(-6), raw(1)), point(raw(6), raw(7), raw(8))};
            made.collision_meshes = {{swapped ? "shield" : "hull", eawr::units::no_index, hull}, {swapped ? "hull" : "shield", 0, shield}};
            made.collision_meshes[0].pose_visible = visible;
            return made;
        };
        eawr::units::UnitTables tables;
        tables.units = {type("Shape_Base", 2, true, false), type("Shape_Variant", 2, false, true), type("Shape_Larger", 3, true, false)};
        const auto together = eawr::units::combat_table(tables);
        expect(static_cast<bool>(together), "DG-36: the shared-shape fixture binds");
        if (together) {
            const auto of = [&](const char* id) { return together.value().find(eawr::assets::object_type_crc(id)); };
            const auto *base = of("Shape_Base"), *variant = of("Shape_Variant"), *larger = of("Shape_Larger");
            expect(base && variant && larger, "DG-36: every type of the shared-shape fixture has a profile");
            if (base && variant && larger) {
                for (std::size_t mesh = 0; mesh < 2; ++mesh) {
                    expect(base->meshes[mesh].triangles.data() == variant->meshes[mesh].triangles.data()
                            && base->meshes[mesh].nodes.data() == variant->meshes[mesh].nodes.data(),
                        "DG-36: a variant with the same shape and scale shares the placed triangles and their tree");
                    expect(base->meshes[mesh].triangles.data() != larger->meshes[mesh].triangles.data(),
                        "DG-36: another scale is another placed shape");
                }
                expect(!base->meshes[0].shield && base->meshes[1].shield && variant->meshes[0].shield && !variant->meshes[1].shield
                        && base->meshes[0].pose_visible && !variant->meshes[0].pose_visible,
                    "DG-36: the shield flag and the pose flag stay with the type");
                for (const auto& single : tables.units) {
                    eawr::units::UnitTables alone;
                    alone.units = {single};
                    const auto separate = eawr::units::combat_table(alone);
                    const auto* shared = of(single.id.c_str());
                    expect(separate && separate.value().profiles[0].meshes == shared->meshes
                            && separate.value().profiles[0].mesh_bounds == shared->mesh_bounds
                            && separate.value().profiles[0].model_collision_radius == shared->model_collision_radius,
                        "DG-36: sharing changes no triangle, tree, bound or radius");
                }
            }
        }
    }
    // WWP-21: combat geometry does not depend on Space_Layer or movement constants.
    for (const auto kind : {UnitKind::ship, UnitKind::craft, UnitKind::squadron}) {
        for (int source = 0; source < 6; ++source) {
            eawr::units::UnitTables tables;
            eawr::units::UnitType type;
            type.id = "Radius_Target";
            type.kind = kind;
            type.scale_factor = Fixed::from_raw(raw(2));
            type.footprint.collision_x = Fixed::from_raw(raw(-40));
            type.footprint.collision_y = Fixed::from_raw(raw(20));
            type.footprint.custom_hard_x = Fixed::from_raw(raw(3));
            type.footprint.custom_hard_y = Fixed::from_raw(raw(4));
            type.footprint.custom_soft_radius = Fixed::from_raw(raw(source == 0 || source == 4 ? 7 : -1));
            type.footprint.obstacle_radius = Fixed::from_raw(raw(source == 1 || source == 5 ? 9 : 0));
            if (source >= 3) {
                type.footprint.collision_x.reset();
                type.footprint.collision_y.reset();
            }
            tables.units.push_back(type);
            tables.constants.scalars.push_back({"Melee_Cutoff_Range", Fixed::from_raw(raw(51)), "51"});
            const auto unset = eawr::units::combat_table(tables);
            expect(unset && !unset.value().auto_rotate_for_targeting,
                "A-05: a table without Auto_Rotate_For_Space_Targeting keeps FoC's false");
            tables.constants.scalars.push_back({"Auto_Rotate_For_Space_Targeting", Fixed::from_raw(raw(1)), "True"});
            const auto converted = eawr::units::combat_table(tables);
            expect(converted && converted.value().auto_rotate_for_targeting,
                "A-05: Auto_Rotate_For_Space_Targeting loads into the combat table");
            const auto* geometry = converted ? converted.value().footprint(eawr::assets::object_type_crc(type.id)) : nullptr;
            const auto expected = source == 0 ? 14 : source == 1 ? 18 : source == 2 ? 80 : 0;
            expect(geometry && geometry->radius == Fixed::from_raw(raw(expected))
                && geometry->x_extent == Fixed::from_raw(raw(6)) && geometry->y_extent == Fixed::from_raw(raw(8))
                && converted.value().melee_cutoff == Fixed::from_raw(raw(51)),
                "WWP-21: model gate precedes custom/obstacle radius and scale; hard overrides stay separate");
            expect(converted && (converted.value().find(geometry->type_id) == nullptr) == (kind == UnitKind::squadron),
                "WWP-21: team geometry does not make a container a combatant");
        }
    }
    for (const bool override_valid : {false, true}) {
        TempTree tree;
        auto xml = units_xml("3600", "Unit_Select_Test");
        const auto insert = [&](const std::string_view opening, const std::string& tags) {
            xml.insert(xml.find(opening) + opening.size(), tags);
        };
        insert("<StarBase Name=\"Test_Base\">", "<Is_Valid_Target>No</Is_Valid_Target>");
        if (override_valid) insert("<StarBase Name=\"Skirmish_Test_Base\">", "<Is_Valid_Target>Yes</Is_Valid_Target>");
        xml.replace(xml.find("<Behavior>SELECTABLE</Behavior>"), std::string_view{"<Behavior>SELECTABLE</Behavior>"}.size(),
            "<Behavior>SELECTABLE, SPECIAL_WEAPON, DUMMY_STAR_BASE</Behavior>");
        write_fixture(tree.root, xml);
        const auto loaded = load(tree.root, models(-40.0F));
        expect(loaded.tables.has_value(), "WCC-25: suitability XML loads");
        if (!loaded.tables) continue;
        const auto combat = eawr::units::combat_table(*loaded.tables);
        expect(static_cast<bool>(combat), "WCC-25: suitability content binds combat");
        if (!combat) continue;
        const auto* station = combat.value().find(eawr::assets::object_type_crc("Skirmish_Test_Base"));
        const auto* ship = combat.value().find(eawr::assets::object_type_crc("Test_Frigate"));
        expect(station && station->valid_target == override_valid && !station->star_base,
            "WCC-25: valid-target inheritance and override apply; XML class does not imply star-base behavior");
        expect(ship && ship->valid_target && ship->special_weapon && ship->star_base,
            "WCC-25: omitted valid-target defaults true; behavior flags bind independently of XML class");
        for (int field = 0; field < 3; ++field) {
            auto changed = *loaded.tables;
            auto* unit = const_cast<eawr::units::UnitType*>(changed.find("Test_Frigate"));
            if (field == 0) unit->valid_target = false;
            if (field == 1) unit->special_weapon = false;
            if (field == 2) unit->star_base = false;
            expect(eawr::units::content_identity(changed) != eawr::units::content_identity(*loaded.tables),
                "WCC-25: each gameplay suitability flag enters content identity");
        }
    }
}


// DG-24: the authored fixed radius reaches the combat profile.
void fixed_scatter_radius() {
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    const std::string opening = "<SpaceUnit Name=\"Test_Frigate\">";
    xml.insert(xml.find(opening) + opening.size(),
        "<Targeting_Fire_Inaccuracy_Fixed_Radius> 120 </Targeting_Fire_Inaccuracy_Fixed_Radius>");
    write_fixture(tree.root, xml);
    const auto loaded = load(tree.root, models(-40.0F));
    if (!loaded.tables) return;
    const auto combat = eawr::units::combat_table(*loaded.tables);
    expect(static_cast<bool>(combat), "DG-24: the XML binds combat profiles");
    if (!combat) return;
    const auto* bound = combat.value().find(eawr::assets::object_type_crc("Test_Frigate"));
    expect(bound != nullptr && bound->fire_inaccuracy_fixed_radius == Fixed::from_raw(raw(120)),
        "DG-24: Targeting_Fire_Inaccuracy_Fixed_Radius reaches the combat profile");
}

// These contracts use XML and existing combat interfaces so the identical tests run on BASE.
void height_adjusted_aim() {
    namespace t = eawr::sim::tactical;
    namespace d = t::detail;
    namespace m = eawr::sim::math;
    const auto at = [](const std::int64_t x, const std::int64_t y, const std::int64_t z) {
        return Vec3{Fixed::from_raw(raw(x)), Fixed::from_raw(raw(y)), Fixed::from_raw(raw(z))};
    };
    for (const bool structure : {false, true}) {
        for (const auto adjustment : {0, 35, 30, -20}) {
            TempTree tree;
            auto xml = units_xml("3600", "Unit_Select_Test");
            const std::string opening = "<SpaceUnit Name=\"Test_Frigate\">";
            const auto start = xml.find(opening);
            if (adjustment != 0) xml.insert(start + opening.size(),
                "<Ranged_Target_Z_Adjust>" + std::to_string(adjustment) + "</Ranged_Target_Z_Adjust>");
            if (structure) {
                const auto end = xml.find("</SpaceUnit>", start);
                xml.replace(end, std::string_view{"</SpaceUnit>"}.size(), "</SpaceStructure>");
                xml.replace(start, opening.size(), "<SpaceStructure Name=\"Test_Frigate\">");
            }
            write_fixture(tree.root, xml);
            const auto loaded = load(tree.root, models(-40.0F));
            if (!loaded.tables) continue;
            const auto combat = eawr::units::combat_table(*loaded.tables);
            expect(static_cast<bool>(combat), "WWP-72: adjusted XML binds combat profiles");
            if (!combat) continue;
            const auto* bound = combat.value().find(eawr::assets::object_type_crc("Test_Frigate"));
            expect(bound != nullptr, "WWP-72: both space object classes have a combat profile");
            if (!bound) continue;
            expect(bound->fire_inaccuracy_fixed_radius == Fixed{}, "DG-24: an unauthored fixed radius stays zero");
            auto target_profile = *bound;
            target_profile.hardpoints.clear();
            target_profile.target_bones.clear();
            t::CombatProfile shooter_profile;
            t::WeaponProfile weapon;
            weapon.range = Fixed::from_raw(raw(1000));
            weapon.cone_width = weapon.cone_height = Fixed::from_raw(raw(360));
            weapon.pulse_count = 1;
            shooter_profile.weapons = {weapon};
            t::CombatState state;
            state.direct = true;
            state.attack_target = 2;
            state.weapons.resize(1);
            state.weapons.front().pulses_left = 1;
            const std::vector<t::Player> players{{1, 1, 1, t::player_flag_commandable},
                {2, 2, 2, t::player_flag_commandable}};
            const std::vector<t::SnapshotPlayer> relations{{1, 1, false}, {2, 2, false}};
            d::CombatUnit shooter;
            shooter.id = 1;
            shooter.owner = shooter.team = 1;
            shooter.profile = &shooter_profile;
            shooter.combat = &state;
            shooter.transform = m::identity_matrix();
            d::CombatUnit target;
            target.id = 2;
            target.owner = target.team = 2;
            target.visible_to = 1;
            target.position = target.previous_position = at(100, 0, 10);
            target.transform = m::to_matrix(m::identity_quat(), target.position).value();
            target.profile = &target_profile;
            d::CombatWorld world;
            world.players = players;
            world.relationships = relations;
            world.units = {shooter, target};
            for (const auto hardpoint : {0U, t::object_weapon}) {
                shooter_profile.weapons.front().hardpoint = hardpoint;
                const auto step = d::step_combat(world, world.units.front());
                expect(step && step.value().events.size() == 1,
                    "WWP-19/50: hardpoint and object fallback produce a shot");
                if (step && !step.value().events.empty()) expect(step.value().events.front().aim == at(100, 0, 10 + adjustment),
                    "WWP-19/50/72: fallback adds the XML adjustment in world Z without model scaling");
            }
            // The target's adjustment must not displace an explicit attachment aim.
            target_profile.hardpoints = {{0, at(0, 0, 0), true}, {1, at(0, 0, 60), true}};
            state.attack_hardpoint = 0;
            auto step = d::step_combat(world, world.units.front());
            expect(step && step.value().events.size() == 1 && step.value().events.front().aim == target.position,
                "WWP-19/50: ordered attachment is independent of target height adjustment");
            // Use the same loaded adjustment as the shooter's nearest-hardpoint reference.
            shooter_profile = *bound;
            shooter_profile.weapons = {weapon};
            shooter_profile.weapons.front().hardpoint = 0;
            world.units.front().position = at(0, 0, 10);
            world.units.front().transform = m::to_matrix(m::identity_quat(), world.units.front().position).value();
            state.attack_hardpoint = t::no_hardpoint;
            step = d::step_combat(world, world.units.front());
            const auto nearest = adjustment > 30 ? 1U : 0U;
            expect(step && step.value().events.size() == 1 && step.value().events.front().target_hardpoint == nearest,
                "WWP-16/72: nearest attachment uses shooter height, with authored order on an exact tie");
            target_profile.hardpoints.clear();
            d::CollectionTrees collection;
            world.projectile_collection = &collection;
            t::ShotProfile shot;
            shot.homing = true;
            shot.turn_rate = Fixed::from_raw(raw(360));
            shot.speed = Fixed::from_raw(raw(1));
            shot.max_travel = Fixed::from_raw(raw(1000));
            t::CombatEvent event;
            event.target = 2;
            event.target_hardpoint = t::no_hardpoint;
            event.aim = target.position;
            const auto missile = d::launch_projectile(event, shot, 1, false, 1, {});
            expect(static_cast<bool>(missile), "WWP-64: missile contract launches");
            if (!missile) continue;
            d::ProjectileScratch scratch;
            const auto steered = d::step_projectile(world, missile.value(), scratch);
            event.aim = at(100, 0, 10 + adjustment);
            const auto expected = d::launch_projectile(event, shot, 1, false, 2, {});
            expect(steered && expected && steered.value().projectile.pitch == expected.value().pitch
                && steered.value().projectile.step == expected.value().step,
                "WWP-64/72 MS-07: no-hardpoint missile pursues the height-adjusted point");
            expect(world.units.back().position == target.position && world.units.back().transform == target.transform,
                "WWP-72: aiming leaves position and collision/model transform unchanged");
        }
    }
}


void living_collision_admission() {
    namespace t = eawr::sim::tactical;
    namespace d = t::detail;
    const auto id = [](const char* name) { return eawr::assets::object_type_crc(name); };
    for (const auto& [team_tags, admitted] : {
        std::tuple{std::string{}, false},
        std::tuple{std::string{"<Collidable_By_Projectile_Living>yes</Collidable_By_Projectile_Living>"}, true},
        std::tuple{std::string{"<Collidable_By_Projectile_Living>no</Collidable_By_Projectile_Living>"}, false}}) {
        TempTree tree;
        auto xml = units_xml("3600", "Unit_Select_Test");
        const auto insert = [&](const std::string_view opening, const std::string& tags) {
            xml.insert(xml.find(opening) + opening.size(), tags);
        };
        // WBP-51: the inherited team flag wins over a contradictory purchase-template flag.
        insert("<Squadron Name=\"Test_Squadron\">",
            "<Collidable_By_Projectile_Living>yes</Collidable_By_Projectile_Living>");
        insert("<Container Name=\"Test_Pair_Base_Container\">", team_tags);
        const auto ship_flag = xml.find("<Collidable_By_Projectile_Living>yes</Collidable_By_Projectile_Living>",
            xml.find("<SpaceUnit Name=\"Test_Frigate\">"));
        xml.erase(ship_flag, std::string_view{"<Collidable_By_Projectile_Living>yes</Collidable_By_Projectile_Living>"}.size());
        write_fixture(tree.root, xml);
        const auto loaded = load(tree.root, models(-40.0F));
        if (!loaded.tables) continue;
        const auto& tables = *loaded.tables;
        const auto* team = tables.find("Test_Squadron_Pair");
        const auto* craft = tables.find("Test_Fighter");
        const auto* ship = tables.find("Test_Frigate");
        expect(team && craft && ship && team->living_projectile_collision == admitted
            && craft->living_projectile_collision && !ship->living_projectile_collision,
            "WBP-50/51: inherited team flags and craft admission are independent; omission is false");
        const auto combat = eawr::units::combat_table(tables);
        eawr::skirmish::SkirmishStart start;
        start.setup.players = {{1, 1, 1, 1}, {2, 2, 1, 1}, {3, 3, 1, 0}};
        const auto economy = eawr::skirmish::economy_rules(start, {}, tables);
        expect(combat && economy, "WBP-51: loaded collision data binds both consumer tables");
        if (!combat || !economy) continue;
        expect(!combat.value().find(id("Test_Squadron_Pair")),
            "WAD-18: the squadron container has no substitute combat damage pool");
        const auto* craft_profile = combat.value().find(id("Test_Fighter"));
        const auto* ship_profile = combat.value().find(id("Test_Frigate"));
        expect(craft_profile && ship_profile && craft_profile->living_projectile_collision
            && !ship_profile->living_projectile_collision, "WAD-14: combat applies resolved collision defaults");
        if (!craft_profile || !ship_profile || admitted) continue;
        const t::CaptureProfile pad{900, Fixed::from_raw(raw(100)), Fixed{}, {1}};
        const std::array<t::CaptureCandidate, 2> candidates{{
            {{1, 2, {}}, id("Test_Squadron_Pair")}, {{2, 1, {}}, id("Test_Fighter")}}};
        t::PadState state;
        expect(t::service_capture(pad, state, 3, 3, start.setup.players, candidates,
            economy.value().pads, 99, {}) == 1,
            "WBP-51: an enemy container cannot contest the craft's capture");
        expect(t::pad_construction_allowed(pad, {}, 1, start.setup.players,
            std::span{candidates}.first(1), economy.value().pads, 99, {}),
            "WBP-51: an enemy container cannot block construction");
        state = {};
        expect(t::service_capture(pad, state, 3, 3, start.setup.players,
            std::span{candidates}.first(1), economy.value().pads, 99, {}) == 3,
            "WBP-51: a container alone cannot capture");
        auto hostile_craft = candidates;
        hostile_craft[0].type = id("Test_Fighter");
        expect(!t::pad_construction_allowed(pad, {}, 1, start.setup.players,
            std::span{hostile_craft}.first(1), economy.value().pads, 99, {}),
            "WBP-07: an enemy craft still blocks construction");
        d::CombatWorld world;
        world.players = start.setup.players;
        const std::array<t::SnapshotPlayer, 3> relationships{{{1, 1, false}, {2, 2, false}, {3, 3, true}}};
        world.relationships = relationships;
        world.table = &combat.value();
        for (const auto& [entity, profile] : {
            std::pair{eawr::sim::EntityId{1}, static_cast<const t::CombatProfile*>(nullptr)},
            std::pair{eawr::sim::EntityId{2}, craft_profile}, std::pair{eawr::sim::EntityId{3}, ship_profile}}) {
            d::CombatUnit unit;
            unit.id = entity;
            unit.owner = 2;
            unit.profile = profile;
            world.units.push_back(unit);
        }
        const std::array<t::SpaceBody, 3> bodies{{{1, 2, {}}, {2, 2, {}}, {3, 2, {}}}};
        auto index = t::SpaceIndex::build(bodies);
        expect(static_cast<bool>(index), "WAD-18: consumer broad phase builds");
        if (!index) continue;
        world.index = std::move(index).value();
        t::Projectile projectile;
        projectile.owner = 1;
        projectile.blast.damage = Fixed::from_raw(raw(12));
        projectile.blast.radius = Fixed::from_raw(raw(80));
        projectile.blast.max_delay = {};
        const auto blast = d::prepare_blast(world, projectile, {});
        expect(blast && blast.value().players[1].recipients.size() == 1
            && blast.value().players[1].recipients.front().id == 2
            && blast.value().players[1].recipients.front().amount == projectile.blast.damage,
            "WAD-14/18: blast hits craft once, excludes the container and omitted ship flag");
        for (const bool craft_near : {false, true}) {
            auto setup = start.setup;
            setup.units = {{1, id("Test_Squadron_Pair"), 2, {}, eawr::sim::math::identity_quat(), {}},
                {2, id("Test_Fighter"), 1, {Fixed::from_raw(raw(craft_near ? 0 : 500)), {}, {}},
                    eawr::sim::math::identity_quat(), {}},
                {99, pad.type, 3, {}, eawr::sim::math::identity_quat(), {}}};
            t::EconomyRules rules;
            rules.pads = economy.value().pads;
            rules.pads.neutral = 3;
            rules.pads.capture = {pad};
            std::vector<std::string> reference;
            for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
                auto session = t::TacticalSession::create(setup, {}, {}, {}, {}, {}, {}, {}, rules);
                expect(static_cast<bool>(session), "WBP-51: craft/container capture session binds");
                if (!session) { std::cerr << session.error().message << '\n'; continue; }
                const eawr::platform::ThreadWorkerAdapter executor(workers);
                std::vector<std::string> hashes;
                for (unsigned frame = 0; frame < 90; ++frame) {
                    const auto stepped = session.value().step(executor);
                    expect(static_cast<bool>(stepped), "WBP-51: capture session advances");
                    if (!stepped) break;
                    hashes.push_back(stepped.value().state_sha256 + stepped.value().snapshot->sha256());
                }
                const auto live = session.value().units();
                const auto point = std::find_if(live.begin(), live.end(), [](const auto& unit) { return unit.entity_id == 99; });
                expect(point != live.end() && point->owner == (craft_near ? 1U : 3U),
                    "WBP-51: craft capture a pad in session; a nearby team alone never captures");
                if (workers == 1) reference = hashes;
                else expect(hashes == reference, "WBP-51: capture hashes match at 1/2/4/8 workers");
            }
        }
    }
}

// AU-82 boolean and spawned-pair parsing. M2 single/list inheritance remains unchanged.
void retail_value_rules() {
    // FM-10: absent and short offset lists are valid; motion binds their missing slots to zero.
    for (const auto value : {"0", "-1", "2.5", "2147483648", "broken"}) {
        TempTree tree;
        auto xml = units_xml("3600", "Unit_Select_Test");
        const std::string opening = "<Squadron Name=\"Test_Squadron\">";
        xml.insert(xml.find(opening) + opening.size(), "<Max_Squad_Size>" + std::string(value) + "</Max_Squad_Size>");
        write_fixture(tree.root, xml);
        const auto loaded = load(tree.root, models(-40.0F));
        // LSA-P1 / #8608: Max_Squad_Size is a signed integer tag, read with the retail integer parse (`2.5` reads 2, an
        // overflow saturates, text reads 0); only a nonpositive result skips the authored type (FL-06).
        const bool kept = std::string_view{value} == "2.5" || std::string_view{value} == "2147483648";
        expect(loaded.tables && (loaded.tables->find("Test_Squadron") != nullptr) == kept
            && loaded.tables->find("Test_Frigate"), "FL-06: a nonpositive maximum skips only its authored type");
        expect(loaded.tables && has_row(loaded.tables->unresolved, "Test_Squadron", "Max_Squad_Size") == !kept,
            "FL-06: a nonpositive maximum names the type and tag in its diagnostic");
        if (kept && loaded.tables && loaded.tables->find("Test_Squadron"))
            expect(loaded.tables->find("Test_Squadron")->max_squad_size == (std::string_view{value} == "2.5" ? 2U : 2147483647U),
                "LSA-P1: the retail integer parse of the maximum");
    }
    for (const std::size_t offset_count : {0U, 176U, 186U}) {
        TempTree tree;
        auto xml = units_xml("3600", "Unit_Select_Test");
        const auto begin = xml.find("<Squadron Name=\"Test_Squadron\">");
        const auto first = xml.find("  <Squadron_Units>", begin);
        const auto last = xml.find("  <Unit_Abilities_Data", first);
        std::string authored = "<Max_Squad_Size>200</Max_Squad_Size>";
        for (std::size_t index = 0; index < 186; ++index)
            authored += "<Squadron_Units>Test_Fighter</Squadron_Units>";
        for (std::size_t index = 0; index < offset_count; ++index)
            authored += "<Squadron_Offsets>30,15,1</Squadron_Offsets>";
        expect(first < last && last != std::string::npos, "FM-10: synthetic squadron range exists");
        if (first >= last || last == std::string::npos) continue;
        xml.replace(first, last - first, authored);
        write_fixture(tree.root, xml);
        const auto loaded = load(tree.root, models(-40.0F));
        const auto* squadron = loaded.tables ? loaded.tables->find("Test_Squadron") : nullptr;
        expect(squadron && squadron->max_squad_size == 200 && squadron->members.size() == 186, "FL-02: all 186 authored craft load");
        if (!squadron) continue;
        expect(!has_row(loaded.tables->unresolved, "Test_Squadron", "Squadron_Offsets"),
            "FM-10: missing offsets do not produce unresolved data");
        const auto motion = eawr::units::motion_table(*loaded.tables);
        expect(static_cast<bool>(motion), "FM-10: large rosters with short or absent offsets bind motion");
        if (!motion) continue;
        const auto* bound = motion.value().squadrons.find_squadron(eawr::assets::object_type_crc("Test_Squadron"));
        expect(bound && bound->max_squad_size == 200 && bound->members.size() == 186 && bound->offsets.size() == 186,
            "FM-10: normalized motion contains every craft and offset");
        if (!bound) continue;
        for (std::size_t index = 0; index < bound->offsets.size(); ++index)
            expect(bound->offsets[index] == (index < offset_count ? point(raw(30), raw(15), raw(1)) : Vec3{}),
                "FM-10: authored offsets survive and each missing offset is zero");
    }
    for (const auto style : {std::string_view{}, std::string_view{"Space_Automatic"}, std::string_view{"User_Input"}}) {
        TempTree tree;
        auto xml = units_xml("3600", "Unit_Select_Test");
        const std::string_view tag = "<SpaceUnit Name=\"Test_Frigate\">";
        const auto position = xml.find(tag);
        expect(position != std::string::npos, "WAB-36: target-handler fixture has its unit");
        if (position == std::string::npos) continue;
        const std::string fields = R"(<Unit_Ability>
          <Type>TRACTOR_BEAM</Type><Recharge_Seconds>20</Recharge_Seconds>
          <GUI_Activated_Ability_Name>Test_Beam</GUI_Activated_Ability_Name>
          </Unit_Ability>)";
        const auto list_end = xml.find("</Unit_Abilities_Data>", position);
        expect(list_end != std::string::npos, "WAB-36: target-handler fixture has its ability list");
        if (list_end == std::string::npos) continue;
        xml.insert(list_end, fields);
        if (!style.empty()) xml.insert(position + tag.size(), "<Abilities SubObjectList=\"Yes\"><Tractor_Beam_Attack_Ability Name=\"Test_Beam\">"
            "<Activation_Style>" + std::string(style) + "</Activation_Style><Activation_Max_Range>500</Activation_Max_Range>"
            "<Target_Speed_Decrease_Percent>0.5</Target_Speed_Decrease_Percent></Tractor_Beam_Attack_Ability></Abilities>");
        write_fixture(tree.root, xml);
        const auto loaded = load(tree.root, models(-40.0F));
        expect(loaded.tables.has_value(), "WAB-36: target-handler fixture loads");
        if (!loaded.tables) continue;
        const auto* ship = loaded.tables->find("Test_Frigate");
        const bool retained = ship && std::any_of(ship->abilities.begin(), ship->abilities.end(), [](const auto& ability) {
            return ability.type == "TRACTOR_BEAM";
        });
        expect(ship && retained == !style.empty(), "WAB-36: only the unresolved ability row is skipped; its unit remains");
        expect(ship && std::any_of(ship->abilities.begin(), ship->abilities.end(), [](const auto& ability) {
            return eawr::sim::tactical::ability_kind(ability.type) == eawr::sim::tactical::AbilityKind::defend;
        }), "WAB-36: an independent valid ability remains on the same unit");
        expect(static_cast<bool>(eawr::units::ability_table(*loaded.tables)),
            "WAB-36: missing or space-automatic handlers never refuse the whole loaded closure");
        if (style.empty()) expect(std::any_of(loaded.tables->notes.begin(), loaded.tables->notes.end(), [](const auto& row) {
            return row.field == "GUI_Activated_Ability_Name" && row.value == "Test_Beam"
                && row.reason.find("unresolved") != std::string::npos;
        }), "WAB-36: skipping an unresolved row emits a counted diagnostic");
    }
    // ML-24: single values use the last real occurrence, preserving inherited values.
    for (const auto& [base_value, variant_value, expected] : {
        std::tuple{std::string{"Frigate"}, std::string{" \t\n"}, std::string{"Frigate"}},
        std::tuple{std::string{"Frigate"}, std::string{" TBD "}, std::string{"Frigate"}},
        std::tuple{std::string{" "}, std::string{"TBD"}, std::string{}},
        std::tuple{std::string{"Frigate"}, std::string{"Corvette"}, std::string{"Corvette"}},
        std::tuple{std::string{"Frigate"}, std::string{"0"}, std::string{"0"}},
        std::tuple{std::string{"Frigate"}, std::string{"None"}, std::string{"None"}},
        std::tuple{std::string{"Frigate"}, std::string{"No"}, std::string{"No"}},
        std::tuple{std::string{"Frigate"}, std::string{"tbd"}, std::string{"tbd"}}}) {
        TempTree tree;
        auto xml = units_xml("3600", "Unit_Select_Test");
        const std::string layer = "<Space_Layer> Frigate </Space_Layer>";
        xml.replace(xml.find(layer), layer.size(),
            "<Space_Layer>" + variant_value + "</Space_Layer>");
        const std::string opening = "<SpaceUnit Name=\"Test_Frigate\">";
        xml.insert(xml.find(opening) + opening.size(),
            "<Variant_Of_Existing_Type>Layer_Base</Variant_Of_Existing_Type>");
        xml.insert(xml.find('>') + 1, "<SpaceUnit Name=\"Layer_Base\"><Space_Layer>"
            + base_value + "</Space_Layer></SpaceUnit>");
        write_fixture(tree.root, xml);
        const auto loaded = load(tree.root, models(-40.0F));
        const auto* ship = loaded.tables ? loaded.tables->find("Test_Frigate") : nullptr;
        expect(ship && ship->movement.space_layer == expected,
            "ML-24: blank/TBD variants inherit, blank base stays absent, real override wins");
    }
    {
        TempTree tree;
        write_fixture(tree.root, units_xml("3600", "Unit_Select_Test"));
        const auto loaded = load(tree.root, models(-40.0F));
        expect(static_cast<bool>(loaded.tables), "ML-24: scenery fixture loads");
        if (loaded.tables) {
            auto tables = *loaded.tables;
            eawr::units::ObstacleType scenery;
            scenery.id = "Layer_Only_Scenery";
            scenery.space_layer = "StaticObject";
            scenery.footprint.obstacle_radius = Fixed{};
            scenery.footprint.collision_x = Fixed::from_raw(raw(1));
            scenery.footprint.collision_y = Fixed::from_raw(raw(1));
            tables.obstacles.push_back(scenery);
            std::vector<eawr::core::Diagnostic> notes;
            const auto motion = eawr::units::motion_table(tables, {}, &notes);
            expect(static_cast<bool>(motion), "ML-24: zero-radius static scenery binds motion");
            if (motion) {
                const auto id = eawr::assets::object_type_crc(scenery.id);
                const auto* footprint = motion.value().footprint(id);
                expect(footprint && footprint->layer == eawr::sim::tactical::SpaceLayer::static_object
                    && !footprint->obstacle && footprint->radius == Fixed{}
                    && motion.value().find(id) == nullptr,
                    "ML-24: a scenery layer adds neither collision radius nor obstacle/motion participation");
                expect(static_cast<bool>(eawr::sim::tactical::validate_motion(motion.value())),
                    "ML-24: zero-radius static scenery bypasses destination-search rings");
                expect(std::count_if(notes.begin(), notes.end(), [&](const auto& note) {
                    return note.code == eawr::units::diagnostic_codes::motion
                        && note.severity == eawr::core::Severity::info
                        && note.message.find(std::to_string(id)) != std::string::npos;
                }) == 1, "static non-mover emits one informational load note");
                eawr::sim::tactical::TacticalSetup setup;
                setup.seed = 1;
                setup.content_identity.fill(1);
                setup.players = {{1, 1, 1, eawr::sim::tactical::player_flag_commandable}};
                setup.units = {{1, id, 1, {}, eawr::sim::math::identity_quat(), {}}};
                auto session = eawr::sim::tactical::TacticalSession::create(setup, {}, {}, motion.value());
                expect(static_cast<bool>(session), "zero-radius StaticObject starts a tactical session");
                if (session) {
                    eawr::sim::tactical::PlayerCommand move{{0, 1, 0}, {1},
                        eawr::sim::tactical::MovePayload{{Fixed::from_raw(raw(100)), {}, {}}}};
                    expect(static_cast<bool>(session.value().submit(move)), "static prop move command submits safely");
                    expect(static_cast<bool>(session.value().step(eawr::sim::InlineExecutor{})),
                        "zero-radius StaticObject session advances after a move command");
                    expect(!session.value().motion_state(1)
                        && session.value().unit_state(1)->position == Vec3{},
                        "profile-less static prop never enters path planning or moves");
                }
                // No explicit obstacle radius: retain the tiny model fallback that triggered the refusal.
                tables.obstacles.back().footprint.obstacle_radius.reset();
                tables.obstacles.back().footprint.collision_x = Fixed::from_raw(1);
                tables.obstacles.back().footprint.collision_y = Fixed::from_raw(1);
                expect(static_cast<bool>(eawr::units::motion_table(tables)),
                    "tiny static model fallback without a locomotor bypasses search validation");
                tables.obstacles.back() = scenery;
                tables.obstacles.back().scale_factor = Fixed::from_raw(raw(2));
                tables.obstacles.back().footprint.custom_soft_radius = Fixed::from_raw(raw(40));
                tables.obstacles.back().footprint.custom_hard_x = Fixed::from_raw(raw(12));
                tables.obstacles.back().footprint.custom_hard_y = Fixed::from_raw(raw(18));
                const auto custom = eawr::units::motion_table(tables);
                expect(static_cast<bool>(custom), "ML-24: authored scenery footprints bind motion");
                const auto* authored = custom ? custom.value().footprint(id) : nullptr;
                expect(authored && authored->radius == Fixed::from_raw(raw(80)),
                    "ML-24: scenery retains custom soft radius times scale");
                expect(authored && authored->x_extent == Fixed::from_raw(raw(24))
                    && authored->y_extent == Fixed::from_raw(raw(36)),
                    "ML-24: scenery retains the custom hard pair times scale");
                tables.obstacles.back() = scenery;
                tables.obstacles.back().footprint.space_obstacle = true;
                expect(static_cast<bool>(eawr::units::motion_table(tables)),
                    "static SPACE_OBSTACLE retains its model fallback without becoming a search subject");
            }
        }
    }
    // ML-26: exercise inheritance through the skirmish loader, including placeholder-only overlays.
    for (const auto& authored : {std::string{}, std::string{"<Squadron_Units> </Squadron_Units>"},
                                std::string{"<Squadron_Units>TBD</Squadron_Units>"}}) {
        TempTree tree;
        auto xml = units_xml("3600", "Unit_Select_Test");
        const auto opening = xml.find("<Squadron Name=\"Test_Squadron_Pair\">");
        const auto end = xml.find("</Squadron>", opening);
        const auto first = xml.find("  <Squadron_Units>", opening);
        const auto offsets = xml.find("  <Squadron_Offsets>", first);
        expect(first < offsets && offsets < end, "ML-26: variant fixture member range exists");
        if (first >= offsets || offsets >= end) continue;
        xml.replace(first, offsets - first, authored);
        write_fixture(tree.root, xml);
        const auto loaded = load(tree.root, models(-40.0F));
        const auto* pair = loaded.tables ? loaded.tables->find("Test_Squadron_Pair") : nullptr;
        expect(pair && pair->members.size() == 3 && pair->members[0].craft == "Test_Fighter"
            && pair->members[2].craft == "Test_Fighter",
            "ML-26: omitted, empty and TBD variants inherit all base squadron members");
    }
    const std::string variant = "<Squadron Name=\"Test_Squadron_Pair\">";
    const std::string base = "<Squadron Name=\"Test_Squadron\">";
    const auto with = [&](const std::vector<std::pair<std::string, std::string>>& inserts) {
        auto xml = units_xml("3600", "Unit_Select_Test");
        for (const auto& [opening, tags] : inserts) xml.insert(xml.find(opening) + opening.size(), tags);
        return xml;
    };
    // Boolean spellings read Y, T or 1 as true and other non-placeholder values as false.
    for (const auto& [base_tag, variant_tag, expected] : {
        std::tuple{std::string{"<Is_Homogeneous>no</Is_Homogeneous>"}, std::string{"<Is_Homogeneous>Y</Is_Homogeneous>"}, true},
        std::tuple{std::string{"<Is_Homogeneous>no</Is_Homogeneous>"}, std::string{"<Is_Homogeneous>trUE</Is_Homogeneous>"}, true},
        std::tuple{std::string{}, std::string{"<Is_Homogeneous>Nope</Is_Homogeneous>"}, false},
        std::tuple{std::string{}, std::string{"<Is_Homogeneous>0</Is_Homogeneous>"}, false}}) {
        TempTree tree;
        write_fixture(tree.root, with({{base, base_tag}, {variant, variant_tag}}));
        const auto loaded = load(tree.root, models(-40.0F));
        const auto* pair = loaded.tables ? loaded.tables->find("Test_Squadron_Pair") : nullptr;
        expect(pair && pair->homogeneous == expected && pair->affiliation == "Rebel",
            "AU-82: " + base_tag + " then " + variant_tag);
        expect(loaded.tables && !has_row(loaded.tables->unresolved, "Test_Squadron_Pair", "Is_Homogeneous"),
            "AU-82: any boolean spelling reads without an unresolved row");
    }
    {
        // Each spawned-unit occurrence reads its first type and count pair.
        TempTree tree;
        auto xml = units_xml("3600", "Unit_Select_Test");
        const std::string authored = "<Starting_Spawned_Units_Tech_0>Test_Squadron, 2</Starting_Spawned_Units_Tech_0>";
        const auto at = xml.find(authored);
        expect(at != std::string::npos, "AU-82: the station authors one starting list");
        if (at == std::string::npos) return;
        xml.replace(at, authored.size(), "<Starting_Spawned_Units_Tech_0>Test_Squadron, 2, Test_Fighter, 5"
            "</Starting_Spawned_Units_Tech_0><Starting_Spawned_Units_Tech_0>Test_Squadron, 1</Starting_Spawned_Units_Tech_0>"
            "<Starting_Spawned_Units_Tech_0>TBD</Starting_Spawned_Units_Tech_0>");
        write_fixture(tree.root, xml);
        const auto loaded = load(tree.root, models(-40.0F));
        const auto* station = loaded.tables ? loaded.tables->find("Skirmish_Test_Base") : nullptr;
        const auto* spawner = station && station->spawner ? &*station->spawner : nullptr;
        expect(spawner && spawner->starting.size() == 2 && spawner->starting[0].squadron == "Test_Squadron"
            && spawner->starting[0].count == 2 && spawner->starting[1].count == 1,
            "AU-82: one pair per spawned-unit occurrence; malformed pairs stay out");
        expect(loaded.tables && has_row(loaded.tables->notes, "Skirmish_Test_Base", "Starting_Spawned_Units_Tech_0"),
            "AU-82: the ignored pairs are noted");
        expect(loaded.tables && has_row(loaded.tables->unresolved, "Skirmish_Test_Base", "Starting_Spawned_Units_Tech_0", "TBD"),
            "M2: malformed spawned pairs remain diagnosed under existing list selection");
    }
    {
        // #5559: a non-station hangar whose only authored squadron does not resolve can never launch; the
        // motion table reports it once (EAWR-LOAD-0456) instead of failing silently in a battle.
        TempTree tree;
        auto xml = units_xml("3600", "Unit_Select_Test");
        const std::string authored = "<Starting_Spawned_Units_Tech_0>Test_Squadron, 2</Starting_Spawned_Units_Tech_0>";
        const auto at = xml.find(authored);
        expect(at != std::string::npos, "#5559: the hangar authors one starting list");
        if (at == std::string::npos) return;
        xml.replace(at, authored.size(), "<Starting_Spawned_Units_Tech_0>No_Such_Squadron, 2</Starting_Spawned_Units_Tech_0>");
        write_fixture(tree.root, xml);
        const auto loaded = load(tree.root, models(-40.0F));
        expect(static_cast<bool>(loaded.tables), "#5559: the unresolved-squadron fixture loads");
        if (loaded.tables) {
            eawr::core::LoadNoteBuffer load_notes;
            const auto motion = eawr::units::motion_table(*loaded.tables, {}, nullptr, &load_notes);
            expect(static_cast<bool>(motion), "#5559: the motion table binds");
            eawr::core::LoadNoteCollector collector;
            collector.merge(load_notes);
            const auto notes = collector.snapshot();
            expect(std::count_if(notes.begin(), notes.end(), [](const auto& note) {
                return note.code == "EAWR-LOAD-0456" && note.object == "Skirmish_Test_Base";
            }) == 1, "#5559: a hangar that can never launch is reported once");
        }
    }
    // #9052 FL-05a: a fighter bay without a resolved Attachment_Bone stays a bay (Halo's
    // UNSC_Supply_Depot_HP). It stands at Fire_Bone_A with a zero spawn vector; with neither bone
    // it stands at the world origin and is noted once (EAWR-LOAD-0458).
    for (const auto& [bones, fire_point, world] : {
        std::tuple{std::string{"<Fire_Bone_A>SPAWN_00</Fire_Bone_A>"}, true, false},
        std::tuple{std::string{"<Attachment_Bone>NO_SUCH_BONE</Attachment_Bone><Fire_Bone_A>SPAWN_00</Fire_Bone_A>"}, true, false},
        std::tuple{std::string{}, false, true}}) {
        TempTree tree;
        write_fixture(tree.root, units_xml("3600", "Unit_Select_Test"));
        auto points = std::string(hardpoints_xml);
        const std::string authored = "<Attachment_Bone>SPAWN_00</Attachment_Bone>";
        const auto at = points.find(authored);
        expect(at != std::string::npos, "#9052: the bay hardpoint authors its attachment bone");
        if (at == std::string::npos) return;
        points.replace(at, authored.size(), bones);
        write(tree.root / "XML" / "eawr_hardpoints.xml", points);
        const auto loaded = load(tree.root, models(-40.0F));
        expect(static_cast<bool>(loaded.tables), "#9052: the bay fixture loads: " + bones);
        if (!loaded.tables) continue;
        eawr::core::LoadNoteBuffer load_notes;
        const auto motion = eawr::units::motion_table(*loaded.tables, {}, nullptr, &load_notes);
        expect(static_cast<bool>(motion), "#9052: the motion table binds: " + bones);
        if (!motion) continue;
        const auto& spawners = motion.value().squadrons.spawners;
        const auto spawner = std::find_if(spawners.begin(), spawners.end(), [](const auto& profile) {
            return profile.type_id == eawr::assets::object_type_crc("Skirmish_Test_Base");
        });
        expect(spawner != spawners.end() && spawner->bays.size() == 1,
            "#9052: a fighter bay without an attachment bone is kept: " + bones);
        if (spawner == spawners.end() || spawner->bays.size() != 1) continue;
        const auto& bay = spawner->bays.front();
        const Vec3 fire{Fixed{}, Fixed{}, Fixed::from_raw(raw(-150))};
        expect(bay.world_origin == world && (!fire_point || bay.position == fire) && bay.spawn_vector == Vec3{},
            "#9052: the bay stands at Fire_Bone_A (or the world origin) with a zero spawn vector: " + bones);
        eawr::core::LoadNoteCollector collector;
        collector.merge(load_notes);
        const auto notes = collector.snapshot();
        expect(std::count_if(notes.begin(), notes.end(), [](const auto& note) {
            return note.code == "EAWR-LOAD-0458" && note.object == "Skirmish_Test_Base";
        }) == (world ? 1 : 0), "#9052: only a bay with neither bone is noted: " + bones);
    }
    {
        // #9052: a type whose only hardpoint is no fighter bay still has no bay and still reports EAWR-LOAD-0456.
        TempTree tree;
        write_fixture(tree.root, units_xml("3600", "Unit_Select_Test"));
        auto points = std::string(hardpoints_xml);
        const std::string authored = "<Type>HARD_POINT_FIGHTER_BAY</Type>";
        const auto at = points.find(authored);
        expect(at != std::string::npos, "#9052: the bay hardpoint authors its type");
        if (at == std::string::npos) return;
        points.replace(at, authored.size(), "<Type>HARD_POINT_ENGINE</Type>");
        write(tree.root / "XML" / "eawr_hardpoints.xml", points);
        const auto loaded = load(tree.root, models(-40.0F));
        expect(static_cast<bool>(loaded.tables), "#9052: the no-bay fixture loads");
        if (loaded.tables) {
            eawr::core::LoadNoteBuffer load_notes;
            const auto motion = eawr::units::motion_table(*loaded.tables, {}, nullptr, &load_notes);
            expect(static_cast<bool>(motion), "#9052: the no-bay fixture binds motion");
            if (!motion) return;
            const auto& spawners = motion.value().squadrons.spawners;
            const auto spawner = std::find_if(spawners.begin(), spawners.end(), [](const auto& profile) {
                return profile.type_id == eawr::assets::object_type_crc("Skirmish_Test_Base");
            });
            expect(spawner == spawners.end() || spawner->bays.empty(),
                "#9052: a type without a fighter-bay hardpoint has no bay");
            eawr::core::LoadNoteCollector collector;
            collector.merge(load_notes);
            const auto notes = collector.snapshot();
            expect(std::count_if(notes.begin(), notes.end(), [](const auto& note) {
                return note.code == "EAWR-LOAD-0456" && note.object == "Skirmish_Test_Base";
            }) == 1 && std::none_of(notes.begin(), notes.end(), [](const auto& note) {
                return note.code == "EAWR-LOAD-0458";
            }), "#9052: a type with no fighter bay at all still reports 0456, not 0458");
        }
    }
    {
        // #9052: motion and hangar notes name where the value was authored (file and line of the type's own
        // definition; the GameConstants file for a rule), not the "stock" default. The provenance is diagnostic only.
        TempTree tree;
        const auto xml = units_xml("3600", "Unit_Select_Test");
        write_fixture(tree.root, xml);
        auto points = std::string(hardpoints_xml);
        const std::string authored = "<Attachment_Bone>SPAWN_00</Attachment_Bone>";
        const auto at = points.find(authored);
        expect(at != std::string::npos, "#9052: the bay hardpoint authors its attachment bone");
        if (at == std::string::npos) return;
        points.replace(at, authored.size(), "");
        write(tree.root / "XML" / "eawr_hardpoints.xml", points);
        const auto loaded = load(tree.root, models(-40.0F));
        expect(static_cast<bool>(loaded.tables), "#9052: the provenance fixture loads");
        if (!loaded.tables) return;
        eawr::core::LoadNoteBuffer load_notes;
        const auto motion = eawr::units::motion_table(*loaded.tables, {}, nullptr, &load_notes);
        expect(static_cast<bool>(motion), "#9052: the provenance fixture binds motion");
        eawr::core::LoadNoteCollector collector;
        collector.merge(load_notes);
        const auto notes = collector.snapshot();
        const auto ends_with = [](std::string text, const std::string_view suffix) {
            std::transform(text.begin(), text.end(), text.begin(), [](const unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return text.size() >= suffix.size() && text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
        };
        const auto definition = xml.find("<StarBase Name=\"Skirmish_Test_Base\">");
        const auto line = static_cast<std::uint64_t>(1 + std::count(xml.begin(), xml.begin() + static_cast<std::ptrdiff_t>(definition), '\n'));
        const auto bay = std::find_if(notes.begin(), notes.end(), [](const auto& note) {
            return note.code == "EAWR-LOAD-0458" && note.object == "Skirmish_Test_Base";
        });
        expect(bay != notes.end() && ends_with(bay->file, "eawr_units.xml") && bay->line == std::optional(line),
            "#9052: a hangar note names the type's own file and definition line");
        // The fixture authors every motion rule; drop one so it takes its default (LSA-P5).
        auto omitted = *loaded.tables;
        std::erase_if(omitted.constants.scalars, [](const auto& entry) { return entry.tag == "Space_Guard_Range"; });
        std::erase_if(omitted.constant_sources, [](const auto& row) { return row.tag == "Space_Guard_Range"; });
        eawr::core::LoadNoteBuffer omitted_buffer;
        const auto omitted_motion = eawr::units::motion_table(omitted, {}, nullptr, &omitted_buffer);
        expect(static_cast<bool>(omitted_motion), "#9052: the omitted-rule fixture binds motion");
        eawr::core::LoadNoteCollector omitted_collector;
        omitted_collector.merge(omitted_buffer);
        const auto omitted_notes = omitted_collector.snapshot();
        const auto rule = std::find_if(omitted_notes.begin(), omitted_notes.end(), [](const auto& note) {
            return note.object == "motion rules" && note.tag == "Space_Guard_Range"
                && note.action == eawr::core::LoadAction::default_used;
        });
        expect(rule != omitted_notes.end() && ends_with(rule->file, "gameconstants.xml") && !rule->line,
            "#9052: an omitted motion rule names the GameConstants file that left it out (got "
            + (rule == omitted_notes.end() ? std::string("no note") : rule->tag + " file '" + rule->file + "' line "
                + (rule->line ? std::to_string(*rule->line) : std::string("none"))) + ")");
        const auto constant = std::find_if(loaded.tables->constant_sources.begin(), loaded.tables->constant_sources.end(),
            [](const auto& row) { return row.tag == "MaxRotationsSpace"; });
        expect(constant != loaded.tables->constant_sources.end() && ends_with(constant->source.file, "gameconstants.xml")
            && constant->source.line > 1, "#9052: an authored constant keeps its file and line");
        // A note stamped first keeps its source: a TurnInPlaceSlowdown clamp names its GameConstants node, and the
        // later stamp from the unit's definition does not overwrite it.
        auto slowdown = *loaded.tables;
        for (auto& entry : slowdown.constants.scalars)
            if (entry.tag == "TurnInPlaceSlowdownFrigate") { entry.value = Fixed{}; entry.text = "0"; }
        eawr::core::LoadNoteBuffer slowdown_buffer;
        const auto slowdown_motion = eawr::units::motion_table(slowdown, {}, nullptr, &slowdown_buffer);
        eawr::core::LoadNoteCollector slowdown_collector;
        slowdown_collector.merge(slowdown_buffer);
        const auto slowdown_notes = slowdown_collector.snapshot();
        const auto turn = std::find_if(slowdown_notes.begin(), slowdown_notes.end(), [](const auto& note) {
            return note.tag == "TurnInPlaceSlowdownFrigate";
        });
        expect(slowdown_motion && turn != slowdown_notes.end() && ends_with(turn->file, "gameconstants.xml") && turn->line,
            "#9052: a note already stamped from its constant keeps that source (got "
            + (turn == slowdown_notes.end() ? std::string("no note") : "file '" + turn->file + "'") + ")");
        // #5297: durability and damage notes name their source too: a type's value its definition, a rule its
        // GameConstants node, an omitted rule the file alone.
        auto hurt = *loaded.tables;
        const auto hull = std::find_if(hurt.units.begin(), hurt.units.end(), [](const auto& unit) {
            return unit.hull && unit.hull->raw() > 0 && unit.source.line > 1;
        });
        expect(hull != hurt.units.end(), "#5297: the fixture has a type with a hull");
        if (hull == hurt.units.end()) return;
        hull->movement.max_speed = eawr::sim::math::Fixed::from_raw(-1);
        for (auto& entry : hurt.constants.scalars)
            if (entry.tag == "Engines_Disabled_Speed_Modifier") {
                entry.value = eawr::sim::math::Fixed::from_integer(2).value();
                entry.text = "2";
            }
        std::erase_if(hurt.constants.scalars, [](const auto& entry) { return entry.tag == "Depleted_Shield_Regen_Cap"; });
        std::erase_if(hurt.constant_sources, [](const auto& row) { return row.tag == "Depleted_Shield_Regen_Cap"; });
        eawr::core::LoadNoteBuffer hurt_buffer;
        const auto hurt_table = eawr::units::durability_table(hurt, nullptr, &hurt_buffer);
        expect(static_cast<bool>(hurt_table), "#5297: the clamped fixture binds durability");
        eawr::core::LoadNoteCollector hurt_collector;
        hurt_collector.merge(hurt_buffer);
        const auto hurt_notes = hurt_collector.snapshot();
        const auto hurt_note = [&](const std::string_view tag) {
            return std::find_if(hurt_notes.begin(), hurt_notes.end(), [&](const auto& note) { return note.tag == tag; });
        };
        const auto speed = hurt_note("Max_Speed");
        expect(speed != hurt_notes.end() && speed->object == hull->id && speed->file == hull->source.file
            && speed->line == std::optional(hull->source.line) && speed->layer.mod_id == hull->source.layer,
            "#5297: a type's durability clamp names the type's definition");
        const auto engines = hurt_note("Engines_Disabled_Speed_Modifier");
        expect(engines != hurt_notes.end() && ends_with(engines->file, "gameconstants.xml") && engines->line,
            "#5297: a durability rule clamp names its GameConstants node");
        const auto cap = hurt_note("Depleted_Shield_Regen_Cap");
        expect(cap != hurt_notes.end() && ends_with(cap->file, "gameconstants.xml") && !cap->line,
            "#5297: an omitted damage rule names the GameConstants file");
        auto cleared = *loaded.tables;
        for (auto& unit : cleared.units) { unit.source = {}; unit.economy_sources.clear(); }
        for (auto& obstacle : cleared.obstacles) obstacle.source = {};
        cleared.constants_file = {};
        cleared.constant_sources.clear();
        expect(eawr::units::content_identity(cleared) == eawr::units::content_identity(*loaded.tables),
            "#9052: note provenance is outside replay content identity");
    }
}

// WSQ-60: container type defaults and inherited overrides are independent of the roster.
void squadron_container_health() {
    for (const auto& [tags, hull, shield] : {
        std::tuple{std::string{}, 100, std::optional<Fixed>{}},
        std::tuple{std::string{"<Tactical_Health>240</Tactical_Health><Shield_Points>25</Shield_Points>"},
            240, std::optional{Fixed::from_raw(raw(25))}},
        std::tuple{std::string{"<Tactical_Health>0</Tactical_Health><Shield_Points>0</Shield_Points>"},
            0, std::optional{Fixed{}}}}) {
        TempTree tree;
        auto xml = units_xml("3600", "Unit_Select_Test");
        const auto begin = xml.find("<Container Name=\"Test_Pair_Base_Container\">");
        xml.insert(begin + std::string_view{"<Container Name=\"Test_Pair_Base_Container\">"}.size(), tags);
        // Dummy squadron health is not the health of the spawned container.
        const auto company = xml.find("<Squadron Name=\"Test_Squadron_Pair\">");
        xml.insert(company + std::string_view{"<Squadron Name=\"Test_Squadron_Pair\">"}.size(),
            "<Tactical_Health>999</Tactical_Health><Shield_Points>999</Shield_Points>");
        write_fixture(tree.root, xml);
        const auto loaded = load(tree.root, models(-40.0F));
        if (!loaded.tables) continue;
        const auto* team = loaded.tables->find("Test_Squadron_Pair");
        expect(team && team->team_hull == std::optional{Fixed::from_raw(raw(hull))}
            && team->team_shield_points == shield && !team->hull,
            "WSQ-60: container defaults, inherited values and zero override the dummy company");
        const auto durability = eawr::units::durability_table(*loaded.tables);
        expect(durability && !durability.value().find(eawr::assets::object_type_crc("Test_Squadron_Pair"))
            && durability.value().find(eawr::assets::object_type_crc("Test_Fighter")),
            "WSQ-60: container reporting does not give the team a second combat damage pool");
        auto metadata = *loaded.tables;
        metadata.units[2].team_hull = Fixed::from_raw(raw(42));
        expect(eawr::units::content_identity(metadata) == eawr::units::content_identity(*loaded.tables),
            "WSQ-60: reporting metadata leaves the authoritative replay identity unchanged");
    }
}

// WTA-21: a plan's Set_Targeting_Priorities can name any set of the registry, so every set loads although no type names one.
// Data that names no set and has no registry reports nothing missing.
void priority_sets_without_type_references() {
    for (const bool registry : {true, false}) {
        TempTree tree;
        auto xml = units_xml("3600", "Unit_Select_Test");
        constexpr std::string_view open = "<Targeting_Priority_Set>", close = "</Targeting_Priority_Set>";
        for (auto at = xml.find(open); at != std::string::npos; at = xml.find(open, at))
            xml.erase(at, xml.find(close, at) + close.size() - at);
        write_fixture(tree.root, xml);
        if (!registry) std::filesystem::remove(tree.root / "XML" / "TargetingPrioritySetFiles.xml");
        const auto loaded = load(tree.root, models(-40.0F));
        expect(loaded.tables.has_value(), "WTA-21: data whose types name no priority set loads");
        if (!loaded.tables) continue;
        const auto& tables = *loaded.tables;
        expect(std::none_of(tables.units.begin(), tables.units.end(), [](const auto& unit) { return unit.targeting_priority_set_index != eawr::units::no_index; }),
            "WTA-21: no type of this data names a priority set");
        std::string names;
        for (const auto& set : tables.priority_sets) names += set.id + ";";
        expect(names == (registry ? "Fighter;Frigate;Unused;" : ""), "WTA-21: every set of the registry loads, in name order: " + names);
        expect(std::none_of(tables.unresolved.begin(), tables.unresolved.end(), [](const auto& row) { return row.owner == "TargetingPrioritySet"; }),
            "WTA-21: a registry nobody asks for is not reported missing");
    }
}

// W-09: omitted Fires_Forward still applies authored extents, and each omitted extent
// independently uses its debug-build default. Explicit yes keeps the facing-only path.
void object_weapon_defaults() {
    for (const auto& [tags, yaw, pitch] : {
             std::tuple{std::string{"<Turret_Rotate_Extent_Degrees>45</Turret_Rotate_Extent_Degrees>"
                                   "<Turret_Elevate_Extent_Degrees>45</Turret_Elevate_Extent_Degrees>"}, 45, 45},
             std::tuple{std::string{}, 360, 180},
             std::tuple{std::string{"<Turret_Rotate_Extent_Degrees>45</Turret_Rotate_Extent_Degrees>"}, 45, 180},
             std::tuple{std::string{"<Turret_Elevate_Extent_Degrees>45</Turret_Elevate_Extent_Degrees>"}, 360, 45},
             std::tuple{std::string{"<Fires_Forward>no</Fires_Forward>"}, 360, 180},
             std::tuple{std::string{"<Variant_Of_Existing_Type>Facing_Base</Variant_Of_Existing_Type>"}, 0, 0},
             std::tuple{std::string{"<Variant_Of_Existing_Type>Facing_Base</Variant_Of_Existing_Type>"
                                   "<Fires_Forward>no</Fires_Forward>"}, 360, 180},
             std::tuple{std::string{"<Fires_Forward>yes</Fires_Forward>"
                                   "<Turret_Rotate_Extent_Degrees>45</Turret_Rotate_Extent_Degrees>"
                                   "<Turret_Elevate_Extent_Degrees>45</Turret_Elevate_Extent_Degrees>"}, 0, 0}}) {
        TempTree tree;
        auto xml = units_xml("3600", "Unit_Select_Test");
        const auto begin = xml.find("<SpaceUnit Name=\"Test_Fighter\">");
        xml.insert(begin + std::string_view{"<SpaceUnit Name=\"Test_Fighter\">"}.size(), tags);
        xml.insert(begin, "<SpaceUnit Name=\"Facing_Base\"><Fires_Forward>Yes</Fires_Forward></SpaceUnit>");
        write_fixture(tree.root, xml);
        const auto loaded = load(tree.root, models(-40.0F));
        if (!loaded.tables) continue;
        const auto* fighter = loaded.tables->find("Test_Fighter");
        expect(fighter && fighter->weapon, "W-09: default test has an object weapon");
        if (!fighter || !fighter->weapon) continue;
        const auto& weapon = *fighter->weapon;
        expect(weapon.cone_width_degrees == (yaw == 0 ? std::nullopt : std::optional{Fixed::from_raw(raw(yaw))})
                   && weapon.cone_height_degrees == (pitch == 0 ? std::nullopt : std::optional{Fixed::from_raw(raw(pitch))}),
               "W-09: absent Fires_Forward and extents use independent defaults; explicit yes skips the cone");
        expect(weapon.fires_forward == (yaw == 0), "OW-04: retained facing flag honors inheritance and false override");
        const auto combat = eawr::units::combat_table(*loaded.tables);
        const auto* profile = combat ? combat.value().find(eawr::assets::object_type_crc("Test_Fighter")) : nullptr;
        expect(profile && std::any_of(profile->weapons.begin(), profile->weapons.end(), [&](const auto& value) {
            return value.hardpoint == eawr::sim::tactical::object_weapon && value.fires_forward == weapon.fires_forward;
        }),
            "OW-04: loaded flag reaches the object combat profile");
        auto cleared = *loaded.tables;
        for (auto& value : cleared.units) if (value.weapon) value.weapon->fires_forward = false;
        expect((eawr::units::content_identity(cleared) == eawr::units::content_identity(*loaded.tables)) == (yaw != 0),
            "OW-04: only the effective true flag adds to immutable content identity");
    }
}

// WWP-47/48 (walks/weapons.md U-06): the object weapon's muzzle bones are the prefix with _00 and
// consecutive two-digit suffixes; a gap ends the list, a missing _00 empties it, and the shot's
// travel is the type's Targeting_Max_Attack_Distance (450 here, the projectile authors 500).
void object_weapon_muzzles() {
    struct Case {
        std::string tag;
        std::vector<std::string> bones;
        std::size_t expected;
    };
    const std::vector<Case> cases{
        {"", {"MuzzleA_00", "MuzzleA_01", "MuzzleA_02", "MuzzleA_03"}, 4},
        {"", {"MUZZLEA_00", "MUZZLEA_01"}, 2},
        {"", {"MuzzleA_00", "MuzzleA_01", "MuzzleA_03"}, 2},
        {"", {"MuzzleA_01", "MuzzleA_02"}, 0},
        {"", {"MuzzleB_00", "MuzzleB_01"}, 0},
        {"<Muzzle_Bone_Name>Gun</Muzzle_Bone_Name>", {"Gun_00", "Gun_01", "MuzzleA_00"}, 2},
        {"", {}, 0}};
    for (const auto& item : cases) {
        TempTree tree;
        auto xml = units_xml("3600", "Unit_Select_Test");
        const std::string opening = "<SpaceUnit Name=\"Test_Fighter\">";
        xml.insert(xml.find(opening) + opening.size(), item.tag);
        write_fixture(tree.root, xml);
        auto assets = models(-40.0F);
        std::vector<eawr::assets::Bone> bones{bone("Root", -1, {0, 0, 0})};
        float offset = 3.0F;
        for (const auto& name : item.bones) bones.push_back(bone(name, 0, {offset++, 1.0F, 0.0F}));
        assets.insert_or_assign("data/art/models/test_fighter.alo", model("data/art/models/test_fighter.alo", bones));
        const auto loaded = load(tree.root, assets);
        expect(loaded.tables.has_value(), "WWP-47: muzzle fixture loads");
        if (!loaded.tables) continue;
        const auto* fighter = loaded.tables->find("Test_Fighter");
        expect(fighter != nullptr && fighter->muzzle_bones.size() == item.expected,
            "WWP-47/U-06: muzzle bones are the prefix with consecutive _00.. suffixes, stopping at the first gap");
        const auto combat = eawr::units::combat_table(*loaded.tables);
        expect(static_cast<bool>(combat), "WWP-47: muzzle content binds combat");
        if (!combat || fighter == nullptr) continue;
        const auto* profile = combat.value().find(eawr::assets::object_type_crc("Test_Fighter"));
        expect(profile != nullptr && !profile->weapons.empty() && profile->weapons.back().hardpoint == eawr::sim::tactical::object_weapon
                && profile->weapons.back().muzzles.size() == item.expected,
            "WWP-47: the object weapon profile carries the discovered muzzles in order");
        if (profile != nullptr && !profile->weapons.empty() && item.expected > 1) {
            const auto& muzzles = profile->weapons.back().muzzles;
            expect(muzzles[0] != muzzles[1], "WWP-47: successive muzzle bones are distinct points");
        }
        expect(profile != nullptr && !profile->weapons.empty() && profile->weapons.back().shot
                && profile->weapons.back().shot->max_travel == Fixed::from_raw(raw(450)),
            "WWP-48: the unit weapon's travel is Targeting_Max_Attack_Distance, not Projectile_Max_Flight_Distance");
    }
    // The muzzle list is gameplay content: it enters content identity.
    TempTree tree;
    write_fixture(tree.root, units_xml("3600", "Unit_Select_Test"));
    auto assets = models(-40.0F);
    assets.insert_or_assign("data/art/models/test_fighter.alo",
        model("data/art/models/test_fighter.alo", {bone("Root", -1, {0, 0, 0}), bone("MuzzleA_00", 0, {3, 1, 0})}));
    const auto with = load(tree.root, assets);
    const auto without = load(tree.root, models(-40.0F));
    expect(with.tables && without.tables
            && eawr::units::content_identity(*with.tables) != eawr::units::content_identity(*without.tables),
        "WWP-47: muzzle bones enter content identity");
}

// #5382: each economy tag keeps the node that authored it, so a note about a mod's one tag names the mod's file.
void economy_tag_sources() {
    TempTree stock;
    TempTree mod;
    auto objects = units_xml("3600", "Unit_Select_Test");
    const std::string ship = "<SpaceUnit Name=\"Test_Frigate\">";
    const auto at = objects.find(ship);
    expect(at != std::string::npos, "#5382: the fixture has the frigate");
    if (at == std::string::npos) return;
    objects.insert(at + ship.size(), R"xml(
<Tactical_Respawn_Time_In_Secs>90</Tactical_Respawn_Time_In_Secs>
<Tactical_Build_Cost_Multiplayer>12</Tactical_Build_Cost_Multiplayer>
<Abilities SubObjectList="Yes"><Income_Stream_Ability Name="Stream">
<Base_Income_Value>30</Base_Income_Value><Base_Interval_In_Secs>1</Base_Interval_In_Secs>
</Income_Stream_Ability>
<Income_Stream_Mod_Ability Name="Skipped"><Income_Multiplier>1</Income_Multiplier></Income_Stream_Mod_Ability>
<Income_Stream_Mod_Ability Name="Applied"><Income_Additive_Value>-60</Income_Additive_Value></Income_Stream_Mod_Ability>
<Bounty_On_Faction_Ability Name="First"><Bounty_Percentage_Amount>1</Bounty_Percentage_Amount></Bounty_On_Faction_Ability>
<Bounty_On_Faction_Ability Name="Second"><Bounty_Percentage_Amount>2</Bounty_Percentage_Amount></Bounty_On_Faction_Ability>
</Abilities>)xml");
    const auto line = static_cast<std::uint64_t>(std::count(objects.begin(), objects.begin() + static_cast<std::ptrdiff_t>(at), '\n')) + 2;
    write_fixture(stock.root, objects);
    write(stock.root / "XML" / "GameObjectFiles.xml",
        "<Game_Object_Files><File>eawr_units.xml</File><File>variant.xml</File></Game_Object_Files>");
    write(stock.root / "XML" / "variant.xml", R"xml(<Objects><SpaceUnit Name="Test_Late_Frigate">
<Variant_Of_Existing_Type>Test_Frigate</Variant_Of_Existing_Type>
<Capture_Point_Radius>5</Capture_Point_Radius></SpaceUnit></Objects>)xml");

    // The later layer replaces the parent file. The variant still comes from the base layer.
    objects.replace(objects.find(">12</Tactical_Build_Cost"), 3, ">-7");
    objects.replace(objects.find(">30</Base_Income_Value>", at), 3, ">-30");
    objects.replace(objects.find(">50</Shield_Refresh_Rate>"), 3, ">-5");
    objects.insert(objects.find("SIMPLE_SPACE_LOCOMOTOR"), "SHIELDED, ");
    write(mod.root / "XML" / "eawr_units.xml", objects);
    auto parts = std::string(hardpoints_xml);
    parts.insert(parts.find("<Health>170.0"), "<Repair_Cost_Per_Frame>-2</Repair_Cost_Per_Frame>");
    write(mod.root / "XML" / "eawr_hardpoints.xml", parts);
    const std::array mounts{eawr::vfs::MountSpec{"mod", mod.root, "data", {}}, eawr::vfs::MountSpec{"base", stock.root, "data", {}}};
    const auto filesystem = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(filesystem), "#5382: two layers mount");
    if (!filesystem) return;
    const auto catalog = eawr::data::load_catalog(filesystem.value(), eawr::data::Profile::foc);
    expect(static_cast<bool>(catalog), "#5382: two layers load");
    if (!catalog) return;
    eawr::units::LoadInput input;
    input.catalog = &catalog.value().catalog;
    input.filesystem = &filesystem.value();
    input.campaign_scene = true;
    input.types = {"Test_Late_Frigate"};
    auto loaded = eawr::units::load_unit_tables(input);
    expect(static_cast<bool>(loaded), "#5382: the variant loads");
    if (!loaded) return;
    const auto* type = loaded.value().find("Test_Late_Frigate");
    expect(type != nullptr, "#5382: the variant is in the tables");
    if (type == nullptr) return;
    const auto& inherited = eawr::units::economy_source(*type, "Tactical_Respawn_Time_In_Secs");
    expect(inherited.layer == "mod" && inherited.file.ends_with("eawr_units.xml") && inherited.line == line,
        "#5382: an inherited tag names the base's own node (got '" + inherited.file + "' line " + std::to_string(inherited.line)
            + ", expected line " + std::to_string(line) + ")");
    const auto& own = eawr::units::economy_source(*type, "Capture_Point_Radius");
    expect(own.layer == "base" && own.file.ends_with("variant.xml") && own.line == 3, "#5382: the variant's own tag names the variant's node");
    const auto& omitted = eawr::units::economy_source(*type, "Tactical_Build_Time_Seconds");
    expect(omitted.file == type->source.file && omitted.line == type->source.line,
        "#5382: an omitted tag names the type's definition");

    for (auto& unit : loaded.value().units)
        if (unit.id == type->id) unit.production.buildable.push_back({"Rebel", {type->id}});
    const auto rules = eawr::skirmish::economy_rules({}, {}, loaded.value());
    expect(static_cast<bool>(rules), "#5382: the layered economy builds");
    if (!rules) return;
    const auto sourced = [&](const auto& notes, std::string_view tag, std::string_view file, std::uint64_t row) {
        return std::any_of(notes.begin(), notes.end(), [&](const auto& note) {
            return note.object.starts_with(type->id) && note.tag == tag && note.layer.mod_id == "mod"
                && note.file == file && note.line == row;
        });
    };
    expect(type->production.build_cost_multiplayer == Fixed::from_raw(raw(-7))
        && sourced(rules.value().load_notes.pending, "purchase", "data/xml/eawr_units.xml", line + 1),
        "#5382: the rejected price names the overriding cost node");
    expect(sourced(rules.value().load_notes.pending, "income", "data/xml/eawr_units.xml", line + 3),
        "#5382: inherited income names the overriding ability field");

    expect(sourced(rules.value().load_notes.pending, "income_bonus", "data/xml/eawr_units.xml", line + 6),
        "#5382: a skipped bonus does not shift the source of a later clamp");

    // Negative bounty percentages are already zero at decode. Exercise the validator with a synthetic
    // negative value in the second decoded row, retaining both rows' distinct XML locations.
    for (auto& unit : loaded.value().units) if (unit.id == type->id && unit.production.bounties.size() == 2) {
        unit.production.upgrade_object = true;
        unit.production.bounties.back().percentage = Fixed::from_raw(raw(-2));
    }
    const auto campaign = eawr::skirmish::economy_rules({}, {}, loaded.value(), true);
    expect(campaign && sourced(campaign.value().load_notes.pending, "Bounty_Percentage", "data/xml/eawr_units.xml", line + 8),
        "#5382: a bounty clamp names the affected ability row");

    eawr::core::LoadNoteBuffer buffer;
    const auto durability = eawr::units::durability_table(loaded.value(), nullptr, &buffer);
    expect(static_cast<bool>(durability), "#5297: the layered durability table builds");
    eawr::core::LoadNoteCollector collector;
    collector.merge(buffer);
    const auto notes = collector.snapshot();
    const auto line_of = [](const std::string& xml, std::string_view tag) {
        const auto prefix = std::string_view(xml).substr(0, xml.find(tag));
        return 1 + std::count(prefix.begin(), prefix.end(), '\n');
    };
    expect(sourced(notes, "Shield_Refresh_Rate", "data/xml/eawr_units.xml", line_of(objects, ">-5</Shield")),
        "#5297: inherited shield refresh names the parent's field");
    expect(sourced(notes, "Repair_Cost_Per_Frame", "data/xml/eawr_hardpoints.xml", line_of(parts, ">-2</Repair")),
        "#5297: a repair clamp names the hardpoint field");
}

void presentation_admission() {
    // WSU-13: inherited map-prop admission preserves impassable and behaviour opt-ins.
    for (const auto& [tags, selectable, mouse] : {
        std::tuple{std::string{}, false, false},
        std::tuple{std::string{"<Is_Asteroid_Field>yes</Is_Asteroid_Field>"}, false, false},
        std::tuple{std::string{"<Is_Impassable_Asteroid>yes</Is_Impassable_Asteroid>"
            "<Is_Valid_Target>no</Is_Valid_Target>"}, false, true},
        std::tuple{std::string{"<Collidable_By_Projectile_Living>yes</Collidable_By_Projectile_Living>"}, false, true},
        std::tuple{std::string{"<Collidable_By_Projectile_Living>yes</Collidable_By_Projectile_Living>"
            "<Is_Valid_Target>no</Is_Valid_Target>"}, false, false},
        std::tuple{std::string{"<Behavior>SELECTABLE</Behavior>"}, true, true},
        std::tuple{std::string{"<Behavior>SELECTABLE</Behavior>"
            "<Not_Really_Selectable>Yes</Not_Really_Selectable>"}, true, true},
        std::tuple{std::string{"<Behavior>TACTICAL_BUILD_OBJECTS</Behavior>"}, false, true},
        std::tuple{std::string{"<Behavior>DUMMY_TOOLTIP</Behavior>"}, false, true}}) {
        TempTree tree;
        auto xml = units_xml("3600", "Unit_Select_Test");
        xml.insert(xml.rfind("</Objects>"), "<SpaceProp Name=\"Test_Mouse_Field_Base\">" + tags
            + "</SpaceProp><SpaceProp Name=\"Test_Mouse_Field\">"
            "<Variant_Of_Existing_Type>Test_Mouse_Field_Base</Variant_Of_Existing_Type></SpaceProp>");
        write_fixture(tree.root, xml);
        const std::array mounts{eawr::vfs::MountSpec{"base", tree.root, "data", {}}};
        auto filesystem = eawr::vfs::Vfs::mount(mounts);
        expect(static_cast<bool>(filesystem), "map-prop admission fixture mounts");
        if (!filesystem) continue;
        auto catalog = eawr::data::load_catalog(filesystem.value(), eawr::data::Profile::foc);
        expect(static_cast<bool>(catalog), "map-prop admission catalog loads");
        if (!catalog) continue;
        eawr::units::LoadInput input;
        input.catalog = &catalog.value().catalog;
        input.filesystem = &filesystem.value();
        input.types = {"Test_Frigate"};
        input.obstacles = {"Test_Mouse_Field"};
        auto loaded = eawr::units::load_unit_tables(input);
        if (tags.find("TACTICAL_BUILD_OBJECTS") != std::string::npos) {
            // WBP-01 / LC-92: a placed build pad is live, so it has a unit row (with the same mouse rule) and no obstacle row.
            const auto* pad = loaded ? loaded.value().find("Test_Mouse_Field") : nullptr;
            expect(pad != nullptr && loaded.value().obstacles.empty() && pad->build_pad && pad->selectable == selectable
                    && pad->mouse_sensitive == mouse, "WBP-01: a placed build pad is a live type that stays pickable");
            continue;
        }
        expect(loaded && loaded.value().obstacles.size() == 1, "map-prop admission profile loads");
        if (!loaded || loaded.value().obstacles.size() != 1) continue;
        const auto& obstacle = loaded.value().obstacles.front();
        expect(obstacle.selectable == selectable && obstacle.mouse_sensitive == mouse,
            "WSU-13: neutral fields pass through, while impassable and opted-in props stay pickable");
        expect(obstacle.selection_denied == (tags.find("Not_Really_Selectable") != std::string::npos),
            "SEL-MOD-01: inherited map-prop selection denial retains selectable behavior");
        auto changed = loaded.value();
        changed.obstacles.front().selectable = !selectable;
        changed.obstacles.front().mouse_sensitive = !mouse;
        changed.obstacles.front().selection_denied = !changed.obstacles.front().selection_denied;
        expect(eawr::units::content_identity(changed) == eawr::units::content_identity(loaded.value()),
            "map-prop mouse admission is presentation-only and leaves replay identity unchanged");
    }
    // WSU-13/50: positive hull alone admits neither a mouse contact nor a hover bar.
    for (const auto& [tags, mouse, bars] : {
        std::tuple{std::string{}, false, false},
        std::tuple{std::string{"<Is_Impassable_Asteroid>yes</Is_Impassable_Asteroid>"
            "<Is_Valid_Target>no</Is_Valid_Target>"}, true, false},
        std::tuple{std::string{"<Collidable_By_Projectile_Living>yes</Collidable_By_Projectile_Living>"}, true, false},
        std::tuple{std::string{"<Collidable_By_Projectile_Living>yes</Collidable_By_Projectile_Living>"
            "<Is_Valid_Target>no</Is_Valid_Target>"}, false, false},
        std::tuple{std::string{"<Behavior>TACTICAL_BUILD_OBJECTS</Behavior>"}, true, false},
        std::tuple{std::string{"<Behavior>DUMMY_TOOLTIP</Behavior>"}, true, false},
        std::tuple{std::string{"<Is_Generic_Hero>yes</Is_Generic_Hero>"}, false, true},
        std::tuple{std::string{"<Is_Named_Hero>yes</Is_Named_Hero>"}, false, true},
        std::tuple{std::string{"<Behavior>TACTICAL_UNDER_CONSTRUCTION</Behavior>"}, false, true}}) {
        TempTree tree;
        auto xml = units_xml("3600", "Unit_Select_Test");
        const auto begin = xml.find("<StarBase Name=\"Test_Base\">");
        xml.insert(begin + std::string_view{"<StarBase Name=\"Test_Base\">"}.size(), tags);
        write_fixture(tree.root, xml);
        const auto loaded = load(tree.root, models(-40.0F));
        if (!loaded.tables) continue;
        const auto* station = loaded.tables->find("Skirmish_Test_Base");
        expect(station && station->mouse_sensitive == mouse && station->bar_admitted == bars,
            "WSU-13/50: inherited data and verified defaults distinguish mouse contact from bar admission");
    }
    // SEL-MOD-01: inherited selection denial does not remove mouse contacts or bars.
    for (const bool override_denial : {false, true}) {
        TempTree tree;
        auto xml = units_xml("3600", "Unit_Select_Test");
        const auto ship = xml.find("<SpaceUnit Name=\"Test_Frigate\">");
        xml.insert(xml.find('>', ship) + 1, "<Not_Really_Selectable>Yes</Not_Really_Selectable>");
        xml.insert(xml.rfind("</Objects>"), std::string{
            "<UniqueUnit Name=\"Test_Selection_Variant\"><Variant_Of_Existing_Type>Test_Frigate"
            "</Variant_Of_Existing_Type>"} + (override_denial
                ? "<Not_Really_Selectable>No</Not_Really_Selectable>" : "") + "</UniqueUnit>");
        write_fixture(tree.root, xml);
        const auto loaded = load(tree.root, models(-40.0F), "Normal_Default",
            eawr::sim::tactical::BattleDomain::space, {"Test_Selection_Variant"});
        if (!loaded.tables) continue;
        const auto* base = loaded.tables->find("Test_Frigate");
        const auto* variant = loaded.tables->find("Test_Selection_Variant");
        expect(base && base->selectable && base->selection_denied && base->mouse_sensitive && base->bar_admitted,
            "SEL-MOD-01: denied ships retain behavior-based hover and bracket admission");
        expect(variant && variant->selectable && variant->selection_denied == !override_denial
                && variant->mouse_sensitive && variant->bar_admitted,
            "SEL-MOD-01: a derived type inherits denial and an explicit No restores selection");
        auto changed = *loaded.tables;
        for (auto& type : changed.units) type.selection_denied = !type.selection_denied;
        expect(eawr::units::content_identity(changed) == eawr::units::content_identity(*loaded.tables),
            "SEL-MOD-01: player selection policy leaves simulation content identity unchanged");
    }
    for (const bool deny_team : {false, true}) {
        TempTree tree;
        auto xml = units_xml("3600", "Unit_Select_Test");
        const auto purchase = xml.find("<Squadron Name=\"Test_Squadron\">");
        xml.insert(xml.find('>', purchase) + 1, "<Not_Really_Selectable>Yes</Not_Really_Selectable>");
        if (deny_team) {
            const auto team = xml.find("<Container Name=\"Team\">");
            xml.insert(xml.find('>', team) + 1, "<Not_Really_Selectable>Yes</Not_Really_Selectable>");
        }
        write_fixture(tree.root, xml);
        const auto loaded = load(tree.root, models(-40.0F));
        if (!loaded.tables) continue;
        const auto* team = loaded.tables->find("Test_Squadron");
        expect(team && team->selectable && team->selection_denied == deny_team && team->mouse_sensitive && team->bar_admitted,
            "SEL-MOD-01: runtime team denial applies, not the purchase template's flag");
    }
}


} // namespace unit_tables_test_support
