#include "../support/env.hpp"
#include "../support/result.hpp"
#include "../support/temp_dir.hpp"
#include "galactic_support.hpp"
#include "workshop_mod_folder.hpp"
#include "eawr/assets/map.hpp"
#include "eawr/campaign/preparation_ahead.hpp"
#include "eawr/campaign/setup.hpp"
#include "eawr/campaign/setup_plan.hpp"
#include "eawr/campaign/space_maps.hpp"
#include "eawr/campaign/story_plots.hpp"
#include "eawr/data/galactic/galactic_data.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/units/script_type_names.hpp"
#include "eawr/units/unit_tables_galactic.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The object types the story battles' scripts name (WST-45): story_script_types answers exactly what the plain walk answers
// (`reference` below: every name is searched in the whole list of names to load): the same types per plot in the same order, and
// the same names to load.
//   no argument  synthetic scripts and types
// The installed modes also compare the map decodes of the same preparation.
//   stock | remake | tr  every campaign of the installed stack; a host without it skips (77)
namespace {
namespace cp = eawr::campaign;
namespace gc = eawr::sim::galactic;
namespace units = eawr::units;
using eawr::testing::take;
using galactic_test::expect;
using Clock = std::chrono::steady_clock;

struct Missing : std::runtime_error { using std::runtime_error::runtime_error; };

std::string upper(std::string_view text) {
    std::string out(text);
    for (char& c : out) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return out;
}
std::string_view trimmed(std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    return first == std::string_view::npos ? std::string_view{} : text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

bool same_name(std::string_view a, std::string_view b) {
    a = trimmed(a); b = trimmed(b);
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const char x, const char y) {
        const auto fold = [](const char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; };
        return fold(x) == fold(y);
    });
}
std::map<std::string, std::vector<std::string>> reference(const eawr::vfs::Vfs& files, const eawr::data::Catalog& catalog,
    const cp::StoryMissions& missions, std::set<std::string>& load_types) {
    std::map<std::string, std::vector<std::string>> out;
    for (const auto& [plot, subplots] : missions.plots)
        for (const auto& sub : subplots) {
            if (sub.script.empty()) continue;
            std::set<std::string> named;
            for (const auto& word : units::story_script_literals(files, sub.script)) {
                if (word.size() > 128) continue;
                if (const auto* found = catalog.find(word, eawr::data::Category::game_object)) named.insert(found->id);
            }
            for (const auto& name : named) {
                const auto known = std::find_if(load_types.begin(), load_types.end(), [&](const auto& row) { return same_name(row, name); });
                const auto spelling = known == load_types.end() ? name : *known;
                load_types.insert(spelling);
                out[plot].push_back(spelling);
            }
        }
    return out;
}

// The space entry preparation decodes its maps on several threads (map_placed_types): the same answer as one thread, map by map,
// for every map of the stack, the ones that do not decode included.
void compare_maps(const eawr::vfs::Vfs& files, const eawr::data::Catalog& catalog, const std::string& label) {
    std::vector<std::string> paths{"data/art/maps/not_a_map_of_this_stack.ted"};
    for (const auto& entry : take(files.enumerate("data/art/maps/", ".ted"))) paths.push_back(entry.canonical_path);
    const auto types = eawr::assets::object_type_catalog(catalog);
    const auto start = Clock::now();
    const auto wanted = cp::map_placed_types(files, paths, types, 1);
    const auto middle = Clock::now();
    const auto actual = cp::map_placed_types(files, paths, types, 4);
    const auto end = Clock::now();
    expect(wanted.size() == paths.size() && actual.size() == paths.size() && !wanted.front(), label + ": one answer per map, a missing map refused");
    std::size_t decoded = 0;
    for (std::size_t i = 0; i < std::min(wanted.size(), actual.size()); ++i) {
        if (wanted[i]) ++decoded;
        const bool same = wanted[i] ? actual[i] && actual[i].value().kind == wanted[i].value().kind && actual[i].value().names == wanted[i].value().names
            : !actual[i] && actual[i].error().code == wanted[i].error().code && actual[i].error().message == wanted[i].error().message;
        expect(same, label + ": " + paths[i] + " answers the same from several threads");
    }
    const auto ms = [](const Clock::duration time) { return std::chrono::duration<double, std::milli>(time).count(); };
    std::cout << label << " maps: " << paths.size() << " decoded=" << decoded << " | one thread ms=" << ms(middle - start) << " four ms=" << ms(end - middle) << '\n';
    const std::atomic<bool> cancelled{true};
    const cp::PreparationAhead ahead{&cancelled};
    const auto stopped = cp::map_placed_types(files, paths, types, 4, &ahead);
    expect(stopped.size() == paths.size() && std::none_of(stopped.begin(), stopped.end(), [](const auto& row) { return static_cast<bool>(row); }),
        label + ": a stopped preparation decodes nothing");
}

