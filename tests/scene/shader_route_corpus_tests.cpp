// The standing shader-route gate for installed mods (docs/load-notes.md, EAWR-LOAD-2000). The header-only sweep of every
// winning model of the installed mod stack runs through scene::audit_model_shaders; its unhandled (layer, shader) pairs
// must equal the checked-in baseline. A mod update that starts naming a shader nothing draws fails here, instead of its
// layers vanishing in a battle; a family that gains a route fails here until the baseline drops its line.
// The stack's stock hull effect must also stay the stock hull (CEM-32).
//
//   shader_route_corpus_tests <baseline file> [--print]
//
// --print writes the current unhandled pairs in baseline format (workshop item id, a tab, the shader name). The stack is
// the Remake's leaf folder (EAWR_REMAKE_MOD_ROOT) with its workshop siblings 3229239424 and 2794270450 beneath/above it as
// the owner's stack mounts them, then the installed game (EAWR_EAW_GAME_ROOT). Without both variables the test is skipped
// (exit 77), like the other installed-data gates.

#include "eawr/scene/scene.hpp"
#include "eawr/scene/shader_routes.hpp"
#include "eawr/mods/chain.hpp"
#include "eawr/mods/discovery.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <cstdlib>
#include <optional>
#include <tuple>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <iostream>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;

std::string environment_or(const char* name, const std::string& fallback) {
#ifdef _MSC_VER
    char* value{}; std::size_t size{};
    if (_dupenv_s(&value, &size, name) || !value) return fallback;
    std::string result(value); std::free(value); return result;
#else
    const char* value = std::getenv(name);
    return value ? value : fallback;
#endif
}

// What a hull that names MeshBumpColorize is drawn as in this mounted data: a file that declares the light lobes gets the
// lobe hull (CEM-32), every other one the stock hull. Asked of the data, never of a mod's name.
std::string hull_program(const eawr::vfs::Vfs& filesystem) {
    eawr::scene::VfsAssetCache cache(filesystem);
    return eawr::scene::drawn_program(cache.access(), "MeshBumpColorize.fx");
}

// Snapshot source: launcher project/data/known-chains.json at launcher SHA 8d97b8ce8.
// Refresh from that launcher file, stripping profile identifiers and evidence; set
// EAWR_LAUNCHER_KNOWN_CHAINS to check the snapshot against a launcher copy.
using Json = eawr::mods::steam::JsonValue;
std::string read_text(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}
std::optional<std::vector<std::tuple<std::string, std::string, std::vector<std::string>, std::string>>>
chain_snapshot(const std::string& text) {
    const auto parsed = eawr::mods::parse_known_chains(text);
    const auto json = eawr::mods::steam::parse_json(text);
    if (!json || !parsed.warnings.empty()) return std::nullopt;
    const auto* rows = json->member("chains");
    if (!rows || rows->kind != Json::Kind::array || rows->array.size() != parsed.chains.size()) return std::nullopt;
    std::vector<std::tuple<std::string, std::string, std::vector<std::string>, std::string>> result;
    for (std::size_t i = 0; i < parsed.chains.size(); ++i) {
        const auto* source = rows->array[i].string_member("source");
        if (!source) return std::nullopt;
        const auto& row = parsed.chains[i];
        result.emplace_back(row.id, row.name, row.parents, source->substr(0, source->find(':')));
    }
    std::sort(result.begin(), result.end());
    return result;
}

