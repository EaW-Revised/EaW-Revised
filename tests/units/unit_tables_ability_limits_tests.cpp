// #4666: a leaf layer's ability values reach the AbilityTable, a type keeps every ability it authors,
// and under skip_object one invalid ability entry skips only its own type.
#include "unit_tables_support.hpp"
#include "unit_tables_synthetic_fixtures.hpp"

#include "eawr/assets/map.hpp"
#include "eawr/sim/tactical/abilities.hpp"
#include "eawr/sim/tactical/ion.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "eawr/vfs/vfs.hpp"
#include "../../src/sim/tactical/combat_internal.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace unit_tables_test_support {
namespace {

namespace t = eawr::sim::tactical;

bool replace_once(std::string& text, const std::string_view from, const std::string_view to) {
    const auto at = text.find(from);
    if (at == std::string::npos || text.find(from, at + 1) != std::string::npos) return false;
    text.replace(at, from.size(), to);
    return true;
}

// The fixture with the frigate's DEFEND authored as `expiration` seconds and a speed multiplier of `speed`.
std::string layer_xml(const std::string_view expiration, const std::string_view speed) {
    auto xml = units_xml("3600", "Unit_Select_Test");
    const bool changed = replace_once(xml, "<Expiration_Seconds>15</Expiration_Seconds>",
                             "<Expiration_Seconds>" + std::string(expiration) + "</Expiration_Seconds>")
        && replace_once(xml, "0.8f", std::string(speed) + "f");
    expect(changed, "#4666: the fixture authors one frigate DEFEND expiration and speed multiplier");
    return xml;
}

// A frigate variant that shares the frigate's data, for the "other types stay" check.
std::string with_second_frigate(std::string xml) {
    const auto at = xml.find("<Squadron Name=\"Test_Squadron\">");
    expect(at != std::string::npos, "#4666: the fixture places a squadron after the frigate");
    if (at != std::string::npos) {
        xml.insert(at, "<SpaceUnit Name=\"Test_Frigate_Two\"><Variant_Of_Existing_Type>Test_Frigate"
                       "</Variant_Of_Existing_Type></SpaceUnit>\n");
    }
    return xml;
}

// Mounts `roots` (strongest first) and loads the fixture's types plus the extra frigate.
std::optional<eawr::units::UnitTables> load_layers(const std::vector<std::filesystem::path>& roots) {
    std::vector<eawr::vfs::MountSpec> mounts;
    for (std::size_t index = 0; index < roots.size(); ++index)
        mounts.push_back({"layer" + std::to_string(index), roots[index], "data", {}});
    auto mounted = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(mounted), "#4666: layered fixture mounts");
    if (!mounted) return std::nullopt;
    auto catalog = eawr::data::load_catalog(mounted.value(), eawr::data::Profile::foc);
    expect(static_cast<bool>(catalog), "#4666: layered catalog loads");
    if (!catalog) return std::nullopt;
    const auto assets = models(-40.0F);
    eawr::units::LoadInput input;
    input.catalog = &catalog.value().catalog;
    input.filesystem = &mounted.value();
    input.model = [&](const std::string_view path) -> const eawr::assets::Model* {
        const auto found = assets.find(std::string(path));
        return found == assets.end() ? nullptr : &found->second;
    };
    input.types = {"Skirmish_Test_Base", "Test_Frigate", "Test_Frigate_Two", "Test_Squadron", "Test_Squadron_Pair"};
    auto tables = eawr::units::load_unit_tables(input);
    expect(static_cast<bool>(tables), "#4666: layered tables load");
    if (!tables) return std::nullopt;
    return std::move(tables).value();
}

const t::AbilityProfile* ability_of(const t::AbilityTable& table, const std::string_view type, const t::AbilityKind kind) {
    const auto* profile = table.find(eawr::assets::object_type_crc(std::string(type)));
    const auto slot = profile != nullptr ? t::ability_slot(*profile, kind) : std::nullopt;
    return slot ? &profile->abilities[*slot] : nullptr;
}

// WAB-77 (#6744): a craft (FIGHTER_LOCOMOTOR) that no squadron lists and that authors its own BUZZ_DROIDS and nested
// data keeps a solo-only entry, last in its profile (a solo ship is its own container, WHE-SQ-02); a ship keeps an
// ordinary entry; a craft some squadron lists as a member keeps no buzz entry at all (AB-60), so squadron members get
// no new slot and their ability state is unchanged.
void solo_buzz_entries() {
    TempTree tree;
    write_fixture(tree.root, units_xml("3600", "Unit_Select_Test"));
    const auto tables = load_layers({tree.root});
    if (!tables) return;
    const auto authored_buzz = [](auto& unit) {
        eawr::units::Ability ability;
        ability.type = "BUZZ_DROIDS";
        ability.authored_type = "BUZZ_DROIDS";
        ability.recharge_seconds = Fixed::from_decimal("120").value();
        unit.abilities.push_back(std::move(ability));
        eawr::units::BuzzDroids buzz;
        buzz.name = "Test_Drones";
        buzz.min_range = Fixed{};
        buzz.max_range = Fixed::from_decimal("500").value();
        buzz.chase_radius = Fixed{};
        buzz.damage_radius = Fixed::from_decimal("500").value();
        buzz.enemy_damage_per_second = Fixed{};
        buzz.own_damage_per_second = Fixed::from_decimal("1").value();
        buzz.activation_seconds = Fixed::from_decimal("1").value();
        buzz.object_type = "Test_Fighter";
        unit.buzz_droids = std::move(buzz);
    };
    for (const bool craft : {false, true}) {
        auto changed = *tables;
        changed.constants.scalars.push_back({"Object_Max_Speed_Multiplier_Space", Fixed::from_decimal("1").value(), {}});
        for (auto& unit : changed.units) {
            if (unit.id == "Test_Frigate") {
                unit.kind = craft ? eawr::units::UnitKind::craft : eawr::units::UnitKind::ship;
                authored_buzz(unit);
            }
            if (unit.id == "Test_Fighter") authored_buzz(unit); // listed by Test_Squadron: a squadron member
        }
        const auto built = eawr::units::ability_table(changed, std::vector<t::PlayerId>{1});
        expect(static_cast<bool>(built), "#6744: a unit with its own buzz droids builds an ability table");
        if (!built) continue;
        const auto* frigate = built.value().find(eawr::assets::object_type_crc("Test_Frigate"));
        const auto slot = frigate ? t::ability_slot(*frigate, t::AbilityKind::buzz_droids) : std::nullopt;
        expect(slot && frigate->abilities[*slot].buzz && frigate->abilities[*slot].solo_only == craft
                && (!craft || *slot + 1 == frigate->abilities.size()),
            craft ? "#6744: a solo-capable craft keeps its own buzz entry, solo-only and last"
                  : "#6744: a ship keeps an ordinary buzz entry, as before");
        expect(frigate && std::count_if(frigate->abilities.begin(), frigate->abilities.end(),
                [](const auto& entry) { return entry.solo_only; }) == (craft ? 1 : 0),
            "#6744: only the craft's own buzz entry is solo-only");
        const auto* member = built.value().find(eawr::assets::object_type_crc("Test_Fighter"));
        expect(member == nullptr || !t::ability_slot(*member, t::AbilityKind::buzz_droids),
            "#6744: a craft that a squadron lists gets no buzz slot, whatever it authors (squadron state is unchanged)");
    }
}

void container_replenishment_loading() {
    const std::string refill = "<Unit_Ability><Type>REPLENISH_WINGMEN</Type>"
        "<Recharge_Seconds>60</Recharge_Seconds><Particle_Effect>test_refill</Particle_Effect></Unit_Ability>";
    // WHE-70: effective TEAM behaviour controls dispatch, including a modded XML class.
    for (const bool container_class : {false, true}) {
        for (const bool authored_team : {false, true}) {
            TempTree tree;
            auto xml = with_second_frigate(layer_xml("15", "0.8"));
            const auto ability_end = xml.find("</Unit_Abilities_Data>");
            xml.insert(ability_end, refill);
            expect(replace_once(xml, "<Behavior>SELECTABLE</Behavior>",
                "<Behavior>SELECTABLE, TEAM</Behavior>"), "WHE-70: fixture authors TEAM behaviour");
            if (authored_team) expect(replace_once(xml, "<Lua_Script>ObjectScript_Test</Lua_Script>",
                "<Create_Team_Type>Test_Squadron</Create_Team_Type><Lua_Script>ObjectScript_Test</Lua_Script>"),
                "WHE-70: a container-local creation-team reference is not used for refill");
            if (container_class) {
                const auto start = xml.find("<SpaceUnit Name=\"Test_Frigate\">");
                const auto end = xml.find("</SpaceUnit>", start);
                xml.replace(end, std::string_view("</SpaceUnit>").size(), "</Container>");
                xml.replace(start, std::string_view("<SpaceUnit").size(), "<Container");
            }
            write_fixture(tree.root, xml);
            const auto tables = load_layers({tree.root});
            if (!tables) continue;
            const auto* unit = tables->find("Test_Frigate");
            expect(unit && unit->replenish_via_members && unit->replenish_team.empty()
                && unit->abilities.size() == 2 && unit->abilities.back().type == "REPLENISH_WINGMEN",
                "WHE-70: container keeps authored display ability without inventing a team");
            expect(std::none_of(tables->unresolved.begin(), tables->unresolved.end(), [](const auto& row) {
                return row.owner == "Test_Frigate" && row.field == "Create_Team_Type";
            }), "WHE-70: container has no missing creation-team diagnostic");
            expect(std::count_if(tables->notes.begin(), tables->notes.end(), [](const auto& row) {
                return row.owner == "Test_Frigate" && row.reason.find("WHE-70") != std::string::npos;
            }) == 1, "WHE-70: member dispatch emits one load note per type");
            const auto before = eawr::units::content_identity(*tables);
            for (const auto policy : {eawr::units::ContentErrors::strict, eawr::units::ContentErrors::skip_object}) {
                std::vector<eawr::core::Diagnostic> diagnostics;
                const auto result = eawr::units::ability_table(*tables, {}, nullptr, true, policy, &diagnostics);
                expect(result && diagnostics.empty(), "WHE-70: strict and tolerant binding retain the container");
                if (!result) continue;
                expect(ability_of(result.value(), "Test_Frigate", t::AbilityKind::replenish_wingmen) == nullptr
                    && ability_of(result.value(), "Test_Frigate", t::AbilityKind::defend) != nullptr,
                    "WHE-70: no local refill executes and unrelated abilities survive");
            }
            expect(before == eawr::units::content_identity(*tables), "WHE-70: binding preserves authored identity");
            auto changed = *tables;
            for (auto& row : changed.units) if (row.id == "Test_Frigate") row.replenish_via_members = false;
            expect(before != eawr::units::content_identity(changed), "WHE-70: standalone dispatch affects mod identity");
        }
    }
    // The stock shape: display container is temporary metadata; only the leader binds a refill.
    TempTree tree;
    auto xml = with_second_frigate(layer_xml("15", "0.8"));
    xml.insert(xml.find("</Unit_Abilities_Data>"), refill);
    expect(replace_once(xml, "<Lua_Script>ObjectScript_Test</Lua_Script>",
        "<Create_Team_Type>Test_Squadron</Create_Team_Type><Lua_Script>ObjectScript_Test</Lua_Script>"),
        "WHE-63: leader authors its creation team");
    expect(replace_once(xml, "<Container Name=\"Team\">", "<Container Name=\"Team\">"
        "<Unit_Abilities_Data SubObjectList=\"Yes\">" + refill + "</Unit_Abilities_Data>"), "WHE-70: display container authors refill");
    write_fixture(tree.root, xml);
    const auto tables = load_layers({tree.root});
    if (!tables) return;
    const auto result = eawr::units::ability_table(*tables);
    const auto* leader = result ? ability_of(result.value(), "Test_Frigate", t::AbilityKind::replenish_wingmen) : nullptr;
    const auto* squadron = tables->find("Test_Squadron");
    expect(leader && leader->replenish_team == eawr::assets::object_type_crc("Test_Squadron")
        && leader->recharge_frames == 1800 && leader->replenish_particle == "test_refill",
        "WHE-63: leader retains its authored team, recharge and effect");
    expect(squadron && !squadron->replenish_via_members && squadron->replenish_team.empty()
        && squadron->team_abilities.size() == 1 && squadron->team_abilities.front().type == "REPLENISH_WINGMEN",
        "WHE-70: stock-shaped squadron retains display data without standalone dispatch metadata");
    const auto bytes = eawr::units::canonical_encoding(*tables);
    const std::string marker = "member-replenishment-v1";
    expect(std::search(bytes.begin(), bytes.end(), marker.begin(), marker.end()) == bytes.end(),
        "WHE-70: stock-shaped loading writes no dispatch extension bytes");
}

void rocket_hero_loading() {
    TempTree tree;
    auto xml = with_second_frigate(layer_xml("15", "0.8"));
    const auto first = xml.find("<SpaceUnit Name=\"Test_Frigate\">");
    const auto last = xml.find("</SpaceUnit>", first);
    xml.replace(last, std::string_view("</SpaceUnit>").size(), "</HeroUnit>");
    xml.replace(first, std::string_view("<SpaceUnit").size(), "<HeroUnit");
    expect(replace_once(xml, "<Type>defend</Type>", "<Type>ROCKET_ATTACK</Type>"
        "<Targeting_Max_Attack_Distance>2500</Targeting_Max_Attack_Distance>"), "WRA-01: standalone hero authors rocket mode");
    write_fixture(tree.root, xml);
    const auto defaults = load_layers({tree.root});
    if (!defaults) return;
    const auto* original = defaults->find("Test_Frigate");
    expect(original && original->xml_type == "HeroUnit" && !original->hardpoints.empty()
        && original->hardpoints.front().weapon && original->hardpoints.front().weapon->fire_in_rocket_mode
        && original->hardpoints.front().weapon->fire_in_normal_mode,
        "WRA-02: standalone hero keeps weapons and omitted mode flags default to Yes");
    auto hardpoints = std::string(hardpoints_xml);
    expect(replace_once(hardpoints, "<Type> HARD_POINT_WEAPON_LASER </Type>",
        "<Type> HARD_POINT_WEAPON_LASER </Type><Fire_When_In_Rocket_Attack_Mode>Yes</Fire_When_In_Rocket_Attack_Mode>"
        "<Fire_When_In_Normal_Attack_Mode>No</Fire_When_In_Normal_Attack_Mode>"), "WRA-02: fixture authors rocket-only weapon");
    write(tree.root / "XML" / "eawr_hardpoints.xml", hardpoints);
    const auto tables = load_layers({tree.root});
    if (!tables) return;
    const auto abilities = eawr::units::ability_table(*tables, std::vector<t::PlayerId>{1});
    const auto combat = eawr::units::combat_table(*tables);
    const auto* rocket = abilities ? ability_of(abilities.value(), "Test_Frigate", t::AbilityKind::rocket_attack) : nullptr;
    expect(rocket && rocket->expiration_frames == 450 && rocket->recharge_frames == 1800 && rocket->supports_autofire
        && rocket->targeting_max_attack_distance == Fixed::from_decimal("2500").value(),
        "WRA-01/03/04: standalone XML hero keeps mode, authored timers, range and autofire in runtime table");
    const auto* profile = combat ? combat.value().find(eawr::assets::object_type_crc("Test_Frigate")) : nullptr;
    expect(profile && !profile->weapons.empty() && profile->weapons.front().fire_in_rocket_mode
        && !profile->weapons.front().fire_in_normal_mode, "WRA-02: hardpoint mode flags reach combat profile");
    expect(eawr::units::content_identity(*defaults) != eawr::units::content_identity(*tables),
        "WRA-02: weapon mode flags participate in content identity");
    auto changed = *tables;
    for (auto& unit : changed.units) if (unit.id == "Test_Frigate")
        unit.abilities.front().targeting_max_attack_distance = Fixed::from_decimal("2600").value();
    expect(eawr::units::content_identity(changed) != eawr::units::content_identity(*tables),
        "WRA-03: active targeting range participates in content identity");
}

void leaf_values_reach_the_table() {
    TempTree base, mid, leaf;
    write_fixture(base.root, with_second_frigate(layer_xml("15", "0.8")));
    write_fixture(mid.root, with_second_frigate(layer_xml("20", "0.5")));
    write_fixture(leaf.root, with_second_frigate(layer_xml("40", "1.5")));
    const auto tables = load_layers({leaf.root, mid.root, base.root});
    if (!tables) return;
    const auto abilities = eawr::units::ability_table(*tables, std::vector<t::PlayerId>{1});
    expect(static_cast<bool>(abilities), "#4666: the layered ability table builds");
    if (!abilities) return;
    for (const auto* type : {"Test_Frigate", "Test_Frigate_Two"}) {
        const auto* defend = ability_of(abilities.value(), type, t::AbilityKind::defend);
        expect(defend != nullptr, std::string("#4666: ") + type + " keeps DEFEND");
        if (defend == nullptr) continue;
        expect(defend->expiration_frames == 40 * t::logical_frames_per_second,
            std::string("#4666: ") + type + " holds the leaf Expiration_Seconds, not the mid or base value");
        expect(defend->modifiers.speed == eawr::units::Fixed::from_decimal("1.5").value(),
            std::string("#4666: ") + type + " holds the leaf SPEED_MULTIPLIER, not the mid or base value");
    }
}

void three_abilities_are_kept() {
    TempTree tree;
    auto xml = with_second_frigate(layer_xml("15", "0.8"));
    const auto ok = replace_once(xml, "<Supports_Autofire>True</Supports_Autofire>",
        "<Supports_Autofire>True</Supports_Autofire></Unit_Ability><Unit_Ability><Type>TURBO</Type>"
        "<Recharge_Seconds>30</Recharge_Seconds></Unit_Ability><Unit_Ability><Type>SPOILER_LOCK</Type>"
        "<Recharge_Seconds>45</Recharge_Seconds>");
    expect(ok, "#4666: the fixture frigate gains two more abilities");
    write_fixture(tree.root, xml);
    const auto tables = load_layers({tree.root});
    if (!tables) return;
    const auto abilities = eawr::units::ability_table(*tables, std::vector<t::PlayerId>{1});
    expect(static_cast<bool>(abilities), "#4666: a type with three abilities builds");
    if (!abilities) return;
    expect(static_cast<bool>(t::validate_abilities(abilities.value())), "#4666: three abilities validate");
    const auto* profile = abilities.value().find(eawr::assets::object_type_crc("Test_Frigate"));
    expect(profile != nullptr && profile->abilities.size() == 3, "#4666: the table keeps all three abilities");
    if (profile == nullptr) return;
    for (const auto kind : {t::AbilityKind::defend, t::AbilityKind::turbo, t::AbilityKind::spoiler_lock})
        expect(t::ability_slot(*profile, kind).has_value(), "#4666: each authored kind has a slot");
    expect(t::initial_abilities(*profile, true).slots.size() == 3, "#4666: the session state holds a slot per ability");

    // The same kind twice stays refused: slots are found by kind.
    auto twice = *profile;
    twice.abilities.push_back(twice.abilities.front());
    expect(!t::validate_ability_profile(twice), "#4666: two abilities of one kind are refused");
}

// UA-06: the drawn S-foils read Deployment_Anim_Rate of a type with SPOILER_LOCK, clips or not; presentation only.
void deployment_rate_is_read() {
    const auto rate_of = [](const std::string_view ability, const std::string_view tag) -> std::optional<Fixed> {
        TempTree tree;
        auto xml = with_second_frigate(layer_xml("15", "0.8"));
        expect(replace_once(xml, "<Supports_Autofire>True</Supports_Autofire>",
                   "<Supports_Autofire>True</Supports_Autofire></Unit_Ability><Unit_Ability><Type>" + std::string(ability)
                       + "</Type><Recharge_Seconds>45</Recharge_Seconds>"), "UA-06: the fixture frigate gains an ability");
        const auto ship = xml.find("<SpaceUnit Name=\"Test_Frigate\">");
        xml.insert(xml.find('>', ship) + 1, tag);
        write_fixture(tree.root, xml);
        auto tables = load_layers({tree.root});
        if (!tables) return std::nullopt;
        const auto* unit = tables->find("Test_Frigate");
        const auto* variant = tables->find("Test_Frigate_Two");
        expect(unit != nullptr && variant != nullptr && variant->deployment_anim_rate == unit->deployment_anim_rate,
            "UA-06: a variant inherits the rate");
        if (unit == nullptr) return std::nullopt;
        const auto rate = unit->deployment_anim_rate;
        const auto identity = eawr::units::content_identity(*tables);
        for (auto& entry : tables->units) entry.deployment_anim_rate = Fixed::from_raw(raw(7));
        expect(eawr::units::content_identity(*tables) == identity, "UA-06: the drawn rate is outside the content identity");
        return rate;
    };
    constexpr std::string_view twice = "<Deployment_Anim_Rate>2.0</Deployment_Anim_Rate>";
    expect(rate_of("SPOILER_LOCK", twice) == Fixed::from_raw(raw(2)), "UA-06: the authored rate reaches the type");
    expect(rate_of("SPOILER_LOCK", "") == Fixed::from_raw(raw(1)), "UA-06: the rate defaults to 1");
    expect(rate_of("TURBO", twice) == Fixed::from_raw(raw(1)), "UA-06: a type without S-foils keeps the default");
}

bool has_warning(const std::vector<eawr::core::Diagnostic>& rows, const std::string_view text) {
    return std::any_of(rows.begin(), rows.end(), [&](const auto& row) {
        return row.severity == eawr::core::Severity::warning && row.message.find(text) != std::string::npos;
    });
}

bool has_type_skip(const std::vector<eawr::core::Diagnostic>& rows) {
    return std::any_of(rows.begin(), rows.end(), [](const auto& row) {
        return row.message.find("skipped unit type") != std::string::npos;
    });
}

