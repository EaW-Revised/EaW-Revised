// RCC-031: which types a console spawn creates in a space battle, read from loaded data through the same function the
// viewer fills its type list with: an invented catalog, and with --stock or --mod the installed game or the Remake chain.
#include "../support/env.hpp"
#include "unit_tables_support.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/presentation/live/space_console.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/units/unit_tables.hpp"
#include "eawr/vfs/vfs.hpp"

#include <array>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace unit_tables_test_support {

int failure_count = 0;
int& failures = failure_count;
void expect(const bool condition, const std::string_view message) {
    if (!condition) { ++failures; std::cerr << "FAIL: " << message << '\n'; }
}

namespace {

void space_console_bodies() {
    TempTree tree;
    auto xml = units_xml("3600", "Unit_Select_Test");
    xml.insert(xml.rfind("</"), R"xml(
<UniqueUnit Name="Capital_Rider"><Is_Named_Hero>yes</Is_Named_Hero></UniqueUnit>
<UniqueUnit Name="Fighter_Rider"><Is_Named_Hero>yes</Is_Named_Hero><Unique_Space_Unit>Team_Ship</Unique_Space_Unit></UniqueUnit>
<UniqueUnit Name="Stranded_Rider"><Is_Named_Hero>yes</Is_Named_Hero><Unique_Space_Unit>Orphan</Unique_Space_Unit></UniqueUnit>
<SpaceUnit Name="Team_Ship"><Variant_Of_Existing_Type>Test_Fighter</Variant_Of_Existing_Type>
  <Create_Team>Yes</Create_Team><Create_Team_Type>Test_Squadron</Create_Team_Type></SpaceUnit>
<HeroCompany Name="Capital_Company"><Company_Transport_Unit>Test_Frigate</Company_Transport_Unit>
  <Company_Units>Capital_Rider</Company_Units></HeroCompany>
<HeroCompany Name="Fighter_Company"><Company_Transport_Unit>Test_Frigate</Company_Transport_Unit>
  <Company_Units>Fighter_Rider</Company_Units></HeroCompany>
<HeroCompany Name="Stranded_Company"><Company_Transport_Unit>Test_Frigate</Company_Transport_Unit>
  <Company_Units>Stranded_Rider</Company_Units></HeroCompany>
<SpaceUnit Name="Orphan"><Variant_Of_Existing_Type>Missing_Template</Variant_Of_Existing_Type></SpaceUnit>
<SpaceUnit Name="Modelled_Orphan"><Variant_Of_Existing_Type>Missing_Template</Variant_Of_Existing_Type>
  <Space_Model_Name>TEST_FRIGATE.ALO</Space_Model_Name></SpaceUnit>
<SpaceUnit Name="Modelless_Orphan"><Variant_Of_Existing_Type>Missing_Template</Variant_Of_Existing_Type>
  <Space_Model_Name>Not_Shipped.alo</Space_Model_Name></SpaceUnit>
<SpaceUnit Name="Absent_File"><Variant_Of_Existing_Type>Test_Frigate</Variant_Of_Existing_Type>
  <Space_Model_Name>Not_Shipped.alo</Space_Model_Name></SpaceUnit>
<SpaceUnit Name="No_Model"><Tactical_Health>10</Tactical_Health></SpaceUnit>
)xml");
    write_fixture(tree.root, xml);
    write(tree.root / "ART" / "MODELS" / "HELD_SHIP.ALO", "x");
    const std::vector<std::string> extra{"Capital_Company", "Fighter_Company", "Stranded_Company", "Orphan",
        "Modelled_Orphan", "Modelless_Orphan", "Absent_File", "No_Model"};
    const auto loaded = load(tree.root, models(-40.0F), "Normal_Default", eawr::sim::tactical::BattleDomain::space, extra);
    expect(loaded.tables.has_value(), "RCC-031: the console spawn fixture loads");
    if (!loaded.tables) return;
    const std::array mounts{eawr::vfs::MountSpec{"base", tree.root, "data", {}}};
    const auto mounted = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(mounted), "RCC-031: the console spawn fixture mounts");
    if (!mounted) return;
    const auto holds = [&](const std::string_view name) {
        return eawr::presentation::live::holds_space_model(mounted.value(), name);
    };
    expect(holds("Held_Ship.alo") && holds("held_ship") && holds("Held_Ship.max") && !holds("Not_Shipped.alo") && !holds(""),
        "RCC-031: a model file is found by the name rule a drawn ship uses (ANR-02)");
    const auto catalog = eawr::data::load_catalog(mounted.value(), eawr::data::Profile::foc);
    expect(static_cast<bool>(catalog), "RCC-031: the console spawn catalog loads");
    if (!catalog) return;
    const auto held = [](const std::string_view name) {
        return eawr::core::iequals(name, "test_frigate.alo") || eawr::core::iequals(name, "test_fighter");
    };
    struct Case { std::string_view type; bool creatable, drawable; std::string_view what; };
    for (const auto& row : {
             Case{"Test_Frigate", true, true, "a ship with a model spawns"},
             Case{"Test_Squadron", true, true, "a squadron spawns through its craft"},
             Case{"Capital_Company", true, true, "a hero company spawns as its transport"},
             Case{"Fighter_Company", true, true, "a hero company spawns as its hero's own squadron"},
             Case{"Stranded_Company", false, false, "a hero company whose own ship has no base creates nothing"},
             Case{"Orphan", false, false, "a variant without its base and without a model creates nothing"},
             Case{"No_Model", false, false, "a type that names no model creates nothing"},
             Case{"Modelled_Orphan", true, false, "a variant without its base whose own model file is held is not refused"},
             Case{"Modelless_Orphan", false, false, "a variant without its base whose own model file is absent creates nothing"},
             Case{"Absent_File", false, false, "a type whose model file is absent creates nothing"}}) {
        const auto* type = loaded.tables->find(row.type);
        expect(type != nullptr, "RCC-031: the fixture lists " + std::string(row.type));
        if (type == nullptr) continue;
        const auto body = eawr::presentation::live::space_console_body(catalog.value().catalog, *loaded.tables, *type, held);
        expect(body.creatable == row.creatable, "RCC-031: " + std::string(row.what));
        expect(body.drawable == row.drawable, "RCC-031, drawn: " + std::string(row.what));
    }
}

