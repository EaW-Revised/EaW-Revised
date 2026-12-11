// The load order view of a synthetic chain: two mods over a synthetic installation. No game data.
#include "eawr/mods/conflicts.hpp"
#include "eawr/mods/steam/text_formats.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
namespace fs = std::filesystem;
using namespace eawr::mods;
#define REQUIRE(value) do { if (!(value)) throw std::runtime_error("conflicts line " + std::to_string(__LINE__) + ": " #value); } while (false)

struct Fixture {
    fs::path root = fs::temp_directory_path() / ("eawr-conflicts-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Fixture() { fs::create_directories(root); }
    ~Fixture() { std::error_code ec; fs::remove_all(root, ec); }
    void write(const fs::path& name, const std::string& bytes) const {
        fs::create_directories((root / name).parent_path());
        std::ofstream(root / name, std::ios::binary) << bytes;
    }
    void meg(const fs::path& name, const std::vector<std::pair<std::string, std::string>>& files) const {
        const auto integer = [](std::string& bytes, std::size_t value, unsigned count) {
            for (unsigned i = 0; i < count; ++i) bytes.push_back(static_cast<char>((value >> (8 * i)) & 255u));
        };
        std::string out;
        integer(out, files.size(), 4);
        integer(out, files.size(), 4);
        std::size_t data = 8;
        for (const auto& [path, payload] : files) {
            integer(out, path.size(), 2);
            out += path;
            data += 2 + path.size() + 20;
        }
        for (std::size_t i = 0; i < files.size(); ++i) {
            integer(out, i + 1, 4);
            integer(out, i, 4);
            integer(out, files[i].second.size(), 4);
            integer(out, data, 4);
            integer(out, i, 4);
            data += files[i].second.size();
        }
        for (const auto& file : files) out += file.second;
        write(name, out);
    }
};

std::string manifest(const std::vector<std::string>& archives) {
    std::string out = "<Mega_Files>";
    for (const auto& archive : archives) out += "<File>Data/" + archive + "</File>";
    return out + "</Mega_Files>";
}
std::string list(const std::vector<std::string>& files) {
    std::string out = "<Game_Object_Files>";
    for (const auto& file : files) out += "<File>" + file + "</File>";
    return out + "</Game_Object_Files>";
}

void build_chain(const Fixture& f) {
    f.write("base/MegaFiles.xml", manifest({"Base.meg"}));
    f.meg("base/Base.meg", {{"Data/Art/only_base.txt", "base"}});
    f.write("base/XML/b.xml", "<base/>");
    f.write("expansion/MegaFiles.xml", manifest({"Config.meg", "Extra.meg"}));
    f.meg("expansion/Config.meg", {{"Data/XML/GameObjectFiles.xml", list({"a.xml", "b.xml"})},
        {"Data/XML/b.xml", "<official/>"}, {"Data/Art/c.txt", "official"}});
    f.meg("expansion/Extra.meg", {{"Data/Art/extra.txt", "extra"}});
    f.meg("expansion/Patch.meg", {{"Data/Art/p.txt", "patch"}, {"Data/Art/official_only.txt", "patch"}});
    f.meg("expansion/64Patch.meg", {{"Data/Art/q.txt", "q"}});
    f.meg("parent/Config.meg", {{"Data/Art/c.txt", "parent"}, {"Data/Art/parent_only.txt", "parent"}});
    f.write("parent/XML/a.xml", "<a/>");
    f.write("parent/XML/b.xml", "<b/>");
    f.write("parent/Art/p.txt", "parent");
    f.write("parent/Art/same.txt", "same");
    f.write("leaf/MegaFiles.xml", manifest({"Config.meg"}));
    f.meg("leaf/Config.meg", {{"Data/Art/c.txt", "leaf"}, {"Data/Art/own.txt", "packed"}});
    f.meg("leaf/64Patch.meg", {{"Data/Art/stand.png", "x"}});
    f.meg("leaf/Megs/Hidden.meg", {{"Data/Art/hidden.txt", "hidden"}});
    f.write("leaf/XML/GameObjectFiles.xml", list({"a.xml"}));
    f.write("leaf/Art/own.txt", "loose");
    f.write("leaf/Art/same.txt", "same");
}

using J = steam::JsonValue;
const J* find_row(const J& rows, std::string_view key, std::string_view value) {
    for (const auto& row : rows.array)
        if (const auto* found = row.string_member(key); found && *found == value) return &row;
    return nullptr;
}

std::uint64_t number(const J* row, std::string_view key) {
    REQUIRE(row && row->member(key));
    return static_cast<std::uint64_t>(row->member(key)->number);
}

std::vector<std::string> paths(const FileIndex& index, std::string_view row, ConflictSection section,
                               std::string_view against = {}, bool hide_identical = false) {
    std::vector<std::string> out;
    for (const auto& item : conflict_items(index, row, section, against, hide_identical)) out.push_back(index.rows[item.path].path);
    return out;
}

const FileRow& at(const FileIndex& index, std::string_view path) {
    const auto found = std::find_if(index.rows.begin(), index.rows.end(), [&](const auto& row) { return row.path == path; });
    REQUIRE(found != index.rows.end());
    return *found;
}

void chain_contract() {
    Fixture fixture;
    build_chain(fixture);
    const std::vector<eawr::vfs::LayerRoot> roots{{"leaf", fixture.root / "leaf"}, {"parent", fixture.root / "parent"},
        {"expansion", fixture.root / "expansion"}, {"base", fixture.root / "base"}};
    const auto chain = eawr::vfs::resolve_manifest_chain(roots);
    REQUIRE(chain);
    std::vector<eawr::vfs::MountSpec> mounts;
    std::vector<std::string> order;
    for (const auto& entry : chain.value()) {
        mounts.push_back(entry.mount);
        order.push_back(entry.mount.layer_id);
    }
    const auto filesystem = eawr::vfs::Vfs::mount(mounts);
    REQUIRE(filesystem);
    const auto built = build_file_index(filesystem.value(), order, std::string(64, 'a'), chain.value());
    REQUIRE(built);
    const auto& index = built.value();

    // Unmounted copies: replaced by name, unlisted by the leaf's manifest, and a patch slot as the cause.
    const auto& c = at(index, "data/art/c.txt");
    REQUIRE(c.candidates.size() == 1 && c.unmounted.size() == 2 && c.unmounted[0].unread == "replaced"
        && c.unmounted[0].cause == "leaf" && c.unmounted[0].sha256);
    REQUIRE(at(index, "data/art/extra.txt").unmounted.at(0).unread == "unlisted");
    REQUIRE(at(index, "data/art/hidden.txt").unmounted.at(0).cause == "leaf");
    REQUIRE(at(index, "data/art/q.txt").unmounted.at(0).cause == "slot:64patch.meg");
    // The include list in use no longer names b.xml; a.xml stays.
    REQUIRE(at(index, "data/xml/b.xml").list_cause == "leaf" && at(index, "data/xml/a.xml").list_cause.empty());

    REQUIRE(index.slots.size() == 2 && index.slots[0].name == "64Patch.meg" && index.slots[0].holder == "leaf"
        && index.slots[0].stand_in && index.slots[0].replaced.size() == 1 && index.slots[0].replaced[0].files == 1);
    REQUIRE(index.slots[1].name == "Patch.meg" && index.slots[1].holder == "expansion" && !index.slots[1].stand_in);

    const auto overview = steam::parse_json('{' + conflict_overview_members(index) + '}');
    REQUIRE(overview);
    const auto& rows = *overview->member("rows");
    REQUIRE(rows.array.size() == 6 && *rows.array[0].string_member("row") == "slot:64patch.meg"
        && *rows.array[2].string_member("row") == "leaf");
    REQUIRE(*find_row(rows, "row", "slot:patch.meg")->string_member("kind") == "patch");
    const auto& pairs = *overview->member("pairs");
    const auto pair = [&](std::string_view winner, std::string_view loser) -> std::pair<std::uint64_t, std::uint64_t> {
        for (const auto& row : pairs.array)
            if (*row.string_member("winner") == winner && *row.string_member("loser") == loser)
                return {number(&row, "files"), number(&row, "never_read")};
        return {0, 0};
    };
    // megafiles.xml and same.txt are the leaf's loose files over a weaker loose copy.
    REQUIRE(pair("leaf", "parent").first == 1);
    REQUIRE(pair("leaf", "expansion").first == 1);
    // c.txt, parent_only.txt (replaced Config.meg) and b.xml (dropped from the list).
    REQUIRE(pair("leaf", "parent").second == 3);
    REQUIRE(pair("slot:64patch.meg", "expansion").second == 1);
    REQUIRE(pair("parent", "slot:patch.meg").first == 1);
    REQUIRE(pair("expansion", "base").first == 1);

    REQUIRE(paths(index, "leaf", ConflictSection::wins, "parent") == std::vector<std::string>{"data/art/same.txt"});
    REQUIRE(paths(index, "leaf", ConflictSection::wins, "parent", true).empty());
    REQUIRE(paths(index, "parent", ConflictSection::loses) == std::vector<std::string>{"data/art/same.txt"});
    // A folder's own loose and packed copy is no conflict.
    const auto alone = paths(index, "leaf", ConflictSection::no_conflicts);
    REQUIRE(std::count(alone.begin(), alone.end(), "data/art/own.txt") == 1
        && std::count(alone.begin(), alone.end(), "data/art/c.txt") == 1);
    REQUIRE(paths(index, "parent", ConflictSection::never_read)
        == (std::vector<std::string>{"data/art/c.txt", "data/art/parent_only.txt", "data/xml/b.xml"}));
    REQUIRE(paths(index, "leaf", ConflictSection::never_read) == std::vector<std::string>{"data/art/hidden.txt"});
    const auto dead = conflict_items(index, "parent", ConflictSection::never_read, "leaf", false);
    REQUIRE(dead.size() == 3 && dead[0].reason == "replaced" && dead[0].other == "leaf" && dead[0].other_copy == 0u);
    REQUIRE(dead[2].reason == "list" && !dead[2].other_copy);
    REQUIRE(number(find_row(rows, "row", "leaf"), "never_read") == 1);
    REQUIRE(find_row(rows, "row", "parent")->member("never_read_archives")->array.size() == 1);

    std::stringstream cache;
    REQUIRE(write_file_index(cache, index));
    const auto loaded = read_file_index(cache, index.chain_fingerprint);
    REQUIRE(loaded && loaded->rows == index.rows && loaded->slots == index.slots && loaded->containers == index.containers);
}

// A row whose every file is read from elsewhere is struck through.
void nothing_read_contract() {
    FileIndex index;
    index.chain_fingerprint = std::string(64, 'a');
    index.layers = {{"top"}, {"under"}};
    index.rows = {{"data/x", {FileCandidate{"top", "loose", "top:loose:x", 1, std::string(64, 'a')},
        FileCandidate{"under", "loose", "under:loose:x", 1, std::string(64, 'b')}}}};
    const auto overview = steam::parse_json('{' + conflict_overview_members(index) + '}');
    REQUIRE(overview);
    const auto& rows = *overview->member("rows");
    REQUIRE(find_row(rows, "row", "under")->member("nothing_read")->boolean);
    REQUIRE(!find_row(rows, "row", "top")->member("nothing_read")->boolean);
}
} // namespace

int main() {
    try {
        chain_contract();
        nothing_read_contract();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
