#include "../support/env.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/data/xml.hpp"
#include "../support/temp_dir.hpp"
#include "../support/check.hpp"
#include "eawr/units/galactic_types.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace {
using eawr::sim::math::Fixed;
eawr::testing::Checker local_checker;
int& failures = local_checker.failures;
void expect(const bool value, const std::string_view message) {
    if (!value) local_checker.check_before_print(value, message, std::cerr, "FAIL: ");
}
void override_free_identity() {
    eawr::units::GalacticType unchanged;
    unchanged.name = "Unchanged"; unchanged.object_class = "SpaceUnit";
    eawr::units::GalacticTypeTable table; table.types.push_back(unchanged);
    // Independent v6 fixture digest: no space override was authored. Re-pinned for the
    // Piracy_Value_Credits field added to the identity (#b92e9cbcf, WGM-150): one more absent-optional byte.
    // Re-pinned again for Score_Cost_Credits (#12246, WBF-45): one more absent-optional byte, 304 to 305 encoded bytes.
    constexpr std::array<std::uint8_t, 32> baseline{
        0x9d, 0x6e, 0x0a, 0x6d, 0xdd, 0x25, 0x2f, 0x33,
        0xf1, 0xae, 0xd0, 0x85, 0x42, 0x36, 0xd4, 0x39,
        0xc9, 0x64, 0xe7, 0xa6, 0xe3, 0xba, 0x3a, 0x4f,
        0x6e, 0xcc, 0x0f, 0x18, 0x54, 0xa6, 0x6d, 0x23};
    const auto current = eawr::units::galactic_content_identity(table);
    if (current != baseline) {
        // The digest itself, two hex digits a byte (sha256_hex would hash it once more).
        std::cerr << "v6 fixture digest is now ";
        for (const auto byte : current) std::cerr << "0123456789abcdef"[byte >> 4] << "0123456789abcdef"[byte & 15];
        std::cerr << '\n';
    }
    expect(current == baseline, "WR-85 v6 content identity matches the reviewed fixture bytes");
    table.types.front().space_override_population_value = Fixed{};
    expect(eawr::units::galactic_content_identity(table) != current,
        "an explicit zero space override contributes to galactic identity");
}
void write(const std::filesystem::path& path, const std::string_view text) { std::ofstream out(path); out << text; }

void production_domain() {
    eawr::units::GalacticType renamed;
    renamed.name = "Mod_Orbital_Company";
    renamed.behavior = {"DUMMY_GROUND_COMPANY"};
    renamed.build_cost_credits = Fixed::from_integer(30).value();
    renamed.required_star_base_level = 1;
    renamed.always_spawn_in_orbit = true;
    expect(!eawr::units::built_on_ground(renamed), "renamed space-priced company selects the orbital build lane");
    renamed.required_ground_base_level = 1;
    expect(eawr::units::built_on_ground(renamed), "nonzero ground requirement wins even with a starbase requirement and orbit spawn");
    renamed.build_cost_credits = Fixed::from_raw(Fixed::scale - 1);
    expect(!eawr::units::built_on_ground(renamed), "lane uses authored cost at least one before location modifiers");
    renamed.build_cost_credits = Fixed::from_integer(1).value();
    renamed.required_ground_base_level = 0;
    renamed.behavior = {"dummy_ground_structure"};
    expect(eawr::units::built_on_ground(renamed), "ground structure role selects ground with zero required level");
    renamed.behavior = {"DUMMY_GROUND_BASE"};
    expect(!eawr::units::built_on_ground(renamed), "ground-base representation alone does not select the lane");
    renamed.build_cost_credits.reset();
    renamed.required_ground_base_level = 1;
    expect(!eawr::units::built_on_ground(renamed), "omitted cost does not select ground");
}

// #8161, WGEP-158: the original's type-load fixup: a buildable non-base type that authors 0 on
// both required levels reads ground level 1, so the build bar offers it on the ground tab; a named hero, a type without a
// cost and a ground structure keep what they author; both levels nonzero clears the starbase level.
void build_level_fixup() {
    const auto root = std::filesystem::temp_directory_path() /
        ("eawr-level-fixup-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root / "XML");
    struct Cleanup { std::filesystem::path path; ~Cleanup() { eawr::testing::remove_temp_directory(path); } } cleanup{root};
    write(root / "XML/GameObjectFiles.xml", "<Game_Object_Files><File>A.xml</File></Game_Object_Files>");
    write(root / "XML/HardpointDataFiles.xml", "<Hard_Point_Files/>");
    write(root / "XML/FactionFiles.xml", "<Faction_Files/>");
    write(root / "XML/CampaignFiles.xml", "<Campaign_Files/>");
    write(root / "XML/SFXEventFiles.xml", "<SFXEvent_Files/>");
    write(root / "XML/A.xml", R"xml(<Types>
      <GroundCompany Name="Zero_Company"><Behavior>DUMMY_GROUND_COMPANY</Behavior><Build_Cost_Credits>100</Build_Cost_Credits>
        <Required_Ground_Base_Level>0</Required_Ground_Base_Level><Required_Star_Base_Level>0</Required_Star_Base_Level></GroundCompany>
      <GroundCompany Name="Omitted_Company"><Behavior>DUMMY_GROUND_COMPANY</Behavior><Build_Cost_Credits>100</Build_Cost_Credits></GroundCompany>
      <GroundCompany Name="Named_Hero_Company"><Behavior>DUMMY_GROUND_COMPANY</Behavior><Is_Named_Hero>Yes</Is_Named_Hero><Build_Cost_Credits>100</Build_Cost_Credits></GroundCompany>
      <GroundCompany Name="Leveled_Parent"><Behavior>DUMMY_GROUND_COMPANY</Behavior><Build_Cost_Credits>100</Build_Cost_Credits><Required_Ground_Base_Level>2</Required_Ground_Base_Level></GroundCompany>
      <GroundCompany Name="Leveled_Child"><Variant_Of_Existing_Type>Leveled_Parent</Variant_Of_Existing_Type></GroundCompany>
      <GroundCompany Name="Omitted_Child"><Variant_Of_Existing_Type>Omitted_Company</Variant_Of_Existing_Type></GroundCompany>
      <GroundCompany Name="Hero_Variant"><Variant_Of_Existing_Type>Named_Hero_Company</Variant_Of_Existing_Type></GroundCompany>
      <GroundCompany Name="Free_Company"><Behavior>DUMMY_GROUND_COMPANY</Behavior><Build_Cost_Credits>0</Build_Cost_Credits></GroundCompany>
      <GroundCompany Name="Unbuildable_Company"><Behavior>DUMMY_GROUND_COMPANY</Behavior><Build_Cost_Credits>-1</Build_Cost_Credits></GroundCompany>
      <GroundCompany Name="Structure"><Behavior>DUMMY_GROUND_STRUCTURE</Behavior><Build_Cost_Credits>100</Build_Cost_Credits></GroundCompany>
      <GroundCompany Name="Starship"><Behavior>DUMMY_STARSHIP</Behavior><Build_Cost_Credits>100</Build_Cost_Credits><Required_Star_Base_Level>2</Required_Star_Base_Level></GroundCompany>
      <GroundCompany Name="Both_Levels"><Behavior>DUMMY_GROUND_COMPANY</Behavior><Build_Cost_Credits>100</Build_Cost_Credits>
        <Required_Ground_Base_Level>2</Required_Ground_Base_Level><Required_Star_Base_Level>3</Required_Star_Base_Level></GroundCompany>
    </Types>)xml");
    const std::array mounts{eawr::vfs::MountSpec{"test", root, "data", {}}};
    const auto filesystem = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(filesystem), "level fixup mounts");
    if (!filesystem) return;
    const auto loaded = eawr::data::load_catalog(filesystem.value(), eawr::data::Profile::foc);
    expect(static_cast<bool>(loaded), "level fixup loads");
    if (!loaded) return;
    namespace profile = eawr::core::load_profile;
    profile::Recording recording;
    profile::active = &recording;
    const auto table = eawr::units::galactic_type_table(loaded.value().catalog);
    static_cast<void>(eawr::units::galactic_economic_table(loaded.value().catalog));
    profile::active = nullptr;
    expect(recording.costs[static_cast<std::size_t>(profile::Phase::catalog_resolve)].calls > 0
        && recording.counters[static_cast<std::size_t>(profile::Counter::resolve_copies)] == 0,
        "#7368: the galactic type tables look objects up without copying them");
    const auto level = [&](const std::string_view name) -> const eawr::units::GalacticType* {
        const auto* type = table.find(name);
        expect(type != nullptr, name);
        return type;
    };
    if (const auto* type = level("Zero_Company")) {
        expect(type->required_ground_base_level == 1 && type->required_star_base_level.value_or(0) == 0,
            "a buildable company authoring 0 on both levels reads ground level 1");
        expect(eawr::units::built_on_ground(*type), "the promoted company is built on the ground tab");
    }
    if (const auto* type = level("Omitted_Company")) {
        expect(type->required_ground_base_level == 1, "omitted levels read as 0 on both, so ground level 1");
        expect(eawr::units::built_on_ground(*type), "the company with omitted levels is built on the ground tab");
    }
    if (const auto* type = level("Named_Hero_Company")) {
        expect(type->required_ground_base_level.value_or(0) == 0 && !eawr::units::built_on_ground(*type),
            "a named hero keeps its authored levels (the original's fixup skips it)");
    }
    if (const auto* type = level("Leveled_Child")) expect(type->required_ground_base_level == 2,
        "a variant with no level tag of its own inherits its parent's authored level and is not promoted");
    if (const auto* type = level("Omitted_Child")) expect(type->required_ground_base_level == 1 && eawr::units::built_on_ground(*type),
        "a variant whose whole chain authors no level reads ground level 1 (absent is 0)");
    if (const auto* type = level("Hero_Variant")) {
        expect(type->named_hero.value_or(false) && type->required_ground_base_level.value_or(0) == 0 && !eawr::units::built_on_ground(*type),
            "a variant of a named hero inherits the flag, so the fixup skips it as well");
    }
    if (const auto* type = level("Free_Company")) expect(type->required_ground_base_level.value_or(0) == 0, "a type without a cost is not promoted");
    if (const auto* type = level("Unbuildable_Company")) expect(type->required_ground_base_level == 1, "cost -1 is promoted like a positive cost");
    if (const auto* type = level("Structure")) expect(type->required_ground_base_level.value_or(0) == 0 && eawr::units::built_on_ground(*type),
        "a ground structure keeps level 0 and builds by its role");
    if (const auto* type = level("Starship")) expect(type->required_ground_base_level.value_or(0) == 0 && type->required_star_base_level == 2,
        "a type that authors a starbase level keeps it");
    if (const auto* type = level("Both_Levels")) expect(type->required_ground_base_level == 2 && type->required_star_base_level == 0,
        "both levels nonzero clears the starbase level");
}