// SKP-15 (owner 11-26): one bad ability row never costs a type; the check runs on each row, the bad row is dropped with
// a note naming it, and the type loads (here with no ability left, so it holds no ability profile).
void bad_entry_skips_only_its_type() {
    TempTree tree;
    write_fixture(tree.root, with_second_frigate(layer_xml("15", "0.8")));
    auto tables = load_layers({tree.root});
    if (!tables) return;
    // Out of bounds (ordinary modifiers: WAB-65 limit; damage modes: 64), as an authored Eclipse-style value is for its own type (#4629).
    const auto bad = std::find_if(tables->units.begin(), tables->units.end(), [](const auto& unit) { return unit.id == "Test_Frigate"; });
    expect(bad != tables->units.end() && !bad->abilities.empty(), "#4666: the frigate authors an ability to break");
    if (bad == tables->units.end() || bad->abilities.empty()) return;
    for (auto& modifier : bad->abilities.front().modifiers) modifier.value = eawr::units::Fixed::from_raw(raw(5000));

    expect(!eawr::units::ability_table(*tables, std::vector<t::PlayerId>{1}),
        "#4666: strict still refuses the table on one bad ability entry");
    std::vector<eawr::core::Diagnostic> skipped;
    const auto lenient = eawr::units::ability_table(*tables, std::vector<t::PlayerId>{1}, nullptr, true,
        eawr::units::ContentErrors::skip_object, &skipped);
    expect(static_cast<bool>(lenient), "#4666: skip_object builds the rest of the table");
    if (!lenient) return;
    expect(!has_type_skip(skipped) && has_warning(skipped, "SKP-15"),
        "SKP-15: the report names the dropped row and no type is skipped");
    expect(lenient.value().find(eawr::assets::object_type_crc("Test_Frigate")) == nullptr,
        "#4666: the type whose only row was bad holds no abilities");
    expect(ability_of(lenient.value(), "Test_Frigate_Two", t::AbilityKind::defend) != nullptr,
        "#4666: the other type keeps its abilities");
    expect(static_cast<bool>(t::validate_abilities(lenient.value())), "#4666: the lenient table validates");
}

// #5696, #5704: a bare SELF_DESTRUCT row (no Expiration_Seconds) never starts in retail (WSD-01), so it is inert.
// A bare BARRAGE row is not inert there (it runs without a time limit), but the remake has no unlimited barrage
// (BARR-05, a known deviation). In both cases the type loads without the row and says so; strict keeps refusing it.
void bare_stub_rows_are_dropped() {
    for (const auto kind : {"SELF_DESTRUCT", "BARRAGE"}) {
        TempTree tree;
        auto xml = with_second_frigate(layer_xml("15", "0.8"));
        const auto ship = xml.find("<SpaceUnit Name=\"Test_Frigate\">");
        const auto begin = xml.find("<Unit_Abilities_Data", ship);
        const auto end = xml.find("</Unit_Abilities_Data>", begin);
        xml.replace(begin, end + std::string_view("</Unit_Abilities_Data>").size() - begin,
            "<Unit_Abilities_Data SubObjectList=\"Yes\"><Unit_Ability><Type>" + std::string(kind) + "</Type></Unit_Ability>"
            "<Unit_Ability><Type>TURBO</Type><Recharge_Seconds>1</Recharge_Seconds></Unit_Ability></Unit_Abilities_Data>");
        write_fixture(tree.root, xml);
        const auto tables = load_layers({tree.root});
        expect(tables.has_value(), "#5696: the stub row fixture loads");
        if (!tables) continue;
        expect(!eawr::units::ability_table(*tables, {}, nullptr, true, eawr::units::ContentErrors::strict),
            "#5696: strict still refuses a row with no expiration");
        std::vector<eawr::core::Diagnostic> diagnostics;
        const auto lenient = eawr::units::ability_table(*tables, {}, nullptr, true,
            eawr::units::ContentErrors::skip_object, &diagnostics);
        expect(static_cast<bool>(lenient), "#5696: a lenient load builds the table");
        if (!lenient) continue;
        expect(ability_of(lenient.value(), "Test_Frigate", t::ability_kind(kind)) == nullptr,
            "#5696: the inert row is dropped");
        expect(ability_of(lenient.value(), "Test_Frigate", t::AbilityKind::turbo) != nullptr,
            "#5696: the type keeps its other abilities");
        expect(std::any_of(diagnostics.begin(), diagnostics.end(), [](const auto& row) {
            return row.severity == eawr::core::Severity::warning && row.message.find("Expiration_Seconds") != std::string::npos;
        }) && std::none_of(diagnostics.begin(), diagnostics.end(), [](const auto& row) {
            return row.message.find("skipped unit type") != std::string::npos;
        }), "#5696: a load note, never a type skip");
        expect(static_cast<bool>(t::validate_abilities(lenient.value())), "#5696: the lenient table validates");
    }
}

// #5704 (WHE-79): a REPLENISH_WINGMEN row on a type that authors no Create_Team_Type has nothing to create; retail has
// no load check for it, so a lenient load drops the row and keeps the type; strict keeps refusing it.
void replenish_row_without_a_team_type() {
    TempTree tree;
    auto xml = with_second_frigate(layer_xml("15", "0.8"));
    const auto ship = xml.find("<SpaceUnit Name=\"Test_Frigate\">");
    const auto begin = xml.find("<Unit_Abilities_Data", ship);
    const auto end = xml.find("</Unit_Abilities_Data>", begin);
    xml.replace(begin, end + std::string_view("</Unit_Abilities_Data>").size() - begin,
        "<Unit_Abilities_Data SubObjectList=\"Yes\"><Unit_Ability><Type>REPLENISH_WINGMEN</Type></Unit_Ability>"
        "<Unit_Ability><Type>TURBO</Type><Recharge_Seconds>1</Recharge_Seconds></Unit_Ability></Unit_Abilities_Data>");
    write_fixture(tree.root, xml);
    const auto tables = load_layers({tree.root});
    expect(tables.has_value(), "#5704: the replenish fixture loads");
    if (!tables) return;
    expect(!eawr::units::ability_table(*tables, {}, nullptr, true, eawr::units::ContentErrors::strict),
        "#5704: strict still refuses a replenish row with no team");
    std::vector<eawr::core::Diagnostic> diagnostics;
    const auto lenient = eawr::units::ability_table(*tables, {}, nullptr, true,
        eawr::units::ContentErrors::skip_object, &diagnostics);
    expect(static_cast<bool>(lenient), "#5704: a lenient load builds the table");
    if (!lenient) return;
    expect(ability_of(lenient.value(), "Test_Frigate", t::AbilityKind::replenish_wingmen) == nullptr,
        "#5704: the inert replenish row is dropped");
    expect(ability_of(lenient.value(), "Test_Frigate", t::AbilityKind::turbo) != nullptr,
        "#5704: the type keeps its other abilities");
    expect(std::any_of(diagnostics.begin(), diagnostics.end(), [](const auto& row) {
        return row.severity == eawr::core::Severity::warning && row.message.find("Create_Team_Type") != std::string::npos;
    }) && std::none_of(diagnostics.begin(), diagnostics.end(), [](const auto& row) {
        return row.message.find("skipped unit type") != std::string::npos;
    }), "#5704: a load note, never a type skip");
    expect(static_cast<bool>(t::validate_abilities(lenient.value())), "#5704: the lenient table validates");
}

// #5696: a SELF_DESTRUCT naming an object that is no area blast (the stock contamination objects name the particle
// Small_Steam_Ground; effective miscobjects.xml l.75-87, l.149-157) keeps the ability and creates nothing; strict refuses.
void non_blast_self_destruct_is_kept() {
    TempTree tree;
    auto xml = with_second_frigate(layer_xml("15", "0.8"));
    const auto ship = xml.find("<SpaceUnit Name=\"Test_Frigate\">");
    const auto begin = xml.find("<Unit_Abilities_Data", ship);
    const auto end = xml.find("</Unit_Abilities_Data>", begin);
    xml.replace(begin, end + std::string_view("</Unit_Abilities_Data>").size() - begin,
        "<Unit_Abilities_Data SubObjectList=\"Yes\"><Unit_Ability><Type>SELF_DESTRUCT</Type><Expiration_Seconds>3</Expiration_Seconds>"
        "<Spawned_Object_Type>Proj_Test_Turbo</Spawned_Object_Type></Unit_Ability>"
        "<Unit_Ability><Type>TURBO</Type><Recharge_Seconds>1</Recharge_Seconds></Unit_Ability></Unit_Abilities_Data>");
    write_fixture(tree.root, xml);
    const auto tables = load_layers({tree.root});
    expect(tables.has_value(), "#5696: the non-blast self destruct fixture loads");
    if (!tables) return;
    const auto strict = eawr::units::ability_table(*tables, {}, nullptr, true, eawr::units::ContentErrors::strict);
    expect(!strict || !t::validate_abilities(strict.value()), "#5696: strict still refuses a non-blast self destruct object");
    std::vector<eawr::core::Diagnostic> diagnostics;
    const auto lenient = eawr::units::ability_table(*tables, {}, nullptr, true,
        eawr::units::ContentErrors::skip_object, &diagnostics);
    expect(lenient.has_value(), "#5696: a lenient load builds the table");
    if (!lenient) return;
    const auto* ability = ability_of(lenient.value(), "Test_Frigate", t::AbilityKind::self_destruct);
    expect(ability && !ability->spawned && ability->unresolved_spawn && *ability->unresolved_spawn == "Proj_Test_Turbo",
        "#5696: the self destruct is kept with its creation skipped");
    expect(ability_of(lenient.value(), "Test_Frigate", t::AbilityKind::turbo) != nullptr, "#5696: other abilities stay");
    expect(has_warning(diagnostics, "no area-blast projectile") && !has_type_skip(diagnostics),
        "#5696: a load note, never a type skip");
    expect(static_cast<bool>(t::validate_abilities(lenient.value())), "#5696: the lenient table validates");
}

void self_destruct_stop_parameter() {
    std::vector<std::array<std::uint8_t, 32>> identities;
    for (const auto authored : {"", "<Stop_When_Activated>Yes</Stop_When_Activated>",
            "<Stop_When_Activated>No</Stop_When_Activated>"}) {
        TempTree tree;
        auto xml = with_second_frigate(layer_xml("15", "0.8"));
        const auto ship = xml.find("<SpaceUnit Name=\"Test_Frigate\">");
        const auto begin = xml.find("<Unit_Abilities_Data", ship);
        const auto end = xml.find("</Unit_Abilities_Data>", begin);
        xml.replace(begin, end + std::string_view("</Unit_Abilities_Data>").size() - begin,
            std::string("<Unit_Abilities_Data SubObjectList=\"Yes\"><Unit_Ability><Type>SELF_DESTRUCT</Type>")
            + "<Expiration_Seconds>3</Expiration_Seconds><Spawned_Object_Type>Proj_Test_Turbo</Spawned_Object_Type>"
            + authored + "</Unit_Ability></Unit_Abilities_Data>");
        write_fixture(tree.root, xml);
        const auto tables = load_layers({tree.root});
        expect(tables.has_value(), "WSD-02: stop parameter fixture loads");
        if (!tables) continue;
        identities.push_back(eawr::units::content_identity(*tables));
        const auto bound = eawr::units::ability_table(*tables, {}, nullptr, true, eawr::units::ContentErrors::skip_object);
        const auto* ability = bound ? ability_of(bound.value(), "Test_Frigate", t::AbilityKind::self_destruct) : nullptr;
        const bool expected = std::string_view(authored).find(">No<") == std::string_view::npos;
        expect(ability && ability->stop_when_activated == expected,
            "WSD-02: default true and authored stop value reach the simulation");
    }
    expect(identities.size() == 3 && identities[0] == identities[1] && identities[1] != identities[2],
        "WSD-02: effective stop value binds content identity");
}

void interdict_default_parameter() {
    std::vector<std::array<std::uint8_t, 32>> identities;
    for (const auto authored : {"", "<Active_By_Default>No</Active_By_Default>",
            "<Active_By_Default>Yes</Active_By_Default>"}) {
        TempTree tree;
        auto xml = with_second_frigate(layer_xml("15", "0.8"));
        const auto ship = xml.find("<SpaceUnit Name=\"Test_Frigate\">");
        const auto begin = xml.find("<Unit_Abilities_Data", ship);
        const auto end = xml.find("</Unit_Abilities_Data>", begin);
        xml.replace(begin, end + std::string_view("</Unit_Abilities_Data>").size() - begin,
            std::string("<Unit_Abilities_Data SubObjectList=\"Yes\"><Unit_Ability><Type>INTERDICT</Type>")
            + authored + "</Unit_Ability></Unit_Abilities_Data>");
        write_fixture(tree.root, xml);
        const auto tables = load_layers({tree.root});
        expect(tables.has_value(), "FS-51: default activation fixture loads");
        if (!tables) continue;
        identities.push_back(eawr::units::content_identity(*tables));
        const auto bound = eawr::units::ability_table(*tables, {}, nullptr, true, eawr::units::ContentErrors::skip_object);
        const auto* ability = bound ? ability_of(bound.value(), "Test_Frigate", t::AbilityKind::interdict) : nullptr;
        const bool expected = std::string_view(authored).find(">Yes<") != std::string_view::npos;
        expect(ability && ability->active_by_default == expected, "FS-51: authored default reaches the simulation");
    }
    expect(identities.size() == 3 && identities[0] == identities[1] && identities[1] != identities[2],
        "FS-51: effective default binds content identity");
}

// WSD-13: a space SELF_DESTRUCT reads the default too (a mod's death leftovers count down from creation).
void self_destruct_default_parameter() {
    for (const auto authored : {"", "<Active_By_Default>Yes</Active_By_Default>"}) {
        TempTree tree;
        auto xml = with_second_frigate(layer_xml("15", "0.8"));
        const auto ship = xml.find("<SpaceUnit Name=\"Test_Frigate\">");
        const auto begin = xml.find("<Unit_Abilities_Data", ship);
        const auto end = xml.find("</Unit_Abilities_Data>", begin);
        xml.replace(begin, end + std::string_view("</Unit_Abilities_Data>").size() - begin,
            std::string("<Unit_Abilities_Data SubObjectList=\"Yes\"><Unit_Ability><Type>SELF_DESTRUCT</Type>")
            + "<Expiration_Seconds>1</Expiration_Seconds><Spawned_Object_Type>Proj_Test_Turbo</Spawned_Object_Type>"
            + authored + "</Unit_Ability></Unit_Abilities_Data>");
        write_fixture(tree.root, xml);
        const auto tables = load_layers({tree.root});
        expect(tables.has_value(), "WSD-13: the default-on self destruct fixture loads");
        if (!tables) continue;
        const auto bound = eawr::units::ability_table(*tables, {}, nullptr, true, eawr::units::ContentErrors::skip_object);
        const auto* ability = bound ? ability_of(bound.value(), "Test_Frigate", t::AbilityKind::self_destruct) : nullptr;
        expect(ability && ability->active_by_default == (*authored != '\0'), "WSD-13: the authored default reaches the simulation");
    }
}

// FS-51: only kinds with a creation-time activation read the default; another kind says so at load and stays unaffected.
void active_by_default_other_kind_note() {
    std::vector<std::array<std::uint8_t, 32>> identities;
    for (const auto authored : {"", "<Active_By_Default>Yes</Active_By_Default>"}) {
        TempTree tree;
        auto xml = with_second_frigate(layer_xml("15", "0.8"));
        const auto ship = xml.find("<SpaceUnit Name=\"Test_Frigate\">");
        const auto begin = xml.find("<Unit_Abilities_Data", ship);
        const auto end = xml.find("</Unit_Abilities_Data>", begin);
        xml.replace(begin, end + std::string_view("</Unit_Abilities_Data>").size() - begin,
            std::string("<Unit_Abilities_Data SubObjectList=\"Yes\"><Unit_Ability><Type>TURBO</Type><Recharge_Seconds>1</Recharge_Seconds>")
            + authored + "</Unit_Ability></Unit_Abilities_Data>");
        write_fixture(tree.root, xml);
        const auto tables = load_layers({tree.root});
        expect(tables.has_value(), "FS-51: other-kind default fixture loads");
        if (!tables) continue;
        identities.push_back(eawr::units::content_identity(*tables));
        const bool noted = std::any_of(tables->notes.begin(), tables->notes.end(), [](const auto& row) {
            return row.owner == "Test_Frigate" && row.field == "Active_By_Default"
                && row.reason.find("Active_By_Default is applied only to") != std::string::npos;
        });
        expect(noted == (*authored != '\0'), "FS-51: an authored default on another kind raises a load note");
        const auto bound = eawr::units::ability_table(*tables, {}, nullptr, true, eawr::units::ContentErrors::skip_object);
        const auto* ability = bound ? ability_of(bound.value(), "Test_Frigate", t::AbilityKind::turbo) : nullptr;
        expect(ability && !ability->active_by_default, "FS-51: another kind's authored default is not applied");
    }
    expect(identities.size() == 2 && identities[0] == identities[1],
        "FS-51: an ignored default does not move content identity");
}

// #5704: retail multiplies SPEED_MULTIPLIER unchecked, so an authored 0.0 (a mod freezes the unit) loads, even strict.
void zero_speed_multiplier_loads() {
    TempTree tree;
    write_fixture(tree.root, with_second_frigate(layer_xml("15", "0.0")));
    const auto tables = load_layers({tree.root});
    expect(tables.has_value(), "#5704: the zero speed multiplier fixture loads");
    if (!tables) return;
    const auto abilities = eawr::units::ability_table(*tables, std::vector<t::PlayerId>{1});
    expect(static_cast<bool>(abilities), "#5704: a zero speed multiplier no longer refuses the table");
    if (!abilities) return;
    const auto* defend = ability_of(abilities.value(), "Test_Frigate", t::AbilityKind::defend);
    expect(defend != nullptr && defend->modifiers.speed.raw() == 0, "#5704: the zero multiplier is kept as authored");
}

void large_speed_multiplier_loads() {
    TempTree tree;
    write_fixture(tree.root, with_second_frigate(layer_xml("15", "200")));
    auto tables = load_layers({tree.root});
    if (!tables) return;
    const auto loaded = eawr::units::ability_table(*tables, std::vector<t::PlayerId>{1});
    expect(static_cast<bool>(loaded), "WAB-24: authored 200x speed loads under strict policy");
    if (!loaded) return;
    for (const auto name : {"Test_Frigate", "Test_Frigate_Two"}) {
        const auto* ability = ability_of(loaded.value(), name, t::AbilityKind::defend);
        expect(ability && ability->modifiers.speed.raw() == raw(200), "WAB-24: direct and inherited 200x speed stay authored");
    }
    // This factor cannot scale the largest admitted formation deceleration in Q24; name only its own type.
    for (auto& unit : tables->units) {
        if (unit.id != "Test_Frigate") continue;
        for (auto& modifier : unit.abilities.front().modifiers)
            if (modifier.modifier == "SPEED_MULTIPLIER") modifier.value = eawr::units::Fixed::from_raw(raw(2097152));
    }
    expect(!eawr::units::ability_table(*tables, std::vector<t::PlayerId>{1}),
        "WAB-24: an overflowing speed factor fails strict loading");
    std::vector<eawr::core::Diagnostic> skipped;
    const auto lenient = eawr::units::ability_table(*tables, std::vector<t::PlayerId>{1}, nullptr, true,
        eawr::units::ContentErrors::skip_object, &skipped);
    // SKP-15: the overflowing row is dropped with a note naming the type; the type itself is not skipped.
    expect(lenient && !skipped.empty() && !has_type_skip(skipped) && has_warning(skipped, "SKP-15")
            && skipped.front().message.find("'Test_Frigate'") != std::string::npos
            && ability_of(lenient.value(), "Test_Frigate", t::AbilityKind::defend) == nullptr,
        "WAB-24: tolerant loading diagnoses the overflowing row and keeps the type");
    expect(lenient && ability_of(lenient.value(), "Test_Frigate_Two", t::AbilityKind::defend) != nullptr,
        "WAB-24: the independently loaded inherited type remains available");
}

void concentrate_fire_large_damage_loads() {
    TempTree tree;
    auto xml = with_second_frigate(layer_xml("15", "0.8"));
    const auto begin = xml.find("<Unit_Abilities_Data");
    const auto end = xml.find("</Unit_Abilities_Data>", begin);
    expect(begin != std::string::npos && end != std::string::npos, "#5704: ability fixture exists");
    if (begin == std::string::npos || end == std::string::npos) return;
    xml.replace(begin, end + std::string_view("</Unit_Abilities_Data>").size() - begin, R"(
      <Unit_Abilities_Data SubObjectList="Yes"><Unit_Ability><Type>CONCENTRATE_FIRE</Type><Effective_Radius>6000</Effective_Radius>
        <Expiration_Seconds>15</Expiration_Seconds><Recharge_Seconds>20</Recharge_Seconds>
        <GUI_Activated_Ability_Name>focus</GUI_Activated_Ability_Name></Unit_Ability></Unit_Abilities_Data>
      <Abilities SubObjectList="Yes"><Concentrate_Fire_Attack_Ability Name="focus"><Activation_Style>User_Input</Activation_Style>
        <Applicable_Unit_Categories>Frigate</Applicable_Unit_Categories><Applicable_Unit_Types/>
        <Stacking_Category>0</Stacking_Category><Target_Damage_Increase_Percent>5</Target_Damage_Increase_Percent>
        <Target_Speed_Decrease_Percent>0</Target_Speed_Decrease_Percent>
      </Concentrate_Fire_Attack_Ability></Abilities>)");
    write_fixture(tree.root, xml);
    const auto tables = load_layers({tree.root});
    if (!tables) return;
    const auto abilities = eawr::units::ability_table(*tables);
    const auto* profile = abilities ? abilities.value().find(eawr::assets::object_type_crc("Test_Frigate")) : nullptr;
    expect(profile && !profile->special.empty() && profile->special.front().target_damage_increase == Fixed::from_decimal("5").value(),
        "#5704: concentrate-fire damage above four is retained");
}

