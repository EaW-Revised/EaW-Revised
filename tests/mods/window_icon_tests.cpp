// The window/taskbar icon chooser (include/eawr/mods/window_icon.hpp): folder listings none / icon.ico /
// one other / several / Data only, the chain order and the Revised fallback. Pure filesystem, no engine.

#include "../support/check.hpp"
#include "../support/temp_dir.hpp"
#include "eawr/mods/window_icon.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
namespace icon = eawr::mods::window_icon;
eawr::testing::Checker checker;

void touch(const fs::path& file) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << "ico";
}
std::string s(const fs::path& path) { return path.string(); }
std::string name(const std::optional<std::string>& path) { return path ? fs::path(*path).filename().string() : std::string("<none>"); }
std::string name(const std::optional<icon::Choice>& choice) { return choice ? fs::path(choice->path).filename().string() : std::string("<none>"); }
void expect(const std::string& got, const std::string& want, const std::string& what) {
    checker.check(got == want, what + ": got " + got + ", want " + want, std::cerr);
}
} // namespace

int main() {
    const auto base = fs::temp_directory_path() / ("eawr_window_icon_" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(base);

    // pick_in_folder: none, icon.ico, one other, several, a missing folder, subfolders ignored, non-.ico ignored.
    touch(base / "empty" / "readme.txt");
    expect(name(icon::pick_in_folder(s(base / "empty"))), "<none>", "a folder without .ico");
    expect(name(icon::pick_in_folder(s(base / "missing"))), "<none>", "a missing folder");
    touch(base / "named" / "Zeta.ico");
    touch(base / "named" / "Icon.ICO");
    touch(base / "named" / "alpha.ico");
    expect(name(icon::pick_in_folder(s(base / "named"))), "Icon.ICO", "icon.ico wins in any case");
    touch(base / "one" / "RaW.ico");
    expect(name(icon::pick_in_folder(s(base / "one"))), "RaW.ico", "exactly one other .ico");
    touch(base / "several" / "Beta.ico");
    touch(base / "several" / "alpha (icon v3).ico");
    touch(base / "several" / "Alpha (icon v2).ico");
    expect(name(icon::pick_in_folder(s(base / "several"))), "Alpha (icon v2).ico", "first by case-insensitive name");
    touch(base / "nested" / "sub" / "deep.ico");
    expect(name(icon::pick_in_folder(s(base / "nested"))), "<none>", "non-recursive");

    // pick_in_mod: root first, then Data/.
    touch(base / "datamod" / "Data" / "icon.ico");
    expect(name(icon::pick_in_mod(s(base / "datamod"))), "icon.ico", "Data/ only");
    touch(base / "bothmod" / "Root.ico");
    touch(base / "bothmod" / "Data" / "icon.ico");
    expect(name(icon::pick_in_mod(s(base / "bothmod"))), "Root.ico", "the root beats Data/");
    touch(base / "nomod" / "Data" / "file.xml");
    expect(name(icon::pick_in_mod(s(base / "nomod"))), "<none>", "a mod without any .ico");

    // choose: chain order (highest priority first), a mod without an icon is skipped, then the Revised file.
    touch(base / "revised" / "revised.ico");
    const std::vector<std::string> chain{s(base / "nomod"), s(base / "one"), s(base / "named")};
    auto picked = icon::choose(chain, s(base / "revised"));
    expect(name(picked), "RaW.ico", "the first mod with an icon (the leaf has none)");
    checker.check(picked && picked->from_mod, "a mod pick is marked from_mod", std::cerr);
    const std::vector<std::string> reversed{s(base / "named"), s(base / "one")};
    expect(name(icon::choose(reversed, s(base / "revised"))), "Icon.ICO", "chain order decides");
    const std::vector<std::string> none{s(base / "nomod"), s(base / "empty")};
    auto fallback = icon::choose(none, s(base / "revised"));
    expect(name(fallback), "revised.ico", "no mod icon falls back to revised.ico");
    checker.check(fallback && !fallback->from_mod, "the fallback is not from_mod", std::cerr);
    expect(name(icon::choose({}, s(base / "revised"))), "revised.ico", "stock game (no chain)");
    expect(name(icon::choose({}, s(base / "missing"))), "<none>", "no mod icon and no Revised file");
    expect(name(icon::choose({}, {})), "<none>", "Revised layer off");

    eawr::testing::remove_temp_directory(base);
    return checker.finish();
}