// --census: per launch chain, every (layer, shader, route) with visible mesh and model counts, translation switch OFF
// (no translated callback). Chains resolve through the launcher's own code (discovery, modinfo dependencies and the
// launcher's known-chains snapshot); each chain prints which source built it. Discovery derives the Steam library
// from EAWR_REMAKE_MOD_ROOT by climbing above the workshop directory. Mount failures return a nonzero status.
int run_census(const fs::path& leaf, const fs::path& game, const fs::path& known_file) {
    const std::string launcher_file = environment_or("EAWR_LAUNCHER_KNOWN_CHAINS", "");
    if (!launcher_file.empty()) {
        const auto snapshot = chain_snapshot(read_text(known_file));
        const auto launcher = chain_snapshot(read_text(fs::path(launcher_file)));
        if (!snapshot || !launcher || *snapshot != *launcher) {
            std::cerr << "ERROR: census known-chains differs from launcher file\n";
            return 1;
        }
        std::cout << "# known-chains drift check passed\n";
    } else std::cout << "# known-chains drift check skipped (EAWR_LAUNCHER_KNOWN_CHAINS unset)\n";
    std::cout << "# ON: unknown (translation depends on fog, skinning and context; not measured)\n";
    const fs::path workshop = leaf.parent_path();
    eawr::mods::DiscoveryInput discovery;
    discovery.walk_trees = false;
    fs::path library = workshop;
    for (int i = 0; i < 4 && library.has_parent_path(); ++i) library = library.parent_path();
    discovery.steam_libraries.push_back(library);
    auto catalog = eawr::mods::discover(discovery);
    eawr::mods::read_mod_metadata(catalog);
    eawr::mods::KnownChains known;
    {
        std::ifstream file(known_file, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        if (!file || text.empty()) std::cout << "# known-chains file unreadable: modinfo-only chains (lower confidence)\n";
        else known = eawr::mods::parse_known_chains(text);
        for (const auto& warning : known.warnings) std::cout << "# known-chains warning " << warning.code << '\n';
    }
    eawr::mods::apply_known_chains(catalog, known);
    int status = 0;
    for (const char* id : {"1770851727", "1129810972", "3460641869", "1125571106", "1976399102", "1397421866", "2191440256", "2712013423"}) {
        const std::string key = std::string("workshop:") + id;
        const auto* record = eawr::mods::find_chain_record(catalog.records, key);
        std::cout << "## mod " << id << ' ' << (record ? record->name : std::string("(not discovered)")) << '\n';
        if (!record || !record->has_data) { std::cout << "# NOT INSTALLED on this host\n"; continue; }
        const auto chain = eawr::mods::resolve_chain(key, catalog.records, known);
        std::cout << "# chain rows (key:source):";
        for (const auto& row : chain.rows) std::cout << ' ' << row.key << ':' << row.why;
        std::cout << "\n# launchable=" << chain.launchable << '\n';
        std::vector<eawr::vfs::LayerRoot> roots;
        std::vector<std::string> names;
        for (const auto& layer : chain.layers) {
            const auto* mod = eawr::mods::find_chain_record(catalog.records, layer);
            if (!mod) { std::cout << "# MISSING chain layer " << layer << '\n'; continue; }
            roots.emplace_back("mod" + std::to_string(names.size()), eawr::vfs::mod_data_root(fs::path(mod->root)));
            names.push_back(layer);
        }
        roots.emplace_back("expansion", game / "corruption/Data");
        roots.emplace_back("base", game / "GameData/Data");
        auto resolved = eawr::vfs::resolve_manifest_chain(roots);
        if (!resolved) { std::cout << "# ERROR chain: " << resolved.error().message << '\n'; status = 1; continue; }
        std::vector<eawr::vfs::MountSpec> mounts;
        for (auto& manifest : resolved.value()) mounts.push_back(std::move(manifest.mount));
        auto filesystem = eawr::vfs::Vfs::mount(mounts);
        if (!filesystem) { std::cout << "# ERROR mount: " << filesystem.error().message << '\n'; status = 1; continue; }
        std::cout << "# MeshBumpColorize drawn as " << hull_program(filesystem.value()) << '\n';
        const auto audit = eawr::scene::audit_model_shaders(filesystem.value(), nullptr, true);
        std::cout << "layer\tshader\troute\tmeshes\tmodels\n";
        for (const auto& entry : audit.routes) {
            std::string layer = entry.use.layer;
            if (layer.rfind("mod", 0) == 0) layer = names.at(static_cast<std::size_t>(std::stoul(layer.substr(3))));
            std::cout << layer << '\t' << entry.use.shader << '\t' << eawr::scene::to_string(entry.route) << '\t'
                      << entry.use.meshes << '\t' << entry.use.models << '\n';
        }
        std::cout << "# models=" << audit.models_scanned << " unreadable=" << audit.models_unreadable
                  << " visible_meshes=" << audit.visible_meshes << '\n';
    }
    return status;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) { std::cerr << "usage: shader_route_corpus_tests <baseline> [--print]\n"; return 2; }
    const bool print = argc > 2 && std::string(argv[2]) == "--print";
    const bool census = argc > 2 && std::string(argv[2]) == "--census";
    const std::string leaf = environment_or("EAWR_REMAKE_MOD_ROOT", "");
    const std::string game = environment_or("EAWR_EAW_GAME_ROOT", "");
    if (leaf.empty() || game.empty()) { std::cout << "SKIPPED: a mod host with the installed game is required\n"; return 77; }
    if (census) return run_census(fs::path(leaf), fs::path(game), fs::path(argv[1]).parent_path() / "shader_census_known_chains.json");

    // Folders in precedence order: first wins, as the owner's stack mounts FFT, then Holdouts, then the Remake.
    std::vector<fs::path> folders;
    const fs::path workshop = fs::path(leaf).parent_path();
    for (const char* sibling : {"3229239424", "2794270450"})
        if (std::error_code ec; fs::is_directory(workshop / sibling, ec)) folders.push_back(workshop / sibling);
    folders.push_back(leaf);
    std::vector<eawr::vfs::LayerRoot> roots;
    std::vector<std::string> names; // layer id -> folder name
    for (std::size_t i = 0; i < folders.size(); ++i) {
        roots.emplace_back("mod" + std::to_string(i), eawr::vfs::mod_data_root(folders[i]));
        names.push_back(folders[i].filename().string());
    }
    roots.emplace_back("expansion", fs::path(game) / "corruption/Data");
    roots.emplace_back("base", fs::path(game) / "GameData/Data");
    auto chain = eawr::vfs::resolve_manifest_chain(roots);
    if (!chain) { std::cerr << "cannot resolve the mod chain: " << chain.error().message << '\n'; return 1; }
    std::vector<eawr::vfs::MountSpec> mounts;
    for (auto& manifest : chain.value()) mounts.push_back(std::move(manifest.mount));
    auto filesystem = eawr::vfs::Vfs::mount(mounts);
    if (!filesystem) { std::cerr << "cannot mount the mod chain: " << filesystem.error().message << '\n'; return 1; }

    const auto audit = eawr::scene::audit_model_shaders(filesystem.value());
    const auto folder_of = [&](const std::string& layer) {
        if (layer.rfind("mod", 0) == 0) return names.at(static_cast<std::size_t>(std::stoul(layer.substr(3))));
        return layer;
    };
    std::set<std::string> current;
    for (const auto& entry : audit.unhandled) current.insert(folder_of(entry.layer) + "\t" + entry.shader);

    if (print) {
        for (const auto& line : current) std::cout << line << '\n';
        return 0;
    }
    std::set<std::string> baseline;
    {
        std::ifstream file(argv[1]);
        if (!file) { std::cerr << "cannot read the baseline " << argv[1] << '\n'; return 2; }
        for (std::string line; std::getline(file, line);) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (line.empty() || line.front() == '#') continue;
            baseline.insert(line);
        }
    }
    int failures = 0;
    if (const std::string hull = hull_program(filesystem.value()); hull != "MeshBumpColorize.fx") {
        std::cerr << "the stack's stock hull effect is drawn as " << hull << '\n';
        ++failures;
    }
    for (const auto& entry : audit.unhandled) {
        const std::string line = folder_of(entry.layer) + "\t" + entry.shader;
        if (baseline.contains(line)) continue;
        std::cerr << "NEW unhandled shader " << entry.shader << " in " << folder_of(entry.layer) << ": " << entry.meshes
                  << " visible mesh layers in " << entry.models << " models (first " << entry.example_model
                  << "); its layers are not drawn. If the owner accepts it, regenerate the baseline with --print\n";
        ++failures;
    }
    for (const auto& line : baseline) {
        if (current.contains(line)) continue;
        std::cerr << "STALE baseline line (now handled or gone, drop it): " << line << '\n';
        ++failures;
    }
    std::cout << "shader route corpus folders (the baseline keys on these names):";
    for (const auto& name : names) std::cout << ' ' << name;
    std::cout << '\n';
    std::cout << "shader route corpus: " << audit.models_scanned << " models, " << audit.visible_meshes
              << " visible mesh layers, " << audit.unhandled.size() << " unhandled pairs, baseline " << baseline.size() << '\n';
    return failures == 0 ? 0 : 1;
}