void oversized_collision_loads_with_warning() {
    TempTree tree;
    write_fixture(tree.root, with_second_frigate(layer_xml("15", "0.8")));
    auto tables = load_layers({tree.root});
    if (!tables) return;
    auto unit = std::find_if(tables->units.begin(), tables->units.end(), [](const auto& row) { return row.id == "Test_Frigate"; });
    expect(unit != tables->units.end(), "#5704: collision fixture has a frigate");
    if (unit == tables->units.end()) return;
    unit->scale_factor = Fixed::from_raw(Fixed::scale);
    unit->collision = eawr::units::CollisionBounds{point(raw(-300000), raw(-1), raw(-1)), point(raw(300000), raw(1), raw(1))};
    unit->collision_meshes.clear();
    std::vector<eawr::core::Diagnostic> diagnostics;
    const auto combat = eawr::units::combat_table(*tables, eawr::units::ContentErrors::skip_object, &diagnostics);
    const auto* profile = combat ? combat.value().find(eawr::assets::object_type_crc("Test_Frigate")) : nullptr;
    expect(profile && !profile->collision && profile->meshes.empty() && !profile->mesh_bounds,
        "#5704: oversized collision geometry is omitted while the type remains");
    expect(has_warning(diagnostics, "collision box exceeds") && !has_type_skip(diagnostics),
        "#5704: oversized collision produces a warning without skipping the type");
}

// #5696: retail reads Projectile_Max_Lifetime unchecked; a lenient load keeps a 5000 s projectile, strict keeps 3600 s.
void long_projectile_lifetime_loads_leniently() {
    TempTree tree;
    auto xml = with_second_frigate(layer_xml("15", "0.8"));
    expect(replace_once(xml, "<Max_Speed>25.0</Max_Speed>",
        "<Max_Speed>25.0</Max_Speed><Projectile_Max_Lifetime>5000</Projectile_Max_Lifetime>"),
        "#5696: the fixture authors a 5000 s lifetime on the frigate's projectile");
    write_fixture(tree.root, xml);
    const auto tables = load_layers({tree.root});
    expect(tables.has_value(), "#5696: the long lifetime fixture loads");
    if (!tables) return;
    expect(!eawr::units::combat_table(*tables, eawr::units::ContentErrors::strict),
        "#5696: strict still refuses a lifetime above 3600 s");
    std::vector<eawr::core::Diagnostic> diagnostics;
    const auto lenient = eawr::units::combat_table(*tables, eawr::units::ContentErrors::skip_object, &diagnostics);
    expect(lenient.has_value() && !has_type_skip(diagnostics), "#5696: a lenient load keeps the type");
    if (!lenient) return;
    const auto* profile = lenient.value().find(eawr::assets::object_type_crc("Test_Frigate"));
    expect(profile != nullptr && !profile->weapons.empty(), "#5696: the frigate's weapons load");
    bool kept = false;
    if (profile != nullptr) for (const auto& weapon : profile->weapons)
        if (weapon.shot && weapon.shot->flight && weapon.shot->flight->lifetime
            && weapon.shot->flight->lifetime->raw() == 5000 * eawr::sim::math::Fixed::scale) kept = true;
    expect(kept, "#5696: the 5000 s lifetime is kept as authored");
}

// #5696 + WAR-108: a Death_Projectiles name that answers no projectile is dropped with a note in a lenient load, but
// the death draw still covers every authored entry; the table records the authored count and kept slots.
void unresolved_death_projectile_is_dropped() {
    for (const bool first : {false, true}) {
        TempTree tree;
        auto xml = with_second_frigate(layer_xml("15", "0.8"));
        const std::string_view marker = "<SpaceUnit Name=\"Test_Frigate\">";
        xml.insert(xml.find(marker) + marker.size(), first
            ? "<Death_Projectiles>Missing_Test_Projectile, Proj_Test_Small</Death_Projectiles>"
            : "<Death_Projectiles>Proj_Test_Small, Missing_Test_Projectile</Death_Projectiles>");
        write_fixture(tree.root, xml);
        const auto tables = load_layers({tree.root});
        expect(tables.has_value(), "#5696: the death projectile fixture loads");
        if (!tables) continue;
        // Retail spawns nothing for a name it cannot find, so a strict load drops the entry too (Remake 4.0 + CWH: a stock type no battle
        // uses stopped a campaign); the type stays and the draw still covers both authored entries.
        const auto strict = eawr::units::combat_table(*tables, eawr::units::ContentErrors::strict);
        expect(strict.has_value(), "#5696: strict drops an unresolved Death_Projectiles entry and keeps the type");
        if (strict) {
            const auto* strict_profile = strict.value().find(eawr::assets::object_type_crc("Test_Frigate"));
            expect(strict_profile && strict_profile->death_projectiles.size() == 1 && strict_profile->death_projectile_authored == 2,
                "#5696: a strict load keeps the resolved entry and the authored count");
        }
        std::vector<eawr::core::Diagnostic> diagnostics;
        const auto lenient = eawr::units::combat_table(*tables, eawr::units::ContentErrors::skip_object, &diagnostics);
        expect(lenient.has_value() && !has_type_skip(diagnostics) && has_warning(diagnostics, "Death_Projectiles"),
            "#5696: a lenient load keeps the type and notes the dropped entry");
        if (!lenient) continue;
        const auto* profile = lenient.value().find(eawr::assets::object_type_crc("Test_Frigate"));
        expect(profile && profile->death_projectiles.size() == 1 && profile->death_projectile_authored == 2
            && profile->death_projectile_slots == std::vector<std::uint32_t>{first ? 1U : 0U},
            "WAR-108: the draw still covers both authored entries and the kept one remembers its slot");
    }
    // A fully resolved list keeps the plain draw over its size (stock content is unchanged).
    TempTree tree;
    auto xml = with_second_frigate(layer_xml("15", "0.8"));
    const std::string_view marker = "<SpaceUnit Name=\"Test_Frigate\">";
    xml.insert(xml.find(marker) + marker.size(), "<Death_Projectiles>Proj_Test_Small, Proj_Test_Turbo</Death_Projectiles>");
    write_fixture(tree.root, xml);
    const auto tables = load_layers({tree.root});
    expect(tables.has_value(), "#5696: the resolved death projectile fixture loads");
    if (!tables) return;
    std::vector<eawr::core::Diagnostic> diagnostics;
    const auto lenient = eawr::units::combat_table(*tables, eawr::units::ContentErrors::skip_object, &diagnostics);
    const auto* profile = lenient ? lenient.value().find(eawr::assets::object_type_crc("Test_Frigate")) : nullptr;
    expect(profile && profile->death_projectiles.size() == 2 && profile->death_projectile_authored == 0
        && profile->death_projectile_slots.empty(), "WAR-108: a fully resolved list is unchanged");
}

// Replaces the frigate's ability block with `abilities` (and its nested handlers `handlers`, if any).
std::string with_abilities(std::string xml, const std::string_view abilities, const std::string_view handlers = {}) {
    const auto ship = xml.find("<SpaceUnit Name=\"Test_Frigate\">");
    const auto begin = xml.find("<Unit_Abilities_Data", ship);
    const auto end = xml.find("</Unit_Abilities_Data>", begin);
    expect(ship != std::string::npos && begin != std::string::npos && end != std::string::npos,
        "#5704: the fixture has a frigate ability block");
    xml.replace(begin, end + std::string_view("</Unit_Abilities_Data>").size() - begin,
        std::string(handlers) + "<Unit_Abilities_Data SubObjectList=\"Yes\">" + std::string(abilities) + "</Unit_Abilities_Data>");
    return xml;
}

// WSPL-01/03/06: load the nested handler, bind it to the unit ability, and preserve retail colour defaults.
void super_laser_loading() {
    for (const bool authored_colour : {false, true}) {
        TempTree tree;
        const std::string colour = authored_colour ? "<Line_Color>12,34,56,78</Line_Color>" : "<Beam_Color>1,2,3,4</Beam_Color>";
        const std::string handler = "<Abilities SubObjectList=\"Yes\"><Super_Laser_Ability Name=\"Test_Beam\">"
            "<Activation_Style>User_Input</Activation_Style><Activation_Max_Range>300</Activation_Max_Range>"
            "<Damage_Per_Frame>20</Damage_Per_Frame><Fire_Delay>2.1</Fire_Delay>" + colour
            + (authored_colour ? "<Face_Target>true</Face_Target><Turn_Rate>-1.0f</Turn_Rate><Firing_Cone>10.0f</Firing_Cone>"
                "<Fire_Frame>60</Fire_Frame><Attack_Anim_Sub_Index>1</Attack_Anim_Sub_Index><Fire_Continuation>0.7</Fire_Continuation>" : "")
            + "</Super_Laser_Ability></Abilities>";
        write_fixture(tree.root, with_second_frigate(with_abilities(layer_xml("15", "0.8"),
            "<Unit_Ability><Type>SUPER_LASER</Type><GUI_Activated_Ability_Name>Test_Beam</GUI_Activated_Ability_Name>"
            "<Expiration_Seconds>2</Expiration_Seconds><Recharge_Seconds>4</Recharge_Seconds></Unit_Ability>", handler)));
        const auto tables = load_layers({tree.root});
        if (!tables) continue;
        const auto abilities = eawr::units::ability_table(*tables, std::vector<t::PlayerId>{1});
        expect(static_cast<bool>(abilities), "WSPL-01: authored super laser binds");
        if (!abilities) continue;
        const auto* profile = abilities.value().find(eawr::assets::object_type_crc("Test_Frigate"));
        expect(profile && t::ability_slot(*profile, t::AbilityKind::super_laser).has_value(), "WSPL-01: ability kind loads");
        if (!profile || profile->special.empty()) continue;
        const auto& special = profile->special.front();
        expect(special.kind == t::SpecialAbilityKind::super_laser && special.fire_delay_frames == 62,
            "WSPL-03: delay seconds convert to truncated logical frames");
        const std::array<std::uint8_t, 4> expected = authored_colour ? std::array<std::uint8_t, 4>{12, 34, 56, 78}
                                                                     : std::array<std::uint8_t, 4>{255, 255, 255, 255};
        expect(special.leech_colour == expected, "WSPL-06: Line_Color applies and Beam_Color does not override white");
        // WSPL-08: the aiming and firing controls read their authored values, and keep the retail defaults when absent.
        // The synthetic tree has no model, so no attack clip resolves.
        const auto ten = eawr::units::Fixed::from_raw(10 * eawr::units::Fixed::scale);
        expect(special.laser_face_target == authored_colour && special.attack_clip_frames == 0,
            "WSPL-08: Face_Target reads, defaulting off");
        expect(special.laser_turn_rate == (authored_colour ? eawr::units::Fixed::from_raw(-eawr::units::Fixed::scale) : ten),
            "WSPL-08: Turn_Rate reads, defaulting to 10");
        expect(special.laser_firing_cone == (authored_colour ? ten : eawr::units::Fixed::from_raw(45 * eawr::units::Fixed::scale)),
            "WSPL-08: Firing_Cone reads, defaulting to 45");
        expect(special.laser_fire_frame == (authored_colour ? eawr::units::Fixed::from_raw(60 * eawr::units::Fixed::scale) : eawr::units::Fixed{})
            && special.laser_anim_sub_index == (authored_colour ? 1U : 0U)
            && special.laser_continuation_frames == (authored_colour ? 21U : 0U),
            "WSPL-08: Fire_Frame, Attack_Anim_Sub_Index and Fire_Continuation read, defaulting to zero");
    }
}

void jamming_parameters_load() {
    for (const auto style : {"Space_Automatic", "Combat_Automatic", "User_Input"}) {
    for (const auto duration : {"0", "0.5", "2.1", "2.5"}) {
        TempTree tree;
        write_fixture(tree.root, with_second_frigate(with_abilities(layer_xml("15", "0.8"), "",
            "<Abilities SubObjectList=\"Yes\"><Sensor_Jamming_Ability Name=\"Test_Jammer\">"
            "<Activation_Style>" + std::string(style) + "</Activation_Style><Duration_In_Secs>" + std::string(duration)
            + "</Duration_In_Secs><Owner_Particle_Effect> Authored_Jammer_Effect </Owner_Particle_Effect>"
            "</Sensor_Jamming_Ability></Abilities>")));
        const auto tables = load_layers({tree.root});
        expect(static_cast<bool>(tables), "WJM-01: style and duration fixture loads");
        if (!tables) continue;
        auto other = *tables;
        for (auto& unit : other.units) for (auto& special : unit.special_abilities) special.jamming_owner_particle = "Other_Effect";
        expect(eawr::units::content_identity(other) == eawr::units::content_identity(*tables),
            "WJM-02: a presentation-only jammer particle preserves save and replay identity");
        for (auto& unit : other.units) unit.team_special_abilities = unit.special_abilities;
        const auto team_identity = eawr::units::content_identity(other);
        for (auto& unit : other.units) for (auto& special : unit.team_special_abilities) special.jamming_owner_particle.clear();
        expect(eawr::units::content_identity(other) == team_identity, "WJM-02: team particle names also preserve identity");
        const auto loaded = eawr::units::ability_table(*tables, {});
        expect(static_cast<bool>(loaded), "WJM-01: jammer fixture binds");
        if (!loaded) continue;
        const auto* profile = loaded.value().find(eawr::assets::object_type_crc("Test_Frigate"));
        expect(profile && !profile->special.empty(), "WJM-01: jammer handler survives loading");
        if (!profile || profile->special.empty()) continue;
        const auto& jammer = profile->special.front();
        if (std::string_view(duration) == "2.1")
            expect(jammer.jamming_duration_frames == 62, "TC-05: jammer truncates the binary32 product");
        expect(jammer.kind == t::SpecialAbilityKind::sensor_jamming
            && jammer.style == t::special_activation_style(style), "WJM-01: authored style reaches the handler");
        expect(jammer.jamming_owner_particle == "Authored_Jammer_Effect", "WJM-02: the authored owner particle reaches the handler");
        auto malformed = *tables;
        for (auto& unit : malformed.units) if (!unit.special_abilities.empty()) {
            auto invalid = jammer;
            invalid.name = "Bad";
            invalid.service_interval = t::max_ability_frames + 1U;
            invalid.jamming_owner_particle = "Wrong";
            unit.special_abilities.insert(unit.special_abilities.begin(), invalid);
        }
        std::vector<eawr::core::Diagnostic> notes;
        const auto lenient = eawr::units::ability_table(malformed, {}, nullptr, true, eawr::units::ContentErrors::skip_object, &notes);
        const auto* kept = lenient ? lenient.value().find(profile->type_id) : nullptr;
        expect(kept && kept->special.size() == 1 && kept->special.front().jamming_owner_particle == "Authored_Jammer_Effect",
            "WJM-02: a rejected earlier handler leaves the particle on the compiled jammer");
        t::AbilityTable isolated;
        t::UnitAbilityProfile source; source.type_id = profile->type_id; source.special = {jammer};
        isolated.profiles = {source};
        t::DurabilityTable health;
        t::DurabilityProfile hull; hull.type_id = source.type_id;
        hull.max_hull = eawr::units::Fixed::from_raw(100 * eawr::units::Fixed::scale);
        health.profiles = {hull};
        t::CombatTable combat;
        t::CombatProfile fighting; fighting.type_id = source.type_id; combat.profiles = {fighting};
        t::TacticalSetup setup; setup.seed = 6242;
        setup.players = {{1, 1, 1, t::player_flag_commandable}, {2, 2, 2, t::player_flag_commandable}};
        setup.units = {{1, source.type_id, 1, {}, eawr::sim::math::identity_quat(), {}}};
        auto created = t::TacticalSession::create(setup, {}, health, {}, std::nullopt, combat, {}, isolated);
        expect(static_cast<bool>(created), "WJM-01: nested-only jammer session creates");
        if (!created) continue;
        auto session = std::move(created).value();
        const eawr::platform::ThreadWorkerAdapter executor(1);
        for (unsigned frame = 0; frame < 20; ++frame)
            expect(static_cast<bool>(session.step(executor)), "WJM-01: jammer session advances");
        const auto state = session.canonical_state_bytes();
        const std::array<std::uint8_t, 4> tag{'P', 'D', 'E', 'F'};
        const bool registered = std::search(state.begin(), state.end(), tag.begin(), tag.end()) != state.end();
        const bool expected = std::string_view(style) == "Combat_Automatic"
            || (std::string_view(style) == "Space_Automatic" && std::string_view(duration) != "0.5");
        expect(registered == expected, "WJM-01: authored style and duration change holder registration");
    }
    }
    {
        // WJM-05: an authored name that matches no nested handler keeps the row (lit, inert).
        TempTree tree;
        const auto ordinary = std::string("<Unit_Ability><Type>SENSOR_JAMMING</Type><GUI_Activated_Ability_Name>Row_Name"
            "</GUI_Activated_Ability_Name><Effective_Radius>150</Effective_Radius>"
            "<Expiration_Seconds>5</Expiration_Seconds></Unit_Ability>");
        write_fixture(tree.root, with_second_frigate(with_abilities(layer_xml("15", "0.8"), ordinary,
            "<Abilities SubObjectList=\"Yes\"><Sensor_Jamming_Ability Name=\"Other_Name\">"
            "<Activation_Style>User_Input</Activation_Style></Sensor_Jamming_Ability></Abilities>")));
        const auto tables = load_layers({tree.root});
        expect(static_cast<bool>(tables), "WJM-05: unmatched jammer fixture loads");
        if (tables) {
            const auto loaded = eawr::units::ability_table(*tables, {});
            const auto* profile = loaded ? loaded.value().find(eawr::assets::object_type_crc("Test_Frigate")) : nullptr;
            const auto slot = profile ? t::ability_slot(*profile, t::AbilityKind::sensor_jamming) : std::nullopt;
            expect(slot.has_value(), "WJM-05: the unmatched row stays in the ability table");
            expect(profile && slot && profile->abilities[*slot].gui_activated_ability_name == "Row_Name",
                "WJM-05: the row keeps its authored name");
        }
    }
    std::array<std::vector<eawr::sim::math::Vec3>, 2> missile_paths;
    std::size_t radius_index = 0;
    for (const int radius : {50, 150}) {
        TempTree tree;
        const auto ordinary = "<Unit_Ability><Type>SENSOR_JAMMING</Type><GUI_Activated_Ability_Name>Test_Jammer"
            "</GUI_Activated_Ability_Name><Effective_Radius>" + std::to_string(radius)
            + "</Effective_Radius><Expiration_Seconds>5</Expiration_Seconds></Unit_Ability>";
        write_fixture(tree.root, with_second_frigate(with_abilities(layer_xml("15", "0.8"), ordinary,
            "<Abilities SubObjectList=\"Yes\"><Sensor_Jamming_Ability Name=\"Test_Jammer\">"
            "<Activation_Style>Combat_Automatic</Activation_Style></Sensor_Jamming_Ability></Abilities>")));
        const auto tables = load_layers({tree.root});
        expect(static_cast<bool>(tables), "WJM-01: radius fixture loads");
        if (!tables) continue;
        const auto loaded = eawr::units::ability_table(*tables, {});
        const auto* profile = loaded ? loaded.value().find(eawr::assets::object_type_crc("Test_Frigate")) : nullptr;
        const auto slot = profile ? t::ability_slot(*profile, t::AbilityKind::sensor_jamming) : std::nullopt;
        expect(slot.has_value(), "WJM-01: authored radius binds to the named jammer");
        if (!slot) continue;
        namespace detail = eawr::sim::tactical::detail;
        t::CombatProfile source; source.type_id = 1; source.passive_missile_shield_radius = eawr::units::Fixed::from_raw(200 * eawr::units::Fixed::scale);
        t::CombatState fighting;
        t::MotionTable motion; t::MotionProfile mover; mover.type_id = 1; motion.profiles = {mover};
        detail::CombatWorld world; world.motion = &motion;
        const std::vector<t::SnapshotPlayer> players{{1, 1, false}};
        world.relationships = players;
        world.units.resize(2);
        for (std::size_t i = 0; i < world.units.size(); ++i) {
            auto& unit = world.units[i]; unit.id = i + 1; unit.type_id = 1; unit.owner = 1;
            unit.profile = &source; unit.combat = &fighting;
        }
        world.units[1].position.x = eawr::units::Fixed::from_raw(100 * eawr::units::Fixed::scale);
        std::vector<detail::ProjectileDefenceAbilityInput> inputs(2);
        inputs[0].active_jamming = true; inputs[0].jamming_radius = profile->abilities[*slot].effective_radius;
        const eawr::platform::ThreadWorkerAdapter executor(1);
        const auto prepared = detail::prepare_projectile_defences(world, inputs, executor);
        expect(prepared && world.units[1].sensor_jammed == (radius == 150),
            "WJM-01: authored ordinary radius overrides passive radius for recipient stamps");

        // Exercise the automatic handler and the ordinary radius through the session's combat world.
        // The passive holder is 200 wide; only its own automatic stamp selects the authored radius.
        const auto q = [](const std::int64_t value) { return eawr::units::Fixed::from_raw(value * eawr::units::Fixed::scale); };
        t::AbilityTable session_abilities;
        auto session_profile = *profile;
        session_profile.type_id = 1;
        session_abilities.profiles = {session_profile};
        t::DurabilityTable health;
        t::DamageRules damage;
        damage.damage_types = 1; damage.armor_types = 1; damage.armor_mods = {q(1)};
        health.damage = damage;
        for (const t::TypeId type : {1, 2, 3}) {
            t::DurabilityProfile hull; hull.type_id = type; hull.max_hull = q(1000); health.profiles.push_back(hull);
        }
        t::CombatTable combat;
        const t::CollisionBox box{point(raw(-20), raw(-10), raw(-10)), point(raw(20), raw(10), raw(10))};
        t::CombatProfile holder; holder.type_id = 1; holder.category_bits = 1;
        holder.passive_missile_shield_radius = q(200); holder.collision = box;
        t::CombatProfile target; target.type_id = 2; target.category_bits = 1; target.collision = box;
        t::CombatProfile shooter; shooter.type_id = 3; shooter.category_bits = 2;
        shooter.max_attack_distance = q(1000); shooter.collision = box;
        t::WeaponProfile weapon; weapon.hardpoint = 0; weapon.range = q(1000); weapon.pulse_count = 1;
        weapon.min_recharge_hundredths = 100; weapon.max_recharge_hundredths = 100;
        weapon.opportunity_when_idle = true; weapon.opportunity_when_targeting = true;
        weapon.cone_width = q(360); weapon.cone_height = q(160);
        weapon.fire_a = point(raw(20), 0, 0);
        weapon.shot = t::ShotProfile{q(1), 0, q(7), q(1000), true, true, {}};
        weapon.shot->homing = true; weapon.shot->turn_rate = q(3); shooter.weapons = {weapon};
        combat.profiles = {holder, target, shooter};
        t::MotionTable moves;
        for (const t::TypeId type : {1, 2, 3}) {
            t::MotionProfile row; row.type_id = type; row.rate_of_turn = q(3); moves.profiles.push_back(row);
        }
        t::TacticalSetup setup; setup.seed = 6242;
        setup.players = {{1, 1, 1, t::player_flag_commandable}, {2, 2, 2, t::player_flag_commandable}};
        setup.units = {{1, 3, 2, point(0, 0, 0), eawr::sim::math::identity_quat(), {}},
            {2, 2, 1, point(raw(800), 0, 0), eawr::sim::math::identity_quat(), {}},
            {3, 1, 1, point(raw(700), 0, 0), eawr::sim::math::identity_quat(), {}}};
        const std::vector<t::SensorProfile> sensors{{1, q(1000)}, {2, q(1000)}, {3, q(1000)}};
        auto created = t::TacticalSession::create(setup, sensors,
            health, moves, std::nullopt, combat, {}, session_abilities);
        expect(static_cast<bool>(created), "WJM-01: radius session creates");
        if (!created) { ++radius_index; continue; }
        auto session = std::move(created).value();
        expect(static_cast<bool>(session.submit({{0, 2, 0}, {1}, t::AttackPayload{2}})),
            "WJM-01: shooter attacks the recipient");
        for (unsigned frame = 0; frame < 180; ++frame) {
            const auto stepped = session.step(executor);
            expect(static_cast<bool>(stepped), "WJM-01: radius session advances");
            if (!stepped) break;
            for (const auto& projectile : session.projectiles())
                if (projectile.shooter == 1) missile_paths[radius_index].push_back(projectile.position);
        }
        ++radius_index;
    }
    expect(!missile_paths[0].empty() && !missile_paths[1].empty() && missile_paths[0] != missile_paths[1],
        "WJM-01: automatic jammer's authored radius changes the session projectile path");
    for (const auto name : {"", "Missing_Jammer"}) {
        TempTree tree;
        const auto ordinary = "<Unit_Ability><Type>SENSOR_JAMMING</Type><GUI_Activated_Ability_Name>"
            + std::string(name) + "</GUI_Activated_Ability_Name></Unit_Ability>";
        write_fixture(tree.root, with_second_frigate(with_abilities(layer_xml("15", "0.8"), ordinary,
            "<Abilities SubObjectList=\"Yes\"><Sensor_Jamming_Ability Name=\"Test_Jammer\">"
            "<Activation_Style>Combat_Automatic</Activation_Style></Sensor_Jamming_Ability></Abilities>")));
        const auto tables = load_layers({tree.root});
        expect(static_cast<bool>(tables), "WJM-01: missing handler fixture loads");
        if (!tables) continue;
        expect(has_row(tables->unresolved, "Test_Frigate", "GUI_Activated_Ability_Name", name),
            "WJM-01: unnamed or unresolved jammer handler is reported");
    }
    std::array<std::array<std::uint8_t, 32>, 2> identities{};
    std::size_t identity_index = 0;
    for (const auto duration : {"3600", "5000"}) {
        TempTree tree;
        write_fixture(tree.root, with_second_frigate(with_abilities(layer_xml("15", "0.8"), "",
            "<Abilities SubObjectList=\"Yes\"><Sensor_Jamming_Ability Name=\"Test_Jammer\">"
            "<Activation_Style>Space_Automatic</Activation_Style><Duration_In_Secs>" + std::string(duration)
            + "</Duration_In_Secs></Sensor_Jamming_Ability></Abilities>")));
        const auto tables = load_layers({tree.root});
        expect(static_cast<bool>(tables), "WJM-01: long-duration fixture loads");
        if (!tables) return;
        identities[identity_index++] = eawr::units::content_identity(*tables);
    }
    expect(identities[0] != identities[1], "WJM-01: durations beyond one hour retain their authored identity");
}

