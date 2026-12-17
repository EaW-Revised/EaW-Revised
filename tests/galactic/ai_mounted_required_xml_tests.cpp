#include "galactic_support.hpp"
#include "../../src/campaign/galactic_ai_runtime.hpp"
#include "eawr/script/foc/galactic_ai.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

// #10403: the galactic AI's stock XML closure is read from the mounted view only. The game has no fixed list of AI files, so a mod
// whose manifest does not list the expansion's Config archive (Pegasus Chronicles) must still prepare its campaign.
namespace {
namespace cp = eawr::campaign;
namespace ga = eawr::script::foc::galactic_ai;
namespace fs = std::filesystem;
using galactic_test::expect;

void write(const fs::path& root, const std::string& logical) {
    const auto path = root / logical;
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << "<xml/>";
}

void closure_keeps_only_mounted_files() {
    const auto root = fs::temp_directory_path() / "eawr-10403-required-xml";
    fs::remove_all(root);
    const auto all = ga::required_xml();
    expect(all.size() > 4, "the stock closure names several files");
    // The mod holds every file of the closure except the last two, as a mod without the expansion's Config archive would.
    for (std::size_t index = 0; index + 2 < all.size(); ++index) write(root / "Data", all[index].substr(5)); // drop "data/"
    eawr::vfs::MountSpec mod; mod.layer_id = "mod"; mod.data_root = root / "Data";
    auto mounted = eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mod});
    expect(static_cast<bool>(mounted), "the synthetic mod mounts");
    const auto kept = cp::mounted_galactic_ai_required_xml(mounted.value());
    expect(kept.size() == all.size() - 2, "the two unmounted names are left out");
    expect(std::equal(kept.begin(), kept.end(), all.begin()), "the mounted names keep the closure's order");
    expect(std::find(kept.begin(), kept.end(), all.back()) == kept.end(), "an unmounted name is not part of the closure");
    fs::remove_all(root);
}

void closure_is_whole_when_everything_is_mounted() {
    const auto root = fs::temp_directory_path() / "eawr-10403-required-xml-full";
    fs::remove_all(root);
    const auto all = ga::required_xml();
    for (const auto& path : all) write(root / "Data", path.substr(5));
    eawr::vfs::MountSpec mod; mod.layer_id = "mod"; mod.data_root = root / "Data";
    auto mounted = eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mod});
    expect(static_cast<bool>(mounted), "the full synthetic mod mounts");
    expect(cp::mounted_galactic_ai_required_xml(mounted.value()) == all, "a fully mounted closure is the stock closure");
    fs::remove_all(root);
}
} // namespace

int case_galactic_ai_mounted_required_xml_tests() {
    try {
        closure_keeps_only_mounted_files();
        closure_is_whole_when_everything_is_mounted();
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    return galactic_test::failures == 0 ? 0 : 1;
}