struct Installed {
    std::vector<eawr::vfs::MountSpec> specs;
    eawr::data::Profile profile{eawr::data::Profile::foc};
};

// 0 = mounted; 77 = skip; 1 = failure.
int mount_installed(const bool mod, Installed& out) {
    const auto root = eawr::testing::environment("EAWR_EAW_GAME_ROOT");
    if (!root || root->empty()) return 77;
    if (mod) {
        const auto mount = eawr::testing::remake_mount();
        if (!mount) { std::cout << "SKIP: Remake chain not configured\n"; return 77; }
        auto roots = eawr::vfs::mod_chain_roots(std::filesystem::path(mount->mod_root));
        for (const auto& [name, folder] : roots) {
            if (!std::filesystem::is_directory(folder)) { std::cout << "SKIP: Remake layer not installed: " << name << '\n'; return 77; }
        }
        roots.emplace_back("expansion", std::filesystem::path(*root) / "corruption" / "Data");
        roots.emplace_back("base", std::filesystem::path(*root) / "GameData" / "Data");
        auto chain = eawr::vfs::resolve_manifest_chain(roots);
        if (!chain) { std::cerr << eawr::core::format_diagnostic(chain.error()) << '\n'; return 1; }
        for (auto& layer : chain.value()) out.specs.push_back(std::move(layer.mount));
        out.profile = eawr::data::Profile::remake;
        return 0;
    }
    for (const auto& [id, folder] : {std::pair{std::string("expansion"), std::string("corruption")},
                                     std::pair{std::string("base"), std::string("GameData")}}) {
        auto manifest = eawr::vfs::resolve_manifest_mount(id, std::filesystem::path(*root) / folder / "Data");
        if (!manifest) { std::cerr << eawr::core::format_diagnostic(manifest.error()) << '\n'; return 1; }
        out.specs.push_back(std::move(manifest).value().mount);
    }
    return 0;
}