void healing_two_way_light_parameters() {
    for (const auto two_way : {false, true}) {
        TempTree tree;
        const auto light = [&](const std::string& side) {
            return "<" + side + "_Light_Effect_Type>" + (two_way ? "Two_Way_Pulse" : "Color_Flash")
                + "</" + side + "_Light_Effect_Type><" + side + "_Light_Effect_Color>4, 0, 0</"
                + side + "_Light_Effect_Color><" + side + "_Light_Effect_Color2>0, 2, 4</"
                + side + "_Light_Effect_Color2><" + side + "_Light_Effect_Duration>2</"
                + side + "_Light_Effect_Duration><" + side + "_Light_Effect_Pulse_Count>3</"
                + side + "_Light_Effect_Pulse_Count>";
        };
        write_fixture(tree.root, with_second_frigate(with_abilities(layer_xml("15", "0.8"), "",
            "<Abilities SubObjectList=\"Yes\"><Force_Healing_Ability Name=\"Second_Colors\">"
            "<Activation_Style>Space_Automatic</Activation_Style>" + light("Owner") + light("Target")
            + "</Force_Healing_Ability></Abilities>")));
        const auto tables = load_layers({tree.root});
        if (!tables) continue;
        const auto bound = eawr::units::ability_table(*tables);
        expect(static_cast<bool>(bound), "ABG-13: authored two-way lights bind");
        if (!bound) continue;
        const auto* profile = bound.value().find(eawr::assets::object_type_crc("Test_Frigate"));
        const auto* handler = profile && !profile->special.empty() ? &profile->special.front() : nullptr;
        expect(handler != nullptr, "ABG-13: two-way handler reaches the ability table");
        if (!handler) continue;
        const auto kind = two_way ? t::HealingLightKind::two_way_pulse : t::HealingLightKind::color_flash;
        expect(handler->heal_owner_light_kind == kind && handler->heal_target_light_kind == kind
            && handler->heal_owner_light_pulses == 3U && handler->heal_target_light_pulses == 3U
            && handler->heal_owner_colour2[2] == Fixed::from_raw((two_way ? 4 : 0) * Fixed::scale)
            && handler->heal_target_colour2[1] == Fixed::from_raw((two_way ? 2 : 0) * Fixed::scale),
            "ABG-13: only Two_Way_Pulse binds second colors on both sides");
        auto changed = *tables;
        for (auto& unit : changed.units) for (auto& special : unit.special_abilities)
            if (special.kind == t::SpecialAbilityKind::force_healing)
                special.heal_target_colour2[0] = Fixed::from_raw(Fixed::scale);
        expect((eawr::units::content_identity(changed) != eawr::units::content_identity(*tables)) == two_way,
            "ABG-13: only a consumed second color participates in content identity");
    }
}

void healing_linear_light_parameters() {
    for (const auto style : {"Color_Flash", "Linear_Pulse", "lInEaR_pUlSe", "Smooth_Pulse", ""}) {
        for (const auto pulses : {1U, 3U}) {
            TempTree tree;
            const auto light = [&](const std::string& side) {
                return "<" + side + "_Light_Effect_Type>" + style + "</" + side + "_Light_Effect_Type>"
                    "<" + side + "_Light_Effect_Color>4, 2, 0</" + side + "_Light_Effect_Color>"
                    "<" + side + "_Light_Effect_Duration>2</" + side + "_Light_Effect_Duration>"
                    "<" + side + "_Light_Effect_Pulse_Count>" + std::to_string(pulses)
                    + "</" + side + "_Light_Effect_Pulse_Count>";
            };
            write_fixture(tree.root, with_second_frigate(with_abilities(layer_xml("15", "0.8"), "",
                "<Abilities SubObjectList=\"Yes\"><Force_Healing_Ability Name=\"Authored_Light\">"
                "<Activation_Style>Space_Automatic</Activation_Style>" + light("Owner") + light("Target")
                + "</Force_Healing_Ability></Abilities>")));
            const auto tables = load_layers({tree.root});
            if (!tables) continue;
            const auto bound = eawr::units::ability_table(*tables);
            expect(static_cast<bool>(bound), "ABG-12: authored healing light binds");
            if (!bound) continue;
            const auto* profile = bound.value().find(eawr::assets::object_type_crc("Test_Frigate"));
            const auto* handler = profile && !profile->special.empty() ? &profile->special.front() : nullptr;
            expect(handler != nullptr, "ABG-12: healing light handler is retained");
            if (!handler) continue;
            const bool linear = std::string_view(style) == "Linear_Pulse" || std::string_view(style) == "lInEaR_pUlSe";
            const bool supported = linear || std::string_view(style) == "Color_Flash";
            const auto kind = linear ? t::HealingLightKind::linear_pulse : t::HealingLightKind::color_flash;
            expect(handler->heal_owner_light_kind == kind && handler->heal_target_light_kind == kind
                && handler->heal_owner_light_frames == (supported ? 60U : 0U)
                && handler->heal_target_light_frames == (supported ? 60U : 0U)
                && handler->heal_owner_light_pulses == (supported ? pulses : 1U)
                && handler->heal_target_light_pulses == (supported ? pulses : 1U),
                "ABG-12: kind, duration and pulse count reach both owner and target presentation profiles");
            expect(handler->heal_owner_colour[0] == Fixed::from_raw((supported ? 4 : 0) * Fixed::scale)
                && handler->heal_target_colour[1] == Fixed::from_raw((supported ? 2 : 0) * Fixed::scale),
                "ABG-12: supported light colors survive; other styles remain unbound");
            auto changed = *tables;
            for (auto& unit : changed.units) for (auto& special : unit.special_abilities)
                if (special.kind == t::SpecialAbilityKind::force_healing)
                    special.heal_owner_light_kind = linear ? t::HealingLightKind::color_flash : t::HealingLightKind::linear_pulse;
            expect(eawr::units::content_identity(changed) != eawr::units::content_identity(*tables),
                "ABG-12: a non-default light selector is bound without changing default encoding");
        }
    }
}

// BHR-10: a placed marker whose type authors an automatic ability loads as a live row with its handler; a marker without one,
// or with a manual style, stays out of the unit tables (a script view row).
void marker_ability_source() {
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    const auto at = xml.find("<Squadron Name=\"Test_Squadron\">");
    expect(at != std::string::npos, "BHR-10: the fixture places a squadron after the frigate");
    if (at == std::string::npos) return;
    const auto marker = [](const std::string_view name, const std::string_view style) {
        std::string text = "<Marker Name=\"" + std::string(name) + "\"><Is_Marker>Yes</Is_Marker><Behavior>MARKER</Behavior>"
            "<Affiliation>Neutral</Affiliation>";
        if (!style.empty())
            text += "<Abilities SubObjectList=\"Yes\"><Force_Healing_Ability Name=\"Bay_Repair\"><Activation_Style>" + std::string(style)
                + "</Activation_Style><Heal_Range>500.0</Heal_Range><Heal_Amount>25.0</Heal_Amount>"
                "<Heal_Interval_In_Secs>1.0</Heal_Interval_In_Secs><Single_Target_Heal>Yes</Single_Target_Heal>"
                "<Applicable_Unit_Categories>Frigate</Applicable_Unit_Categories></Force_Healing_Ability></Abilities>";
        return text + "</Marker>\n";
    };
    xml.insert(at, marker("Test_Heal_Bay", "Space_Automatic") + marker("Test_Plain_Marker", "")
        + marker("Test_Manual_Bay", "User_Input") + "<Marker Name=\"Test_Heal_Bay_Variant\"><Variant_Of_Existing_Type>Test_Heal_Bay"
        "</Variant_Of_Existing_Type></Marker>\n");
    write_fixture(tree.root, xml);
    const std::vector<eawr::vfs::MountSpec> mounts{{"layer0", tree.root, "data", {}}};
    auto mounted = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(mounted), "BHR-10: fixture mounts"); if (!mounted) return;
    auto catalog = eawr::data::load_catalog(mounted.value(), eawr::data::Profile::foc);
    expect(static_cast<bool>(catalog), "BHR-10: catalog loads"); if (!catalog) return;
    const auto authors = [&](const std::string_view name, const t::BattleDomain domain) {
        const auto object = catalog.value().catalog.resolve(name, eawr::data::Category::game_object);
        return object && eawr::units::authors_automatic_ability(object.value(), domain);
    };
    expect(authors("Test_Heal_Bay", t::BattleDomain::space) && authors("Test_Heal_Bay_Variant", t::BattleDomain::space),
        "BHR-10: a marker type (or its variant) with a Space_Automatic heal serves it");
    expect(!authors("Test_Plain_Marker", t::BattleDomain::space) && !authors("Test_Manual_Bay", t::BattleDomain::space)
        && !authors("Test_Heal_Bay", t::BattleDomain::land), "BHR-10: no ability, a manual style or another domain serves nothing");
    const auto assets = models(-40.0F);
    eawr::units::LoadInput input;
    input.catalog = &catalog.value().catalog;
    input.filesystem = &mounted.value();
    input.model = [&](const std::string_view path) -> const eawr::assets::Model* {
        const auto found = assets.find(std::string(path));
        return found == assets.end() ? nullptr : &found->second;
    };
    input.types = {"Test_Frigate"};
    input.obstacles = {"Test_Heal_Bay", "Test_Plain_Marker", "Test_Manual_Bay"};
    const auto tables = eawr::units::load_unit_tables(input);
    expect(static_cast<bool>(tables), "BHR-10: tables load"); if (!tables) return;
    const auto* bay = tables.value().find("Test_Heal_Bay");
    expect(bay != nullptr && std::any_of(bay->special_abilities.begin(), bay->special_abilities.end(), [](const auto& h) {
        return h.kind == t::SpecialAbilityKind::force_healing && h.heal_range.raw() == 500 * eawr::units::Fixed::scale;
    }), "BHR-10: the healing marker loads as a row with its automatic handler");
    expect(tables.value().find("Test_Plain_Marker") == nullptr && tables.value().find("Test_Manual_Bay") == nullptr,
        "BHR-10: other markers stay out of the unit rows");
}

// WHZ-01a: a placed field whose hardpoints carry a weapon loads as a live row with that weapon and its hazard, although it
// authors no health and nothing can hit it. A field without a weapon stays an obstacle row.
void armed_field() {
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    const auto at = xml.find("<Squadron Name=\"Test_Squadron\">");
    expect(at != std::string::npos, "WHZ-01a: the fixture places a squadron after the frigate");
    if (at == std::string::npos) return;
    const auto field = [](const std::string_view name, const std::string_view hardpoints) {
        return "<SpaceProp_Obstacle Name=\"" + std::string(name) + "\"><Space_Model_Name>Test_Frigate.alo</Space_Model_Name>"
            "<SpaceBehavior>SPACE_OBSTACLE, TARGETING, IDLE</SpaceBehavior><Space_Layer>StaticObject</Space_Layer>"
            "<Targeting_Max_Attack_Distance>2000</Targeting_Max_Attack_Distance>"
            "<Collidable_By_Projectile_Living>No</Collidable_By_Projectile_Living><Is_Valid_Target>False</Is_Valid_Target>"
            "<Is_Asteroid_Field>Yes</Is_Asteroid_Field><Space_Obstacle_Radius>400</Space_Obstacle_Radius>"
            "<HardPoints>" + std::string(hardpoints) + "</HardPoints></SpaceProp_Obstacle>\n";
    };
    xml.insert(at, field("Test_Armed_Field", "HP_Test_Engine, HP_Test_Laser") + field("Test_Engine_Field", "HP_Test_Engine")
        + field("Test_Plain_Field", ""));
    write_fixture(tree.root, xml);
    const std::vector<eawr::vfs::MountSpec> mounts{{"layer0", tree.root, "data", {}}};
    auto mounted = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(mounted), "WHZ-01a: fixture mounts"); if (!mounted) return;
    auto catalog = eawr::data::load_catalog(mounted.value(), eawr::data::Profile::foc);
    expect(static_cast<bool>(catalog), "WHZ-01a: catalog loads"); if (!catalog) return;
    const auto assets = models(-40.0F);
    eawr::units::LoadInput input;
    input.catalog = &catalog.value().catalog;
    input.filesystem = &mounted.value();
    input.model = [&](const std::string_view path) -> const eawr::assets::Model* {
        const auto found = assets.find(std::string(path));
        return found == assets.end() ? nullptr : &found->second;
    };
    input.types = {"Test_Frigate"};
    input.obstacles = {"Test_Armed_Field", "Test_Engine_Field", "Test_Plain_Field"};
    const auto tables = eawr::units::load_unit_tables(input);
    expect(static_cast<bool>(tables), "WHZ-01a: tables load"); if (!tables) return;
    const auto* armed = tables.value().find("Test_Armed_Field");
    expect(armed != nullptr && !armed->hull && armed->footprint.hazard.asteroid_field && armed->footprint.space_obstacle
        && armed->movement.space_layer == "StaticObject" && std::any_of(armed->hardpoints.begin(), armed->hardpoints.end(),
            [](const auto& point) { return point.weapon && point.weapon->projectile == "Proj_Test_Turbo"; }),
        "WHZ-01a: an armed field without health is a live row that keeps its weapon and its hazard");
    const auto obstacle = [&](const std::string_view name) {
        return std::any_of(tables.value().obstacles.begin(), tables.value().obstacles.end(),
            [&](const auto& row) { return row.id == name; });
    };
    for (const auto* name : {"Test_Engine_Field", "Test_Plain_Field"})
        expect(tables.value().find(name) == nullptr && obstacle(name), "WHZ-01a: a field without a weapon stays an obstacle row");
    // The fixture models carry no mesh, and only a type with a collision box can be hit.
    auto boxed = tables.value();
    for (auto& unit : boxed.units)
        if (unit.id == "Test_Frigate")
            unit.collision = eawr::units::CollisionBounds{point(raw(-60), raw(-60), raw(-60)), point(raw(60), raw(60), raw(60))};
    const auto combat = eawr::units::combat_table(boxed);
    expect(static_cast<bool>(combat), "WHZ-01a: the combat table builds"); if (!combat) return;
    const auto* profile = combat.value().find(eawr::assets::object_type_crc("Test_Armed_Field"));
    expect(profile != nullptr && profile->weapons.size() == 1, "WHZ-01a: the field's weapon reaches the combat table");
    if (profile == nullptr) return;
    // The field has no hull row, yet it shoots a hostile ship and takes its health; its neutral owner's field never fires.
    const auto health = eawr::units::durability_table(tables.value());
    expect(static_cast<bool>(health), "WHZ-01a: the durability table builds"); if (!health) return;
    const auto field_type = eawr::assets::object_type_crc("Test_Armed_Field");
    const auto ship_type = eawr::assets::object_type_crc("Test_Frigate");
    const auto at_xy = [](const int x, const int y) {
        using eawr::units::Fixed;
        return eawr::sim::math::Vec3{Fixed::from_raw(x * Fixed::scale), Fixed::from_raw(y * Fixed::scale), Fixed{}};
    };
    for (const bool neutral : {false, true}) {
        auto fighting = combat.value();
        fighting.pad_neutral_factions.clear();
        if (neutral) fighting.pad_neutral_factions.push_back(3);
        t::TacticalSetup setup; setup.seed = 11302;
        setup.players = {{1, 1, 1, t::player_flag_commandable}, {2, 2, 3, 0}};
        // The fixture weapon has a fixed cone: one ship on each side of the field.
        setup.units = {{1, field_type, 2, {}, eawr::sim::math::identity_quat(), {}}};
        const std::array<std::array<int, 2>, 4> sides{{{300, 0}, {-300, 0}, {0, 300}, {0, -300}}};
        for (std::size_t side = 0; side < sides.size(); ++side)
            setup.units.push_back({side + 2, ship_type, 1, at_xy(sides[side][0], sides[side][1]), eawr::sim::math::identity_quat(), {}});
        const auto reach = at_xy(2000, 0).x;
        const std::vector<t::SensorProfile> sensors{{std::min(field_type, ship_type), reach}, {std::max(field_type, ship_type), reach}};
        auto created = t::TacticalSession::create(setup, sensors, health.value(), {}, std::nullopt, fighting);
        expect(static_cast<bool>(created), "WHZ-01a: the field session creates");
        if (!created) { std::cerr << created.error().message << '\n'; continue; }
        auto session = std::move(created).value();
        expect(!session.durability_state(1), "WHZ-01a: the field has no hull");
        const eawr::platform::ThreadWorkerAdapter executor(2);
        std::size_t fired = 0, landed = 0;
        for (unsigned frame = 0; frame < 300; ++frame) {
            const auto stepped = session.step(executor);
            expect(static_cast<bool>(stepped), "WHZ-01a: the field session advances");
            if (!stepped) break;
            for (const auto& event : stepped.value().snapshot->combat_events()) {
                if (event.shooter != 1) continue;
                fired += event.kind == t::CombatEventKind::weapon_fired ? 1U : 0U;
                landed += event.kind == t::CombatEventKind::projectile_hit ? 1U : 0U;
            }
        }
        if (!neutral && (fired == 0 || landed == 0)) std::cerr << "field fired=" << fired << " landed=" << landed << '\n';
        expect(neutral ? fired == 0 && landed == 0 : fired > 0 && landed > 0,
            neutral ? "WHZ-51: a neutral player's field shoots no one" : "WHZ-01a: a hostile player's field shoots and hits a ship");
    }
}

