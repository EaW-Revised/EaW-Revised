#include "data_test_support.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/vfs/vfs.hpp"

#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace eawr::tests::data_contracts {

// ML-27 (#12303): a base type's repeated behaviour list tags are one list; a variant's last occurrence replaces it.
void behavior_list_contracts() {
    using namespace eawr::data;
    const auto root = std::filesystem::temp_directory_path() /
        ("eawr-behavior-lists-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root / "XML");
    std::ofstream(root / "XML/GameObjectFiles.xml") << "<Game_Object_Files><File>objects.xml</File></Game_Object_Files>";
    std::ofstream(root / "XML/objects.xml") << R"xml(<Objects>
<Marker Name="Repeated"><Behavior> ALPHA, BETA </Behavior><LandBehavior>GAMMA</LandBehavior><Mass>1</Mass>
  <behavior>ALPHA,DELTA</behavior><LandBehavior>EPSILON</LandBehavior><SpaceBehavior>ZETA</SpaceBehavior>
  <SpaceBehavior>ETA THETA</SpaceBehavior><Mass>2</Mass></Marker>
<Marker Name="Inherits"><Variant_Of_Existing_Type>Repeated</Variant_Of_Existing_Type></Marker>
<Marker Name="Replaces"><Variant_Of_Existing_Type>Repeated</Variant_Of_Existing_Type>
  <Behavior>IOTA</Behavior><Behavior>KAPPA</Behavior></Marker>
<Marker Name="Blank"><Behavior>ALPHA</Behavior><Behavior>TBD</Behavior><Behavior> </Behavior></Marker>
<Marker Name="Mixed"><Behavior>ONE</Behavior><Behavior> </Behavior><Behavior>TWO</Behavior><Behavior>TBD</Behavior></Marker>
<Marker Name="Single"><Behavior>ALPHA,BETA</Behavior></Marker>
</Objects>)xml";
    {
        const std::array mounts{eawr::vfs::MountSpec{"synthetic", root, "data", {}}};
        auto filesystem = eawr::vfs::Vfs::mount(mounts);
        expect(static_cast<bool>(filesystem), "behaviour lists: the synthetic data mounts");
        if (!filesystem) return;
        auto loaded = load_catalog(filesystem.value(), Profile::foc);
        expect(static_cast<bool>(loaded), "behaviour lists: the synthetic data loads");
        if (!loaded) return;
        const auto& catalog = loaded.value().catalog;
        const auto text = [](const Catalog& from, const std::string_view id, const std::string_view tag) {
            const auto object = from.resolve(id);
            const auto* value = object ? object.value().value(tag) : nullptr;
            const std::array<std::string_view, 1> tags{tag};
            std::array<std::optional<std::string>, 1> read;
            expect(from.read_texts(id, Category::game_object, tags, read) == static_cast<bool>(object)
                && read[0].has_value() == (value != nullptr) && (value == nullptr || *read[0] == value->value.raw_text),
                "read_texts() gives the resolved object's list");
            return object ? object.value().single_text(tag) : std::string("<unresolved>");
        };
        expect(text(catalog, "Repeated", "Behavior") == "ALPHA, BETA, ALPHA, DELTA",
            "ML-27: a base type's Behavior tags append in document order and keep a repeated name");
        expect(text(catalog, "Repeated", "LandBehavior") == "GAMMA, EPSILON", "ML-27: LandBehavior tags append");
        expect(text(catalog, "Repeated", "SpaceBehavior") == "ZETA, ETA, THETA", "ML-27: SpaceBehavior tags append");
        expect(text(catalog, "Repeated", "Mass") == "2", "ML-23: another repeated tag keeps its last value");
        expect(text(catalog, "Inherits", "Behavior") == "ALPHA, BETA, ALPHA, DELTA", "ML-27: a variant inherits the whole list");
        expect(text(catalog, "Replaces", "Behavior") == "KAPPA" && text(catalog, "Replaces", "LandBehavior") == "GAMMA, EPSILON",
            "ML-27: each occurrence in a variant replaces the list, and the other lists stay inherited");
        expect(text(catalog, "Blank", "Behavior") == "ALPHA", "ML-24: an empty or TBD occurrence adds nothing");
        expect(text(catalog, "Single", "Behavior") == "ALPHA,BETA", "a single occurrence keeps its authored text");
        // The readers of the definition itself (the galactic tables) see the same list.
        const std::array<const Definition*, 1> layers{catalog.find("Repeated")};
        const auto* node = layers.front() ? retail::single(layers, "Behavior") : nullptr;
        expect(node != nullptr && node->raw_text == "ALPHA, BETA, ALPHA, DELTA", "ML-27: the layered reader sees the whole list");
        const std::vector<ValueOverride> changes{{"Single", "Behavior", {"ONE", "TWO"}}};
        const auto changed = with_overrides(catalog, changes);
        expect(changed && text(changed.value(), "Single", "Behavior") == "ONE, TWO", "ML-27: overridden occurrences append too");

        const auto has_behavior = [&](const Catalog& from, std::string_view id, std::string_view expected) {
            const std::array<const Definition*, 1> own{from.find(id)};
            const auto* value = retail::single(own, "Behavior");
            return value && value->raw_text == expected && text(from, id, "Behavior") == expected;
        };
        expect(has_behavior(catalog, "Mixed", "ONE, TWO"), "ML-24: placeholders leave both real occurrences in the list");
        const std::array reparent{ValueOverride{"Repeated", "Variant_Of_Existing_Type", {"Single"}}};
        const auto derived = with_overrides(catalog, reparent);
        expect(derived && has_behavior(derived.value(), "Repeated", "ALPHA,DELTA") &&
            text(derived.value(), "Inherits", "Behavior") == "ALPHA,DELTA" &&
            text(derived.value(), "Repeated", "LandBehavior") == "EPSILON" &&
            text(derived.value(), "Repeated", "SpaceBehavior") == "ETA THETA",
            "ML-27: a loaded base becoming a variant uses only its last occurrences, including for descendants");
        const std::array detach{ValueOverride{"Replaces", "Variant_Of_Existing_Type", {}}};
        const auto detached = with_overrides(catalog, detach);
        expect(detached && has_behavior(detached.value(), "Replaces", "IOTA, KAPPA"),
            "ML-27: removing a variant parent restores all authored occurrences");

        const std::array parent{ValueOverride{"Single", "Variant_Of_Existing_Type", {"Repeated"}}};
        const std::array list_first{changes.front(), parent.front()};
        const std::array parent_first{parent.front(), changes.front()};
        const auto list_then_parent = with_overrides(catalog, list_first);
        const auto parent_then_list = with_overrides(catalog, parent_first);
        expect(list_then_parent && parent_then_list && has_behavior(list_then_parent.value(), "Single", "TWO") &&
            has_behavior(parent_then_list.value(), "Single", "TWO"),
            "ML-27: edit order within one overlay does not change the final variant list");
        const auto parent_only = with_overrides(catalog, parent);
        expect(parent_only && changed, "both starting overlays load");
        if (parent_only && changed) {
            const auto add_parent = with_overrides(changed.value(), parent);
            const auto add_list = with_overrides(parent_only.value(), changes);
            expect(add_parent && add_list && has_behavior(add_parent.value(), "Single", "TWO") &&
                has_behavior(add_list.value(), "Single", "TWO") && has_behavior(changed.value(), "Single", "ONE, TWO"),
                "ML-27: stacked overlays use the final parent without modifying the first overlay");
        }
    }
    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
}

} // namespace eawr::tests::data_contracts
