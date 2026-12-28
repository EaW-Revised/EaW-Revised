// ML-24: the stock FoC variants whose blank or TBD values inherit a parent's real value, through
// EffectiveObject::single_text (the reader the battle-audio, minimap and scene readers use).
// Runs against EAWR_EAW_GAME_ROOT; exit 77 (skip) without it.

#include "../support/self_test.hpp"
#include "../support/env.hpp"
#include "../support/check.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/vfs/vfs.hpp"

#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

eawr::testing::Checker local_checker;
int& failures = local_checker.failures;

void expect(const bool condition, const std::string& message) {
    local_checker.check(condition, message, std::cerr);
}

std::optional<std::string> environment(const char* name) {
    return eawr::testing::environment(name);
}

struct Row {
    std::string_view object;
    std::string_view tag;
    std::string_view expected;
};

} // namespace

int main() {
    if (!eawr::testing::support_contract_self_test()) {
        std::cerr << "FAIL: shared check/require self-test\n";
        return 1;
    }
    const auto root = environment("EAWR_EAW_GAME_ROOT");
    if (!root) return 77;
    std::vector<eawr::vfs::MountSpec> specs;
    for (const auto& [id, folder] : {std::pair{std::string("expansion"), std::string("corruption")},
                                     std::pair{std::string("base"), std::string("GameData")}}) {
        auto manifest = eawr::vfs::resolve_manifest_mount(id, std::filesystem::path(*root) / folder / "Data");
        expect(static_cast<bool>(manifest), "FoC layer mounts");
        if (!manifest) return 1;
        specs.push_back(std::move(manifest).value().mount);
    }
    auto filesystem = eawr::vfs::Vfs::mount(specs);
    expect(static_cast<bool>(filesystem), "FoC vfs mounts");
    if (!filesystem) return 1;
    auto loaded = eawr::data::load_catalog(filesystem.value(), eawr::data::Profile::foc);
    expect(static_cast<bool>(loaded), "FoC catalog loads");
    if (!loaded) return 1;

    std::vector<Row> rows;
    for (const auto* hero : {"Biggs_XWing", "Hobbie_XWing", "Porkins_XWing"}) {
        rows.push_back({hero, "SFXEvent_Assist_Move", "Unit_Assist_Move_Wedge"});
        rows.push_back({hero, "SFXEvent_Assist_Attack", "Unit_Assist_Attack_Wedge"});
    }
    rows.push_back({"Red_Leader_XWing", "SFXEvent_Assist_Move", "Unit_Assist_Move_X_Wing"});
    rows.push_back({"Red_Leader_XWing", "SFXEvent_Assist_Attack", "Unit_Assist_Attack_X_Wing"});
    for (const auto* hero : {"Rogue_2_XWing", "Rogue_4_XWing", "Rogue_7_XWing", "Rogue_10_XWing", "Rogue_11_XWing"}) {
        rows.push_back({hero, "SFXEvent_Assist_Move", "Unit_Assist_Move_Wedge_Rogue"});
        rows.push_back({hero, "SFXEvent_Assist_Attack", "Unit_Assist_Attack_Wedge_Rogue"});
    }
    rows.push_back({"Millennium_Falcon_Ground_CIN", "SFXEvent_Select", "Unit_Select_Han_Solo"});
    rows.push_back({"Millennium_Falcon_Ground_CIN", "SFXEvent_Move", "Unit_Move_Han_Solo"});
    rows.push_back({"Millennium_Falcon_Ground_CIN", "SFXEvent_Fleet_Move", "Unit_Fleet_Move_Han_Solo"});
    rows.push_back({"Millennium_Falcon_Ground_CIN", "SFXEvent_Attack", "Unit_Attack_Han_Solo"});
    rows.push_back({"Millennium_Falcon_Ground_CIN", "SFXEvent_Guard", "Unit_Guard_Han_Solo"});
    rows.push_back({"Underworld_Vehicle_Transport_Landing_CIN", "SFXEvent_Guard", "Unit_Guard_Han_Solo"});
    rows.push_back({"The_Peacebringer", "No_Colorization_Color", "255, 255, 255, 255"});
    rows.push_back({"Underworld_Vehicle_Transport_Landing_Saleucami_CIN", "LandBehavior", "HIDE_WHEN_FOGGED"});

    for (const auto& row : rows) {
        const std::string label = std::string(row.object) + " " + std::string(row.tag);
        const auto object = loaded.value().catalog.resolve(row.object);
        expect(static_cast<bool>(object), label + ": resolves");
        if (!object) continue;
        expect(object.value().single_text(row.tag) == row.expected, label + ": inherits " + std::string(row.expected));
        // The stock variant's own occurrence is blank (the old value() read saw nothing).
        const auto* own = object.value().value(row.tag);
        expect(own != nullptr && own->value.raw_text != row.expected, label + ": the variant itself authors a placeholder");
    }
    // ML-27 (#12303): the stock base types that repeat a behaviour list tag hold every occurrence, in document order.
    const std::vector<Row> repeated{
        {"N_Small_Ground_Base_Shield_Build_Pad", "Behavior",
            "TACTICAL_BUILD_OBJECTS, REVEAL, HIDE_WHEN_FOGGED, CAPTURE_POINT, BASE_SHIELD, TACTICAL_BUILD_OBJECTS, REVEAL"},
        {"Prop_Good_Ground_Area", "LandBehavior", "DUMMY_TOOLTIP, UNIT_AI"},
        {"Prop_MoistureCollector", "LandBehavior", "LAND_OBSTACLE, LAND_OBSTACLE"},
        // Its faction variant authors the tag once, which replaces the inherited list.
        {"E_Small_Ground_Base_Shield_Build_Pad", "Behavior", "TACTICAL_BUILD_OBJECTS,REVEAL, BASE_SHIELD, HIDE_WHEN_FOGGED"}};
    for (const auto& row : repeated) {
        const auto object = loaded.value().catalog.resolve(row.object);
        expect(object && object.value().single_text(row.tag) == row.expected,
            std::string(row.object) + " " + std::string(row.tag) + ": reads " + std::string(row.expected));
    }
    if (failures != 0) {
        std::cerr << failures << " stock ML-24 contract(s) failed\n";
        return 1;
    }
    std::cout << "stock ML-24 inheritance: " << rows.size() << " rows\n";
    return 0;
}