// WSH-10: XML perturbations must reach health, not merely survive parsing.
void healing_automatic_modes() {
    using eawr::units::Fixed;
    const auto whole = [](const int value) { return Fixed::from_raw(value * Fixed::scale); };
    for (const auto style : {"Space_Automatic", "Skirmish_Automatic", "Global_Automatic", "Combat_Automatic"}) {
        for (const int radius : {0, 80, 160}) {
            TempTree tree;
            const auto interval = radius == 160 ? 12U : 6U;
            const auto percent = radius == 160 ? "0.05" : "0.025";
            const auto flat = radius == 160 ? "7" : "3";
            const auto blob_colour = radius == 160 ? "90, 80, 70, 60" : "12, 34, 56, 78";
            const auto blob_material = radius == 160 ? "Other_Range" : "Custom_Range";
            const std::string owner_particle = radius == 160 ? "Other_Owner_Pulse" : "Authored_Owner_Pulse";
            write_fixture(tree.root, with_second_frigate(with_abilities(layer_xml("15", "0.8"), "",
                "<Abilities SubObjectList=\"Yes\"><Force_Healing_Ability Name=\"Authored_Repair\">"
                "<Activation_Style>" + std::string(style) + "</Activation_Style><Heal_Range>" + std::to_string(radius)
                + "</Heal_Range><Blob_Color>" + blob_colour + "</Blob_Color><Heal_Range_Blob_Material>" + blob_material
                + "</Heal_Range_Blob_Material><Heal_Percent>" + percent + "</Heal_Percent><Heal_Amount>" + flat
                + "</Heal_Amount><Heal_Interval_In_Secs>" + (radius == 160 ? "0.4" : "0.2")
                + "</Heal_Interval_In_Secs><Single_Target_Heal>No</Single_Target_Heal>"
                "<Owner_Particle_Effect>" + owner_particle + "</Owner_Particle_Effect>"
                "<Owner_Particle_Bone_Name>Repair_Socket</Owner_Particle_Bone_Name>"
                "<Applicable_Unit_Types>Test_Frigate_Two</Applicable_Unit_Types>"
                "</Force_Healing_Ability></Abilities>")));
            const auto tables = load_layers({tree.root});
            if (!tables) continue;
            const auto unit = std::find_if(tables->units.begin(), tables->units.end(), [](const auto& value) {
                return value.id == "Test_Frigate";
            });
            expect(unit != tables->units.end() && unit->healing_blobs.size() == 1,
                "WSH-11: automatic healer retains presentation data");
            if (unit != tables->units.end() && unit->healing_blobs.size() == 1) {
                const auto& blob = unit->healing_blobs.front();
                const auto expected_colour = radius == 160 ? std::array<std::uint8_t, 4>{90, 80, 70, 60}
                    : std::array<std::uint8_t, 4>{12, 34, 56, 78};
                expect(blob.material == blob_material && blob.colour == expected_colour && blob.range == whole(radius), "WSH-11: authored material, colour and radius survive loading");
            }
            const std::array<t::PlayerId, 2> players{1, 2};
            const auto loaded = eawr::units::ability_table(*tables, players);
            expect(static_cast<bool>(loaded), "WSH-10: automatic healer XML binds");
            if (!loaded) continue;
            const auto type = eawr::assets::object_type_crc("Test_Frigate");
            const auto target = eawr::assets::object_type_crc("Test_Frigate_Two");
            const auto* profile = loaded.value().find(type);
            expect(profile != nullptr, "WSH-10: authored healer type binds");
            if (!profile) continue;
            const auto found = std::find_if(profile->special.begin(), profile->special.end(), [](const auto& h) {
                return h.kind == t::SpecialAbilityKind::force_healing;
            });
            expect(found != profile->special.end(), "WSH-10: authored automatic healing handler is retained");
            if (found == profile->special.end()) continue;
            const auto& heal = *found;
            expect(heal.heal_owner_particle == owner_particle && heal.heal_owner_bone == "Repair_Socket",
                "WSH-12: authored owner particle and socket reach the bound handler");
            auto changed_owner = *tables;
            auto& changed_source = *std::find_if(changed_owner.units.begin(), changed_owner.units.end(), [](const auto& value) {
                return value.id == "Test_Frigate";
            });
            const auto changed_heal = std::find_if(changed_source.special_abilities.begin(), changed_source.special_abilities.end(), [](const auto& h) {
                return h.kind == t::SpecialAbilityKind::force_healing;
            });
            changed_heal->heal_owner_particle += "_Changed";
            expect(eawr::units::content_identity(changed_owner) != eawr::units::content_identity(*tables),
                "WSH-12: changing the owner particle changes content identity");
            expect(heal.style == t::special_activation_style(style) && heal.heal_range == whole(radius)
                && heal.heal_percent == Fixed::from_decimal(percent).value() && heal.heal_amount == Fixed::from_decimal(flat).value()
                && heal.heal_interval_frames == interval, "WSH-10: authored style, range, percent, amount and cadence survive");
            t::AbilityTable abilities;
            t::UnitAbilityProfile isolated; isolated.type_id = type; isolated.special.push_back(heal);
            abilities.profiles.push_back(isolated);
            t::DurabilityTable health;
            t::CombatTable combat;
            for (const auto id : {type, target}) {
                t::DurabilityProfile h; h.type_id = id; h.max_hull = whole(1000); health.profiles.push_back(h);
                t::CombatProfile c; c.type_id = id; combat.profiles.push_back(c);
            }
            t::TacticalSetup setup; setup.seed = 6237;
            setup.players = {{1, 1, 1, t::player_flag_commandable}, {2, 2, 2, t::player_flag_commandable}};
            setup.units = {{1, type, 1, {}, eawr::sim::math::identity_quat(), {}},
                {2, target, 1, {whole(120), {}, {}}, eawr::sim::math::identity_quat(), {}},
                {3, target, 2, {whole(120), {}, {}}, eawr::sim::math::identity_quat(), {}},
                {4, type, 1, {whole(120), {}, {}}, eawr::sim::math::identity_quat(), {}}};
            // The second source must not obscure recipient filtering.
            setup.units.back().type_id = eawr::assets::object_type_crc("Excluded_Recipient");
            auto excluded_health = health.profiles.front(); excluded_health.type_id = setup.units.back().type_id;
            health.profiles.push_back(excluded_health);
            auto excluded_combat = combat.profiles.front(); excluded_combat.type_id = excluded_health.type_id;
            combat.profiles.push_back(excluded_combat);
            std::sort(health.profiles.begin(), health.profiles.end(), [](const auto& a, const auto& b) { return a.type_id < b.type_id; });
            std::sort(combat.profiles.begin(), combat.profiles.end(), [](const auto& a, const auto& b) { return a.type_id < b.type_id; });
            for (const bool multiplayer : {true, false}) {
                auto mode_setup = setup;
                t::EconomyRules economy;
                if (!multiplayer) {
                    economy.campaign = true;
                    for (const t::PlayerId id : {1U, 2U}) {
                        t::EconomyPlayer account; account.player = id; account.population_cap = 99;
                        account.start_tech = 1; account.max_tech = 5; account.credit_cap = whole(10000);
                        economy.players.push_back(account);
                    }
                    mode_setup.first_free_entity_id = 5;
                    mode_setup.campaign = t::CampaignBattleSetup{};
                    mode_setup.campaign->players = economy.players;
                }
                const bool admitted = multiplayer || std::string_view(style) != "Skirmish_Automatic";
                auto made = t::TacticalSession::create(mode_setup, {}, health, {}, std::nullopt, combat, {}, abilities, economy);
                expect(static_cast<bool>(made), "WSH-10: authored healer session creates");
                if (!made) continue;
                auto& session = made.value();
                for (const eawr::sim::EntityId id : {1U, 2U, 3U, 4U})
                    expect(static_cast<bool>(session.submit({{1, 1, id}, {id}, t::DamagePayload{whole(500), t::hull_target}})),
                        "WSH-10: fixture damage submits");
                const auto first = session.ability_state(1)->special.slots[0].next_service_frame;
                const auto expected_increment = eawr::sim::math::add(
                    eawr::sim::math::multiply(whole(1000), heal.heal_percent).value(), heal.heal_amount).value();
                std::uint32_t pulses = 0;
                const eawr::platform::ThreadWorkerAdapter executor(2);
                for (std::uint64_t tick = 0; tick <= first + interval * 2; ++tick) {
                    const auto step = session.step(executor);
                    expect(static_cast<bool>(step), "WSH-10: authored healer advances");
                    if (!step) break;
                    const auto due = tick >= 1 && tick >= first && (tick - first) % interval == 0;
                    const auto recipient = radius == 0 ? 1U : 2U;
                    const auto count = std::count_if(step.value().snapshot->combat_events().begin(),
                        step.value().snapshot->combat_events().end(), [&](const auto& event) {
                            return event.kind == t::CombatEventKind::heal_pulse && event.target == recipient;
                        });
                    expect(count == (admitted && due && radius != 80 ? 1 : 0),
                        "WSH-10: healing obeys mode, self/area range and authored cadence");
                    if (admitted && due && radius != 80) ++pulses;
                }
                expect(session.durability_state(radius == 0 ? 1U : 2U)->hull
                    == Fixed::from_raw(whole(500).raw() + expected_increment.raw() * pulses),
                    "WSH-10: perturbed percent and flat amount change measured hull");
                expect(session.durability_state(3)->hull == whole(500) && session.durability_state(4)->hull == whole(500),
                    "WSH-10: hostile and exact-type-excluded recipients never heal");
            }
        }
    }
}

// WSH-04 (#5696): Heal_Amount below 0 together with a Heal_Percent loads leniently (retail adds percent x maximum and
// amount); strict keeps refusing the combination.
void healing_negative_amount_with_percent() {
    TempTree tree;
    write_fixture(tree.root, with_second_frigate(with_abilities(layer_xml("15", "0.8"),
        "",
        "<Abilities SubObjectList=\"Yes\"><Force_Healing_Ability Name=\"Test_Heal\"><Activation_Style>Space_Automatic</Activation_Style>"
        "<Heal_Range>100.0</Heal_Range><Heal_Amount>-0.5</Heal_Amount><Heal_Percent>0.005</Heal_Percent>"
        "<Heal_Interval_In_Secs>0.1</Heal_Interval_In_Secs><Applicable_Unit_Categories>Corvette, Frigate, Capital</Applicable_Unit_Categories>"
        "</Force_Healing_Ability></Abilities>")));
    const auto tables = load_layers({tree.root});
    expect(tables.has_value(), "WSH-04: the healing fixture loads");
    if (!tables) return;
    const auto strict = eawr::units::ability_table(*tables, {}, nullptr, true, eawr::units::ContentErrors::strict);
    expect(!strict || !t::validate_abilities(strict.value()), "WSH-09: strict still refuses a negative amount with a percent");
    std::vector<eawr::core::Diagnostic> diagnostics;
    const auto lenient = eawr::units::ability_table(*tables, {}, nullptr, true,
        eawr::units::ContentErrors::skip_object, &diagnostics);
    expect(lenient.has_value() && !has_type_skip(diagnostics), "WSH-04: a lenient load keeps the type");
    if (!lenient) return;
    const auto* profile = lenient.value().find(eawr::assets::object_type_crc("Test_Frigate"));
    bool heal = false;
    if (profile != nullptr) for (const auto& special : profile->special)
        if (special.kind == t::SpecialAbilityKind::force_healing)
            heal = special.heal_amount.raw() < 0 && special.heal_percent.raw() > 0;
    expect(heal, "WSH-04: the negative amount and the percent both stay");
    expect(static_cast<bool>(t::validate_abilities(lenient.value())), "WSH-04: the table validates");
}

// WAR-108 (#5696): when every Death_Projectiles entry is dropped the table keeps no projectile, only the authored count;
// the death service must read nothing from the empty list.
void all_death_projectiles_dropped() {
    TempTree tree;
    auto xml = with_second_frigate(layer_xml("15", "0.8"));
    const std::string_view marker = "<SpaceUnit Name=\"Test_Frigate\">";
    xml.insert(xml.find(marker) + marker.size(), "<Death_Projectiles>Missing_Test_A, Missing_Test_B</Death_Projectiles>");
    write_fixture(tree.root, xml);
    const auto tables = load_layers({tree.root});
    expect(tables.has_value(), "#5696: the all-dropped fixture loads");
    if (!tables) return;
    std::vector<eawr::core::Diagnostic> diagnostics;
    const auto lenient = eawr::units::combat_table(*tables, eawr::units::ContentErrors::skip_object, &diagnostics);
    expect(lenient.has_value() && !has_type_skip(diagnostics), "#5696: a lenient load keeps the type");
    if (!lenient) return;
    const auto* profile = lenient.value().find(eawr::assets::object_type_crc("Test_Frigate"));
    expect(profile && profile->death_projectiles.empty() && profile->death_projectile_authored == 2
        && profile->death_projectile_slots.empty(),
        "WAR-108: no projectile kept, authored count 2; the death service gates on the authored count, so nothing spawns");
}

// #5696 rule: Retreat_Self_Destruct_Explosion naming no projectile (FotR templates, 71 types) has no retail load check;
// strict refuses, a lenient load keeps the type with a note and no retreat blast. A resolved name still binds.
void unresolved_retreat_explosion_is_dropped() {
    for (const bool resolved : {false, true}) {
        TempTree tree;
        auto xml = with_second_frigate(layer_xml("15", "0.8"));
        const std::string_view marker = "<SpaceUnit Name=\"Test_Frigate\">";
        xml.insert(xml.find(marker) + marker.size(), resolved
            ? "<Retreat_Self_Destruct_Explosion>Proj_Test_Small</Retreat_Self_Destruct_Explosion>"
            : "<Retreat_Self_Destruct_Explosion>Missing_Test_Projectile</Retreat_Self_Destruct_Explosion>");
        write_fixture(tree.root, xml);
        const auto tables = load_layers({tree.root});
        expect(tables.has_value(), "#5696: the retreat explosion fixture loads");
        if (!tables) continue;
        // A strict load keeps the type with no retreat blast, as retail does (TR: a stock station type no battle used stopped a campaign).
        const auto strict = eawr::units::combat_table(*tables, eawr::units::ContentErrors::strict);
        expect(strict.has_value(), "#5696: strict keeps a type whose Retreat_Self_Destruct_Explosion is unresolved");
        if (strict) {
            const auto* strict_profile = strict.value().find(eawr::assets::object_type_crc("Test_Frigate"));
            expect(strict_profile && strict_profile->retreat_explosion.has_value() == resolved,
                "#5696: a strict load binds the retreat blast only when the name resolves");
        }
        std::vector<eawr::core::Diagnostic> diagnostics;
        const auto lenient = eawr::units::combat_table(*tables, eawr::units::ContentErrors::skip_object, &diagnostics);
        expect(lenient.has_value() && !has_type_skip(diagnostics), "#5696: a lenient load keeps the type");
        if (!lenient) continue;
        const auto* profile = lenient.value().find(eawr::assets::object_type_crc("Test_Frigate"));
        expect(profile && profile->retreat_explosion.has_value() == resolved
            && has_warning(diagnostics, "Retreat_Self_Destruct_Explosion") == !resolved,
            "#5696: the retreat blast binds only when the name resolves; otherwise a load note");
    }
}

// #5724: Proj_Ancient_Superlaser_Strong authors Projectile_Damage 9999999 (above the sim's hit damage bound). Strict still
// refuses; a lenient load keeps the type, saturates the damage at the bound and notes it.
void oversized_projectile_damage_saturates() {
    TempTree tree;
    auto xml = with_second_frigate(layer_xml("15", "0.8"));
    const auto projectile = xml.find("<Projectile Name=\"Proj_Test_Small\">");
    const std::string_view authored = "<Projectile_Damage>5.0</Projectile_Damage>";
    const auto at = xml.find(authored, projectile);
    expect(projectile != std::string::npos && at != std::string::npos, "#5724: the fixture projectile is found");
    if (at == std::string::npos) return;
    xml.replace(at, authored.size(), "<Projectile_Damage>9999999.0</Projectile_Damage>");
    write_fixture(tree.root, xml);
    const auto tables = load_layers({tree.root});
    expect(tables.has_value(), "#5724: the oversized damage fixture loads");
    if (!tables) return;
    expect(!eawr::units::combat_table(*tables, eawr::units::ContentErrors::strict),
        "#5724: strict still refuses a hit damage above the bound");
    std::vector<eawr::core::Diagnostic> diagnostics;
    const auto lenient = eawr::units::combat_table(*tables, eawr::units::ContentErrors::skip_object, &diagnostics);
    expect(lenient.has_value() && !has_type_skip(diagnostics), "#5724: a lenient load keeps the type");
    expect(has_warning(diagnostics, "Projectile_Damage"), "#5724: the saturation is noted");
}

// #5702: a sub-frame Expiration_Seconds (0.01) is an authored expiration above 0: the row stays, one frame long.
void sub_frame_expiration_is_one_frame() {
    for (const auto kind : {"SELF_DESTRUCT", "BARRAGE"}) {
        TempTree tree;
        auto xml = with_second_frigate(layer_xml("15", "0.8"));
        const auto ship = xml.find("<SpaceUnit Name=\"Test_Frigate\">");
        const auto begin = xml.find("<Unit_Abilities_Data", ship);
        const auto end = xml.find("</Unit_Abilities_Data>", begin);
        xml.replace(begin, end + std::string_view("</Unit_Abilities_Data>").size() - begin,
            "<Unit_Abilities_Data SubObjectList=\"Yes\"><Unit_Ability><Type>" + std::string(kind)
            + "</Type><Expiration_Seconds>0.01</Expiration_Seconds></Unit_Ability></Unit_Abilities_Data>");
        write_fixture(tree.root, xml);
        const auto tables = load_layers({tree.root});
        expect(static_cast<bool>(tables), "#5702: the fixture loads");
        if (!tables) continue;
        const auto lenient = eawr::units::ability_table(*tables, {}, nullptr, true, eawr::units::ContentErrors::skip_object);
        expect(static_cast<bool>(lenient), "#5702: a lenient load builds the table");
        if (!lenient) continue;
        const auto* row = ability_of(lenient.value(), "Test_Frigate", t::ability_kind(kind));
        expect(row != nullptr && row->expiration_frames == 1, "#5702: a 0.01 s expiration is one frame, not dropped");
        expect(static_cast<bool>(t::validate_abilities(lenient.value())), "#5702: the table validates");
    }
}

template <typename Ability>
void expect_decal_distance(const Ability& ability, const int expected) {
    if constexpr (requires { ability.area_effect_decal_distance; }) {
        const auto authored = ability.area_effect_decal_distance;
        expect(authored && authored->raw() == expected * Fixed::scale,
            "target preview retains each authored distance even before Type");
    } else {
        static_cast<void>(ability);
        static_cast<void>(expected);
        expect(false, "target preview retains each authored distance even before Type");
    }
}

void area_decal_distance_is_authored() {
    for (const auto kind : {"BARRAGE", "BUZZ_DROIDS", "FOW_REVEAL_PING", "WEAKEN_ENEMY", "PROXIMITY_MINES"}) {
        for (const auto distance : {"120", "345"}) {
            TempTree tree;
            auto xml = with_second_frigate(layer_xml("15", "0.8"));
            const auto ship = xml.find("<SpaceUnit Name=\"Test_Frigate\">");
            const auto begin = xml.find("<Unit_Abilities_Data", ship);
            const auto end = xml.find("</Unit_Abilities_Data>", begin);
            xml.replace(begin, end + std::string_view("</Unit_Abilities_Data>").size() - begin,
                "<Unit_Abilities_Data SubObjectList=\"Yes\"><Unit_Ability><Area_Effect_Decal_Distance>" + std::string(distance)
                + "</Area_Effect_Decal_Distance><Type>" + kind + "</Type>"
                  "</Unit_Ability></Unit_Abilities_Data>");
            write_fixture(tree.root, xml);
            const auto tables = load_layers({tree.root});
            expect(static_cast<bool>(tables), "target preview fixture loads");
            if (!tables) continue;
            const auto unit = std::find_if(tables->units.begin(), tables->units.end(),
                [](const auto& row) { return row.id == "Test_Frigate"; });
            expect(unit != tables->units.end() && !unit->abilities.empty(), "target preview ability retained");
            if (unit == tables->units.end() || unit->abilities.empty()) continue;
            expect_decal_distance(unit->abilities.front(), std::stoi(distance));
        }
    }
}


// What a lenient and a strict combat_table give for the base tables after `edit`.
struct PolicyRun final {
    bool strict_refuses{};
    std::optional<eawr::sim::tactical::CombatTable> lenient;
    std::vector<eawr::core::Diagnostic> notes;
    const eawr::sim::tactical::CombatProfile* frigate{};
};

template <typename Edit>
PolicyRun policy_run(const eawr::units::UnitTables& base, const Edit& edit) {
    auto tables = base;
    edit(tables);
    PolicyRun run;
    run.strict_refuses = !eawr::units::combat_table(tables, eawr::units::ContentErrors::strict);
    auto lenient = eawr::units::combat_table(tables, eawr::units::ContentErrors::skip_object, &run.notes);
    expect(static_cast<bool>(lenient), "SKP: a lenient load builds the table");
    if (!lenient) return run;
    run.lenient = std::move(lenient).value();
    run.frigate = run.lenient->find(eawr::assets::object_type_crc("Test_Frigate"));
    return run;
}

eawr::units::Hardpoint* first_weapon_hardpoint(eawr::units::UnitTables& tables, const std::string_view unit) {
    for (auto& row : tables.units) {
        if (row.id != unit) continue;
        for (auto& hardpoint : row.hardpoints)
            if (hardpoint.weapon) return &hardpoint;
    }
    return nullptr;
}