// Runs both over one list of names to load and compares everything they answer.
void compare(const eawr::vfs::Vfs& files, const eawr::data::Catalog& catalog, const cp::StoryMissions& missions,
    const std::set<std::string>& load_types, const std::string& label) {
    auto wanted_load = load_types, load = load_types;
    const auto wanted = reference(files, catalog, missions, wanted_load);
    const auto actual = cp::story_script_types(files, catalog, missions, load);
    expect(actual.by_plot == wanted, label + ": the same types per plot, in the same order");
    expect(load == wanted_load, label + ": the same names to load");
    std::cout << label << ": scripts=" << actual.scripts << " names=" << actual.names << " names to load " << load_types.size()
        << " -> " << load.size() << '\n';
}

void synthetic() {
    struct Tree {
        std::filesystem::path root = std::filesystem::temp_directory_path()
            / ("eawr-story-script-types-" + std::to_string(Clock::now().time_since_epoch().count()));
        ~Tree() { eawr::testing::remove_temp_directory(root); }
    } tree;
    const auto write = [&](const std::string& path, const std::string_view value) {
        std::filesystem::create_directories((tree.root / path).parent_path());
        std::ofstream(tree.root / path, std::ios::binary) << value;
    };
    write("XML/GameObjectFiles.xml", "<Game_Object_Files><File>objects.xml</File></Game_Object_Files>");
    write("XML/objects.xml", R"xml(<Objects><SpaceUnit Name="Zeta_Ship"/><SpaceUnit Name="Alpha_Ship"/><SpaceUnit Name="Beta_Ship"/>
<SpaceUnit Name="Module_Ship"/><SpaceUnit Name="Deep_Ship"/><SpaceUnit Name="Never_Named"/></Objects>)xml");
    // Two scripts over the same modules; the modules require each other, one is missing, one is found in the second root.
    write("Scripts/Story/first.lua", "require('Shared')\nrequire(\"Absent\")\nlocal t = { 'ZETA_SHIP', \"Alpha_Ship\", 'Not_A_Type' }\n");
    write("Scripts/Story/second.lua", "require \"shared\"\nlocal t = \"beta_ship\"\nlocal u = 'Zeta_Ship'\n");
    write("Scripts/Library/shared.lua", "require(\"Deep\")\nlocal m = 'Module_Ship'\n");
    write("Scripts/GameObject/deep.lua", "require(\"Shared\")\nlocal d = 'deep_ship'\n");
    const std::array mounts{eawr::vfs::MountSpec{"base", tree.root, "data", {}}};
    const auto files = take(eawr::vfs::Vfs::mount(mounts));
    const auto loaded = take(eawr::data::load_catalog(files, eawr::data::Profile::foc));
    cp::StoryMissions missions;
    const auto sub = [](std::string script) { gc::story::SubPlotDef row; row.script = std::move(script); return row; };
    missions.plots["A.XML"] = {sub("First"), sub(""), sub("Second.lua")};
    missions.plots["B.XML"] = {sub(" Second "), sub("Missing")};
    const std::set<std::string> load{"ALPHA_SHIP", "Alpha_ship", "Zeta_Ship", "module_ship"};
    compare(files, loaded.catalog, missions, load, "synthetic");
    compare(files, loaded.catalog, missions, {}, "synthetic, nothing loaded yet");

    auto names = load;
    const auto found = cp::story_script_types(files, loaded.catalog, missions, names);
    expect(found.by_plot.at("A.XML") == std::vector<std::string>{"ALPHA_SHIP", "Deep_Ship", "module_ship", "Zeta_Ship",
            "Beta_Ship", "Deep_Ship", "module_ship", "Zeta_Ship"},
        "each script's types in name order, script after script, a loaded type in the spelling it is loaded with");
    expect(found.by_plot.at("B.XML") == std::vector<std::string>{"Beta_Ship", "Deep_Ship", "module_ship", "Zeta_Ship"},
        "a second plot with the same script names the same types");
    expect(names == std::set<std::string>{"ALPHA_SHIP", "Alpha_ship", "Beta_Ship", "Deep_Ship", "Zeta_Ship", "module_ship"},
        "only types the campaign does not load in any case are added");
}

std::vector<eawr::vfs::MountSpec> mount_stack(const std::string& mod) {
    const auto root = eawr::testing::game_root();
    if (!root) throw Missing("set EAWR_EAW_GAME_ROOT");
    const std::filesystem::path game(*root);
    std::vector<eawr::vfs::LayerRoot> layers;
    if (!mod.empty()) {
        const auto folder = galactic_test::workshop_mod_folder(mod, game);
        if (folder.empty()) throw Missing("workshop mod folder " + mod + " is not on this host");
        layers = eawr::vfs::mod_chain_roots(folder);
    }
    layers.emplace_back("expansion", game / "corruption" / "Data");
    layers.emplace_back("base", game / "GameData" / "Data");
    std::vector<eawr::vfs::MountSpec> mounts;
    for (auto& layer : take(eawr::vfs::resolve_manifest_chain(layers))) mounts.push_back(std::move(layer.mount));
    return mounts;
}