// WTA-36 (#13359): Is_Hero reads the first company unit of every company class, then the first squadron unit, then the type.
void built_hero() {
    const auto root = std::filesystem::temp_directory_path() /
        ("eawr-built-hero-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root / "XML");
    struct Cleanup { std::filesystem::path path; ~Cleanup() { eawr::testing::remove_temp_directory(path); } } cleanup{root};
    write(root / "XML/GameObjectFiles.xml", "<Game_Object_Files><File>A.xml</File></Game_Object_Files>");
    write(root / "XML/HardpointDataFiles.xml", "<Hard_Point_Files/>");
    write(root / "XML/FactionFiles.xml", "<Faction_Files/>");
    write(root / "XML/CampaignFiles.xml", "<Campaign_Files/>");
    write(root / "XML/SFXEventFiles.xml", "<SFXEvent_Files/>");
    write(root / "XML/A.xml", R"xml(<Types>
      <GroundInfantry Name="Trooper"/>
      <GenericHeroUnit Name="Generic"><Is_Generic_Hero>Yes</Is_Generic_Hero></GenericHeroUnit>
      <GenericHeroUnit Name="Named"><Is_Named_Hero>Yes</Is_Named_Hero></GenericHeroUnit>
      <GenericHeroUnit Name="Named_Child"><Variant_Of_Existing_Type>Named</Variant_Of_Existing_Type></GenericHeroUnit>
      <SpaceUnit Name="Weapon"><Is_Special_Weapon_In_Space>Yes</Is_Special_Weapon_In_Space><Tech_Level>1</Tech_Level></SpaceUnit>
      <GroundCompany Name="Plain_Squad"><Company_Units>Trooper, Trooper</Company_Units><Tech_Level>1</Tech_Level></GroundCompany>
      <GroundCompany Name="Commander_Squad"><Variant_Of_Existing_Type>Plain_Squad</Variant_Of_Existing_Type><Company_Units>Named_Child, Trooper</Company_Units></GroundCompany>
      <GroundCompany Name="Commander_Copy"><Variant_Of_Existing_Type>Commander_Squad</Variant_Of_Existing_Type><Tech_Level>2</Tech_Level></GroundCompany>
      <GroundCompany Name="Named_Wrapper"><Is_Named_Hero>Yes</Is_Named_Hero><Company_Units>Named</Company_Units></GroundCompany>
      <GroundCompany Name="Named_Wrapper_Plain"><Variant_Of_Existing_Type>Named_Wrapper</Variant_Of_Existing_Type><Company_Units>Trooper, Named</Company_Units></GroundCompany>
      <GroundCompany Name="Generic_Squad"><Company_Units>Generic</Company_Units></GroundCompany>
      <GroundCompany Name="Weapon_Squad"><Company_Units>Weapon</Company_Units></GroundCompany>
      <GroundCompany Name="Gap_Squad"><Company_Units>Missing, Named</Company_Units></GroundCompany>
      <HeroCompany Name="Hero_Team"><Company_Units>Named</Company_Units></HeroCompany>
      <Squadron Name="Hero_Wing"><Squadron_Units>Named, Trooper</Squadron_Units></Squadron>
      <Squadron Name="Named_Wing"><Is_Named_Hero>Yes</Is_Named_Hero><Squadron_Units>Trooper</Squadron_Units></Squadron>
    </Types>)xml");
    const std::array mounts{eawr::vfs::MountSpec{"test", root, "data", {}}};
    const auto filesystem = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(filesystem), "built hero fixture mounts");
    if (!filesystem) return;
    const auto loaded = eawr::data::load_catalog(filesystem.value(), eawr::data::Profile::foc);
    expect(static_cast<bool>(loaded), "built hero fixture loads");
    if (!loaded) return;
    const auto table = eawr::units::galactic_type_table(loaded.value().catalog);
    for (const auto& [name, hero] : {std::pair{"Trooper", false}, std::pair{"Generic", false}, std::pair{"Named", true}, std::pair{"Weapon", true},
             std::pair{"Plain_Squad", false}, std::pair{"Commander_Squad", true}, std::pair{"Commander_Copy", true},
             std::pair{"Named_Wrapper", true}, std::pair{"Named_Wrapper_Plain", false}, std::pair{"Generic_Squad", false},
             std::pair{"Weapon_Squad", true}, std::pair{"Gap_Squad", true}, std::pair{"Hero_Team", true},
             std::pair{"Hero_Wing", true}, std::pair{"Named_Wing", false}}) {
        expect(table.find(name) != nullptr, std::string("built hero fixture type ") + name);
        expect(eawr::units::builds_hero(table, name) == hero, std::string("WTA-36 the built unit answers for ") + name);
    }
    expect(!eawr::units::builds_hero(table, "Nowhere"), "a type the table does not hold is no hero");
}

void member_timeline() {
    const auto root = std::filesystem::temp_directory_path() /
        ("eawr-member-timeline-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root / "XML");
    struct Cleanup { std::filesystem::path path; ~Cleanup() { eawr::testing::remove_temp_directory(path); } } cleanup{root};
    write(root / "XML/GameObjectFiles.xml", "<Game_Object_Files><File>A.xml</File><File>B.xml</File><File>C.xml</File></Game_Object_Files>");
    write(root / "XML/HardpointDataFiles.xml", "<Hard_Point_Files/>");
    write(root / "XML/FactionFiles.xml", "<Faction_Files/>");
    write(root / "XML/CampaignFiles.xml", "<Campaign_Files/>");
    write(root / "XML/SFXEventFiles.xml", "<SFXEvent_Files/>");
    write(root / "XML/A.xml", R"xml(<Types>
      <GroundUnit Name="Base"/>
      <GroundUnit Name="Early"><Variant_Of_Existing_Type>Base</Variant_Of_Existing_Type></GroundUnit>
      <GroundUnit Name="EarlyChain"><Variant_Of_Existing_Type>Early</Variant_Of_Existing_Type></GroundUnit>
      <GroundCompany Name="Marker"><Company_Units>Base Pending Replayed</Company_Units><Squadron_Units>base Pending Replayed</Squadron_Units></GroundCompany>
      <GroundUnit Name="Untouched"/>
    </Types>)xml");
    write(root / "XML/B.xml", R"xml(<Types>
      <GroundUnit Name="Late"><Variant_Of_Existing_Type>Pending</Variant_Of_Existing_Type></GroundUnit>
      <GroundUnit Name="Pending"><Variant_Of_Existing_Type>LaterBase</Variant_Of_Existing_Type></GroundUnit>
      <GroundUnit Name="Replayed"><Variant_Of_Existing_Type>Untouched</Variant_Of_Existing_Type></GroundUnit>
      <GroundUnit Name="LateFromBase"><Variant_Of_Existing_Type>Base</Variant_Of_Existing_Type></GroundUnit>
    </Types>)xml");
    write(root / "XML/C.xml", "<Types><GroundUnit Name=\"LaterBase\"/></Types>");
    const std::array mounts{eawr::vfs::MountSpec{"test", root, "data", {}}};
    const auto filesystem = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(filesystem), "member timeline mounts");
    if (!filesystem) return;
    const auto loaded = eawr::data::load_catalog(filesystem.value(), eawr::data::Profile::foc);
    expect(static_cast<bool>(loaded), "member timeline loads");
    if (!loaded) return;
    const auto& catalog = loaded.value().catalog;
    const auto check = [&](const std::string_view name, const bool ground, const bool squadron) {
        const auto value = catalog.member_flags(name);
        expect(value && value.value() == eawr::data::TypeMemberFlags{ground, squadron}, name);
    };
    check("Base", true, true);
    check("Early", false, false);
    check("EarlyChain", false, false);
    check("Late", true, true); // copied Pending's first-pass marks before its own overlay
    check("LateFromBase", true, true); // complete variant replayed with an incomplete sibling
    check("Pending", true, true); // copied false, then marked again by the next fix-up
    check("Replayed", true, true); // overwritten marks are re-applied each pass
    check("Marker", false, false); // owning a roster does not mark the containing type
    check("Untouched", false, false);
    expect(!catalog.member_flags("Missing"), "unknown member type refuses");
    const auto table = eawr::units::galactic_type_table(catalog);
    const auto* base = table.find("Base");
    expect(base && base->ground_company_member == true && base->squadron_member == true,
        "bare referenced member gets a typed galactic row");
    const std::array overrides{eawr::data::ValueOverride{"Marker", "Company_Units", {"Missing"}}};
    const auto invalid = eawr::data::with_overrides(catalog, overrides);
    expect(static_cast<bool>(invalid), "member perturbation overlay loads");
    if (invalid) {
        // EAWR recovery policy under RGC-154: an undefined roster member is skipped per slot and reported; the timeline stays
        // available, so every type keeps its flags and the owner is unchanged. The debug build's behaviour is undefined here.
        const auto value = invalid.value().member_flags("Base");
        expect(value && !value.value().ground_company_member && value.value().squadron_member,
            "an undefined roster member does not make the member timeline unavailable");
        const auto& notes = invalid.value().member_roster_notes();
        expect(notes.size() == 1 && notes[0].owner == "Marker" && notes[0].tag == "Company_Units" && notes[0].slot == 0
            && notes[0].name == "Missing", "the skipped slot is reported with owner, roster, slot and name");
        expect(catalog.member_roster_notes().empty(), "the override does not report into the shared load");
        const auto recovered = eawr::units::galactic_type_table(invalid.value());
        const auto* marker = recovered.find("Marker");
        expect(marker && marker->ground_company_member == false && marker->squadron_member == false,
            "the owner keeps real flags after a skipped slot");
        expect(std::any_of(recovered.issues.begin(), recovered.issues.end(), [](const auto& issue) {
            return issue.owner == "Marker" && issue.tag == "Company_Units" && issue.reason.find("slot 0") != std::string::npos
                && issue.reason.find("Missing") != std::string::npos; }), "the type table lists the skipped slot as an issue");
        const std::array more{eawr::data::ValueOverride{"Marker", "Company_Units", {"Base Ghost Pending"}}};
        const auto middle = eawr::data::with_overrides(catalog, more);
        expect(middle && middle.value().member_roster_notes().size() == 1 && middle.value().member_roster_notes()[0].slot == 1
            && middle.value().member_flags("Pending") && middle.value().member_flags("Pending").value().ground_company_member
            && middle.value().member_flags("Base").value().ground_company_member,
            "siblings of a skipped middle slot are still marked");
    }
    check("Base", true, true); // override does not mutate the shared load

    // RGC-180..187: a duplicate game-object name does not abort the member pass; the duplicate keeps its own slot. Roster
    // references resolve to the same entry catalog lookups answer (the first registered one, as the debug
    // build keeps it).
    write(root / "XML/GameObjectFiles.xml", "<Game_Object_Files><File>A.xml</File><File>Dup.xml</File></Game_Object_Files>");
    write(root / "XML/Dup.xml", R"xml(<Types>
      <GroundUnit Name="Twin"/>
      <GroundUnit Name="Twin"/>
      <GroundCompany Name="Holder"><Company_Units>Twin</Company_Units></GroundCompany>
      <GroundUnit Name="Selfie"><Variant_Of_Existing_Type>Selfie</Variant_Of_Existing_Type></GroundUnit>
      <GroundUnit Name="SelfieKid"><Variant_Of_Existing_Type>selfie</Variant_Of_Existing_Type></GroundUnit>
      <GroundUnit Name="Orphan"><Variant_Of_Existing_Type>Nowhere</Variant_Of_Existing_Type></GroundUnit>
    </Types>)xml");
    const auto duplicate_filesystem = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(duplicate_filesystem), "duplicate-name fixture mounts");
    if (duplicate_filesystem) {
        const auto duplicated = eawr::data::load_catalog(duplicate_filesystem.value(), eawr::data::Profile::foc);
        expect(duplicated && duplicated.value().catalog.member_flags("Base")
            && duplicated.value().catalog.member_flags("Twin") && duplicated.value().catalog.member_flags("Holder")
            && duplicated.value().catalog.member_flags("Selfie"),
            "a duplicate name and a variant naming itself as base keep the member timeline available for every type");
        // Pinned (#3741): the roster reference marks the entry that lookups answer, here the first registered duplicate.
        expect(duplicated && duplicated.value().catalog.member_flags("Twin")
            && duplicated.value().catalog.member_flags("Twin").value().ground_company_member,
            "a roster reference marks the duplicate that catalog lookups answer");
        std::vector<std::string> noted;
        if (duplicated) for (const auto& note : duplicated.value().notes)
            if (note.code == eawr::core::load_note_codes::incomplete_variant) noted.push_back(note.object);
        expect(noted == std::vector<std::string>{"Selfie", "SelfieKid"},
            "RGC-74: a type based on itself and its variant are noted; one with an absent base is not");
    }

    {
        // CGS-13: a variant whose base is absent keeps its own tags and never completes; that alone leaves the timeline available.
        const std::array missing{eawr::data::ValueOverride{"Early", "Variant_Of_Existing_Type", {"Missing"}}};
        const auto unresolved = eawr::data::with_overrides(catalog, missing);
        expect(unresolved && unresolved.value().member_flags("Base") && unresolved.value().member_flags("Early")
            && unresolved.value().member_flags("EarlyChain"), "a variant with an absent base does not make the member timeline unavailable");
        // #9998: a cyclic chain stays incomplete and registered, as in retail (RGC-74); it refuses nothing, every type keeps its flags.
        const std::array cycle{eawr::data::ValueOverride{"Base", "Variant_Of_Existing_Type", {"Early"}}};
        const auto cyclic = eawr::data::with_overrides(catalog, cycle);
        expect(cyclic && cyclic.value().member_flags("Base") && cyclic.value().member_flags("Marker")
            && cyclic.value().member_flags("Untouched") && cyclic.value().member_flags("Late")
            && cyclic.value().member_flags("Late").value().ground_company_member,
            "a cyclic base does not make the member timeline unavailable (#9998)");
    }

    std::string registry = "<Game_Object_Files>";
    for (int index = 0; index < 12; ++index) {
        const auto file = "Chain" + std::to_string(index) + ".xml";
        registry += "<File>" + file + "</File>";
        const auto link = index == 11 ? std::string{} : "<Variant_Of_Existing_Type>Type"
            + std::to_string(index + 1) + "</Variant_Of_Existing_Type>";
        write(root / "XML" / file, "<Types><GroundUnit Name=\"Type" + std::to_string(index) + "\">" + link + "</GroundUnit></Types>");
    }
    write(root / "XML/GameObjectFiles.xml", registry + "</Game_Object_Files>");
    const auto chain_filesystem = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(chain_filesystem), "long chain mounts");
    if (!chain_filesystem) return;
    const auto long_chain = eawr::data::load_catalog(chain_filesystem.value(), eawr::data::Profile::foc);
    // #9998: the ten-pass limit leaves Type0 incomplete (it stays registered with its own state, RGC-74); it refuses neither
    // Type0 nor any other type, and one EAWR-LOAD-0007 note names the incomplete variant and its file.
    expect(long_chain && long_chain.value().catalog.member_flags("Type0") && long_chain.value().catalog.member_flags("Type11")
        && long_chain.value().catalog.member_flags("Type5"), "an incomplete ten-pass chain refuses no type's member flags");
    if (long_chain) {
        std::size_t incomplete_notes = 0; bool names_type0 = false;
        for (const auto& note : long_chain.value().notes) {
            if (note.code != eawr::core::load_note_codes::incomplete_variant) continue;
            ++incomplete_notes; names_type0 = names_type0 || (note.object == "Type0" && note.file.find("chain0.xml") != std::string::npos);
        }
        expect(incomplete_notes >= 1 && names_type0, "an incomplete ten-pass variant is noted once with its type and file");
        const auto type0 = long_chain.value().catalog.member_flags("Type0");
        expect(type0 && type0.value() == eawr::data::TypeMemberFlags{false, false},
            "an incomplete variant keeps the retail initial false bits");
        // Pass zero completes Type11 and Type10's file comes before it, so each later pass completes one more type.
        const auto chain_of = [&](const char* id) {
            const auto resolved = long_chain.value().catalog.resolve(id);
            return resolved ? resolved.value().chain.size() : std::size_t{0};
        };
        expect(chain_of("Type0") == 1 && chain_of("Type1") == 1 && chain_of("Type2") == 10 && chain_of("Type11") == 1,
            "a type the ten passes leave incomplete resolves with its own tags, one below the limit with its bases");
    }

    // #9998 (Soafe 'A Galaxy at War'): stray root-level elements with no Name sit in a game-object file. They are left out with
    // one EAWR-LOAD-0006 note each (file and line); no type loses its flags and a roster still marks its members.
    write(root / "XML/GameObjectFiles.xml", "<Game_Object_Files><File>A.xml</File><File>Stray.xml</File></Game_Object_Files>");
    write(root / "XML/Stray.xml", R"xml(<Types>
      <GroundUnit Name="StrayOwner"><Company_Units>Base</Company_Units></GroundUnit>
      <Abilities SubObjectList="Yes"><Energy_Weapon_Attack_Ability Name="Stray_Ability"/></Abilities>
      <Tech_Level>1</Tech_Level>
      <GroundUnit Name="AfterStray"><Variant_Of_Existing_Type>Base</Variant_Of_Existing_Type></GroundUnit>
    </Types>)xml");
    const auto stray_filesystem = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(stray_filesystem), "nameless-element fixture mounts");
    if (!stray_filesystem) return;
    const auto stray = eawr::data::load_catalog(stray_filesystem.value(), eawr::data::Profile::foc);
    expect(static_cast<bool>(stray), "a file with nameless top-level elements loads");
    if (!stray) return;
    for (const auto* name : {"Base", "Early", "EarlyChain", "Marker", "Untouched", "StrayOwner", "AfterStray"})
        expect(static_cast<bool>(stray.value().catalog.member_flags(name)), std::string("a nameless element does not refuse ") + name);
    expect(stray.value().catalog.member_flags("Base") && stray.value().catalog.member_flags("Base").value() == eawr::data::TypeMemberFlags{true, true},
        "a nameless element leaves the roster marks of the other types intact");
    // AfterStray is complete at creation and copies Base before the pass-0 roster marks (WGA-364: copy-time state); nothing replays
    // its file, so it keeps the false bits, exactly as it would without the nameless elements.
    expect(stray.value().catalog.member_flags("AfterStray")
        && stray.value().catalog.member_flags("AfterStray").value() == eawr::data::TypeMemberFlags{false, false},
        "a variant after a nameless element copies its base at creation, as without the element");
    {
        std::size_t nameless_notes = 0; bool names_path = false;
        for (const auto& note : stray.value().notes) {
            if (note.code != eawr::core::load_note_codes::nameless_object) continue;
            ++nameless_notes; names_path = names_path || (note.file.find("stray.xml") != std::string::npos && note.line && *note.line > 1);
        }
        expect(nameless_notes >= 1 && names_path, "each nameless element is noted with its file and line (EAWR-LOAD-0006)");
        const auto table = eawr::units::galactic_type_table(stray.value().catalog);
        const auto* base = table.find("Base");
        expect(base && base->ground_company_member == true && base->squadron_member == true,
            "the type table still carries the roster marks");
        bool every_type_flagged = !table.types.empty();
        for (const auto& type : table.types)
            every_type_flagged = every_type_flagged && type.ground_company_member.has_value() && type.squadron_member.has_value();
        expect(every_type_flagged, "every type of the table carries both member flags (true or false), none is left absent");
    }
}