// SKP-01..05, SKP-16 (owner 11-26): a value the combat table cannot carry degrades its own part (a clamp, a dropped
// weapon, a dropped projectile detail) with a named note; the unit type is never skipped for it. Strict loads keep
// refusing. Stock content authors none of these values.
void unit_type_policy_combat() {
    TempTree tree;
    write_fixture(tree.root, with_second_frigate(layer_xml("15", "0.8")));
    const auto base = load_layers({tree.root});
    expect(base.has_value(), "SKP: the policy fixture loads");
    if (!base) return;
    // SKP-03 (SKI-08): a negative or huge recharge reads as 0 or the supported maximum, and the weapon stays.
    auto run = policy_run(*base, [](eawr::units::UnitTables& tables) {
        auto* hardpoint = first_weapon_hardpoint(tables, "Test_Frigate");
        if (hardpoint == nullptr) return;
        hardpoint->weapon->min_recharge_seconds = Fixed::from_raw(raw(-5));
        hardpoint->weapon->max_recharge_seconds = Fixed::from_raw(raw(100000));
    });
    expect(run.strict_refuses, "SKP-03: strict still refuses a recharge outside the range");
    expect(!has_type_skip(run.notes) && has_warning(run.notes, "SKP-03"), "SKP-03: a note names the clamp, no type is skipped");
    if (run.frigate != nullptr && !run.frigate->weapons.empty()) {
        const auto& weapon = run.frigate->weapons.front();
        expect(weapon.min_recharge_hundredths == 0 && weapon.max_recharge_hundredths == t::max_recharge_hundredths,
            "SKP-03: the recharge is clamped into the supported range");
    } else {
        expect(false, "SKP-03: the type and its weapon stay");
    }
    // SKP-05 (SKI-09): a manual cooldown above the clock's range reads as the longest cooldown.
    run = policy_run(*base, [](eawr::units::UnitTables& tables) {
        auto* hardpoint = first_weapon_hardpoint(tables, "Test_Frigate");
        if (hardpoint == nullptr) return;
        hardpoint->requires_manual_target = true;
        hardpoint->manual_cooldown_seconds = Fixed::from_raw(raw(5000));
    });
    expect(run.strict_refuses, "SKP-05: strict still refuses a manual cooldown above the range");
    expect(!has_type_skip(run.notes) && has_warning(run.notes, "SKP-05"), "SKP-05: a note names the clamp");
    expect(run.frigate != nullptr && !run.frigate->weapons.empty()
            && run.frigate->weapons.front().manual_cooldown_frames == 108000,
        "SKP-05: the weapon stays with the longest supported cooldown");
    // SKP-02 (SKI-69): a negative projectile lifetime reads as unauthored and the projectile keeps flying.
    run = policy_run(*base, [](eawr::units::UnitTables& tables) {
        for (auto& projectile : tables.projectiles)
            if (projectile.id == "Proj_Test_Turbo") projectile.max_lifetime = Fixed::from_raw(raw(-1));
    });
    expect(run.strict_refuses, "SKP-02: strict still refuses a negative lifetime");
    expect(!has_type_skip(run.notes) && has_warning(run.notes, "SKP-02"), "SKP-02: a note names the repaired lifetime");
    expect(run.frigate != nullptr && !run.frigate->weapons.empty() && run.frigate->weapons.front().shot
            && (!run.frigate->weapons.front().shot->flight || !run.frigate->weapons.front().shot->flight->lifetime),
        "SKP-02: the weapon stays and its projectile has no lifetime");
    // SKP-04 (EN-08, SKI-07): an engine-disable duration no frame count holds never recovers.
    run = policy_run(*base, [](eawr::units::UnitTables& tables) {
        for (auto& projectile : tables.projectiles) {
            if (projectile.id != "Proj_Test_Turbo") continue;
            projectile.disables_engines_when_power_drained = true;
            projectile.disable_engines_duration = Fixed::from_raw(raw(200000000));
        }
    });
    expect(run.strict_refuses, "SKP-04: strict still refuses a duration above the frame storage");
    expect(!has_type_skip(run.notes) && has_warning(run.notes, "SKP-04"), "SKP-04: a note names the saturated duration");
    expect(run.frigate != nullptr && !run.frigate->weapons.empty() && run.frigate->weapons.front().shot
            && run.frigate->weapons.front().shot->disable_engines_frames == t::indefinite_engine_disable_frames,
        "SKP-04: the engines stay disabled with no recovery");
    // SKP-17 (IS-01): a stun above the supported hour clamps to it; a stun that lasts no frame is dropped, the
    // projectile and its weapon stay. Strict still refuses both.
    run = policy_run(*base, [](eawr::units::UnitTables& tables) {
        for (auto& projectile : tables.projectiles) {
            if (projectile.id != "Proj_Test_Turbo") continue;
            projectile.ion_stun = true;
            projectile.ion_stun_duration = Fixed::from_raw(raw(4000));
        }
    });
    expect(run.strict_refuses, "SKP-17: strict still refuses a stun above the supported hour");
    expect(!has_type_skip(run.notes) && has_warning(run.notes, "SKP-17"), "SKP-17: a note names the clamped stun");
    expect(run.frigate != nullptr && !run.frigate->weapons.empty() && run.frigate->weapons.front().shot
            && run.frigate->weapons.front().shot->ion_stun
            && run.frigate->weapons.front().shot->ion_stun->frames == t::max_ion_stun_frames,
        "SKP-17: the stun lasts the supported hour");
    run = policy_run(*base, [](eawr::units::UnitTables& tables) {
        const auto time = Fixed::from_decimal("2.1").value();
        if (auto* point = first_weapon_hardpoint(tables, "Test_Frigate")) point->weapon->pulse_delay_seconds = time;
        for (auto& unit : tables.units) {
            if (unit.id != "Test_Frigate") continue;
            auto& weapon = unit.tactical_super_weapon.emplace();
            weapon.power_up_countdown_seconds = time;
            weapon.attack_clip_seconds = Fixed::from_decimal("0.7").value();
        }
    });
    expect(run.frigate && !run.frigate->weapons.empty() && run.frigate->weapons.front().pulse_delay_frames == 62,
        "TC-05: weapon pulse delay truncates after binary32 multiplication");
    expect(run.frigate && run.frigate->tactical_super_weapon && run.frigate->tactical_super_weapon->power_up_frames == 62
            && run.frigate->tactical_super_weapon->attack_anim_frames == 21,
        "TC-05: superweapon countdown and attack clip truncate after binary32 multiplication");
    // The spawn draw uses seconds directly, independently of the integer burst recharge draw.
    for (const auto& [seconds, hundredths, limit] : {std::tuple{"0.2", 20U, 6U}, std::tuple{"0.4", 40U, 12U},
             std::tuple{"4.2", 419U, 125U}, std::tuple{"4.7", 469U, 141U}}) {
        run = policy_run(*base, [&](eawr::units::UnitTables& tables) {
            if (auto* point = first_weapon_hardpoint(tables, "Test_Frigate")) {
                const auto time = Fixed::from_decimal(seconds).value();
                point->weapon->min_recharge_seconds = point->weapon->max_recharge_seconds = time;
            }
        });
        expect(run.frigate && !run.frigate->weapons.empty()
            && run.frigate->weapons.front().min_recharge_hundredths == hundredths
            && run.frigate->weapons.front().max_recharge_hundredths == hundredths
            && run.frigate->weapons.front().spawn_limit_frames == limit,
            std::string("TC-05: independent hardpoint recharge and spawn bounds at ") + seconds + " s");
        if (!run.frigate || run.frigate->weapons.empty()) continue;
        t::CombatRandom draw(12345, 0, 1, t::spawn_slot_flag);
        expect(t::initial_combat(*run.frigate, 12345, 0, 1).weapons.front().countdown == draw.uniform(0, limit),
            "TC-05: the spawn draw uses the unquantized maximum seconds");
    }
    // TC-05 (IS-01): the stun's frames are the truncated binary32 product.
    for (const auto& [seconds, frames] : {std::pair{"0.2", 6U}, std::pair{"0.4", 12U}, std::pair{"0.7", 21U}, std::pair{"1.0", 30U}, std::pair{"1.2", 36U}, std::pair{"2.1", 62U}}) {
        run = policy_run(*base, [&](eawr::units::UnitTables& tables) {
            for (auto& projectile : tables.projectiles) {
                if (projectile.id != "Proj_Test_Turbo") continue;
                projectile.ion_stun = true;
                projectile.ion_stun_duration = Fixed::from_decimal(seconds).value();
            }
        });
        expect(run.frigate != nullptr && !run.frigate->weapons.empty() && run.frigate->weapons.front().shot
                && run.frigate->weapons.front().shot->ion_stun
                && run.frigate->weapons.front().shot->ion_stun->frames == frames,
            std::string("TC-05: an ion stun of ") + seconds + " s");
    }
    run = policy_run(*base, [](eawr::units::UnitTables& tables) {
        for (auto& projectile : tables.projectiles)
            if (projectile.id == "Proj_Test_Turbo") projectile.ion_stun = true; // no duration: a stun of no frame
    });
    expect(run.strict_refuses, "SKP-17: strict still refuses a stun that lasts no frame");
    expect(!has_type_skip(run.notes) && has_warning(run.notes, "SKP-17"), "SKP-17: a note names the dropped stun");
    expect(run.frigate != nullptr && !run.frigate->weapons.empty() && run.frigate->weapons.front().shot
            && !run.frigate->weapons.front().shot->ion_stun,
        "SKP-17: the weapon stays and its shot carries no stun");
    // SKP-16 (the #4589 per-profile fallback): a profile the combat-table check refuses loses only the part the
    // refusal names. A cone above 720 degrees drops that one weapon; a negative attack distance reads as unauthored.
    run = policy_run(*base, [](eawr::units::UnitTables& tables) {
        auto* hardpoint = first_weapon_hardpoint(tables, "Test_Frigate");
        if (hardpoint == nullptr) return;
        hardpoint->weapon->cone_width_degrees = Fixed::from_raw(raw(100000));
    });
    expect(run.strict_refuses, "SKP-16: strict still refuses an out-of-range cone");
    expect(!has_type_skip(run.notes) && has_warning(run.notes, "SKP-16"), "SKP-16: a note names the dropped weapon");
    expect(run.frigate != nullptr && run.frigate->weapons.empty() && !run.frigate->hardpoints.empty(),
        "SKP-16: the type stays, only the refused weapon is gone");
    run = policy_run(*base, [](eawr::units::UnitTables& tables) {
        for (auto& unit : tables.units)
            if (unit.id == "Test_Frigate") unit.targeting_max_attack_distance = Fixed::from_raw(raw(-5));
    });
    expect(run.strict_refuses, "SKP-16: strict still refuses a negative attack distance");
    expect(!has_type_skip(run.notes) && has_warning(run.notes, "SKP-16"), "SKP-16: a note names the unauthored distance");
    expect(run.frigate != nullptr && !run.frigate->max_attack_distance && !run.frigate->weapons.empty(),
        "SKP-16: the type keeps its weapons and reads the distance as unauthored");
    // The sibling type is untouched by all of it.
    expect(run.lenient && run.lenient->find(eawr::assets::object_type_crc("Test_Frigate_Two")) != nullptr,
        "SKP: the other types stay");
}

std::array<Vec3, 3> identity_axes() {
    return {point(raw(1), 0, 0), point(0, raw(1), 0), point(0, 0, raw(1))};
}

// A one-triangle hull mesh inside a small box; `corner` is the triangle's third vertex.
void author_hull_mesh(eawr::units::UnitType& unit, const Vec3& corner) {
    unit.collision = eawr::units::CollisionBounds{point(raw(-10), raw(-10), raw(-10)), point(raw(10), raw(10), raw(10))};
    unit.collision_meshes = {{"hull", eawr::units::no_index,
        eawr::units::IndexedCollisionTriangles{
            {point(raw(1), raw(2), raw(3)), point(raw(4), raw(2), raw(3)), corner}, {{0, 1, 2}}}}};
}

void author_manual_turret(eawr::units::Hardpoint& hardpoint) {
    hardpoint.manual_is_turret = true;
    for (auto* bone : {&hardpoint.attachment, &hardpoint.manual_turret}) {
        bone->position = point(0, 0, 0);
        bone->axes = identity_axes();
    }
}

// SKP-01, SKP-06..11 (owner 11-26): geometry and weapon parts this build cannot place degrade that part only
// and the type stays. `overflow_scale` makes the placement of a point at the largest coordinate overflow the Q24 range.
void unit_type_policy_geometry() {
    TempTree tree;
    write_fixture(tree.root, with_second_frigate(layer_xml("15", "0.8")));
    const auto base = load_layers({tree.root});
    expect(base.has_value(), "SKP geometry: the policy fixture loads");
    if (!base) return;
    const auto overflow_scale = Fixed::from_raw(raw(2));
    const auto huge = point(std::numeric_limits<std::int64_t>::max(), 0, 0);
    const auto find_frigate = [](eawr::units::UnitTables& tables) -> eawr::units::UnitType* {
        for (auto& row : tables.units)
            if (row.id == "Test_Frigate") return &row;
        return nullptr;
    };
    // SKP-01: a hardpoint whose point overflows loses its weapon only; the sibling type is untouched.
    auto run = policy_run(*base, [&](eawr::units::UnitTables& tables) {
        auto* unit = find_frigate(tables);
        auto* hardpoint = first_weapon_hardpoint(tables, "Test_Frigate");
        if (unit == nullptr || hardpoint == nullptr) return;
        unit->scale_factor = overflow_scale;
        hardpoint->attachment.position = huge;
    });
    expect(run.strict_refuses, "SKP-01: strict still refuses a hardpoint point that overflows");
    expect(!has_type_skip(run.notes) && has_warning(run.notes, "SKP-01"), "SKP-01: a note names the dropped weapon, no type is skipped");
    expect(run.frigate != nullptr && run.frigate->weapons.empty(), "SKP-01: the type stays and the hardpoint's weapon is gone");
    // SKP-01: an object weapon whose muzzle bone overflows is dropped, the hardpoint weapon stays.
    run = policy_run(*base, [&](eawr::units::UnitTables& tables) {
        auto* unit = find_frigate(tables);
        auto* hardpoint = first_weapon_hardpoint(tables, "Test_Frigate");
        if (unit == nullptr || hardpoint == nullptr) return;
        unit->scale_factor = overflow_scale;
        unit->weapon = *hardpoint->weapon;
        eawr::units::BonePoint muzzle;
        muzzle.bone = "MUZZLEA_00";
        muzzle.position = huge;
        unit->muzzle_bones.push_back(muzzle);
    });
    expect(run.strict_refuses, "SKP-01: strict still refuses an object weapon muzzle that overflows");
    expect(!has_type_skip(run.notes) && has_warning(run.notes, "the object weapon is dropped"),
        "SKP-01: a note names the dropped object weapon, no type is skipped");
    expect(run.frigate != nullptr && run.frigate->weapons.size() == 1,
        "SKP-01: the type keeps its hardpoint weapon and holds no object weapon");
    // SKP-08 (UA-05): an ordinary turret whose bone axes cannot be normalised drives no turret; the weapon stays.
    run = policy_run(*base, [&](eawr::units::UnitTables& tables) {
        auto* unit = find_frigate(tables);
        auto* hardpoint = first_weapon_hardpoint(tables, "Test_Frigate");
        if (unit == nullptr || hardpoint == nullptr) return;
        unit->weapon = *hardpoint->weapon;
        eawr::units::UnitType::ObjectTurret turret;
        turret.turret.position = point(0, 0, 0);
        turret.turret.axes = std::array<Vec3, 3>{point(0, 0, 0), point(0, 0, 0), point(0, 0, 0)};
        unit->object_turret = turret;
    });
    expect(run.strict_refuses, "SKP-08: strict still refuses unusable turret axes");
    expect(!has_type_skip(run.notes) && has_warning(run.notes, "SKP-08"), "SKP-08: a note names the dropped turret geometry");
    expect(run.frigate != nullptr && run.frigate->weapons.size() == 2 && !run.frigate->weapons.back().object_turret,
        "SKP-08: the object weapon stays with no turret geometry");
    // SKP-07 (SKI-10): planetary weapon timings outside [0, 1 h] clamp. The profile needs the object weapon alone.
    run = policy_run(*base, [&](eawr::units::UnitTables& tables) {
        auto* unit = find_frigate(tables);
        auto* hardpoint = first_weapon_hardpoint(tables, "Test_Frigate");
        if (unit == nullptr || hardpoint == nullptr) return;
        auto weapon = *hardpoint->weapon;
        for (auto& row : unit->hardpoints) row.weapon.reset();
        weapon.min_recharge_seconds = Fixed::from_raw(raw(-5));
        weapon.pulse_delay_seconds = Fixed::from_raw(raw(5000));
        unit->weapon = weapon;
        unit->special_weapon = true;
        unit->planetary_weapon = eawr::units::UnitType::PlanetaryWeapon{0, 0, 1};
    });
    expect(run.strict_refuses, "SKP-07: strict still refuses a planetary timing outside the range");
    expect(!has_type_skip(run.notes) && has_warning(run.notes, "SKP-07"), "SKP-07: a note names the clamp");
    expect(run.frigate != nullptr && run.frigate->planetary_weapon && run.frigate->planetary_weapon->recharge_frames == 0
            && run.frigate->planetary_weapon->pulse_delay_frames == 3600U * 30U,
        "SKP-07: the timings clamp to 0 and to an hour of frames");
    // SKP-09 (FD-10): model collision geometry that overflows is dropped, the type stays.
    run = policy_run(*base, [&](eawr::units::UnitTables& tables) {
        auto* unit = find_frigate(tables);
        if (unit == nullptr) return;
        unit->scale_factor = overflow_scale;
        unit->model_collision_box = eawr::units::CollisionBounds{point(0, 0, 0), huge};
    });
    expect(run.strict_refuses, "SKP-09: strict still refuses a model collision box that overflows");
    expect(!has_type_skip(run.notes) && has_warning(run.notes, "SKP-09"), "SKP-09: a note names the dropped geometry");
    expect(run.frigate != nullptr && !run.frigate->model_collision_box && !run.frigate->collision
            && run.frigate->meshes.empty() && run.frigate->model_collision_radius.raw() == 0,
        "SKP-09: the type stays with no collision geometry");
    // SKP-09: a target bone that cannot be placed is left out and the others stay.
    run = policy_run(*base, [&](eawr::units::UnitTables& tables) {
        auto* unit = find_frigate(tables);
        if (unit == nullptr) return;
        unit->scale_factor = overflow_scale;
        eawr::units::BonePoint bad, good;
        bad.bone = "TARGET_BAD";
        bad.position = huge;
        good.bone = "TARGET_GOOD";
        good.position = point(0, 0, 0);
        unit->target_bones = {bad, good};
    });
    expect(run.strict_refuses, "SKP-09: strict still refuses a target bone that overflows");
    expect(!has_type_skip(run.notes) && has_warning(run.notes, "target bone this build cannot place"),
        "SKP-09: a note names the dropped target bone");
    expect(run.frigate != nullptr && run.frigate->target_bones.size() == 1, "SKP-09: the placeable target bone stays");
    // SKP-09: a Collision_Box_Modifier above the limit clamps and the geometry stays.
    run = policy_run(*base, [&](eawr::units::UnitTables& tables) {
        auto* unit = find_frigate(tables);
        if (unit == nullptr) return;
        author_hull_mesh(*unit, point(raw(1), raw(5), raw(3)));
        unit->collision_box_modifier = Fixed::from_raw(raw(300));
    });
    expect(run.strict_refuses, "SKP-09: strict still refuses a Collision_Box_Modifier above the limit");
    expect(!has_type_skip(run.notes) && has_warning(run.notes, "Collision_Box_Modifier above"), "SKP-09: a note names the clamp");
    expect(run.frigate != nullptr && run.frigate->meshes.size() == 1 && run.frigate->sphere_modifier
            && run.frigate->sphere_modifier->raw() == raw(t::max_sphere_modifier),
        "SKP-09: the type keeps its geometry with the clamped modifier");
    // SKP-06 (HPT-09): a manual turret frame with two parallel axes cannot be made orthonormal.
    run = policy_run(*base, [&](eawr::units::UnitTables& tables) {
        auto* hardpoint = first_weapon_hardpoint(tables, "Test_Frigate");
        if (hardpoint == nullptr) return;
        author_manual_turret(*hardpoint);
        (*hardpoint->manual_turret.axes)[1] = (*hardpoint->manual_turret.axes)[0];
    });
    expect(run.strict_refuses, "SKP-06: strict still refuses a manual turret frame with parallel axes");
    expect(!has_type_skip(run.notes) && has_warning(run.notes, "SKP-06"), "SKP-06: a note names the dropped turret geometry");
    expect(run.frigate != nullptr && run.frigate->weapons.size() == 1 && !run.frigate->weapons.front().manual_turret
            && run.frigate->weapons.front().shot,
        "SKP-06: the weapon stays with no manual turret");
    // SKP-10 (WDP-01): a deploy pose that overflows drops the pose table, the weapon keeps its bind point.
    run = policy_run(*base, [&](eawr::units::UnitTables& tables) {
        auto* unit = find_frigate(tables);
        auto* hardpoint = first_weapon_hardpoint(tables, "Test_Frigate");
        if (unit == nullptr || hardpoint == nullptr) return;
        unit->scale_factor = overflow_scale;
        for (auto* bone : {&hardpoint->attachment, &hardpoint->fire_a}) {
            bone->position = point(0, 0, 0);
            bone->from_attached_model = false;
            bone->owner_bone_index = 7;
        }
        auto& poses = unit->deploy_poses.emplace();
        poses.bones = {7};
        poses.deploy.frames = 1;
        poses.deploy.frames_per_tick = Fixed::from_raw(raw(1));
        poses.deploy.segments.push_back({0, {huge}});
        poses.undeploy = poses.deploy;
    });
    expect(run.strict_refuses, "SKP-10: strict still refuses a deploy pose that overflows");
    expect(!has_type_skip(run.notes) && has_warning(run.notes, "SKP-10"), "SKP-10: a note names the dropped pose table");
    expect(run.frigate != nullptr && !run.frigate->deploy_poses && run.frigate->weapons.size() == 1
            && run.frigate->weapons.front().fire_a == point(0, 0, 0),
        "SKP-10: the type stays and its weapon keeps the bind point");
    // SKP-11: a survivor bay axis that cannot be turned leaves the survivors without a bay direction.
    run = policy_run(*base, [&](eawr::units::UnitTables& tables) {
        auto* unit = find_frigate(tables);
        if (unit == nullptr) return;
        unit->destruction_survivors.push_back({"Test_Frigate_Two", Fixed::from_raw(raw(1)), eawr::units::no_index});
        unit->survivor_bay.axes = std::array<Vec3, 3>{
            point(0, std::numeric_limits<std::int64_t>::min(), 0), point(0, 0, 0), point(0, 0, 0)};
    });
    expect(run.strict_refuses, "SKP-11: strict still refuses a survivor bay axis it cannot turn");
    expect(!has_type_skip(run.notes) && has_warning(run.notes, "SKP-11"), "SKP-11: a note names the lost bay direction");
    expect(run.frigate != nullptr && run.frigate->destruction_survivors && !run.frigate->destruction_survivors->bay_direction
            && run.frigate->destruction_survivors->choices.size() == 1,
        "SKP-11: the survivors stay without a bay direction");
}

