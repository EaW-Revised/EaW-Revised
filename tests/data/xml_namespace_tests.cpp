#include "eawr/core/interned_string.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <new>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

int main() {
    using namespace eawr::data;
    int failures{};
    const auto expect = [&](bool condition, const char* message) {
        if (!condition) { ++failures; std::cerr << "FAIL: " << message << '\n'; }
    };
    const auto root = std::filesystem::temp_directory_path() /
        ("eawr-xml-namespaces-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root / "XML");
    std::ofstream(root / "XML/GameObjectFiles.xml") << "<Game_Object_Files><File>objects.xml</File></Game_Object_Files>";
    // Invented identities collide on both the derived object and its variant base.
    std::ofstream(root / "XML/objects.xml") << R"xml(<Objects>
<UpgradeObject Name="Base"><Tactical_Build_Cost_Multiplayer>10</Tactical_Build_Cost_Multiplayer>
<Abilities><Combat_Bonus_Ability Name="Base"><Damage_Bonus_Percentage>.1</Damage_Bonus_Percentage></Combat_Bonus_Ability></Abilities></UpgradeObject>
<UpgradeObject Name="Derived"><Variant_Of_Existing_Type>Base</Variant_Of_Existing_Type>
<Abilities><Combat_Bonus_Ability Name="Derived"><Variant_Of_Existing_Type>Base</Variant_Of_Existing_Type></Combat_Bonus_Ability></Abilities></UpgradeObject>
<UpgradeObject Name="Later"><Tactical_Build_Cost_Multiplayer>1</Tactical_Build_Cost_Multiplayer></UpgradeObject>
<UpgradeObject Name="Later"><Tactical_Build_Cost_Multiplayer>2</Tactical_Build_Cost_Multiplayer>
<Abilities><Combat_Bonus_Ability Name="Later"/></Abilities></UpgradeObject>
<UpgradeObject Name="Holder"><Abilities><Combat_Bonus_Ability Name="AbilOnly"><Damage_Bonus_Percentage>.1</Damage_Bonus_Percentage></Combat_Bonus_Ability></Abilities></UpgradeObject>
</Objects>)xml";
    const std::array mounts{eawr::vfs::MountSpec{"synthetic", root, "data", {}}};
    auto filesystem = eawr::vfs::Vfs::mount(mounts);
    if (!filesystem) return 2;
    auto loaded = load_catalog(filesystem.value(), Profile::foc);
    if (!loaded) return 2;
    const auto& catalog = loaded.value().catalog;
    {   // The shared strings behind SourceLocation and XmlNode names: equal contents are one pool entry and read as a string.
        const eawr::core::InternedString a("Data/XML/Objects.xml");
        const eawr::core::InternedString b(std::string("Data/XML/Objects.xml"));
        expect(a == b && &a.str() == &b.str(), "equal interned strings share one pool entry");
        expect(a == "Data/XML/Objects.xml" && a != std::string("other") && !a.empty() && eawr::core::InternedString().empty(),
            "interned string compares and reads as a string");
        expect(std::string("x/") + a == "x/Data/XML/Objects.xml", "interned string concatenates");
        const auto* derived = catalog.find("Derived");
        expect(derived && !derived->root.children.empty() && derived->root.source.logical_path == derived->root.children.front().source.logical_path
            && &derived->root.source.logical_path.str() == &derived->root.children.front().source.logical_path.str(),
            "every node of a file shares its path string");
    }
    // Duplicate Names keep every definition and the FIRST registered one answers a global lookup (PL-20, #5700):
    // the game object precedes the ability nested inside it.
    expect(catalog.find("Derived") && catalog.find("Derived")->category == Category::game_object,
        "legacy find answers the first registered definition");
    const auto copy = catalog;
    for (int repeat = 0; repeat < 3; ++repeat) {
        if (repeat == 2) copy.release_resolved_objects();
        const auto legacy = catalog.resolve("Derived");
        const auto object = catalog.resolve("derived", Category::game_object);
        const auto ability = catalog.resolve("DERIVED", Category::ability);
        expect(legacy && legacy.value().category == Category::game_object && legacy.value().type_name == "UpgradeObject",
            "legacy cache remains separate");
        expect(object && object.value().type_name == "UpgradeObject" && object.value().chain.size() == 2,
            "game-object variant chain stays in its namespace, including cached resolves");
        if (object) {
            const auto* cost = object.value().value("Tactical_Build_Cost_Multiplayer");
            expect(cost && cost->value.raw_text == "10", "base object's cost is inherited across a colliding name");
        }
        expect(ability && ability.value().type_name == "Combat_Bonus_Ability" && ability.value().chain.size() == 2,
            "ability namespace resolves its own variant base without a false cycle");
    }
    {   // What a release reports is what a later rebuild holds again, each under the lookup that asked for it.
        catalog.release_resolved_objects();
        const auto before = catalog.resolve_shared("derived", Category::game_object);
        static_cast<void>(catalog.resolve("Derived", Category::ability));
        static_cast<void>(catalog.resolve("Derived"));
        std::vector<ResolvedId> dropped;
        copy.release_resolved_objects(&dropped);
        const auto held = [&](const std::optional<Category> category) {
            return std::count_if(dropped.begin(), dropped.end(), [&](const ResolvedId& one) {
                return one.object_id == "Derived" && one.category == category;
            });
        };
        expect(dropped.size() == 3 && held(Category::game_object) == 1 && held(Category::ability) == 1 && held(std::nullopt) == 1,
            "a release reports every object it held once");
        // The exact lookups, in one order; read before anything asks the catalog again.
        const auto lookups = [](std::vector<ResolvedId> ids) {
            std::sort(ids.begin(), ids.end(), [](const ResolvedId& a, const ResolvedId& b) {
                return a.object_id != b.object_id ? a.object_id < b.object_id : a.category < b.category;
            });
            std::vector<std::pair<std::string, std::optional<Category>>> result;
            for (auto& id : ids) result.emplace_back(std::move(id.object_id), id.category);
            return result;
        };
        std::atomic<bool> stop{true};
        std::vector<ResolvedId> remade;
        catalog.remake_resolved_objects(dropped, catalog.resolved_trims(), stop);
        catalog.release_resolved_objects(&remade);
        expect(remade.empty(), "a stopped rebuild makes nothing");
        stop = false;
        catalog.remake_resolved_objects(dropped, copy.resolved_trims(), stop);
        catalog.release_resolved_objects(&remade);
        expect(lookups(remade) == lookups(dropped), "a rebuild holds exactly the reported lookups again");
        catalog.release_resolved_objects(&remade);
        expect(remade.empty(), "a release leaves nothing behind");
        catalog.remake_resolved_objects(dropped, catalog.resolved_trims(), stop);
        const auto after = catalog.resolve_shared("Derived", Category::game_object);
        expect(before && after && before.value() != after.value() && before.value()->values.size() == after.value()->values.size()
            && before.value()->chain == after.value()->chain, "a rebuilt object equals the one given back");

        // A rebuild decided on before a drop keeps nothing after it, not even the object it was making at that moment.
        const auto decided = catalog.resolved_trims();
        catalog.release_resolved_objects();
        catalog.remake_resolved_objects(dropped, decided, stop);
        catalog.release_resolved_objects(&remade);
        expect(remade.empty(), "a rebuild from before a release makes nothing");
        static std::barrier<> made(2), dropped_again(2);
        std::thread worker([&, trims = catalog.resolved_trims()] {
            catalog.remake_resolved_objects(dropped, trims, stop, [] { made.arrive_and_wait(); dropped_again.arrive_and_wait(); });
        });
        made.arrive_and_wait(); // the worker holds its first object and has not kept it
        catalog.release_resolved_objects(&remade);
        expect(remade.empty(), "the held object is not in the cache yet");
        dropped_again.arrive_and_wait();
        worker.join(); // a second object would wait at the barrier for ever
        catalog.release_resolved_objects(&remade);
        expect(remade.empty(), "a release across a running rebuild stays empty");

        // Out of memory ends the rebuild, not the program; the catalog goes on.
        catalog.remake_resolved_objects(dropped, catalog.resolved_trims(), stop, [] { throw std::bad_alloc(); });
        catalog.release_resolved_objects(&remade);
        expect(remade.empty(), "a rebuild without memory gives up");
        expect(static_cast<bool>(catalog.resolve("Derived", Category::game_object)), "a lookup works after a rebuild gave up");
    }
    expect(catalog.find("Later", Category::game_object) && catalog.find("Later", Category::game_object)->namespace_winner,
        "namespace winner is retained for a name that is also an ability");
    const auto later = catalog.resolve("Later", Category::game_object);
    expect(later && later.value().value("Tactical_Build_Cost_Multiplayer") &&
        later.value().value("Tactical_Build_Cost_Multiplayer")->value.raw_text == "1",
        "same-namespace duplicates: the first registered definition answers (PL-20)");
    expect(!catalog.find("Derived", Category::hardpoint) && !catalog.resolve("Derived", Category::hardpoint),
        "a namespace miss never falls back to another registry");
    // A legacy override addresses the first registered definition of the name: the game object for "Derived", the
    // ability for the ability-only name.
    const std::array overrides{ValueOverride{"Derived", "Tactical_Build_Cost_Multiplayer", {"7"}},
                               ValueOverride{"AbilOnly", "Damage_Bonus_Percentage", {".5"}}};
    const auto changed = with_overrides(catalog, overrides);
    expect(static_cast<bool>(changed), "legacy ability override succeeds");
    if (changed) {
        const auto object = changed.value().resolve("Derived", Category::game_object);
        changed.value().release_resolved_objects();
        const auto refreshed = changed.value().resolve("Derived", Category::game_object);
        const auto original = catalog.resolve("Derived", Category::game_object);
        expect(refreshed && refreshed.value().single_text("Tactical_Build_Cost_Multiplayer") == "7"
            && original && original.value().single_text("Tactical_Build_Cost_Multiplayer") == "10",
            "discarding merged XML preserves overlay and base provenance on refill");
        const auto ability = changed.value().resolve("Derived", Category::ability);
        const auto only = changed.value().resolve("AbilOnly", Category::ability);
        expect(object && object.value().type_name == "UpgradeObject", "overlay keeps game-object selection");
        expect(object && object.value().value("Tactical_Build_Cost_Multiplayer") &&
            object.value().value("Tactical_Build_Cost_Multiplayer")->value.raw_text == "7",
            "overlay selects the overridden game object for the colliding name");
        expect(ability && ability.value().type_name == "Combat_Bonus_Ability" &&
            !ability.value().value("Tactical_Build_Cost_Multiplayer"),
            "the colliding ability namespace does not take the game-object override");
        expect(only && only.value().value("Damage_Bonus_Percentage") &&
            only.value().value("Damage_Bonus_Percentage")->value.raw_text == ".5",
            "overlay and namespace cache select the overridden ability");
    }
    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
    return failures ? 1 : 0;
}