// A cross-layer override: the base layer defines Shared, a stronger layer redefines it in another file that its registry
// lists after the base file. The stronger layer's roster drives the member flags, never the base layer's.
void member_timeline_cross_layer() {
    const auto stamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    const auto base_root = std::filesystem::temp_directory_path() / ("eawr-member-base-" + stamp);
    const auto mod_root = std::filesystem::temp_directory_path() / ("eawr-member-mod-" + stamp);
    std::filesystem::create_directories(base_root / "XML");
    std::filesystem::create_directories(mod_root / "XML");
    struct Cleanup { std::filesystem::path a, b; ~Cleanup() { eawr::testing::remove_temp_directory(a); eawr::testing::remove_temp_directory(b); } }
        cleanup{base_root, mod_root};
    write(base_root / "XML/GameObjectFiles.xml", "<Game_Object_Files><File>Objects.xml</File></Game_Object_Files>");
    write(base_root / "XML/HardpointDataFiles.xml", "<Hard_Point_Files/>");
    write(base_root / "XML/FactionFiles.xml", "<Faction_Files/>");
    write(base_root / "XML/CampaignFiles.xml", "<Campaign_Files/>");
    write(base_root / "XML/SFXEventFiles.xml", "<SFXEvent_Files/>");
    write(base_root / "XML/Objects.xml", R"xml(<Types>
      <GroundUnit Name="OnlyBase"/>
      <GroundUnit Name="OnlyTop"/>
      <GroundCompany Name="Shared"><Company_Units>OnlyBase</Company_Units></GroundCompany>
    </Types>)xml");
    write(mod_root / "XML/GameObjectFiles.xml", "<Game_Object_Files><File>Objects.xml</File><File>Override.xml</File></Game_Object_Files>");
    write(mod_root / "XML/Override.xml", R"xml(<Types>
      <GroundCompany Name="Shared"><Company_Units>OnlyTop</Company_Units></GroundCompany>
    </Types>)xml");
    // Mounts are supplied highest-precedence first.
    const std::array mounts{eawr::vfs::MountSpec{"mod", mod_root, "data", {}}, eawr::vfs::MountSpec{"base", base_root, "data", {}}};
    const auto filesystem = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(filesystem), "cross-layer fixture mounts");
    if (!filesystem) return;
    const auto loaded = eawr::data::load_catalog(filesystem.value(), eawr::data::Profile::foc);
    expect(static_cast<bool>(loaded), "cross-layer fixture loads");
    if (!loaded) return;
    const auto& catalog = loaded.value().catalog;
    const auto top = catalog.member_flags("OnlyTop");
    const auto bottom = catalog.member_flags("OnlyBase");
    expect(top && top.value().ground_company_member && bottom && !bottom.value().ground_company_member,
        "a stronger layer's redefinition decides the member flags, not the base layer's");
}