// SKP-16: neutralise_combat_profile picks its fix by the text of the combat table's refusal, so a reworded refusal would
// fall back to skipping the type. Each refusal a unit table can reach is fed once. Not reachable from unit tables, because
// the build sorts, bounds or clamps the value first: the collision box and sphere refusals, the mesh bounds and tree, the
// aimed routes, the fixed inaccuracy radius and the death-projectile height. Not fed: more than 65535 weapons, for its size.
void unit_type_policy_refusals() {
    TempTree tree;
    write_fixture(tree.root, with_second_frigate(layer_xml("15", "0.8")));
    const auto base = load_layers({tree.root});
    expect(base.has_value(), "SKP-16 refusals: the policy fixture loads");
    if (!base) return;
    using Tables = eawr::units::UnitTables;
    using Unit = eawr::units::UnitType;
    using Point = eawr::units::Hardpoint;
    using Profile = t::CombatProfile;
    const auto beyond = raw(4000000); // past the combat domain (2^18 units) at any fixture scale, far inside the Q24 range
    const auto add_projectile = [](Tables& tables, const std::int64_t speed) -> eawr::units::Projectile& {
        eawr::units::Projectile projectile;
        projectile.id = "Proj_Policy";
        if (speed > 0) projectile.max_speed = Fixed::from_raw(raw(speed));
        tables.projectiles.push_back(projectile);
        return tables.projectiles.back();
    };
    const auto last_projectile = [](const Tables& tables) { return static_cast<std::uint32_t>(tables.projectiles.size() - 1); };
    struct Case {
        std::string_view name;
        std::string_view refusal; // part of the refusal text
        std::string_view effect;  // the note's own words
        std::function<void(Tables&, Unit&, Point&)> edit;
        std::function<bool(const Profile&)> kept;
    };
    const auto weapons = [](const std::size_t count) {
        return [count](const Profile& profile) { return profile.weapons.size() == count; };
    };
    const std::vector<Case> cases{
        {"survivor weight", "invalid destruction survivor weights", "the destruction survivors are dropped",
            [](Tables&, Unit& unit, Point&) {
                unit.destruction_survivors.push_back({"Test_Frigate_Two", Fixed::from_raw(raw(-1)), eawr::units::no_index});
            },
            [](const Profile& profile) { return !profile.destruction_survivors && profile.weapons.size() == 1; }},
        {"missile shield radius", "projectile defence radius or height", "are clamped",
            [beyond](Tables&, Unit& unit, Point&) {
                unit.passive_missile_shield_radius = Fixed::from_raw(beyond);
                unit.ranged_target_z_adjust = Fixed::from_raw(-beyond);
            },
            [](const Profile& profile) {
                return profile.passive_missile_shield_radius.raw() == raw(t::max_combat_distance)
                    && profile.ranged_target_z_adjust.raw() == raw(-t::max_combat_distance);
            }},
        // One weapon above the bound: every hardpoint index stays legal, so the count is the only refusal.
        {"weapon count", "too many weapons (65536, at most 65535)", "the weapons beyond the supported count are dropped",
            [](Tables&, Unit& unit, Point& hardpoint) {
                unit.weapon = *hardpoint.weapon;
                const Point armed = hardpoint;
                unit.hardpoints.assign(t::max_weapons_per_type, armed);
            },
            [](const Profile& profile) {
                return profile.weapons.size() == t::max_weapons_per_type && profile.weapons.front().hardpoint == 0
                    && profile.weapons.back().hardpoint == t::max_weapons_per_type - 1
                    && profile.hardpoints.size() == t::max_weapons_per_type;
            }},
        {"planetary weapon", "invalid planetary weapon profile", "the planetary weapon is dropped",
            [](Tables&, Unit& unit, Point& hardpoint) {
                unit.weapon = *hardpoint.weapon;
                for (auto& row : unit.hardpoints) row.weapon.reset();
                unit.special_weapon = true;
                unit.planetary_weapon = Unit::PlanetaryWeapon{2, 0, 1};
            },
            [](const Profile& profile) { return !profile.planetary_weapon && profile.weapons.size() == 1; }},
        {"tactical super weapon", "invalid tactical super weapon profile", "the tactical super weapon is dropped",
            [](Tables&, Unit& unit, Point&) { unit.tactical_super_weapon.emplace().attack_distance = Fixed::from_raw(raw(-1)); },
            [](const Profile& profile) { return !profile.tactical_super_weapon && profile.weapons.size() == 1; }},
        {"holder override", "invalid holder projectile override", "the lucky-shot projectile overrides are dropped",
            [&](Tables& tables, Unit& unit, Point&) {
                add_projectile(tables, 0); // no speed: the override holds no shot
                eawr::units::Ability lucky;
                lucky.type = lucky.authored_type = "LUCKY_SHOT";
                lucky.projectile_index = last_projectile(tables);
                unit.abilities.insert(unit.abilities.begin(), lucky);
            },
            [](const Profile& profile) { return profile.weapons.size() == 1 && profile.weapons.front().lucky_shots.empty(); }},
        {"object turret", "invalid object turret", "the turret geometry is dropped",
            [](Tables&, Unit& unit, Point& hardpoint) {
                unit.weapon = *hardpoint.weapon;
                auto& turret = unit.object_turret.emplace();
                turret.turret.position = point(0, 0, 0);
                turret.turret.axes = identity_axes();
                turret.speed = Fixed::from_raw(raw(1000));
            },
            [](const Profile& profile) { return profile.weapons.size() == 2 && !profile.weapons.back().object_turret; }},
        {"manual turret", "invalid manual turret of weapon", "the turret geometry is dropped",
            [](Tables&, Unit&, Point& hardpoint) {
                author_manual_turret(hardpoint);
                hardpoint.manual_rotate_speed = Fixed::from_raw(raw(1000));
            },
            [](const Profile& profile) { return profile.weapons.size() == 1 && !profile.weapons.front().manual_turret; }},
        {"muzzle bones", "invalid muzzle bones of weapon", "the muzzle bones are dropped",
            [](Tables&, Unit& unit, Point& hardpoint) {
                unit.weapon = *hardpoint.weapon;
                eawr::units::BonePoint muzzle;
                muzzle.position = point(0, 0, 0);
                unit.muzzle_bones.assign(101, muzzle);
            },
            [](const Profile& profile) { return profile.weapons.size() == 2 && profile.weapons.back().muzzles.empty(); }},
        {"deployed bones", "invalid muzzle bones of deployed weapon", "the deployed weapon bones are dropped",
            [](Tables&, Unit& unit, Point& hardpoint) {
                unit.weapon = *hardpoint.weapon;
                eawr::units::BonePoint muzzle;
                muzzle.position = point(0, 0, 0);
                unit.muzzle_bones.assign(1, muzzle);
                unit.deployed_weapon.emplace(); // no muzzle bone on the deployed side
            },
            [](const Profile& profile) {
                return profile.weapons.size() == 2 && !profile.weapons.back().deployed && profile.weapons.back().muzzles.size() == 1;
            }},
        {"mesh vertex", "exceeds cap", "the collision geometry is dropped",
            [beyond](Tables&, Unit& unit, Point&) { author_hull_mesh(unit, point(beyond, 0, 0)); },
            [](const Profile& profile) { return profile.meshes.empty() && !profile.collision && profile.weapons.size() == 1; }},
        {"fast shot", "units a frame with collision meshes", "the collision geometry is dropped",
            [&](Tables& tables, Unit& unit, Point& hardpoint) {
                author_hull_mesh(unit, point(raw(1), raw(5), raw(3)));
                add_projectile(tables, 5000);
                hardpoint.weapon->projectile_index = last_projectile(tables);
            },
            [](const Profile& profile) { return profile.meshes.empty() && profile.weapons.size() == 1; }},
        {"hardpoint projectile", "invalid projectile of hardpoint 0", "the weapon is dropped",
            [&](Tables& tables, Unit&, Point& hardpoint) {
                add_projectile(tables, 10).blast.tiers = 2000;
                hardpoint.weapon->projectile_index = last_projectile(tables);
            },
            weapons(0)},
        {"object projectile", "invalid projectile of object weapon", "the weapon is dropped",
            [&](Tables& tables, Unit& unit, Point& hardpoint) {
                unit.weapon = *hardpoint.weapon;
                add_projectile(tables, 10).blast.tiers = 2000;
                unit.weapon->projectile_index = last_projectile(tables);
            },
            [](const Profile& profile) { return profile.weapons.size() == 1 && profile.weapons.front().hardpoint == 0; }},
        // The payload refusal reads "projectile of object weapon" too; the type's own object weapon is not at fault.
        {"death projectile", "invalid projectile of object weapon", "the death and retreat projectiles are dropped",
            [&](Tables& tables, Unit& unit, Point& hardpoint) {
                unit.weapon = *hardpoint.weapon;
                add_projectile(tables, 10).blast.tiers = 2000;
                unit.death_projectile_indices = {last_projectile(tables)};
            },
            [](const Profile& profile) { return profile.weapons.size() == 2 && profile.death_projectiles.empty(); }},
        {"death projectile speed", "death projectile speed exceeds", "the death and retreat projectiles are dropped",
            [&](Tables& tables, Unit& unit, Point&) {
                author_hull_mesh(unit, point(raw(1), raw(5), raw(3)));
                add_projectile(tables, 5000);
                unit.death_projectile_indices = {last_projectile(tables)};
            },
            [](const Profile& profile) {
                return profile.death_projectiles.empty() && profile.meshes.size() == 1 && profile.weapons.size() == 1;
            }},
        {"target bone", "target bone out of range", "the target bones are dropped",
            [beyond](Tables&, Unit& unit, Point&) {
                eawr::units::BonePoint bone;
                bone.position = point(beyond, 0, 0);
                unit.target_bones = {bone};
            },
            [](const Profile& profile) { return profile.target_bones.empty() && profile.weapons.size() == 1; }},
        {"target hardpoint", "invalid target hardpoint", "target points outside the supported range are dropped",
            [beyond](Tables&, Unit& unit, Point&) {
                Point bay;
                bay.id = "HP_Policy_Far";
                bay.attachment.position = point(beyond, 0, 0);
                unit.hardpoints.push_back(bay);
            },
            [](const Profile& profile) {
                return profile.weapons.size() == 1 && !profile.hardpoints.empty()
                    && std::none_of(profile.hardpoints.begin(), profile.hardpoints.end(), [](const auto& hardpoint) {
                           return std::llabs(hardpoint.position.x.raw()) > raw(t::max_combat_distance)
                               || std::llabs(hardpoint.position.y.raw()) > raw(t::max_combat_distance);
                       });
            }},
    };
    for (const auto& row : cases) {
        const auto run = policy_run(*base, [&](Tables& tables) {
            auto* hardpoint = first_weapon_hardpoint(tables, "Test_Frigate");
            for (auto& unit : tables.units)
                if (unit.id == "Test_Frigate" && hardpoint != nullptr) row.edit(tables, unit, *hardpoint);
        });
        const auto label = "SKP-16 " + std::string(row.name) + ": ";
        expect(run.strict_refuses, label + "strict still refuses it");
        expect(!has_type_skip(run.notes), label + "no type is skipped");
        expect(std::any_of(run.notes.begin(), run.notes.end(), [&](const eawr::core::Diagnostic& note) {
            return note.message.find(row.refusal) != std::string::npos && note.message.find(row.effect) != std::string::npos
                && note.message.find("(SKP-16)") != std::string::npos;
        }), label + "a note names the refusal and the dropped part");
        expect(run.frigate != nullptr && row.kept(*run.frigate), label + "only that part of the type changes");
    }
    // A shot_profile refusal is not neutralised (it would skip the type), so a lenient load must repair every one of them.
    using Projectile = eawr::units::Projectile;
    const std::vector<std::pair<std::string_view, std::function<void(Projectile&)>>> shots{
        {"negative flight distance", [](Projectile& shot) { shot.max_flight_distance = Fixed::from_raw(raw(-1)); }},
        {"curve distance outside the domain", [beyond](Projectile& shot) { shot.rocket_curve_distance = Fixed::from_raw(beyond); }},
        {"no curve distance", [](Projectile& shot) { shot.rocket_curve_distance = Fixed{}; }},
        {"straight distance outside the domain", [beyond](Projectile& shot) { shot.rocket_straight_distance = Fixed::from_raw(beyond); }},
        {"curve offset outside the domain", [beyond](Projectile& shot) { shot.rocket_curve_offset = Fixed::from_raw(beyond); }},
        {"negative lifetime", [](Projectile& shot) { shot.max_lifetime = Fixed::from_raw(raw(-1)); }},
        {"lifetime above the limit", [beyond](Projectile& shot) { shot.max_lifetime = Fixed::from_raw(beyond); }},
        {"engine disable above the frame storage", [](Projectile& shot) {
            shot.disables_engines_when_power_drained = true;
            shot.disable_engines_duration = Fixed::from_raw(raw(200000000));
        }},
        {"stun of no frame", [](Projectile& shot) { shot.ion_stun = true; }},
        {"stun above an hour", [](Projectile& shot) {
            shot.ion_stun = true;
            shot.ion_stun_duration = Fixed::from_raw(raw(4000));
        }},
    };
    for (const auto& row : shots) {
        const auto run = policy_run(*base, [&](Tables& tables) {
            auto* hardpoint = first_weapon_hardpoint(tables, "Test_Frigate");
            if (hardpoint == nullptr) return;
            auto& projectile = add_projectile(tables, 10);
            projectile.category = "ROCKET";
            row.second(projectile);
            hardpoint->weapon->projectile_index = last_projectile(tables);
            for (auto& unit : tables.units)
                if (unit.id == "Test_Frigate") unit.weapon = *hardpoint->weapon;
        });
        const auto label = "SKP-01 shot refusal, " + std::string(row.first) + ": ";
        expect(run.strict_refuses, label + "strict still refuses it");
        expect(!has_type_skip(run.notes), label + "no type is skipped");
        expect(run.frigate != nullptr && run.frigate->weapons.size() == 2 && run.frigate->weapons.front().shot
                && run.frigate->weapons.back().shot,
            label + "the hardpoint weapon and the object weapon both keep their shot");
    }
}

// SKP-15: an object script's stand-in and the deploy poses serve one ability. When the check drops that row and the type
// keeps another one, the flag goes with it; while the row stays, so does the flag.
void dropped_row_clears_its_flag() {
    TempTree tree;
    write_fixture(tree.root, with_second_frigate(layer_xml("15", "0.8")));
    const auto base = load_layers({tree.root});
    expect(base.has_value(), "SKP-15 flags: the policy fixture loads");
    if (!base) return;
    struct Case {
        std::string_view type;
        t::AbilityKind kind;
        std::string_view script;
        bool t::UnitAbilityProfile::* flag;
        std::string_view other_type;
        t::AbilityKind other;
    };
    using Kind = t::AbilityKind;
    using Profile = t::UnitAbilityProfile;
    const std::vector<Case> cases{
        {"DEFEND", Kind::defend, "ObjectScript_PowerToShields", &Profile::defend_script, "SPOILER_LOCK", Kind::spoiler_lock},
        {"SELF_DESTRUCT", Kind::self_destruct, "ObjectScript_Krayt", &Profile::self_destruct_script, "DEFEND", Kind::defend},
        {"CLUSTER_BOMB", Kind::cluster_bomb, "ObjectScript_MC30", &Profile::mc30_script, "DEFEND", Kind::defend},
        {"SPOILER_LOCK", Kind::spoiler_lock, "", &Profile::deploy_poses, "DEFEND", Kind::defend},
    };
    // The type authors the row under test and a second one; `broken` names the row that fails the check, if any.
    const auto load = [&](const Case& row, const std::string_view broken, std::vector<eawr::core::Diagnostic>& notes) {
        auto tables = *base;
        for (auto& unit : tables.units) {
            if (unit.id != "Test_Frigate" || unit.abilities.empty()) continue;
            const auto authored = unit.abilities.front(); // the fixture's DEFEND row
            unit.abilities.clear();
            for (const auto type : {row.type, row.other_type}) {
                auto ability = authored;
                ability.type = ability.authored_type = std::string(type);
                if (type == "CLUSTER_BOMB") ability.gui_activated_ability_name = "Test_Cluster";
                if (type == broken) for (auto& modifier : ability.modifiers) modifier.value = Fixed::from_raw(raw(2097152));
                unit.abilities.push_back(std::move(ability));
            }
            unit.lua_script = std::string(row.script);
            if (row.kind == Kind::cluster_bomb) {
                auto& bomb = unit.cluster_bomb.emplace();
                bomb.name = "Test_Cluster";
                bomb.style = t::SpecialActivationStyle::user_input;
            }
            if (row.kind == Kind::spoiler_lock) unit.deploy_poses.emplace();
        }
        return eawr::units::ability_table(tables, std::vector<t::PlayerId>{1}, nullptr, true,
            eawr::units::ContentErrors::skip_object, &notes);
    };
    const auto type_id = eawr::assets::object_type_crc("Test_Frigate");
    for (const auto& row : cases) {
        const auto label = "SKP-15 flags, " + std::string(row.type) + ": ";
        std::vector<eawr::core::Diagnostic> notes;
        const auto intact = load(row, "", notes);
        const auto* profile = intact ? intact.value().find(type_id) : nullptr;
        expect(profile != nullptr && t::ability_slot(*profile, row.kind) && profile->*row.flag && !has_warning(notes, "SKP-15"),
            label + "a sound row sets its flag");
        notes.clear();
        const auto other = load(row, row.other_type, notes);
        profile = other ? other.value().find(type_id) : nullptr;
        expect(profile != nullptr && t::ability_slot(*profile, row.kind) && !t::ability_slot(*profile, row.other)
                && profile->*row.flag && has_warning(notes, "SKP-15"),
            label + "the flag stays when another row is dropped");
        notes.clear();
        const auto dropped = load(row, row.type, notes);
        profile = dropped ? dropped.value().find(type_id) : nullptr;
        expect(profile != nullptr && !t::ability_slot(*profile, row.kind) && t::ability_slot(*profile, row.other)
                && has_warning(notes, "SKP-15") && !has_type_skip(notes),
            label + "the bad row is dropped and the type keeps its other row");
        expect(profile != nullptr && !(profile->*row.flag), label + "the flag goes with its dropped row");
    }
}

// SKP-12, SKP-13 (owner 11-26): the ability table degrades the offending part instead of skipping the type.
void unit_type_policy_abilities() {
    TempTree tree;
    write_fixture(tree.root, with_second_frigate(layer_xml("15", "0.8")));
    const auto base = load_layers({tree.root});
    expect(base.has_value(), "SKP: the ability policy fixture loads");
    if (!base) return;
    // SKP-12 (SKI-24): Stealth_Detection_Time above an hour caps at an hour; strict refuses the table.
    auto tables = *base;
    tables.constants.scalars.push_back({"Stealth_Detection_Time", Fixed::from_decimal("5000").value(), {}});
    expect(!eawr::units::ability_table(tables, std::vector<t::PlayerId>{1}),
        "SKP-12: strict still refuses a stealth detection time above an hour");
    std::vector<eawr::core::Diagnostic> notes;
    auto lenient = eawr::units::ability_table(tables, std::vector<t::PlayerId>{1}, nullptr, true,
        eawr::units::ContentErrors::skip_object, &notes);
    expect(static_cast<bool>(lenient) && has_warning(notes, "SKP-12") && !has_type_skip(notes),
        "SKP-12: a lenient load builds the table with a note and no type skip");
    const auto* frigate = lenient ? lenient.value().find(eawr::assets::object_type_crc("Test_Frigate")) : nullptr;
    expect(frigate != nullptr && frigate->stealth_detection_frames == 3600 * 30, "SKP-12: the hold is capped at an hour of frames");
    // SKP-13 (WAB-71): a buzz-droid row whose droid type does not exist is dropped, the other abilities stay.
    tables = *base;
    tables.constants.scalars.push_back({"Object_Max_Speed_Multiplier_Space", Fixed::from_decimal("1").value(), {}});
    for (auto& unit : tables.units) {
        if (unit.id != "Test_Frigate") continue;
        eawr::units::Ability ability;
        ability.type = "BUZZ_DROIDS";
        ability.authored_type = "BUZZ_DROIDS";
        ability.recharge_seconds = Fixed::from_decimal("120").value();
        unit.abilities.push_back(std::move(ability));
        eawr::units::BuzzDroids buzz;
        buzz.name = "Test_Drones";
        buzz.object_type = "No_Such_Droid_Type";
        unit.buzz_droids = std::move(buzz);
    }
    expect(!eawr::units::ability_table(tables, std::vector<t::PlayerId>{1}),
        "SKP-13: strict still refuses a buzz-droid row with no droid type");
    notes.clear();
    lenient = eawr::units::ability_table(tables, std::vector<t::PlayerId>{1}, nullptr, true,
        eawr::units::ContentErrors::skip_object, &notes);
    expect(static_cast<bool>(lenient) && has_warning(notes, "SKP-13") && !has_type_skip(notes),
        "SKP-13: a lenient load drops the row with a note and skips no type");
    expect(lenient && ability_of(lenient.value(), "Test_Frigate", t::AbilityKind::defend) != nullptr
            && ability_of(lenient.value(), "Test_Frigate", t::AbilityKind::buzz_droids) == nullptr,
        "SKP-13: the type keeps its other abilities and holds no buzz-droid row");
    // TC-05 (AB-04): an ability's seconds become the truncated binary32 product.
    for (const auto& [seconds, frames] : {std::pair{"0.2", 6U}, std::pair{"0.4", 12U}, std::pair{"0.7", 21U}, std::pair{"1.2", 36U}, std::pair{"2.1", 62U}, std::pair{"15", 450U}}) {
        tables = *base;
        tables.constants.scalars.push_back({"Object_Max_Speed_Multiplier_Space", Fixed::from_decimal("1").value(), {}});
        for (auto& unit : tables.units) {
            if (unit.id != "Test_Frigate") continue;
            for (auto& ability : unit.abilities)
                if (ability.type == "DEFEND") ability.recharge_seconds = ability.expiration_seconds = Fixed::from_decimal(seconds).value();
        }
        const auto timed = eawr::units::ability_table(tables, std::vector<t::PlayerId>{1});
        const auto* defend = timed ? ability_of(timed.value(), "Test_Frigate", t::AbilityKind::defend) : nullptr;
        expect(defend != nullptr && defend->recharge_frames == frames && defend->expiration_frames == frames,
            std::string("TC-05: an ability timer of ") + seconds + " s");
    }
    // SKP-14 (WHE-61): an inconsistent spawned projectile index creates nothing, and the note names the index.
    tables = *base;
    for (auto& unit : tables.units) {
        if (unit.id != "Test_Frigate") continue;
        eawr::units::Ability bomb;
        bomb.type = bomb.authored_type = "HARMONIC_BOMB";
        bomb.recharge_seconds = Fixed::from_raw(raw(20));
        bomb.spawned_object = "Proj_Gone";
        bomb.spawned_projectile_index = 4242;
        unit.abilities.push_back(bomb);
    }
    expect(!eawr::units::ability_table(tables, std::vector<t::PlayerId>{1}),
        "SKP-14: strict still refuses an inconsistent spawned projectile index");
    notes.clear();
    lenient = eawr::units::ability_table(tables, std::vector<t::PlayerId>{1}, nullptr, true,
        eawr::units::ContentErrors::skip_object, &notes);
    expect(static_cast<bool>(lenient) && has_warning(notes, "inconsistent Spawned_Object_Type index 4242 ('Proj_Gone')")
            && !has_type_skip(notes),
        "SKP-14: the note names the inconsistent index and no type is skipped");
    const auto* bomb = lenient ? ability_of(lenient.value(), "Test_Frigate", t::AbilityKind::harmonic_bomb) : nullptr;
    expect(bomb != nullptr && !bomb->spawned && bomb->unresolved_spawn, "SKP-14: the ability stays and creates nothing");
}

} // namespace

