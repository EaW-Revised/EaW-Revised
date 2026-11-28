#include "../../apps/viewer/src/galactic/planet_search.hpp"
#include "../../apps/viewer/src/galactic/planet_search_layout.hpp"
#include "ui_test_support.hpp"
#include "../support/runtime_path.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>

int main() {
    using namespace eawr;
    namespace search = viewer::galactic;
    using test::ui::expect;
    expect(search::planet_search_name(false, "", "Planète cachée", "Internal") == "Planète cachée",
        "hidden HUD captions resolve the authored localized name without discovery facts");
    expect(search::planet_search_name(false, "", "", "Internal") == "Internal",
        "hidden names retain the map's internal-name fallback");
    expect(search::planet_search_name(false, "", "   ", "Dummy") == "   ",
        "an explicitly blank authored dummy stays blank for index exclusion");
    expect(search::planet_search_name(true, "", "Label", "Internal").empty(),
        "normal rows preserve the HUD's blank-name admission");
    search::PlanetSearchIndex index;
    const auto alphabetical = [](const auto& a, const auto& b) { return a < b; };
    std::vector<search::PlanetSearchEntry> source{
        {4, "Beta", "beta", true}, {2, "Hidden system", "hidden system", false},
        {9, "Alpha", "alpha", true}, {6, "Alpha", "alpha", true},
        {11, "Planète", "planète", true}, {18, "Missing_Text_Internal", "missing_text_internal", true},
        {23, "   ", "   ", true}};
    expect(index.update(source, alphabetical), "new discovered/localized names build an index");
    expect(index.filter("") == std::vector<std::uint64_t>({9,6,4,2,18,11}), "empty query includes hidden names alphabetically; equal names retain campaign order");
    expect(index.filter("ph") == std::vector<std::uint64_t>({9,6}), "incremental substring searches display text");
    expect(index.filter("hidden") == std::vector<std::uint64_t>({2}), "undiscovered names remain searchable");
    expect(index.filter("   ").empty(), "a mod's deliberately blank-name dummy has no search row");
    expect(index.filter("planète") == std::vector<std::uint64_t>({11}), "localized UTF-8 keys survive the model intact");
    expect(index.filter("missing_text") == std::vector<std::uint64_t>({18}), "the caller's internal-name fallback is searchable");
    expect(!index.update(source, alphabetical), "unchanged discovery and language do not sort again");
    source[1].name = "Another hidden name";
    expect(index.update(source, alphabetical), "hidden-name changes refresh the listed name");
    source[2].discovered = false;
    expect(index.update(source, alphabetical) && index.filter("alpha") == std::vector<std::uint64_t>({9,6}), "observer changes retain names but update row admission");
    const auto discovered = [&](std::uint64_t id) {
        const auto row = std::find_if(index.entries().begin(), index.entries().end(),
            [id](const auto& entry) { return entry.id == id; });
        return row != index.entries().end() && row->discovered;
    };
    expect(!discovered(9), "a retained hidden row carries no selection/art admission");
    source[2].discovered = true;
    expect(index.update(source, alphabetical) && discovered(9), "exploration turns the same retained row into a normal row");
    source[3].name = "Autre nom"; source[3].folded = "autre nom";
    expect(index.update(source, alphabetical) && index.filter("alpha") == std::vector<std::uint64_t>({9}), "language/name changes replace the old search text");
    // A relocated test package (the cross route's Windows test stage) supplies the source root at run time (#7546).
    const auto directory = testing::runtime_path("EAWR_TEST_SOURCE_ROOT", "tools/revised_planet_search",
        EAWR_SOURCE_DIR "/tools/revised_planet_search");
    const std::array mounts{vfs::MountSpec{"project", directory, "data/xml", {}}};
    auto files = vfs::Vfs::mount(mounts);
    expect(bool(files), "the shipped project dialog mounts without retail assets");
    if (files) {
        bool invalid{};
        const auto layout = search::load_planet_search_layout(files.value(), invalid);
        expect(bool(layout) && !invalid, "the shipped dialog parses through the mounted project layer");
        if (layout) {
            expect(layout->dialog.controls.size() == 4, "dialog has text, results, the owned-only toggle and close; no unrequested extras");
            expect(layout->picture && layout->emblem, "both optional art columns are enabled by the layout");
            expect(layout->row_scale == 1.2F, "the shipped layout enlarges the result rows by Row_Scale 1.2");
        }
        auto document = data::load_document(files.value(), "Data/XML/RevisedPlanetSearch.xml");
        if (document) {
            auto unscaled = document.value();
            std::erase_if(unscaled.root.children, [](const auto& node) { return node.name == "Row_Scale"; });
            const auto plain = search::parse_planet_search_layout(unscaled);
            expect(plain && plain->row_scale == 1.0F, "an absent Row_Scale keeps the kit's List_Box size (1.0)");
            auto scaled = document.value();
            for (auto& child : scaled.root.children) if (child.name == "Row_Scale") child.raw_text = " 1.5 ";
            const auto larger = search::parse_planet_search_layout(scaled);
            expect(larger && larger->row_scale == 1.5F, "a mod restyle may set its own Row_Scale");
            for (auto& child : scaled.root.children) if (child.name == "Row_Scale") child.raw_text = "large";
            expect(!search::parse_planet_search_layout(scaled), "a non-numeric Row_Scale rejects the restyle whole");
            for (auto& child : scaled.root.children) if (child.name == "Row_Scale") child.raw_text = "0";
            expect(!search::parse_planet_search_layout(scaled), "a collapsing Row_Scale rejects the restyle whole");
            const auto toggle = std::find_if(layout->dialog.controls.begin(), layout->dialog.controls.end(),
                [](const auto& control) { return control.id_name == "IDC_PLANET_SEARCH_OWNED"; });
            expect(toggle != layout->dialog.controls.end() && toggle->statement == "CONTROL" && toggle->class_name == "Button"
                && std::find(toggle->style.begin(), toggle->style.end(), "BS_AUTOCHECKBOX") != toggle->style.end(),
                "PS-10: the owned-only toggle is a plain autocheckbox control");
            auto no_toggle = document.value();
            std::erase_if(no_toggle.root.children, [](const auto& node) {
                if (node.name != "Control") return false;
                for (const auto& attribute : node.attributes) if (attribute.value == "IDC_PLANET_SEARCH_OWNED") return true;
                return false;
            });
            const auto without_toggle = search::parse_planet_search_layout(no_toggle);
            expect(without_toggle && without_toggle->dialog.controls.size() == 3, "PS-10: a mod layout may omit the toggle");
            auto broken = document.value();
            std::erase_if(broken.root.children, [](const auto& node) { return node.name == "Control"; });
            expect(!search::parse_planet_search_layout(broken), "a restyle without required controls is rejected whole");
            auto restyled = document.value();
            for (auto& child : restyled.root.children) if (child.name == "Owner_Emblem") child.raw_text = "False";
            const auto without_emblem = search::parse_planet_search_layout(restyled);
            expect(without_emblem && !without_emblem->emblem, "a mod may remove the emblem column through XML");
            for (auto& child : restyled.root.children) if (child.name == "Size") child.raw_text = "NaN 280";
            expect(!search::parse_planet_search_layout(restyled), "non-numeric geometry cannot reach the viewer");
        }
    }
    const auto temporary = std::filesystem::temp_directory_path() /
        ("eawr-search-layout-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto lower = temporary / "lower", higher = temporary / "higher";
    std::filesystem::create_directories(lower / "XML");
    std::filesystem::create_directories(higher / "XML");
    std::filesystem::copy_file(directory / "RevisedPlanetSearch.xml", lower / "XML/RevisedPlanetSearch.xml");
    {
        std::ofstream broken(higher / "XML/RevisedPlanetSearch.xml");
        broken << "<Planet_Search><Size>240 280</Size><Offset>16 96</Offset></Planet_Search>";
    }
    const std::array layered_mounts{vfs::MountSpec{"mod", higher, "data", {}}, vfs::MountSpec{"project", lower, "data", {}}};
    auto layered = vfs::Vfs::mount(layered_mounts);
    expect(bool(layered), "a higher mod layout and lower project layer mount together");
    if (layered) {
        bool invalid{};
        const auto layout = search::load_planet_search_layout(layered.value(), invalid);
        expect(layout && invalid && layout->dialog.controls.size() == 4, "a broken mod restyle reports invalid but retains the valid lower dialog");
    }
    testing::remove_temp_directory(temporary);
    source.clear();
    for (std::uint64_t id = 1; id <= 240; ++id) source.push_back({id, "System " + std::to_string(id), "system " + std::to_string(id), true});
    expect(index.update(source, alphabetical) && index.filter("").size() == 240, "large mod-sized galaxies have no result cap");
    expect(index.filter("system 239") == std::vector<std::uint64_t>({239}), "a planet beyond the initial visible rows remains searchable");
    // PS-10: owned-only filter.
    source = {{1, "Alpha", "alpha", true, true}, {2, "Beta", "beta", true, false}, {3, "Gamma", "gamma", false, false},
        {4, "Alphard", "alphard", true, true}, {5, "Delta", "delta", true, true}};
    expect(index.update(source, alphabetical), "owned flags build the index");
    expect(index.filter("") == std::vector<std::uint64_t>({1,4,2,5,3}), "toggle off (default) lists every planet as before");
    expect(index.filter("", false) == index.filter(""), "an explicit off equals the default");
    expect(index.filter("", true) == std::vector<std::uint64_t>({1,4,5}), "toggle on lists only the observer's planets");
    expect(index.filter("alph", true) == std::vector<std::uint64_t>({1,4}), "the text filter still narrows an owned-only list");
    expect(index.filter("beta", true).empty() && index.filter("gamma", true).empty(),
        "another player's planet and an undiscovered planet never appear owned-only");
    source[1].owned = true;
    expect(index.update(source, alphabetical) && index.filter("", true).size() == 4, "capturing a planet changes the index");
    return test::ui::failures() ? 1 : 0;
}