void retail_numeric_families() {
    const auto root = std::filesystem::temp_directory_path() /
        ("eawr-retail-gc-numbers-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root / "XML");
    struct Cleanup { std::filesystem::path path; ~Cleanup() { eawr::testing::remove_temp_directory(path); } } cleanup{root};
    write(root / "XML/GameObjectFiles.xml", "<Game_Object_Files><File>Objects.xml</File></Game_Object_Files>");
    write(root / "XML/HardpointDataFiles.xml", "<Hard_Point_Files/>");
    write(root / "XML/FactionFiles.xml", "<Faction_Files/>");
    write(root / "XML/CampaignFiles.xml", "<Campaign_Files/>");
    write(root / "XML/SFXEventFiles.xml", "<SFXEvent_Files/>");
    write(root / "XML/Objects.xml", R"xml(<Types>
      <SpaceUnit Name="Fraction"><Hyperspace_Speed>-1.25tail</Hyperspace_Speed><Build_Cost_Credits>-2.9</Build_Cost_Credits><Build_Time_Seconds>2.9</Build_Time_Seconds></SpaceUnit>
      <SpaceUnit Name="Negative"><Hyperspace_Speed>-2</Hyperspace_Speed><Build_Cost_Credits>-1</Build_Cost_Credits><Build_Time_Seconds>-1</Build_Time_Seconds></SpaceUnit>
      <SpaceUnit Name="Text"><Hyperspace_Speed>nonsense</Hyperspace_Speed><Build_Cost_Credits>text</Build_Cost_Credits><Build_Time_Seconds>text</Build_Time_Seconds></SpaceUnit>
      <SpaceUnit Name="Overflow"><Hyperspace_Speed>1e99</Hyperspace_Speed><Build_Cost_Credits>9999999999999999999999</Build_Cost_Credits><Build_Time_Seconds>-99999999999999999</Build_Time_Seconds></SpaceUnit>
      <SpaceUnit Name="Empty"><Variant_Of_Existing_Type>Negative</Variant_Of_Existing_Type><Build_Cost_Credits/><Build_Time_Seconds>TBD</Build_Time_Seconds></SpaceUnit>
    </Types>)xml");
    const std::array mounts{eawr::vfs::MountSpec{"test", root, "data", {}}};
    const auto filesystem = eawr::vfs::Vfs::mount(mounts).value();
    const auto catalog = eawr::data::load_catalog(filesystem, eawr::data::Profile::foc).value();
    const auto table = eawr::units::galactic_type_table(catalog.catalog);
    const auto fraction = eawr::units::resolve_initial_galactic_type(table, "Fraction").value();
    const auto negative = eawr::units::resolve_initial_galactic_type(table, "Negative").value();
    const auto text = eawr::units::resolve_initial_galactic_type(table, "Text").value();
    const auto overflow = eawr::units::resolve_initial_galactic_type(table, "Overflow").value();
    const auto empty = eawr::units::resolve_initial_galactic_type(table, "Empty").value();
    expect(fraction.hyperspace_speed == Fixed::from_ratio(-5, 4).value()
        && fraction.build_cost_credits == Fixed::from_integer(-2).value()
        && fraction.build_time_seconds == Fixed::from_integer(2).value(), "float fractions retained; integer price/time stop at decimal point");
    expect(negative.hyperspace_speed == Fixed::from_integer(-2).value()
        && negative.build_cost_credits == Fixed::from_integer(-1).value()
        && negative.build_time_seconds == Fixed::from_integer(4294967295LL).value(), "negative sign retained or unsigned-reinterpreted by parser kind");
    expect(text.hyperspace_speed == Fixed{} && text.build_cost_credits == Fixed{} && text.build_time_seconds == Fixed{}, "text is numeric zero, never a missing-value load error");
    expect(overflow.hyperspace_speed == Fixed::from_raw(std::numeric_limits<std::int64_t>::max())
        && overflow.build_cost_credits == Fixed::from_integer(2147483647).value()
        && overflow.build_time_seconds == Fixed::from_integer(2147483648LL).value(), "integer overflow saturates before unsigned reinterpretation; float overflow uses representable endpoint");
    expect(empty.build_cost_credits == negative.build_cost_credits && empty.build_time_seconds == negative.build_time_seconds,
        "empty and TBD keep inherited values");
}

// Every field of a table, issues and provenance included (galactic_content_identity leaves some out on purpose).
std::string every_field(const eawr::units::GalacticTypeTable& table) {
    std::string out;
    const auto text = [&](const std::string_view value) { out += std::to_string(value.size()); out += ':'; out += value; };
    const auto whole = [&](const auto value) { text(std::to_string(value)); };
    const auto maybe = [&](const auto& value) {
        if (!value) { out += '-'; return; }
        if constexpr (std::is_same_v<std::decay_t<decltype(*value)>, Fixed>) whole(value->raw());
        else whole(static_cast<std::int64_t>(*value));
    };
    const auto list = [&](const std::vector<std::string>& values) { whole(values.size()); for (const auto& value : values) text(value); };
    whole(table.types.size());
    for (const auto& t : table.types) {
        text(t.name); text(t.object_class); text(t.file); whole(t.line);
        for (const auto* value : {&t.hyperspace_speed, &t.population_value, &t.space_override_population_value, &t.political_control,
                 &t.cheap_bribe_cost, &t.expensive_bribe_cost, &t.build_cost_credits, &t.piracy_value_credits, &t.build_time_seconds,
                 &t.maintenance_cost, &t.ai_combat_power}) maybe(*value);
        for (const auto* value : {&t.squadron_capacity, &t.tech_level, &t.required_ground_base_level, &t.required_star_base_level,
                 &t.base_level, &t.additional_population_capacity, &t.build_limit_current_per_player, &t.build_limit_lifetime_per_player,
                 &t.build_advances_tech_level}) maybe(*value);
        for (const auto* value : {&t.can_hyperspace_without_ability, &t.hyperspace_capable, &t.always_spawn_in_orbit,
                 &t.build_initially_locked, &t.build_requires_initial_placement, &t.build_time_reduced_by_multiple_factories,
                 &t.ground_company_member, &t.squadron_member, &t.named_hero, &t.superweapon_killer, &t.stealth_company,
                 &t.can_participate_in_space, &t.stays_in_transport, &t.generic_hero, &t.special_weapon_in_space}) maybe(*value);
        for (const auto* value : {&t.next_level_base, &t.political_faction, &t.required_special_structures, &t.company_transport,
                 &t.additional_creation_type, &t.unique_space_unit, &t.unique_ground_unit, &t.land_bomber_type, &t.sellable}) text(*value);
        for (const auto* value : {&t.required_orbiting_units, &t.required_planets, &t.affiliation, &t.squadron_units, &t.company_units,
                 &t.category_mask, &t.behavior, &t.space_behavior, &t.land_behavior, &t.galactic_behavior}) list(*value);
        for (const auto& row : t.starting_spawned_units) { whole(row.size()); for (const auto& spawn : row) { text(spawn.type); whole(spawn.count); } }
        whole(t.strength_bonuses.size());
        for (const auto& bonus : t.strength_bonuses) {
            list(bonus.categories); maybe(bonus.health); maybe(bonus.damage); maybe(bonus.enhancement); whole(int{bonus.defense});
        }
        whole(t.initial_stealth.size());
        for (const auto& stealth : t.initial_stealth) { maybe(stealth.initially_enabled); text(stealth.activation_style); maybe(stealth.evade_chance); }
        whole(t.control_abilities.size());
        for (const auto& ability : t.control_abilities) {
            text(ability.name); whole(int{ability.protection}); maybe(ability.initially_enabled); text(ability.activation_style);
            maybe(ability.multiplier); maybe(ability.category);
        }
    }
    whole(table.issues.size());
    for (const auto& issue : table.issues) {
        whole(static_cast<int>(issue.kind)); text(issue.file); whole(issue.line); text(issue.owner); text(issue.tag); text(issue.value); text(issue.reason);
    }
    return out;
}

// The four askers of a campaign start: the roster (every type but planets, plus the campaign's names), the AI content and the
// object scripts (planets too), and the start owners (a few names only). Each gets the table an own read gives, first and again.
void kept_rows_equal_an_own_read(const eawr::data::Catalog& catalog, const std::vector<std::string>& names) {
    struct Ask { bool planets; bool named; bool only; const char* who; };
    for (int round = 0; round < 2; ++round)
        for (const auto& ask : {Ask{false, true, true, "start owners"}, Ask{false, true, false, "campaign roster"},
                 Ask{true, false, false, "AI content and object scripts"}, Ask{false, false, false, "lobby"}}) {
            const auto wanted = ask.named ? std::span<const std::string>(names) : std::span<const std::string>{};
            const auto kept = eawr::units::galactic_type_table(catalog, ask.planets, wanted, ask.only);
            const auto own = eawr::units::read_galactic_type_table(catalog, ask.planets, wanted, ask.only);
            expect(!own.types.empty() && every_field(kept) == every_field(own), std::string("kept type rows give the own table: ") + ask.who);
            expect(own.types.empty() || kept.find(own.types.back().name) == &kept.types.back(), "a kept table indexes its own rows");
        }
}

void synthetic() {
    const auto root = std::filesystem::temp_directory_path() /
        ("eawr-gc-types-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root / "XML");
    struct Cleanup { std::filesystem::path path; ~Cleanup() { eawr::testing::remove_temp_directory(path); } } cleanup{root};
    write(root / "XML/GameObjectFiles.xml", "<Game_Object_Files><File>Objects.xml</File></Game_Object_Files>");
    write(root / "XML/HardpointDataFiles.xml", "<Hard_Point_Files/>");
    write(root / "XML/FactionFiles.xml", "<Faction_Files><File>Factions.xml</File></Faction_Files>");
    write(root / "XML/CampaignFiles.xml", "<Campaign_Files/>");
    write(root / "XML/SFXEventFiles.xml", "<SFXEvent_Files/>");
    write(root / "XML/Factions.xml", "<FactionList><Faction Name=\"Custom_Side\"><Is_Playable>Yes</Is_Playable></Faction></FactionList>");
    write(root / "XML/Objects.xml", R"xml(<GameObjectData>
      <SpaceUnit Name="Carrier"><Is_Stealth_Company>Yes</Is_Stealth_Company><Can_Hyperspace_Without_Activating_Ability>True</Can_Hyperspace_Without_Activating_Ability><Hyperspace_Speed>1.5f</Hyperspace_Speed><Population_Value>2.5</Population_Value><Space_Override_Population_Value>3</Space_Override_Population_Value>
        <Hyperspace>Yes</Hyperspace><Always_Spawn_In_Orbit>Yes</Always_Spawn_In_Orbit><Create_Additional_Object>Variant</Create_Additional_Object>
        <Stay_In_Transport_During_Ground_Battle>Yes</Stay_In_Transport_During_Ground_Battle>
        <Squadron_Capacity>4</Squadron_Capacity><Political_Control>1</Political_Control><Cheap_Bribe_Cost>50</Cheap_Bribe_Cost>
        <Expensive_Bribe_Cost>150</Expensive_Bribe_Cost><Build_Cost_Credits>500</Build_Cost_Credits><Build_Time_Seconds>30</Build_Time_Seconds>
        <Build_Initially_Locked>Yep</Build_Initially_Locked><Required_Ground_Base_Level>2</Required_Ground_Base_Level>
        <Required_Special_Structures>Factory | Research</Required_Special_Structures><Affiliation>Custom_Side</Affiliation>
        <Abilities><Galactic_Stealth_Ability Name="Initial"><Activation_Style>Galactic_Automatic</Activation_Style></Galactic_Stealth_Ability>
          <Political_Control_Protection_Ability Name="Mod_Shield"/>
          <Political_Transition_Bonus_Ability Name="Mod_Rate"><Time_Reduction_Percentage>0.375</Time_Reduction_Percentage><Stacking_Category>4</Stacking_Category></Political_Transition_Bonus_Ability>
        </Abilities></SpaceUnit>
      <SpaceUnit Name="Variant"><Variant_Of_Existing_Type>Carrier</Variant_Of_Existing_Type><Hyperspace_Speed>TBD</Hyperspace_Speed>
        <Hyperspace>No</Hyperspace>
        <Stay_In_Transport_During_Ground_Battle>No</Stay_In_Transport_During_Ground_Battle>
        <Build_Cost_Credits>600</Build_Cost_Credits><Build_Initially_Locked>nope</Build_Initially_Locked></SpaceUnit>
      <Squadron Name="Flight"><Company_Transport_Unit>Variant</Company_Transport_Unit><Squadron_Units>Carrier</Squadron_Units><Squadron_Units>Variant</Squadron_Units></Squadron>
      <Squadron Name="Extra_Flight"><Variant_Of_Existing_Type>Flight</Variant_Of_Existing_Type><Squadron_Units>Carrier</Squadron_Units></Squadron>
      <Squadron Name="Explicit_No"><Hyperspace>No</Hyperspace><Squadron_Units>Variant Carrier</Squadron_Units></Squadron>
      <Squadron Name="Explicit_Yes"><Hyperspace>Yes</Hyperspace><Squadron_Units>Carrier Variant</Squadron_Units></Squadron>
      <GroundCompany Name="Company"><Behavior>DUMMY_GROUND_COMPANY</Behavior><Company_Units>Carrier Variant</Company_Units><Population_Value>1</Population_Value><Build_Cost_Credits>30</Build_Cost_Credits><Required_Star_Base_Level>1</Required_Star_Base_Level><Build_Tab_Heroes>Yes</Build_Tab_Heroes></GroundCompany>
      <GroundCompany Name="Renamed_Orbital_Team"><Variant_Of_Existing_Type>Company</Variant_Of_Existing_Type><Build_Tab_Space_Units>Yes</Build_Tab_Space_Units></GroundCompany>
      <StarBase Name="Base"><Base_Level>2</Base_Level><Next_Level_Base>Missing_Base</Next_Level_Base><Additional_Population_Capacity>10</Additional_Population_Capacity></StarBase>
      <SpaceUnit Name="Bad"><Build_Cost_Credits>lots</Build_Cost_Credits><Squadron_Capacity>2.5</Squadron_Capacity><Bogus_GC_Tag>1</Bogus_GC_Tag></SpaceUnit>
      <UpgradeObject Name="Tech2"><Build_Advances_Tech_Level>2</Build_Advances_Tech_Level></UpgradeObject>
      <UpgradeObject Name="Tech3"><Build_Advances_Tech_Level>3</Build_Advances_Tech_Level></UpgradeObject>
      <UpgradeObject Name="Tech4"><Build_Advances_Tech_Level>4</Build_Advances_Tech_Level></UpgradeObject>
      <UpgradeObject Name="Tech5"><Build_Advances_Tech_Level>5</Build_Advances_Tech_Level></UpgradeObject>
      <UpgradeObject Name="BadTech"><Build_Advances_Tech_Level>unknown</Build_Advances_Tech_Level></UpgradeObject>
      <UpgradeObject Name="NegativeTech"><Build_Advances_Tech_Level>-1</Build_Advances_Tech_Level></UpgradeObject>
      <UpgradeObject Name="MaxTech"><Build_Advances_Tech_Level>2147483647</Build_Advances_Tech_Level></UpgradeObject>
      <UpgradeObject Name="OverflowTech"><Build_Advances_Tech_Level>2147483648</Build_Advances_Tech_Level></UpgradeObject>
      <Planet Name="Planet"><Population_Value>20</Population_Value></Planet>
      <Projectile Name="Shot"><Max_Speed>10</Max_Speed></Projectile>
    </GameObjectData>)xml");
    const std::array mounts{eawr::vfs::MountSpec{"test", root, "data", {}}};
    const auto filesystem = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(filesystem), "mount synthetic GC types");
    if (!filesystem) return;
    const auto catalog = eawr::data::load_catalog(filesystem.value(), eawr::data::Profile::foc);
    expect(static_cast<bool>(catalog), "load synthetic GC catalog");
    if (!catalog) return;
    for (const auto& [text, expected] : std::array<std::pair<std::string_view, std::int32_t>, 6>{{
            {"2.9", 2}, {"-2.9", -2}, {"text", 0}, {"1e3", 1},
            {"9999999999999999999999", 2147483647}, {"-9999999999999999999999", -2147483647 - 1}}}) {
        const std::array overrides{
            eawr::data::ValueOverride{"Carrier", "Tech_Level", {std::string(text)}},
            eawr::data::ValueOverride{"Carrier", "Additional_Population_Capacity", {std::string(text)}},
            eawr::data::ValueOverride{"Carrier", "Squadron_Capacity", {std::string(text)}},
            eawr::data::ValueOverride{"Carrier", "Build_Advances_Tech_Level", {std::string(text)}},
            eawr::data::ValueOverride{"Carrier", "Starting_Spawned_Units_Tech_0", {"Variant, " + std::string(text == "text" ? "TBD" : text)}}};
        const auto changed = eawr::data::with_overrides(catalog.value().catalog, overrides);
        expect(static_cast<bool>(changed), "numeric object overlay loads");
        if (!changed) continue;
        const auto parsed = eawr::units::galactic_type_table(changed.value());
        const auto* numeric = parsed.find("Carrier");
        expect(numeric && numeric->tech_level == expected && numeric->additional_population_capacity == expected,
            "LSA-04 signed counts truncate, saturate and accept text");
        expect(numeric && numeric->squadron_capacity == static_cast<std::uint32_t>(expected)
            && numeric->build_advances_tech_level == static_cast<std::uint32_t>(expected),
            "LSA-07/08 atoi result is reinterpreted as uint32");
        expect(numeric && numeric->starting_spawned_units[0].size() == 1
            && numeric->starting_spawned_units[0][0].count == expected, "LSA-05 spawned pair uses atoi");
        expect(static_cast<bool>(eawr::units::resolve_initial_galactic_type(parsed, "Carrier")),
            "numeric authoring survives original-type resolution");
    }
    // Names in another case, one no table tracks (Shot) and one that does not exist.
    kept_rows_equal_an_own_read(catalog.value().catalog, {"carrier", "Flight", "Company", "SHOT", "Absent"});
    const auto table = eawr::units::galactic_type_table(catalog.value().catalog);
    expect(table.types.size() == 18 && !table.find("Planet") && !table.find("Shot"), "GC types exclude planets and unrelated projectiles");
    for (const auto name : {"Company", "Renamed_Orbital_Team"}) {
        const auto* team = table.find(name);
        expect(team && !eawr::units::built_on_ground(*team), "hero and space category companies inherit an orbital production lane");
    }
    for (std::int64_t target = 2; target <= 5; ++target) {
        const auto* technology = table.find("Tech" + std::to_string(target));
        expect(technology && technology->build_advances_tech_level == target,
            "WGEP-42 technology target 2-5 is numeric rather than Boolean");
    }
    expect(eawr::units::resolve_initial_galactic_type(table, "BadTech")
        && eawr::units::resolve_initial_galactic_type(table, "NegativeTech")
        && table.find("BadTech")->build_advances_tech_level == 0
        && table.find("NegativeTech")->build_advances_tech_level == 4294967295LL,
        "LSA-08 text becomes zero and negative technology targets retain unsigned bits");
    expect(eawr::units::resolve_initial_galactic_type(table, "MaxTech")
        && eawr::units::resolve_initial_galactic_type(table, "OverflowTech")
        && table.find("OverflowTech")->build_advances_tech_level == 2147483647,
        "LSA-P1 overflow saturates before unsigned interpretation");
    {
        // A type's bad values refuse it whether its rows were there when the name index was built or were added later.
        eawr::units::GalacticTypeTable manual;
        for (const auto* name : {"Early", "Late", "Clean"}) manual.types.emplace_back().name = name;
        const auto bad = [&](const char* owner) {
            manual.issues.push_back({eawr::data::galactic::IssueKind::bad_value, "x.xml", 1, owner, "Build_Cost_Credits", {}, "bad"});
        };
        bad("EARLY");
        manual.rebuild_name_index();
        bad("Late");
        expect(!eawr::units::resolve_initial_galactic_type(manual, "Early")
            && !eawr::units::resolve_initial_galactic_type(manual, "late")
            && eawr::units::resolve_initial_galactic_type(manual, "Clean"),
            "a bad value refuses its owner only, before and after the index was built");
    }
    const auto* carrier = table.find("carrier");
    const auto* variant = table.find("Variant");
    expect(carrier && variant && carrier->control_abilities.size() == 2 && variant->control_abilities.size() == 2
        && carrier->control_abilities[0].name == "Mod_Shield" && carrier->control_abilities[0].protection
        && carrier->control_abilities[0].initially_enabled == true
        && carrier->control_abilities[0].activation_style == "Galactic_Automatic"
        && carrier->control_abilities[1].multiplier == Fixed::from_ratio(3, 8).value()
        && carrier->control_abilities[1].category == 4,
        "renamed nonhero control abilities retain authored values, constructor defaults and variant inheritance");
    expect(carrier && variant && carrier->space_override_population_value == Fixed::from_integer(3).value()
        && variant->space_override_population_value == carrier->space_override_population_value
        && eawr::units::population_in_space(variant->population_value, variant->space_override_population_value) == Fixed::from_integer(3).value(),
        "space population override inherits without changing the galactic base population");
    for (const auto& value : {std::string{"0"}, std::string{"-1"}}) {
        const std::array changes{eawr::data::ValueOverride{"Variant", "Space_Override_Population_Value", {value}}};
        const auto changed = eawr::data::with_overrides(catalog.value().catalog, changes);
        expect(static_cast<bool>(changed), "space population variant override applies");
        if (!changed) continue;
        const auto changed_types = eawr::units::galactic_type_table(changed.value());
        const auto* changed_variant = changed_types.find("Variant");
        const auto expected = value == "0" ? Fixed{} : Fixed::from_decimal("2.5").value();
        expect(changed_variant && eawr::units::population_in_space(changed_variant->population_value,
            changed_variant->space_override_population_value) == expected,
            "zero space override clears population; negative space override falls back to base");
        expect(eawr::units::galactic_content_identity(changed_types) != eawr::units::galactic_content_identity(table),
            "space population override is retained by galactic content identity");
    }
    expect(carrier && variant && carrier->stays_in_transport == true && variant->stays_in_transport == false,
        "current transport-stay authoring inherits and supports explicit override");
    expect(carrier && carrier->hyperspace_speed == Fixed::from_decimal("1.5").value()
        && carrier->population_value == Fixed::from_decimal("2.5").value() && carrier->squadron_capacity == 4
        && carrier->cheap_bribe_cost == Fixed::from_decimal("50").value() && carrier->build_initially_locked == true,
        "movement/population/bribe fields and retail first-letter boolean");
    expect(carrier && variant && variant->hyperspace_speed == carrier->hyperspace_speed && variant->squadron_capacity == 4
        && variant->build_cost_credits == Fixed::from_decimal("600").value() && variant->build_initially_locked == false,
        "variant inheritance, placeholder no-op and explicit overrides");
    expect(carrier && variant && carrier->can_hyperspace_without_ability == true && variant->can_hyperspace_without_ability == true,
        "WGM-83 original-type flag loads and inherits");
    const auto* flight = table.find("Extra_Flight");
    expect(table.find("Flight") && table.find("Flight")->hyperspace_capable == false
        && flight && flight->hyperspace_capable == true,
        "WR-85 omitted squadron capability follows the last craft after variant composition replacement");
    expect(table.find("Explicit_No") && table.find("Explicit_No")->hyperspace_capable == true
        && table.find("Explicit_Yes") && table.find("Explicit_Yes")->hyperspace_capable == false,
        "WR-85 the last craft replaces both explicit squadron flag values, rather than any/all/first craft");
    expect(carrier && variant && carrier->initial_stealth.size() == 1 && variant->initial_stealth.size() == 1
        && !variant->initial_stealth[0].initially_enabled
        && variant->initial_stealth[0].activation_style == "Galactic_Automatic",
        "initial stealth authoring inherits while constructor defaults remain a consumer decision");
    expect(carrier && variant && carrier->hyperspace_capable == true && variant->hyperspace_capable == false
        && variant->always_spawn_in_orbit == true && variant->additional_creation_type == "Variant",
        "starting-force flags and additional creation inherit with explicit false taking precedence");
    eawr::units::GalacticType omitted; omitted.name = "Omitted";
    auto defaults_table = table; defaults_table.types.push_back(omitted);
    const auto defaults = eawr::units::resolve_initial_galactic_type(defaults_table, "Omitted");
    expect(defaults && defaults.value().hyperspace_speed == Fixed{} && defaults.value().political_control == Fixed{}
        && defaults.value().squadron_capacity == 0 && defaults.value().hyperspace_capable == false
        && defaults.value().always_spawn_in_orbit == false, "WGS-92 shared omission defaults");
    {
        // WGA-507: a squadron type resolves to the slowest hyperspace speed among its member craft, whatever it authors itself.
        const auto craft = [](const char* name, std::optional<Fixed> speed) {
            eawr::units::GalacticType type; type.name = name; type.hyperspace_speed = speed; return type;
        };
        auto squadron_table = table;
        squadron_table.types.push_back(craft("Fast_Craft", Fixed::from_decimal("0.75").value()));
        squadron_table.types.push_back(craft("Slow_Craft", Fixed::from_decimal("0.5").value()));
        squadron_table.types.push_back(craft("Unspeeded_Craft", std::nullopt));
        const auto add_squadron = [&](const char* name, std::optional<Fixed> own, std::vector<std::string> members) {
            auto squadron = craft(name, own); squadron.squadron_units = std::move(members); squadron_table.types.push_back(squadron);
        };
        add_squadron("Squadron_No_Speed", std::nullopt, {"Fast_Craft", "Slow_Craft"});
        add_squadron("Squadron_Own_Speed", Fixed::from_decimal("2").value(), {"Fast_Craft", "Slow_Craft"});
        add_squadron("Squadron_Gaps", std::nullopt, {"Missing_Craft", "Unspeeded_Craft", "Fast_Craft"});
        add_squadron("Squadron_Nothing_Counted", Fixed::from_decimal("2").value(), {"Missing_Craft", "Unspeeded_Craft"});
        const auto speed_of = [&](const char* name) {
            const auto resolved = eawr::units::resolve_initial_galactic_type(squadron_table, name);
            return resolved ? resolved.value().hyperspace_speed : std::nullopt;
        };
        expect(speed_of("Squadron_No_Speed") == Fixed::from_decimal("0.5").value()
            && speed_of("Squadron_Own_Speed") == Fixed::from_decimal("0.5").value(),
            "WGA-507 a squadron takes the slowest member speed, also over an authored one");
        expect(speed_of("Squadron_Gaps") == Fixed::from_decimal("0.75").value(),
            "WGA-507 members outside the table or without a speed are not counted");
        expect(speed_of("Squadron_Nothing_Counted") == Fixed::from_decimal("2").value(),
            "WGA-507 with no counted member the squadron keeps its own value");
        expect(speed_of("Slow_Craft") == Fixed::from_decimal("0.5").value() && speed_of("Unspeeded_Craft") == Fixed{},
            "WGA-507 a type without squadron members is unchanged");
    }
    expect(defaults && !defaults.value().build_cost_credits && !defaults.value().build_time_seconds
        && !defaults.value().can_hyperspace_without_ability,
        "content-bearing originals retain omissions for consumer defaults");
    expect(static_cast<bool>(eawr::units::resolve_initial_galactic_type(table, "Bad")), "LSA-04 fractional capacity resolves as its leading integer");
    expect(carrier && variant && carrier->stealth_company == true && variant->stealth_company == true,
        "stealth company metadata retains inherited authoring without fabricating live action traits");
    expect(flight && flight->squadron_units == std::vector<std::string>{"Carrier"},
        "WAR-84 first nonempty variant squadron occurrence replaces inherited membership");
    expect(flight && flight->company_transport == "Variant", "WGEP-78 original company transport loads and inherits");
    const auto* bad = table.find("Bad");
    expect(bad && bad->build_cost_credits == Fixed{} && bad->squadron_capacity == 2, "LSA-42 text becomes zero and LSA-04 fractions truncate");
    expect(carrier && carrier->required_special_structures == "Factory | Research", "preserve production prerequisite group grammar");
    bool trailing = false, unknown = false, dangling = false;
    for (const auto& row : table.issues) {
        trailing = trailing || row.kind == eawr::data::galactic::IssueKind::trailing_text;
        unknown = unknown || row.kind == eawr::data::galactic::IssueKind::unknown_tag;
        dangling = dangling || row.kind == eawr::data::galactic::IssueKind::dangling_reference;
        expect(!row.file.empty() && !row.owner.empty() && !row.tag.empty(), "diagnostics retain named provenance");
    }
    expect(trailing && unknown && dangling, "trailing text, unknown tag and dangling base reference diagnosed");
    const auto identity = eawr::units::galactic_content_identity(table);
    auto changed_members = table;
    changed_members.types.front().ground_company_member = !changed_members.types.front().ground_company_member.value_or(false);
    expect(identity != eawr::units::galactic_content_identity(changed_members), "derived ground membership contributes to content identity");
    changed_members = table;
    changed_members.types.front().squadron_member.reset();
    expect(identity != eawr::units::galactic_content_identity(changed_members), "unknown squadron membership differs from known false or true in identity");
    expect(identity == eawr::units::galactic_content_identity(eawr::units::galactic_type_table(catalog.value().catalog)), "deterministic GC identity");
    auto changed = table;
    changed.issues.clear();
    changed.types[0].file = "other.xml";
    expect(identity == eawr::units::galactic_content_identity(changed), "provenance and issues excluded from identity");
    changed.types[0].population_value = Fixed::from_decimal("3").value();
    expect(identity != eawr::units::galactic_content_identity(changed), "GC population contributes to identity");
    changed = table; changed.types[0].company_transport = "Carrier";
    expect(identity != eawr::units::galactic_content_identity(changed), "WGEP-78 static transport link contributes to GC content identity");
    changed = table; changed.types[0].initial_stealth.front().initially_enabled = true;
    expect(identity != eawr::units::galactic_content_identity(changed), "nonempty authored stealth inputs contribute to identity");

    // WGM-215: validation clears despawn for every style. Perturb real XML inputs,
    // including inherited abilities, without adding a state-bearing ignored flag.
    for (const auto style : {"Global_Automatic", "Space_Automatic", "Ground_Automatic", "Ground_Activated", "Galactic_Automatic",
            "User_Input", "Skirmish_Automatic", "Unknown"}) {
        const std::array style_override{eawr::data::ValueOverride{"Carrier",
            "Abilities/Galactic_Stealth_Ability/Activation_Style", {style}}};
        const auto authored = eawr::data::with_overrides(catalog.value().catalog, style_override);
        expect(bool(authored), "stealth activation-style perturbation loads");
        if (!authored) continue;
        const auto baseline = eawr::units::galactic_type_table(authored.value());
        for (const auto value : {"No", "Yes"}) {
            const std::array despawn_override{eawr::data::ValueOverride{"Carrier",
                "Abilities/Galactic_Stealth_Ability/Causes_Despawn", {value}}};
            const auto perturbed = eawr::data::with_overrides(authored.value(), despawn_override);
            expect(bool(perturbed), "stealth despawn perturbation loads");
            if (!perturbed) continue;
            const auto parsed = eawr::units::galactic_type_table(perturbed.value());
            expect(eawr::units::galactic_content_identity(parsed) == eawr::units::galactic_content_identity(baseline),
                "WGM-215 omitted, false and true despawn have identical galactic constructor state");
            for (const auto name : {"Carrier", "Variant"}) {
                const auto* actual = parsed.find(name);
                const auto* original = baseline.find(name);
                expect(actual && original && actual->initial_stealth.size() == 1 && original->initial_stealth.size() == 1
                    && actual->initial_stealth[0].initially_enabled == original->initial_stealth[0].initially_enabled
                    && actual->initial_stealth[0].activation_style == original->initial_stealth[0].activation_style
                    && actual->initial_stealth[0].evade_chance == original->initial_stealth[0].evade_chance,
                    "WGM-215 direct and inherited stealth retain identical enabled, style and evade inputs");
            }
        }
    }
}

// Legacy #11338: a building lists its planets in one Required_Planets tag per galaxy. The original adds every occurrence of
// the three prerequisite lists; a variant's first one replaces what it inherits and its further ones add (WAR-84's list kind).
void repeated_prerequisites() {
    using Names = std::vector<std::string>;
    const auto root = std::filesystem::temp_directory_path() /
        ("eawr-repeated-prerequisites-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root / "XML");
    struct Cleanup { std::filesystem::path path; ~Cleanup() { eawr::testing::remove_temp_directory(path); } } cleanup{root};
    write(root / "XML/GameObjectFiles.xml", "<Game_Object_Files><File>Objects.xml</File></Game_Object_Files>");
    write(root / "XML/HardpointDataFiles.xml", "<Hard_Point_Files/>");
    write(root / "XML/FactionFiles.xml", "<Faction_Files/>");
    write(root / "XML/CampaignFiles.xml", "<Campaign_Files/>");
    write(root / "XML/SFXEventFiles.xml", "<SFXEvent_Files/>");
    write(root / "XML/Objects.xml", R"xml(<GameObjectData>
      <Planet Name="Large_A"/><Planet Name="Large_B"/><Planet Name="Small_A"/><Planet Name="Other_A"/>
      <SpaceUnit Name="Scout"><Tech_Level>1</Tech_Level></SpaceUnit><SpaceUnit Name="Tug"><Tech_Level>1</Tech_Level></SpaceUnit>
      <SpecialStructure Name="Yard"><Required_Planets>
          Large_A,
          Large_B
        </Required_Planets><Required_Planets>TBD</Required_Planets><Required_Planets>Small_A</Required_Planets><Required_Planets/>
        <Required_Orbiting_Units>Scout</Required_Orbiting_Units><Required_Orbiting_Units>Tug</Required_Orbiting_Units>
        <Required_Special_Structures>Dock | Pier |</Required_Special_Structures><Required_Special_Structures>Mill</Required_Special_Structures>
        <Required_Special_Structures/></SpecialStructure>
      <SpecialStructure Name="Yard_Inherits"><Variant_Of_Existing_Type>Yard</Variant_Of_Existing_Type><Tech_Level>2</Tech_Level>
        <Required_Planets></Required_Planets></SpecialStructure>
      <SpecialStructure Name="Yard_Replaces"><Variant_Of_Existing_Type>Yard</Variant_Of_Existing_Type>
        <Required_Planets>Other_A</Required_Planets><Required_Planets>Large_B</Required_Planets>
        <Required_Orbiting_Units>Tug</Required_Orbiting_Units>
        <Required_Special_Structures>Mill</Required_Special_Structures><Required_Special_Structures>| Dock</Required_Special_Structures></SpecialStructure>
    </GameObjectData>)xml");
    const std::array mounts{eawr::vfs::MountSpec{"test", root, "data", {}}};
    const auto filesystem = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(filesystem), "mount repeated prerequisites");
    if (!filesystem) return;
    const auto catalog = eawr::data::load_catalog(filesystem.value(), eawr::data::Profile::foc);
    expect(static_cast<bool>(catalog), "load repeated prerequisites");
    if (!catalog) return;
    const auto table = eawr::units::galactic_type_table(catalog.value().catalog);
    const auto* yard = table.find("Yard");
    const auto* inherits = table.find("Yard_Inherits");
    const auto* replaces = table.find("Yard_Replaces");
    expect(yard && inherits && replaces, "the three structures load");
    if (!yard || !inherits || !replaces) return;
    expect(yard->required_planets == Names{"Large_A", "Large_B", "Small_A"}, "every Required_Planets occurrence adds its planets");
    expect(yard->required_orbiting_units == Names{"Scout", "Tug"}, "every Required_Orbiting_Units occurrence adds its units");
    expect(inherits->required_planets == yard->required_planets && inherits->required_orbiting_units == yard->required_orbiting_units
        && inherits->required_special_structures == yard->required_special_structures,
        "a variant that authors nothing keeps the whole inherited lists");
    expect(replaces->required_planets == Names{"Other_A", "Large_B"} && replaces->required_orbiting_units == Names{"Tug"},
        "a variant's occurrences replace the inherited list and add to each other");
    // The '|' links two names of one occurrence, or the name before an occurrence that starts with it; a trailing one links nothing.
    expect(yard->required_special_structures == "Dock | Pier, Mill", "every Required_Special_Structures occurrence adds its groups");
    expect(replaces->required_special_structures == "Mill, | Dock", "a leading '|' still links to the occurrence before it");
}

// WGEP-163: the credit-halt sabotage profile follows the authored ability data; the stock files
// never author these two tags, so mods are the only source.
void credit_halt_authoring() {
    const auto root = std::filesystem::temp_directory_path() /
        ("eawr-credit-halt-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root / "XML");
    write(root / "XML/TradeRouteFiles.xml", "<Trade_Route_Files/>");
    struct Cleanup { std::filesystem::path path; ~Cleanup() { eawr::testing::remove_temp_directory(path); } } cleanup{root};
    write(root / "XML/GameObjectFiles.xml", "<Game_Object_Files><File>Objects.xml</File></Game_Object_Files>");
    write(root / "XML/HardpointDataFiles.xml", "<Hard_Point_Files/>");
    write(root / "XML/FactionFiles.xml", "<Faction_Files/>");
    write(root / "XML/CampaignFiles.xml", "<Campaign_Files/>");
    write(root / "XML/SFXEventFiles.xml", "<SFXEvent_Files/>");
    write(root / "XML/Objects.xml", R"xml(<GameObjectData>
      <HeroUnit Name="Halter"><Abilities SubObjectList="Yes"><Galactic_Sabotage_Ability Name="Halter_Sabotage">
        <Can_Halt_Credit_Production>Yes</Can_Halt_Credit_Production><Duration_Of_Credit_Halt>12.5</Duration_Of_Credit_Halt>
        <Can_Destroy_Special_Structure>True</Can_Destroy_Special_Structure></Galactic_Sabotage_Ability></Abilities></HeroUnit>
      <HeroUnit Name="Inherits"><Variant_Of_Existing_Type>Halter</Variant_Of_Existing_Type></HeroUnit>
      <HeroUnit Name="Structure_Only"><Abilities SubObjectList="Yes"><Galactic_Sabotage_Ability Name="Plain_Sabotage">
        <Can_Destroy_Special_Structure>True</Can_Destroy_Special_Structure></Galactic_Sabotage_Ability></Abilities></HeroUnit>
      <HeroUnit Name="Disabled"><Abilities SubObjectList="Yes"><Galactic_Sabotage_Ability Name="Off_Sabotage">
        <Can_Halt_Credit_Production>No</Can_Halt_Credit_Production><Duration_Of_Credit_Halt>9</Duration_Of_Credit_Halt>
        </Galactic_Sabotage_Ability></Abilities></HeroUnit>
      <HeroUnit Name="No_Duration"><Abilities SubObjectList="Yes"><Galactic_Sabotage_Ability Name="Open_Sabotage">
        <Can_Halt_Credit_Production>Yes</Can_Halt_Credit_Production></Galactic_Sabotage_Ability></Abilities></HeroUnit>
      <HeroUnit Name="Zero_Duration"><Abilities SubObjectList="Yes"><Galactic_Sabotage_Ability Name="Zero_Sabotage">
        <Duration_Of_Credit_Halt>0</Duration_Of_Credit_Halt><Can_Halt_Credit_Production>Yes</Can_Halt_Credit_Production>
        </Galactic_Sabotage_Ability></Abilities></HeroUnit>
      <HeroUnit Name="Negative_Duration"><Abilities SubObjectList="Yes"><Galactic_Sabotage_Ability Name="Negative_Sabotage">
        <Can_Halt_Credit_Production>Yes</Can_Halt_Credit_Production><Duration_Of_Credit_Halt>-1</Duration_Of_Credit_Halt>
        </Galactic_Sabotage_Ability></Abilities></HeroUnit>
      <HeroUnit Name="Text_Duration"><Abilities SubObjectList="Yes"><Galactic_Sabotage_Ability Name="Text_Sabotage">
        <Can_Halt_Credit_Production>Yes</Can_Halt_Credit_Production><Duration_Of_Credit_Halt>long</Duration_Of_Credit_Halt>
        </Galactic_Sabotage_Ability></Abilities></HeroUnit>
      <GenericHeroUnit Name="Mod_Scout"><Abilities SubObjectList="Yes">
        <System_Spy_Ability Name="Mod_Scout_Spy"><Initially_Enabled>No</Initially_Enabled>
        <Activation_Style>Ground_Activated</Activation_Style><Causes_Despawn>Yes</Causes_Despawn>
        <See_Fleet_Contents>Yes</See_Fleet_Contents><Duration_In_Secs>17</Duration_In_Secs>
        </System_Spy_Ability></Abilities></GenericHeroUnit>
      <GenericHeroUnit Name="Scout_Variant"><Variant_Of_Existing_Type>Mod_Scout</Variant_Of_Existing_Type></GenericHeroUnit>
      <Planet Name="Arbitrary_Network"><Galactic_Position>0,0,0</Galactic_Position><Behavior>PLANET</Behavior>
        <Galactic_Influence_Range>23</Galactic_Influence_Range><Abilities SubObjectList="Yes">
        <System_Spy_Ability Name="Mod_Network"><Initially_Enabled>Yes</Initially_Enabled>
        <Activation_Style>Galactic_Automatic</Activation_Style><See_Fleet_Contents>Yes</See_Fleet_Contents>
        <See_Credit_Income_Breakdown>Yes</See_Credit_Income_Breakdown><Duration_In_Secs>7</Duration_In_Secs>
        </System_Spy_Ability></Abilities></Planet>
      <Planet Name="Renamed_Network"><Variant_Of_Existing_Type>Arbitrary_Network</Variant_Of_Existing_Type>
        <Galactic_Influence_Range>0</Galactic_Influence_Range></Planet>
      <Planet Name="Cleared_Network"><Variant_Of_Existing_Type>Arbitrary_Network</Variant_Of_Existing_Type>
        <Abilities SubObjectList="Yes"/></Planet>
    </GameObjectData>)xml");
    const std::array mounts{eawr::vfs::MountSpec{"test", root, "data", {}}};
    const auto filesystem = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(filesystem), "credit-halt fixture mounts");
    if (!filesystem) return;
    const auto catalog = eawr::data::load_catalog(filesystem.value(), eawr::data::Profile::foc);
    expect(static_cast<bool>(catalog), "credit-halt fixture loads");
    if (!catalog) return;
    const auto table = eawr::units::galactic_economic_table(catalog.value().catalog);
    const auto find = [&](std::string_view name) {
        return std::find_if(table.types.begin(), table.types.end(), [&](const auto& row) { return row.name == name; });
    };
    const auto halter = find("Halter");
    expect(halter != table.types.end() && halter->credit_halt == std::optional<bool>(true)
        && halter->credit_halt_seconds == Fixed::from_decimal("12.5").value(), "authored halt flag and duration load");
    const auto inherited = find("Inherits");
    expect(inherited != table.types.end() && inherited->credit_halt == std::optional<bool>(true)
        && inherited->credit_halt_seconds == Fixed::from_decimal("12.5").value(), "variant inherits the authored halt");
    const auto structure = find("Structure_Only");
    expect(structure != table.types.end() && !structure->credit_halt && !structure->credit_halt_seconds,
        "other sabotage tags author no halt profile");
    const auto disabled = find("Disabled");
    expect(disabled != table.types.end() && disabled->credit_halt == std::optional<bool>(false),
        "an authored false flag is retained as not a halt ability");
    const auto open = find("No_Duration");
    expect(open != table.types.end() && open->credit_halt == std::optional<bool>(true) && !open->credit_halt_seconds,
        "an absent duration stays absent for the setup to qualify");
    for (const auto name : {"Zero_Duration", "Negative_Duration", "Text_Duration"}) {
        const auto row = find(name);
        expect(row != table.types.end() && row->credit_halt_seconds == Fixed::from_integer(10).value()
            && std::any_of(table.issues.begin(), table.issues.end(), [&](const auto& issue) {
                return issue.owner == name && issue.reason.find("10 seconds") != std::string::npos; }),
            std::string("LSA-27: an authored halt of zero or less is reported and lasts ten seconds: ") + name);
    }
    for (const auto name : {"Mod_Scout", "Scout_Variant"}) {
        const auto scout = find(name);
        expect(scout != table.types.end() && scout->system_spies.size() == 1
            && scout->system_spies[0].activation_style == "Ground_Activated"
            && scout->system_spies[0].duration == Fixed::from_integer(17).value()
            && scout->system_spies[0].mask == 64U && scout->system_spies[0].causes_despawn
            && !scout->system_spies[0].initially_enabled,
            "unit and inherited variant retain authored ground-spy flags without a planet-class gate");
    }
    const auto renamed = find("Renamed_Network");
    const auto authored = find("Arbitrary_Network");
    expect(authored != table.types.end() && authored->system_spies.size() == 1
        && authored->system_spies[0].influence_range == Fixed::from_raw(23 * Fixed::scale)
        && authored->system_spies[0].mask == (64U | 32768U), "economic loader retains a mod-authored nonzero range and distinct flags");
    expect(renamed != table.types.end() && renamed->system_spies.size() == 1
        && renamed->system_spies[0].mask == (64U | 32768U) && renamed->system_spies[0].duration == Fixed::from_raw(7 * Fixed::scale)
        && renamed->system_spies[0].influence_range == Fixed{}, "economic loader inherits renamed planet flags/duration with an effective zero range");
    const auto cleared = find("Cleared_Network");
    expect(cleared != table.types.end() && cleared->system_spies.empty(), "authored variant ability list replaces inherited spy definitions");
    const auto galaxy = eawr::data::galactic::load_galactic_data(filesystem.value(), catalog.value().catalog);
    if (!galaxy) std::cerr << galaxy.error().message << '\n';
    expect(static_cast<bool>(galaxy), "galactic spy fixture loads");
    if (galaxy) {
        const auto* planet = galaxy.value().planet("Renamed_Network");
        expect(planet && planet->system_spies.size() == 1 && planet->system_spies[0].mask == (64U | 32768U)
            && planet->system_spies[0].influence_range == Fixed{}, "galactic and economic loaders share the same effective spy profile");
    }
}
void gambling_authoring() {
    const auto root = std::filesystem::temp_directory_path() /
        ("eawr-gambling-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root / "XML");
    struct Cleanup { std::filesystem::path path; ~Cleanup() { eawr::testing::remove_temp_directory(path); } } cleanup{root};
    write(root / "XML/GameObjectFiles.xml", "<Game_Object_Files><File>Objects.xml</File></Game_Object_Files>");
    for (const auto& [file, element] : {std::pair{"HardpointDataFiles", "Hard_Point_Files"},
            std::pair{"FactionFiles", "Faction_Files"}, std::pair{"CampaignFiles", "Campaign_Files"}, std::pair{"SFXEventFiles", "SFXEvent_Files"}})
        write(root / (std::string("XML/") + file + ".xml"), std::string("<") + element + "/>");
    // AaW Ground_Cantina_* authors a positive minimum; stock arenas author -0.20.
    write(root / "XML/Objects.xml", R"xml(<GameObjectData>
      <SpecialStructure Name="Cantina"><Abilities SubObjectList="Yes"><Planet_Income_Gambling_Ability Name="Bet">
        <Evaluation_Interval_In_Secs>30.0</Evaluation_Interval_In_Secs><Min_Income_Modifier>0.05</Min_Income_Modifier>
        <Max_Income_Modifier>0.80</Max_Income_Modifier><Chance_To_Win>0.80</Chance_To_Win>
      </Planet_Income_Gambling_Ability></Abilities></SpecialStructure>
      <SpecialStructure Name="Arena"><Abilities SubObjectList="Yes"><Planet_Income_Gambling_Ability Name="Bet">
        <Evaluation_Interval_In_Secs>-1</Evaluation_Interval_In_Secs><Min_Income_Modifier>-0.20</Min_Income_Modifier>
        <Max_Income_Modifier>-5.0</Max_Income_Modifier><Chance_To_Win>1.5</Chance_To_Win>
      </Planet_Income_Gambling_Ability></Abilities></SpecialStructure>
    </GameObjectData>)xml");
    const std::array mounts{eawr::vfs::MountSpec{"test", root, "data", {}}};
    const auto filesystem = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(filesystem), "gambling fixture mounts"); if (!filesystem) return;
    const auto catalog = eawr::data::load_catalog(filesystem.value(), eawr::data::Profile::foc);
    expect(static_cast<bool>(catalog), "gambling fixture loads"); if (!catalog) return;
    const auto table = eawr::units::galactic_economic_table(catalog.value().catalog);
    const auto row = [&](std::string_view name) -> const eawr::units::GalacticEconomicType& {
        const auto at = std::find_if(table.types.begin(), table.types.end(), [&](const auto& value) { return value.name == name; });
        if (at == table.types.end()) throw std::runtime_error("missing gambling fixture " + std::string(name));
        return *at;
    };
    const auto& cantina = row("Cantina");
    expect(cantina.gambling && cantina.gambling_minimum == Fixed{} && cantina.gambling_maximum == Fixed::from_decimal("0.80").value()
        && cantina.gambling_chance == Fixed::from_decimal("0.80").value(), "WGEP-11: a minimum above 0 resets to 0, the rest stays");
    const auto& arena = row("Arena");
    expect(arena.gambling_minimum == Fixed::from_decimal("-0.20").value() && arena.gambling_maximum == Fixed{}
        && arena.gambling_chance == Fixed{} && arena.gambling_interval == Fixed{},
        "WGEP-11: a negative maximum or interval and a chance above 1 reset to 0");
    const auto reported = std::count_if(table.issues.begin(), table.issues.end(), [](const auto& issue) {
        return (issue.owner == "Cantina" || issue.owner == "Arena") && issue.reason.find("reset to 0") != std::string::npos; });
    expect(reported == 4, "each reset is reported");
}
void stacking_category_numbers() {
    const auto root = std::filesystem::temp_directory_path() /
        ("eawr-stacking-category-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root / "XML");
    struct Cleanup { std::filesystem::path path; ~Cleanup() { eawr::testing::remove_temp_directory(path); } } cleanup{root};
    write(root / "XML/GameObjectFiles.xml", "<Game_Object_Files><File>Objects.xml</File></Game_Object_Files>");
    for (const auto& [file, element] : {std::pair{"HardpointDataFiles", "Hard_Point_Files"},
            std::pair{"FactionFiles", "Faction_Files"}, std::pair{"CampaignFiles", "Campaign_Files"}, std::pair{"SFXEventFiles", "SFXEvent_Files"}})
        write(root / (std::string("XML/") + file + ".xml"), std::string("<") + element + "/>");
    // LSA-22/LSA-24: the tag is an integer, read as LSA-P1 reads one.
    const std::vector<std::pair<std::string, std::int64_t>> cases{{"4", 4}, {"-1", -1}, {"2.9", 2}, {"text", 0},
        {"99999999999", 2147483647}, {"-99999999999", -2147483648LL}, {"", 0}, {"TBD", 0}};
    std::string objects = "<GameObjectData>";
    for (std::size_t at = 0; at < cases.size(); ++at) {
        const auto category = "<Stacking_Category>" + cases[at].first + "</Stacking_Category>";
        objects += "<SpaceUnit Name=\"Case_" + std::to_string(at) + "\"><Abilities SubObjectList=\"Yes\">"
            "<Political_Transition_Bonus_Ability Name=\"Rate\">" + category + "</Political_Transition_Bonus_Ability>"
            "<Reduce_Production_Price_Ability Name=\"Price\">" + category + "</Reduce_Production_Price_Ability></Abilities></SpaceUnit>";
    }
    write(root / "XML/Objects.xml", objects + "</GameObjectData>");
    const std::array mounts{eawr::vfs::MountSpec{"test", root, "data", {}}};
    const auto filesystem = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(filesystem), "stacking fixture mounts"); if (!filesystem) return;
    const auto catalog = eawr::data::load_catalog(filesystem.value(), eawr::data::Profile::foc);
    expect(static_cast<bool>(catalog), "stacking fixture loads"); if (!catalog) return;
    const auto types = eawr::units::galactic_type_table(catalog.value().catalog);
    const auto economy = eawr::units::galactic_economic_table(catalog.value().catalog);
    for (std::size_t at = 0; at < cases.size(); ++at) {
        const auto name = "Case_" + std::to_string(at);
        const auto* type = types.find(name);
        expect(type && type->control_abilities.size() == 1 && type->control_abilities[0].category == cases[at].second,
            "LSA-22: control Stacking_Category " + cases[at].first);
        const auto row = std::find_if(economy.types.begin(), economy.types.end(), [&](const auto& value) { return value.name == name; });
        expect(row != economy.types.end() && row->reductions.size() == 1 && row->reductions[0].category == cases[at].second,
            "LSA-24: reduction Stacking_Category " + cases[at].first);
        for (const auto* issues : {&types.issues, &economy.issues})
            expect(std::count_if(issues->begin(), issues->end(), [&](const auto& issue) { return issue.owner == name; }) == (at < 2 || at > 5 ? 0 : 1)
                && std::none_of(issues->begin(), issues->end(), [&](const auto& issue) {
                       return issue.owner == name && issue.kind == eawr::data::galactic::IssueKind::bad_value; }),
                "a converted Stacking_Category " + cases[at].first + " is reported and does not refuse its owner");
    }
}
void technology_price_authoring() {
    const auto root = std::filesystem::temp_directory_path() /
        ("eawr-technology-price-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root / "XML");
    struct Cleanup { std::filesystem::path path; ~Cleanup() { eawr::testing::remove_temp_directory(path); } } cleanup{root};
    write(root / "XML/GameObjectFiles.xml", "<Game_Object_Files><File>Objects.xml</File></Game_Object_Files>");
    for (const auto& [file, element] : {std::pair{"HardpointDataFiles", "Hard_Point_Files"},
            std::pair{"FactionFiles", "Faction_Files"}, std::pair{"CampaignFiles", "Campaign_Files"}, std::pair{"SFXEventFiles", "SFXEvent_Files"}})
        write(root / (std::string("XML/") + file + ".xml"), std::string("<") + element + "/>");
    write(root / "XML/Objects.xml", R"xml(<GameObjectData>
      <Planet Name="Renamed_Bonus"><Abilities SubObjectList="Yes">
        <Reduce_Technology_Price_Ability Name="Source"><Price_Reduction_Percentage>0.37</Price_Reduction_Percentage></Reduce_Technology_Price_Ability>
      </Abilities></Planet>
      <Planet Name="Inherited_Bonus"><Variant_Of_Existing_Type>Renamed_Bonus</Variant_Of_Existing_Type></Planet>
      <Planet Name="Replaced_Bonus"><Variant_Of_Existing_Type>Renamed_Bonus</Variant_Of_Existing_Type><Abilities SubObjectList="Yes">
        <Reduce_Technology_Price_Ability Name="Source"><Price_Reduction_Percentage>-0.25</Price_Reduction_Percentage></Reduce_Technology_Price_Ability>
      </Abilities></Planet>
      <Planet Name="Cleared_Bonus"><Variant_Of_Existing_Type>Renamed_Bonus</Variant_Of_Existing_Type><Abilities SubObjectList="Yes"/></Planet>
      <Planet Name="Defaults"><Abilities SubObjectList="Yes"><Reduce_Technology_Price_Ability Name="Default"/></Abilities></Planet>
      <Planet Name="Malformed"><Abilities SubObjectList="Yes"><Reduce_Technology_Price_Ability Name="Bad"><Price_Reduction_Percentage>bad</Price_Reduction_Percentage></Reduce_Technology_Price_Ability></Abilities></Planet>
      <Planet Name="Duplicate"><Abilities SubObjectList="Yes">
        <Reduce_Technology_Price_Ability Name="Same"><Price_Reduction_Percentage>0.1</Price_Reduction_Percentage></Reduce_Technology_Price_Ability>
        <Reduce_Technology_Price_Ability Name="Same"><Price_Reduction_Percentage>0.2</Price_Reduction_Percentage></Reduce_Technology_Price_Ability>
        <Reduce_Technology_Price_Ability Name="Other"><Price_Reduction_Percentage>0.3</Price_Reduction_Percentage></Reduce_Technology_Price_Ability>
      </Abilities></Planet>
    </GameObjectData>)xml");
    const std::array mounts{eawr::vfs::MountSpec{"test", root, "data", {}}};
    const auto filesystem = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(filesystem), "technology-price fixture mounts"); if (!filesystem) return;
    const auto catalog = eawr::data::load_catalog(filesystem.value(), eawr::data::Profile::foc);
    expect(static_cast<bool>(catalog), "technology-price fixture loads"); if (!catalog) return;
    const auto table = eawr::units::galactic_economic_table(catalog.value().catalog);
    const auto row = [&](std::string_view name) -> const eawr::units::GalacticEconomicType& {
        const auto at = std::find_if(table.types.begin(), table.types.end(), [&](const auto& value) { return value.name == name; });
        if (at == table.types.end()) throw std::runtime_error("missing technology-price fixture " + std::string(name));
        return *at;
    };
    expect(row("Renamed_Bonus").technology_prices[0].reduction == Fixed::from_decimal("0.37").value()
        && row("Inherited_Bonus").technology_prices[0].reduction == Fixed::from_decimal("0.37").value(), "arbitrary planet names and inheritance retain authored technology price");
    expect(row("Replaced_Bonus").technology_prices[0].reduction == Fixed::from_decimal("-0.25").value()
        && row("Cleared_Bonus").technology_prices.empty(), "variant block replaces or clears the inherited ability");
    const auto& defaults = row("Defaults").technology_prices[0];
    expect(defaults.initially_enabled == true && defaults.activation_style == "Galactic_Automatic"
        && defaults.reduction == Fixed{}, "specific technology-price constructor defaults are sourced");
    expect(row("Malformed").technology_prices[0].reduction == Fixed{}, "LSA-42 text percentage converts to zero through the retail float reader");
    expect(row("Duplicate").technology_prices.size() == 2
        && row("Duplicate").technology_prices[0].reduction == Fixed::from_decimal("0.2").value(), "same authored source replaces; distinct names remain independent");
}
void installed() {
    const auto root = eawr::testing::game_root();
    if (!root) { std::cout << "GC type census skipped (set EAWR_EAW_GAME_ROOT)\n"; return; }
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& folder : {"corruption", "GameData"}) {
        const auto manifest = eawr::vfs::resolve_manifest_mount(folder, std::filesystem::path(*root) / folder / "Data");
        expect(static_cast<bool>(manifest), "installed type manifest");
        if (!manifest) return;
        mounts.push_back(manifest.value().mount);
    }
    const auto filesystem = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(filesystem), "installed type VFS");
    if (!filesystem) return;
    const auto catalog = eawr::data::load_catalog(filesystem.value(), eawr::data::Profile::foc);
    expect(static_cast<bool>(catalog), "installed type catalog");
    if (!catalog) return;
    const auto table = eawr::units::galactic_type_table(catalog.value().catalog);
    const auto* transport = table.find("Imperial_Landing_Craft");
    expect(table.find("Rebel_X-Wing_Squadron") && table.find("Rebel_X-Wing_Squadron")->hyperspace_capable == true,
        "WR-85 stock bought X-wing squadron derives hyperspace from its craft");
    expect(transport && transport->hyperspace_speed == Fixed::from_decimal("1.5").value(), "WGM-26 stock transport speed");
    bool movement_flag = false;
    for (const auto& type : table.types) movement_flag = movement_flag || type.can_hyperspace_without_ability.has_value();
    expect(movement_flag, "installed WGM-83 original-type reader");
    expect(!table.types.empty(), "installed galactic type census is nonempty");
    {
        std::vector<std::string> names{"Galactic_Fleet", "Galactic_Squadron"};
        const auto galactic = eawr::data::galactic::load_galactic_data(filesystem.value(), catalog.value().catalog);
        expect(static_cast<bool>(galactic), "installed galactic data");
        if (galactic) for (const auto& campaign : galactic.value().campaigns)
            for (const auto& force : campaign.starting_forces) names.push_back(force.type);
        expect(names.size() > 100, "the installed campaigns name starting types");
        kept_rows_equal_an_own_read(catalog.value().catalog, names);
    }
    std::map<std::string, std::size_t> classes;
    for (const auto& type : table.types) ++classes[type.object_class];
    const auto identity = eawr::units::galactic_content_identity(table);
    std::string digest;
    constexpr char hex[] = "0123456789abcdef";
    for (const auto byte : identity) { digest += hex[byte >> 4U]; digest += hex[byte & 15U]; }
    std::cout << "GC type census: types=" << table.types.size() << " issues=" << table.issues.size()
        << " identity=" << digest << '\n';
    std::map<std::string, eawr::data::TypeMemberFlags> member_rows;
    std::size_t ground = 0, squadron = 0;
    for (const auto& definition : catalog.value().catalog.definitions()) {
        if (definition.category != eawr::data::Category::game_object || !definition.namespace_winner) continue;
        const auto flags = catalog.value().catalog.member_flags(definition.id);
        expect(static_cast<bool>(flags), "every stock current-type member flag is qualified");
        if (!flags) continue;
        auto key = definition.id;
        for (char& ch : key) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
        member_rows.emplace(key, flags.value());
        ground += flags.value().ground_company_member ? 1U : 0U;
        squadron += flags.value().squadron_member ? 1U : 0U;
        if (const auto* type = table.find(definition.id)) {
            expect(type->ground_company_member == flags.value().ground_company_member
                && type->squadron_member == flags.value().squadron_member, "typed table preserves both loader flags");
        } else expect(!flags.value().ground_company_member && !flags.value().squadron_member,
            "every stock company/squadron member has a typed row");
    }
    std::string member_bytes;
    for (const auto& [name, flags] : member_rows) {
        member_bytes += name + ':';
        member_bytes += flags.ground_company_member ? '1' : '0';
        member_bytes += flags.squadron_member ? '1' : '0';
        member_bytes += '\n';
    }
    // Independent stock XML audit under WGA-363/364, including all unmarked variants.
    expect(member_rows.size() == 3345 && ground == 186 && squadron == 40,
        "stock member counts match the independent parse-timeline audit");
    expect(eawr::core::sha256_hex({reinterpret_cast<const std::uint8_t*>(member_bytes.data()), member_bytes.size()})
        == "7bf52f2dab27abe947c6cab8efeb50948749e8815c685af53fbbfe2f52709d88",
        "both flags for every stock game-object type match the independent audit");
    const auto stock_flags = [&](const std::string_view name, const eawr::data::TypeMemberFlags expected) {
        const auto value = catalog.value().catalog.member_flags(name);
        expect(value && value.value() == expected, name);
    };
    stock_flags("Scout_Trooper", {true, false});
    stock_flags("Scout_Trooper_Converted_To_Enemy", {false, false});
    stock_flags("Squad_Rebel_Trooper", {true, false});
    stock_flags("Squad_Rebel_Trooper_Converted_To_Enemy", {false, false});
    stock_flags("TIE_Fighter", {false, true});
    stock_flags("CIN_TIE_Fighter_Intro", {false, false});
    for (const auto& [name, count] : classes) std::cout << name << '=' << count << '\n';
    expect(identity == eawr::units::galactic_content_identity(eawr::units::galactic_type_table(catalog.value().catalog)), "installed GC table determinism");
}
} // namespace

int main(const int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--installed") {
        const auto root = eawr::testing::game_root();
        if (!root || root->empty()) return 77;
        installed();
    } else if (argc == 1) {
        override_free_identity(); production_domain(); build_level_fixup(); retail_numeric_families(); synthetic(); built_hero(); member_timeline(); member_timeline_cross_layer();
        repeated_prerequisites(); credit_halt_authoring(); stacking_category_numbers(); technology_price_authoring(); gambling_authoring();
    } else return 2;
    return failures == 0 ? 0 : 1;
}