// RCC-031 on installed data: hero companies spawn as the ship they arrive in. In the Remake chain the _MP Tector names a
// base no layer defines and no model of its own, and two ships name a model file no layer holds: the original was seen to
// create nothing for them. Blackhand's base is missing too, but its own model is there: the original creates it.
int installed_bodies(const bool mod) {
    Installed installed;
    if (const int status = mount_installed(mod, installed)) return status;
    auto filesystem = eawr::vfs::Vfs::mount(installed.specs);
    if (!filesystem) { std::cerr << eawr::core::format_diagnostic(filesystem.error()) << '\n'; return 1; }
    auto catalog = eawr::data::load_catalog(filesystem.value(), installed.profile);
    if (!catalog) { std::cerr << eawr::core::format_diagnostic(catalog.error()) << '\n'; return 1; }
    const std::string tector = "Tector_Star_Destroyer_Republic_MP";
    std::vector<std::string> spawned{"Darth_Team_Space_MP", "IG88_Team_Space_MP", "Boba_Fett_Team_Space_MP"};
    if (mod) {
        if (catalog.value().catalog.find(tector, eawr::data::Category::game_object) == nullptr) {
            std::cout << "SKIP: the mounted Remake layers do not define " << tector << '\n';
            return 77;
        }
        spawned.insert(spawned.end(), {"Luke_Skirmish_Company", "Venator_Rep"});
    } else spawned.insert(spawned.end(), {"Han_Solo_Team_Space_MP", "Bossk_Team_Space_MP", "Star_Destroyer"});
    eawr::scene::VfsAssetCache cache(filesystem.value());
    eawr::units::LoadInput input;
    input.catalog = &catalog.value().catalog;
    input.filesystem = &filesystem.value();
    input.model = cache.access().model;
    input.types = spawned;
    const std::vector<std::string> refused{tector, "Song_of_War", "J45_Sabre_E"};
    const std::string baseless = "Blackhand";
    if (mod) {
        input.types.insert(input.types.end(), refused.begin(), refused.end());
        input.types.push_back(baseless);
    }
    auto tables = eawr::units::load_unit_tables(input);
    if (!tables) { std::cerr << eawr::core::format_diagnostic(tables.error()) << '\n'; return 1; }
    const auto held = [&](const std::string_view name) {
        return eawr::presentation::live::holds_space_model(filesystem.value(), name);
    };
    const auto check = [&](const std::string& id, const bool created, const bool drawn) {
        const auto* type = tables.value().find(id);
        expect(type != nullptr, "RCC-031: the installed tables list " + id);
        if (type == nullptr) return;
        const auto body = eawr::presentation::live::space_console_body(catalog.value().catalog, tables.value(), *type, held);
        std::cout << id << ": arrives as " << (type->deployed_space_type.empty() ? "itself" : type->deployed_space_type)
                  << ", created " << body.creatable << ", drawn " << body.drawable << '\n';
        expect(body.creatable == created && body.drawable == drawn,
            "RCC-031: " + id + (drawn ? " spawns and is drawn" : created ? " spawns undrawn" : " creates nothing"));
    };
    for (const auto& id : spawned) check(id, true, true);
    if (mod) {
        for (const auto& id : refused) check(id, false, false);
        check(baseless, true, false);
    }
    return failures == 0 ? 0 : 1;
}

} // namespace
} // namespace unit_tables_test_support

int main(const int argc, char** argv) {
    using namespace unit_tables_test_support;
    const std::string_view mode = argc > 1 ? argv[1] : "";
    if (mode == "--stock" || mode == "--mod") return installed_bodies(mode == "--mod");
    space_console_bodies();
    return failures == 0 ? 0 : 1;
}