// WRB-01: the element name does not decide who carries a Redirect_Blaster handler. An object with a space body keeps it
// with every value it authors; the same type without a model (a carried hero) has none.
void redirect_carriers() {
    for (const std::string spelling : {"GenericHeroUnit", "StarBase", "Generic_Structure"}) for (const bool body : {true, false}) {
        // A station and a structure are placed objects: only a hero is carried without a body.
        if (!body && spelling != "GenericHeroUnit") continue;
        TempTree tree;
        auto xml = with_second_frigate(layer_xml("15", "0.8"));
        const auto first = xml.find("<SpaceUnit Name=\"Test_Frigate\">");
        xml.replace(xml.find("</SpaceUnit>", first), std::string_view("</SpaceUnit>").size(), "</" + spelling + ">");
        xml.replace(first, std::string_view("<SpaceUnit").size(), "<" + spelling);
        expect(replace_once(xml, "<Lua_Script>ObjectScript_Test</Lua_Script>",
            "<Abilities SubObjectList=\"Yes\"><Redirect_Blaster_Ability Name=\"Test_Shield\">"
            "<Activation_Style>Take_Damage</Activation_Style><Initially_Enabled>No</Initially_Enabled>"
            "<Applicable_Unit_Types>Test_Fighter</Applicable_Unit_Types>"
            "<Applicable_Unit_Categories>Frigate</Applicable_Unit_Categories>"
            "<Excluded_Unit_Categories>Fighter</Excluded_Unit_Categories>"
            "<Redirect_Chance>0.25</Redirect_Chance><Block_Chance>0.5</Block_Chance>"
            "<Reaction_Arc_In_Degrees>270</Reaction_Arc_In_Degrees>"
            "<Max_Projectile_Redirection_Angle_In_Degrees>30</Max_Projectile_Redirection_Angle_In_Degrees>"
            "<SFXEvent_Activate>Test_Block</SFXEvent_Activate>"
            "</Redirect_Blaster_Ability></Abilities><Lua_Script>ObjectScript_Test</Lua_Script>"),
            "WRB-01: the fixture authors a redirect handler on a " + spelling);
        if (!body) expect(replace_once(xml, "TARGETING,REVEAL , HIDE_WHEN_FOGGED, SIMPLE_SPACE_LOCOMOTOR",
            "TARGETING,REVEAL , HIDE_WHEN_FOGGED"), "WRB-01: the carried hero has no space locomotor");
        write_fixture(tree.root, xml);
        const auto tables = load_layers({tree.root});
        if (!tables) continue;
        const auto* unit = tables->find("Test_Frigate");
        const auto redirects = [](const auto& special) { return special.kind == t::SpecialAbilityKind::redirect_blaster; };
        const auto handlers = unit == nullptr ? 0
            : std::count_if(unit->special_abilities.begin(), unit->special_abilities.end(), redirects);
        expect(unit && unit->xml_type == spelling && handlers == (body ? 1 : 0),
            body ? "WRB-01: a " + spelling + " with a space body loads its redirect handler"
                 : "WRB-01: a carried hero loads no redirect handler");
        if (!body || handlers != 1) continue;
        const auto& handler = *std::find_if(unit->special_abilities.begin(), unit->special_abilities.end(), redirects);
        expect(handler.name == "Test_Shield" && handler.initially_enabled == false && handler.redirect_activate_sfx == "Test_Block"
                && handler.redirect_chance == Fixed::from_decimal("0.25").value()
                && handler.block_chance == Fixed::from_decimal("0.5").value()
                && handler.reaction_arc == Fixed::from_integer(270).value()
                && handler.max_redirect_angle == Fixed::from_integer(30).value(),
            "WRB-04/05/12: the handler of a " + spelling + " keeps its name, state, chances, arc, angle and sound");
        expect(handler.filter.applicable_types == std::vector<t::TypeId>{eawr::assets::object_type_crc("Test_Fighter")}
                && handler.filter.applicable_categories != 0 && handler.filter.excluded_categories != 0
                && handler.filter.applicable_categories != handler.filter.excluded_categories,
            "WRB-06: the handler of a " + spelling + " keeps its shooter filter");
    }
}

void ability_limits() {
    unit_type_policy_combat();
    unit_type_policy_geometry();
    unit_type_policy_refusals();
    dropped_row_clears_its_flag();
    unit_type_policy_abilities();
    solo_buzz_entries();
    area_decal_distance_is_authored();
    container_replenishment_loading();
    rocket_hero_loading();
    redirect_carriers();
    // WHE-61: unknown and omitted references retain the ability and its sibling in both modes.
    for (const auto kind : {"HARMONIC_BOMB", "WEAKEN_ENEMY", "SELF_DESTRUCT", "FOW_REVEAL_PING"}) {
        for (const bool omitted : {false, true}) {
            TempTree tree;
            auto xml = with_second_frigate(layer_xml("15", "0.8"));
            const auto ship = xml.find("<SpaceUnit Name=\"Test_Frigate\">");
            const auto begin = xml.find("<Unit_Abilities_Data", ship);
            const auto end = xml.find("</Unit_Abilities_Data>", begin);
            xml.replace(begin, end + std::string_view("</Unit_Abilities_Data>").size() - begin,
                "<Unit_Abilities_Data SubObjectList=\"Yes\"><Unit_Ability><Type>" + std::string(kind) + "</Type>"
                + (omitted ? "" : "<Spawned_Object_Type>Missing_Test_Object</Spawned_Object_Type>")
                + "<Expiration_Seconds>3</Expiration_Seconds><Recharge_Seconds>20</Recharge_Seconds>"
                  "</Unit_Ability><Unit_Ability><Type>TURBO</Type><Recharge_Seconds>1</Recharge_Seconds>"
                  "</Unit_Ability></Unit_Abilities_Data>");
            write_fixture(tree.root, xml);
            const auto tables = load_layers({tree.root});
            if (!tables) continue;
            const auto before = eawr::units::content_identity(*tables);
            for (const auto policy : {eawr::units::ContentErrors::strict, eawr::units::ContentErrors::skip_object}) {
                std::vector<eawr::core::Diagnostic> diagnostics;
                const auto result = eawr::units::ability_table(*tables, {}, nullptr, true, policy, &diagnostics);
                expect(static_cast<bool>(result), "WHE-61: null reference loads in both policies");
                if (!result) continue;
                const auto* ability = ability_of(result.value(), "Test_Frigate", t::ability_kind(kind));
                expect(ability && !ability->spawned && ability->unresolved_spawn
                    && *ability->unresolved_spawn == (omitted ? "" : "Missing_Test_Object"),
                    "WHE-61: explicit unresolved state retains the authored reference");
                expect(ability_of(result.value(), "Test_Frigate", t::AbilityKind::turbo) != nullptr,
                    "WHE-61: an unrelated ability survives");
                expect(!diagnostics.empty() && std::all_of(diagnostics.begin(), diagnostics.end(), [](const auto& row) {
                    return row.severity == eawr::core::Severity::warning
                        && row.message.find("Spawned_Object_Type") != std::string::npos
                        && row.message.find("skipped unit type") == std::string::npos;
                }), "WHE-61: recoverable diagnostics are warnings, never type skips");
                expect(before == eawr::units::content_identity(*tables), "WHE-61: binding never mutates authored identity");
            }
            const auto bytes = eawr::units::canonical_encoding(*tables);
            const std::string marker = "unresolved-ability-spawn-v1";
            expect(std::search(bytes.begin(), bytes.end(), marker.begin(), marker.end()) != bytes.end(),
                "WHE-61: unresolved semantic state is explicitly serialized into content identity");
            auto changed = *tables;
            for (auto& unit : changed.units) if (unit.id == "Test_Frigate")
                unit.abilities.front().spawned_object = "Another_Missing_Object";
            expect(before != eawr::units::content_identity(changed), "WHE-61: distinct missing references change identity");
        }
    }
    // WFP-02 (#10210): a ping naming a type of a game-object class (not Projectile) creates that object; it is no projectile.
    {
        TempTree tree;
        auto xml = with_second_frigate(layer_xml("15", "0.8"));
        const auto ship = xml.find("<SpaceUnit Name=\"Test_Frigate\">");
        const auto begin = xml.find("<Unit_Abilities_Data", ship);
        const auto end = xml.find("</Unit_Abilities_Data>", begin);
        xml.replace(begin, end + std::string_view("</Unit_Abilities_Data>").size() - begin,
            "<Unit_Abilities_Data SubObjectList=\"Yes\"><Unit_Ability><Type>FOW_REVEAL_PING</Type>"
            "<Spawned_Object_Type>Test_Frigate_Two</Spawned_Object_Type><Recharge_Seconds>20</Recharge_Seconds>"
            "</Unit_Ability></Unit_Abilities_Data>");
        write_fixture(tree.root, xml);
        const auto tables = load_layers({tree.root});
        if (tables) {
            const auto* unit = tables->find("Test_Frigate");
            expect(unit && !unit->abilities.empty() && unit->abilities.front().spawned_game_object
                && unit->abilities.front().spawned_projectile_index == eawr::units::no_index,
                "WFP-02: a non-projectile Spawned_Object_Type is a game object, not a projectile");
            const auto result = eawr::units::ability_table(*tables, {}, nullptr, true, eawr::units::ContentErrors::strict, nullptr);
            expect(static_cast<bool>(result), "WFP-02: the game-object ping binds");
            if (result) {
                const auto* ability = ability_of(result.value(), "Test_Frigate", t::AbilityKind::fow_reveal_ping);
                expect(ability && !ability->spawned && !ability->unresolved_spawn
                    && ability->spawned_object_type == eawr::assets::object_type_crc("Test_Frigate_Two"),
                    "WFP-02: the profile names the object type to create");
            }
        }
    }
    // WSD-14: a SELF_DESTRUCT naming a unit creates that object; it is no blast projectile.
    {
        TempTree tree;
        auto xml = with_second_frigate(layer_xml("15", "0.8"));
        const auto ship = xml.find("<SpaceUnit Name=\"Test_Frigate\">");
        const auto begin = xml.find("<Unit_Abilities_Data", ship);
        const auto end = xml.find("</Unit_Abilities_Data>", begin);
        xml.replace(begin, end + std::string_view("</Unit_Abilities_Data>").size() - begin,
            "<Unit_Abilities_Data SubObjectList=\"Yes\"><Unit_Ability><Type>SELF_DESTRUCT</Type>"
            "<Spawned_Object_Type>Test_Frigate_Two</Spawned_Object_Type><Expiration_Seconds>0.01</Expiration_Seconds>"
            "</Unit_Ability></Unit_Abilities_Data>");
        write_fixture(tree.root, xml);
        const auto tables = load_layers({tree.root});
        if (tables) {
            const auto result = eawr::units::ability_table(*tables, {}, nullptr, true, eawr::units::ContentErrors::strict, nullptr);
            expect(static_cast<bool>(result), "WSD-14: the self destruct naming a unit binds strictly");
            if (result) {
                const auto* ability = ability_of(result.value(), "Test_Frigate", t::AbilityKind::self_destruct);
                expect(ability && !ability->spawned && !ability->unresolved_spawn && ability->expiration_frames == 1
                    && ability->spawned_object_type == eawr::assets::object_type_crc("Test_Frigate_Two"),
                    "WSD-14: the profile names the object type to create");
            }
        }
    }
    // WHE-58: XML values above the former ceiling remain authored distances.
    for (const auto range : {"65535", "65536", "65537", "500000"}) {
        TempTree tree;
        auto xml = with_second_frigate(layer_xml("15", "0.8"));
        const auto ship = xml.find("<SpaceUnit Name=\"Test_Frigate\">");
        const auto begin = xml.find("<Unit_Abilities_Data", ship);
        const auto end = xml.find("</Unit_Abilities_Data>", begin);
        xml.replace(begin, end + std::string_view("</Unit_Abilities_Data>").size() - begin,
            "<Abilities SubObjectList=\"Yes\"><Energy_Weapon_Attack_Ability Name=\"Test_Beam\"><Activation_Style>User_Input</Activation_Style>"
            "<Activation_Max_Range>" + std::string(range) + "</Activation_Max_Range>"
            "<Activation_Min_Range>" + std::string(range) + "</Activation_Min_Range>"
            "</Energy_Weapon_Attack_Ability></Abilities><Unit_Abilities_Data SubObjectList=\"Yes\"><Unit_Ability><Type>ENERGY_WEAPON</Type>"
            "<GUI_Activated_Ability_Name>Test_Beam</GUI_Activated_Ability_Name></Unit_Ability></Unit_Abilities_Data>");
        write_fixture(tree.root, xml);
        const auto tables = load_layers({tree.root});
        if (!tables) continue;
        for (const auto policy : {eawr::units::ContentErrors::strict, eawr::units::ContentErrors::skip_object}) {
            std::vector<eawr::core::Diagnostic> diagnostics;
            const auto result = eawr::units::ability_table(*tables, {}, nullptr, true, policy, &diagnostics);
            expect(static_cast<bool>(result) && diagnostics.empty(), "WHE-58: large authored range never omits a type");
            const auto* profile = result ? result.value().find(eawr::assets::object_type_crc("Test_Frigate")) : nullptr;
            expect(profile && !profile->special.empty() && profile->special.front().beam_max_range
                == eawr::units::Fixed::from_decimal(range).value()
                && profile->special.front().beam_min_range == eawr::units::Fixed::from_decimal(range).value(),
                "WHE-58: authored ranges are unchanged");
        }
    }

    {
        TempTree tree;
        write_fixture(tree.root, with_second_frigate(layer_xml("15", "0.8")));
        const auto tables = load_layers({tree.root});
        if (tables) {
            const auto bytes = eawr::units::canonical_encoding(*tables);
            const std::string marker = "unresolved-ability-spawn-v1";
            expect(std::search(bytes.begin(), bytes.end(), marker.begin(), marker.end()) == bytes.end(),
                "WHE-61: supported content serializes no null-spawn extension bytes");
        }
    }
    // AB-22/AB-23 (#4868): an authored regen interval multiplier of 0 loads; a negative one is still refused.
    for (const auto authored : {"0", "-0.5"}) {
        TempTree tree;
        auto xml = with_second_frigate(layer_xml("15", "0.8"));
        expect(replace_once(xml, "<Mod_Multiplier>SPEED_MULTIPLIER,",
            std::string("<Mod_Multiplier>SHIELD_REGEN_INTERVAL_MULTIPLIER, ") + authored
            + "</Mod_Multiplier><Mod_Multiplier>ENERGY_REGEN_INTERVAL_MULTIPLIER, " + authored
            + "</Mod_Multiplier><Mod_Multiplier>SPEED_MULTIPLIER,"), "AB-22: the fixture authors interval multipliers");
        write_fixture(tree.root, xml);
        const auto tables = load_layers({tree.root});
        if (!tables) continue;
        const bool zero = std::string_view(authored) == "0";
        const auto strict = eawr::units::ability_table(*tables, std::vector<t::PlayerId>{1});
        if (!zero) {
            expect(!strict, "AB-22: a negative interval multiplier is still refused");
            continue;
        }
        expect(static_cast<bool>(strict) && static_cast<bool>(t::validate_abilities(strict.value())),
            "AB-22: a zero interval multiplier loads and validates");
        if (!strict) continue;
        const auto* defend = ability_of(strict.value(), "Test_Frigate", t::AbilityKind::defend);
        expect(defend != nullptr && defend->modifiers.shield_regen_interval.raw() == 0
            && defend->modifiers.energy_regen_interval.raw() == 0, "AB-22: the authored 0 reaches the profile unchanged");
    }
    // WSH-09 (#4868): a negative Heal_Amount on an automatic healer loads (it is passive damage in retail) in both
    // policies; a negative Heal_Percent is reset to 0 as retail does.
    for (const auto policy : {eawr::units::ContentErrors::strict, eawr::units::ContentErrors::skip_object}) {
        TempTree tree;
        auto xml = with_second_frigate(layer_xml("15", "0.8"));
        const auto ship = xml.find("<SpaceUnit Name=\"Test_Frigate\">");
        const auto begin = xml.find("<Unit_Abilities_Data", ship);
        const auto end = xml.find("</Unit_Abilities_Data>", begin);
        xml.replace(begin, end + std::string_view("</Unit_Abilities_Data>").size() - begin,
            "<Abilities SubObjectList=\"Yes\"><Force_Healing_Ability Name=\"Test_Aura\">"
            "<Activation_Style>Space_Automatic</Activation_Style><Heal_Range>1000</Heal_Range>"
            "<Heal_Amount>-30</Heal_Amount><Heal_Percent>-0.5</Heal_Percent>"
            "<Heal_Interval_In_Secs>0.5</Heal_Interval_In_Secs>"
            "<Applicable_Unit_Categories>Corvette, Frigate, Capital</Applicable_Unit_Categories>"
            "</Force_Healing_Ability></Abilities>");
        write_fixture(tree.root, xml);
        const auto tables = load_layers({tree.root});
        if (!tables) continue;
        std::vector<eawr::core::Diagnostic> diagnostics;
        const auto result = eawr::units::ability_table(*tables, {}, nullptr, true, policy, &diagnostics);
        expect(static_cast<bool>(result) && static_cast<bool>(t::validate_abilities(result.value())),
            "WSH-09: a negative Heal_Amount loads and validates");
        // The fixture's damage-type list has no Damage_Force_Corruption: one warning, never a type skip.
        const auto missing_type = std::count_if(diagnostics.begin(), diagnostics.end(), [](const auto& row) {
            return row.message.find("Damage_Force_Corruption") != std::string::npos
                && row.severity == eawr::core::Severity::warning && row.message.find("skipped unit type") == std::string::npos;
        });
        expect(missing_type == 1 && diagnostics.size() == 1, "WSH-09: a missing force-corruption damage type warns once");
        expect(result && result.value().passive_damage_type == t::no_type_index, "WSH-09: the missing row stays unbound");
        const auto* profile = result ? result.value().find(eawr::assets::object_type_crc("Test_Frigate")) : nullptr;
        expect(profile && !profile->special.empty() && profile->special.front().kind == t::SpecialAbilityKind::force_healing
            && profile->special.front().heal_amount == eawr::units::Fixed::from_decimal("-30").value()
            && profile->special.front().heal_percent.raw() == 0 && profile->special.front().heal_interval_frames == 15,
            "WSH-09: the signed amount reaches the profile; a negative percent resets to 0");
    }
    super_laser_loading();
    leaf_values_reach_the_table();
    deployment_rate_is_read();
    three_abilities_are_kept();
    bad_entry_skips_only_its_type();
    bare_stub_rows_are_dropped();
    replenish_row_without_a_team_type();
    non_blast_self_destruct_is_kept();
    self_destruct_stop_parameter();
    interdict_default_parameter();
    active_by_default_other_kind_note();
    self_destruct_default_parameter();
    zero_speed_multiplier_loads();
    large_speed_multiplier_loads();
    concentrate_fire_large_damage_loads();
    oversized_collision_loads_with_warning();
    long_projectile_lifetime_loads_leniently();
    unresolved_death_projectile_is_dropped();
    healing_negative_amount_with_percent();
    healing_automatic_modes();
    healing_linear_light_parameters();
    healing_two_way_light_parameters();
    jamming_parameters_load();
    all_death_projectiles_dropped();
    unresolved_retreat_explosion_is_dropped();
    oversized_projectile_damage_saturates();
    sub_frame_expiration_is_one_frame();
    marker_ability_source();
    armed_field();
}

} // namespace unit_tables_test_support
