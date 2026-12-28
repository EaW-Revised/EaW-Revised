// Which model materials leave a texture parameter of their legacy family unset (legacy #9684).
//
// Mounts the FoC view (corruption/Data over GameData/Data, optionally one mod folder on top), loads every model the view
// resolves and, for each submesh whose effect names a family with per-binding textures (src/presentation/godot/legacy/),
// counts the texture parameters of that family the submesh does not author. The stock game is expected to leave none unset,
// so the unset-texture rule (docs/behaviour/unset-material-textures.md) changes no stock draw; a mod folder reports what the
// rule newly admits. A submesh whose effect has no file in the view is left out and counted by name: it draws with the
// built-in material (ALDEFAULT-01) and never reaches a family, as with the stock models that name alDefault.fx.
//
//   legacy_unset_texture_scan [--mod <folder>] [--expect-none]
//
// The game root comes from EAWR_EAW_GAME_ROOT (exit 77 without it). Report lines: `program parameter submeshes unset`, then
// `no effect file`, `models`, `unreadable` and the first model of each unset row. --expect-none fails (exit 1) when a stock
// submesh leaves one unset, or when no submesh reached a family at all. The report names logical paths only.

#include "eawr/assets/assets.hpp"
#include "eawr/assets/model_listing.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/vfs/vfs.hpp"
#include "legacy/registry.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <map>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace legacy = eawr::presentation::godot_backend::legacy;

[[nodiscard]] std::string environment_or(const char* name, const std::string& fallback) {
#ifdef _MSC_VER
    char* value{};
    std::size_t size{};
    if (_dupenv_s(&value, &size, name) || !value) return fallback;
    std::string result(value);
    std::free(value);
    return result;
#else
    const char* value = std::getenv(name);
    return value ? value : fallback;
#endif
}

// The effect name without its extension, lower case: a family row names `.fx` where a model may name `.fxo`.
[[nodiscard]] std::string stem(std::string_view program) {
    std::string result(program);
    for (char& c : result) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (const auto dot = result.rfind('.'); dot != std::string::npos) result.erase(dot);
    return result;
}

[[nodiscard]] bool same_name(std::string_view left, std::string_view right) {
    return left.size() == right.size() && std::equal(left.begin(), left.end(), right.begin(), [](char a, char b) {
        return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
    });
}

struct Row final {
    std::uint64_t submeshes{};
    std::uint64_t unset{};
    std::string example;
};

} // namespace

int main(int argc, char** argv) {
    bool expect_none = false;
    fs::path mod;
    for (int index = 1; index < argc; ++index) {
        const std::string_view flag = argv[index];
        if (flag == "--expect-none") expect_none = true;
        else if (flag == "--mod" && index + 1 < argc) mod = argv[++index];
        else { std::cerr << "usage: legacy_unset_texture_scan [--mod <folder>] [--expect-none]\n"; return 2; }
    }
    const std::string game = environment_or("EAWR_EAW_GAME_ROOT", "");
    if (game.empty()) { std::cout << "SKIPPED: the installed game is required\n"; return 77; }

    std::vector<eawr::vfs::LayerRoot> roots;
    if (!mod.empty()) roots.emplace_back("mod", eawr::vfs::mod_data_root(mod));
    roots.emplace_back("expansion", fs::path(game) / "corruption/Data");
    roots.emplace_back("base", fs::path(game) / "GameData/Data");
    auto chain = eawr::vfs::resolve_manifest_chain(roots);
    if (!chain) { std::cerr << "cannot resolve the view: " << chain.error().message << '\n'; return 1; }
    std::vector<eawr::vfs::MountSpec> mounts;
    for (auto& manifest : chain.value()) mounts.push_back(std::move(manifest.mount));
    auto filesystem = eawr::vfs::Vfs::mount(mounts);
    if (!filesystem) { std::cerr << "cannot mount the view: " << filesystem.error().message << '\n'; return 1; }
    auto models = eawr::assets::list_models(filesystem.value());
    if (!models) { std::cerr << "cannot list the models: " << models.error().message << '\n'; return 1; }

    // (family program, parameter) -> counts. A program can have several techniques; the parameter sets are read from every
    // family row of the program, and a row is counted once per submesh.
    std::map<std::pair<std::string, std::string>, Row> rows;
    std::uint64_t scanned = 0;
    std::uint64_t unreadable = 0;
    eawr::scene::AssetAccess access;
    access.exists = [&](const std::string_view logical) { return static_cast<bool>(filesystem.value().stat(logical)); };
    std::map<std::string, bool> effect_missing; // by authored name
    std::map<std::string, std::uint64_t> without_file; // family program -> submeshes
    std::map<std::string, std::uint64_t> failures; // load failure text (first 90 bytes) -> models
    for (const auto& record : models.value()) {
        const std::string path = record.original_path.empty() ? record.canonical_path : record.original_path;
        auto model = eawr::assets::load_model(filesystem.value(), record.canonical_path);
        if (!model) {
            ++unreadable;
            std::string why = model.error().message.substr(0, 90);
            std::replace_if(why.begin(), why.end(), [](const char c) { return c == 0x09 || c == 0x0a || c == 0x0d; }, ' ');
            ++failures[why];
            continue;
        }
        ++scanned;
        for (const auto& mesh : model.value().meshes) {
            for (const auto& submesh : mesh.submeshes) {
                const auto [known, first] = effect_missing.try_emplace(submesh.shader, false);
                if (first) known->second = eawr::scene::missing_material_effect(access, submesh.shader);
                if (known->second) {
                    const auto families = legacy::registry();
                    const bool named = std::any_of(families.begin(), families.end(), [&](const legacy::Family& family) {
                        return !family.binding_textures.empty() && stem(family.program) == stem(submesh.shader);
                    });
                    if (named) ++without_file[stem(submesh.shader)];
                    continue;
                }
                std::vector<std::string_view> seen;
                for (const legacy::Family& family : legacy::registry()) {
                    if (family.binding_textures.empty() || stem(family.program) != stem(submesh.shader)) continue;
                    for (const legacy::TextureBinding& sampled : family.binding_textures) {
                        if (std::find(seen.begin(), seen.end(), sampled.name) != seen.end()) continue;
                        seen.push_back(sampled.name);
                        Row& row = rows[{stem(family.program), std::string(sampled.name)}];
                        ++row.submeshes;
                        const bool authored = std::any_of(submesh.parameters.begin(), submesh.parameters.end(),
                            [&](const eawr::assets::MaterialParameter& parameter) {
                                return same_name(parameter.name, sampled.name);
                            });
                        if (authored) continue;
                        if (row.unset++ == 0) row.example = path;
                    }
                }
            }
        }
    }
    std::uint64_t total_unset = 0;
    std::cout << "program\tparameter\tsubmeshes\tunset\texample\n";
    for (const auto& [key, row] : rows) {
        std::cout << key.first << '\t' << key.second << '\t' << row.submeshes << '\t' << row.unset << '\t' << row.example << '\n';
        total_unset += row.unset;
    }
    for (const auto& [program, count] : without_file) std::cout << "# no effect file\t" << program << '\t' << count << '\n';
    for (const auto& [why, count] : failures) std::cout << "# unreadable\t" << count << '\t' << why << '\n';
    std::cout << "# models=" << scanned << " unreadable=" << unreadable << " unset_total=" << total_unset << '\n';
    if (expect_none && rows.empty()) { std::cerr << "no submesh reached a family: the view is not the installed game\n"; return 1; }
    if (expect_none && total_unset != 0) { std::cerr << "a submesh leaves a family texture parameter unset\n"; return 1; }
    return 0;
}
