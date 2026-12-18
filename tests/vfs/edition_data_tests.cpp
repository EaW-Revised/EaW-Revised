// A 2007 installation (EAWR_2007_GAME_ROOT: GameData and corruption folders) with the two patch archives of a Steam
// installation (EAWR_EAW_GAME_ROOT) against that Steam installation: every file the game reads must be the same.
// Prints paths and counts only.

#include "../support/check.hpp"
#include "../support/env.hpp"
#include "eawr/core/diagnostic.hpp"
#include "eawr/vfs/vfs.hpp"

#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
namespace vfs = eawr::vfs;

eawr::core::Result<vfs::Vfs> mount(const fs::path& root) {
    const std::vector<vfs::LayerRoot> roots{{"expansion", root / "corruption" / "Data"}, {"base", root / "GameData" / "Data"}};
    auto chain = vfs::resolve_manifest_chain(roots);
    if (!chain) return eawr::core::Result<vfs::Vfs>::failure(chain.error());
    std::vector<vfs::MountSpec> specs;
    for (auto& manifest : chain.value()) specs.push_back(std::move(manifest.mount));
    return vfs::Vfs::mount(specs);
}

// Winners that differ in record or, for what the simulation reads, in bytes. `print` names them.
std::size_t differences(const vfs::Vfs& left, const vfs::Vfs& right, const bool print) {
    const auto a = left.enumerate({}, {}), b = right.enumerate({}, {});
    if (!a || !b) return 1;
    std::size_t count = 0, compared = 0;
    const auto differ = [&](const std::string& path) {
        if (path.starts_with("data/xmlold/")) return; // a folder only Steam has; nothing reads it
        ++count;
        if (print && count <= 40) std::cerr << "differs: " << path << '\n';
    };
    auto x = a.value().begin();
    auto y = b.value().begin();
    while (x != a.value().end() || y != b.value().end()) {
        if (y == b.value().end() || (x != a.value().end() && x->canonical_path < y->canonical_path)) { differ((x++)->canonical_path); continue; }
        if (x == a.value().end() || y->canonical_path < x->canonical_path) { differ((y++)->canonical_path); continue; }
        const auto& path = x->canonical_path;
        bool same = *x == *y;
        if (same && (path.ends_with(".xml") || path.ends_with(".lua") || path.ends_with(".ted"))) {
            const auto one = left.open(path), two = right.open(path);
            same = one && two && one.value() == two.value();
            ++compared;
        }
        if (!same) differ(path);
        ++x;
        ++y;
    }
    std::cout << a.value().size() << " and " << b.value().size() << " files, " << compared
                         << " scripts, XML files and maps compared by content, " << count << " different\n";
    return count;
}

int run() {
    const auto steam = eawr::testing::game_root(), old = eawr::testing::environment("EAWR_2007_GAME_ROOT");
    if (!steam || !old) {
        std::cout << "SKIPPED: EAWR_EAW_GAME_ROOT and EAWR_2007_GAME_ROOT are not both set\n";
        return 0;
    }
    eawr::testing::Checker checker;
    const auto expect = [&](const bool condition, const char* message) { checker.check(condition, message, std::cerr); };
    const auto whole = mount(*steam), first = mount(*old);
    const auto set = vfs::use_steam_patches(fs::path(*steam) / "corruption" / "Data", fs::path(*steam) / "GameData" / "Data");
    const auto patched = mount(*old);
    expect(whole && first && set && patched, "the installations mount");
    if (!whole || !first || !set || !patched) return checker.finish();
    expect(differences(first.value(), whole.value(), false) > 0, "the two editions differ before");
    expect(differences(patched.value(), whole.value(), true) == 0, "and not with Steam's patch archives");
    return checker.finish();
}
} // namespace

int main() { return run(); }