// The tactical plots of the space corruption missions, as the space entry preparation collects them.
std::vector<std::string> mission_plots(const eawr::data::Catalog& catalog, const cp::CampaignSetupPlan& plan) {
    std::vector<std::string> out;
    for (const auto& location : plan.locations()) if (location.planet) {
        const auto planet = catalog.resolve(location.original_type, eawr::data::Category::game_object);
        if (!planet) continue;
        for (int slot = 1; slot <= 3; ++slot) {
            const auto prefix = "Corruption_" + std::to_string(slot) + "_Tactical_";
            if (upper(planet.value().single_text(prefix + "Game_Mode")) != "SPACE") continue;
            if (const auto script = planet.value().single_text(prefix + "Script_Name"); !script.empty()) out.push_back(script);
        }
    }
    return out;
}

void installed(const std::string& label, const std::string& mod) {
    const auto files = take(eawr::vfs::Vfs::mount(mount_stack(mod)));
    const auto loaded = take(eawr::data::load_catalog(files, mod.empty() ? eawr::data::Profile::foc : eawr::data::Profile::remake));
    const auto data = take(eawr::data::galactic::load_galactic_data(files, loaded.catalog));
    const auto types = units::galactic_type_table(loaded.catalog);
    cp::CampaignSetupOptions options;
    for (const auto& faction : data.factions) {
        const auto id = static_cast<gc::PlayerId>(options.players.size() + 1);
        options.players.push_back({{id, id, 0}, faction.name, true});
    }
    std::vector<std::string> names;
    for (const auto& type : types.types) names.push_back(type.name);
    std::sort(names.begin(), names.end());
    for (const auto& name : names) options.types.push_back({options.types.size() + 1, name});
    auto routing = data; // the starting forces do not matter to the plots
    for (auto& row : routing.campaigns) row.starting_forces.clear();
    std::size_t campaigns = 0, skipped = 0, with_scripts = 0;
    std::set<std::pair<std::string, std::set<std::string>>> compared;
    for (const auto& campaign : data.campaigns) {
        if (campaign.planets.empty()) continue;
        const auto human = std::find_if(options.players.begin(), options.players.end(), [&](const auto& row) {
            return upper(row.faction) == upper(campaign.starting_active_player);
        });
        if (human == options.players.end()) continue;
        options.solo_reference_human = human->player.player_id;
        options.seats = {{{1}, human->player.player_id, gc::SeatKind::human, 0, true, 1}};
        const auto planned = cp::plan_campaign_setup(routing, types, campaign.name, options);
        if (!planned) { ++skipped; continue; }
        const auto& plan = planned.value();
        const auto plots = take(cp::load_story_plots(files, data, plan));
        const auto missions = cp::load_story_missions(files, plots.subplots, mission_plots(loaded.catalog, plan));
        ++campaigns;
        std::set<std::string> load, others;
        bool take_it = false;
        for (const auto& binding : plan.type_bindings()) {
            load.insert(binding.original_type);
            // Half of the types, in another case: the names a script adds and the ones it finds in another spelling.
            if ((take_it = !take_it)) others.insert(upper(binding.original_type));
        }
        std::string scripts;
        for (const auto& [plot, subplots] : missions.plots)
            for (const auto& sub : subplots) if (!sub.script.empty()) scripts += plot + '|' + sub.script + '\n';
        if (!scripts.empty()) ++with_scripts;
        // The campaigns of a mod mostly share their plots and types: each different input is compared once.
        if (!compared.insert({std::move(scripts), load}).second) continue;
        compare(files, loaded.catalog, missions, load, label + " " + campaign.name);
        compare(files, loaded.catalog, missions, others, label + " " + campaign.name + ", half the types");
    }
    // Every story script of the stack, also where no campaign links to one (Remake): one plot each, every galactic type loaded.
    cp::StoryMissions every;
    for (const auto& entry : take(files.enumerate("data/scripts/story/", ".lua"))) {
        gc::story::SubPlotDef sub;
        sub.script = entry.canonical_path.substr(std::string_view("data/scripts/story/").size());
        const auto plot = upper(sub.script);
        every.plots[plot].push_back(std::move(sub));
    }
    expect(!every.plots.empty(), label + ": the stack has story scripts");
    std::set<std::string> half;
    for (std::size_t i = 0; i < names.size(); i += 2) half.insert(upper(names[i]));
    compare(files, loaded.catalog, every, {names.begin(), names.end()}, label + " every story script");
    compare(files, loaded.catalog, every, half, label + " every story script, half the types");
    compare_maps(files, loaded.catalog, label);
    std::cout << label << ": campaigns=" << campaigns << " with story battle scripts=" << with_scripts << " different=" << compared.size()
        << " not planned=" << skipped << '\n';
}
} // namespace

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
    std::cout << std::unitbuf;
    try {
        if (mode.empty()) synthetic();
        else if (mode == "stock") installed(mode, "");
        else if (mode == "remake") installed(mode, "1770851727");
        else if (mode == "tr") installed(mode, "1125571106");
        else throw std::runtime_error("unknown mode " + mode);
    } catch (const Missing& missing) {
        std::cout << "SKIPPED: " << missing.what() << '\n';
        return 77;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return galactic_test::checker.finish();
}
