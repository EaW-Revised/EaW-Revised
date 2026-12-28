// The load order view of a synthetic chain: two mods over a synthetic installation. No game data.
#include "eawr/mods/conflicts.hpp"
#include "eawr/mods/steam/text_formats.hpp"
#include "eawr/vfs/patches.hpp"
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

const FileRow& at_path(const FileIndex& index, std::string_view path) {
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
    const auto& c = at_path(index, "data/art/c.txt");
    REQUIRE(c.candidates.size() == 1 && c.unmounted.size() == 2 && c.unmounted[0].unread == "replaced"
        && c.unmounted[0].cause == "leaf" && c.unmounted[0].sha256);
    REQUIRE(at_path(index, "data/art/extra.txt").unmounted.at(0).unread == "unlisted");
    REQUIRE(at_path(index, "data/art/hidden.txt").unmounted.at(0).cause == "leaf");
    REQUIRE(at_path(index, "data/art/q.txt").unmounted.at(0).cause == "slot:64patch.meg");
    // The include list in use no longer names b.xml; a.xml stays.
    REQUIRE(at_path(index, "data/xml/b.xml").list_cause == "leaf" && at_path(index, "data/xml/a.xml").list_cause.empty());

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

// Submod patches: a patched file counts for the submod that patches it.
struct PatchedChain {
    Fixture fixture;
    FileIndex index;
    explicit PatchedChain(const std::vector<std::pair<std::string, std::vector<std::pair<std::string, std::string>>>>& layers) {
        std::vector<eawr::vfs::MountSpec> mounts;
        std::vector<std::string> order;
        for (const auto& [name, files] : layers) {
            fs::create_directories(fixture.root / name);
            for (const auto& [path, text] : files) fixture.write(fs::path(name) / path, text);
            mounts.push_back({.layer_id = name, .data_root = fixture.root / name, .loose_logical_prefix = "data", .active_archives = {}});
            order.push_back(name);
        }
        const auto merged = eawr::vfs::Vfs::mount(mounts);
        const auto files = eawr::vfs::Vfs::mount(mounts, false);
        REQUIRE(merged && files);
        for (const auto& feature : merged.value().patch_features()) if (!feature.problem.empty()) std::cerr << feature.problem << '\n';
        auto built = build_file_index(files.value(), order, std::string(64, 'a'), {}, nullptr, true, merged.value().patch_features());
        REQUIRE(built && hash_remaining_copies(built.value()));
        std::stringstream cache;
        REQUIRE(write_file_index(cache, built.value()));
        auto loaded = read_file_index(cache, built.value().chain_fingerprint);
        REQUIRE(loaded && loaded->rows == built.value().rows && loaded->merged == built.value().merged);
        index = std::move(*loaded);
    }
    // "path>other" of a section; "~" for a partial item.
    [[nodiscard]] std::string items(const std::string_view row, const ConflictSection section, const std::string_view against = {}, const bool hide = true) const {
        std::string out;
        for (const auto& item : conflict_items(index, row, section, against, hide))
            out += (out.empty() ? "" : " ") + index.rows[item.path].path.substr(5) + '>' + item.other + (item.partial ? "~" : "");
        return out;
    }
    [[nodiscard]] std::uint64_t stat(const std::string_view row, const std::string_view key) const {
        const auto overview = steam::parse_json('{' + conflict_overview_members(index) + '}');
        REQUIRE(overview);
        return number(find_row(*overview->member("rows"), "row", row), key);
    }
    [[nodiscard]] std::uint64_t pair(const std::string_view winner, const std::string_view loser) const {
        const auto overview = steam::parse_json('{' + conflict_overview_members(index) + '}');
        for (const auto& row : overview->member("pairs")->array)
            if (*row.string_member("winner") == winner && *row.string_member("loser") == loser) return number(&row, "files");
        return 0;
    }
};

std::string set_patch(const std::string& path, const std::string& tag, const std::string& value) {
    return "<patch><file path=\"" + path + "\"><set sel=\"/A/" + tag + "\" value=\"" + value + "\"/></file></patch>";
}

void patched_contract() {
    const std::string text = "<A><V>1</V><W>1</W></A>", at = "EAWR/Patches/";
    using S = ConflictSection;
    {
        // One submod over two mods with a full copy; b.xml already says what the patch wants.
        const PatchedChain one({{"sub", {{at + "queue.eawpatch", set_patch("a.xml|b.xml", "V", "2")}}}, {"top", {{"a.xml", text}}},
            {"low", {{"a.xml", text}, {"b.xml", "<A><V>2</V></A>"}, {"c.xml", "x"}}}});
        REQUIRE(one.items("sub", S::wins) == "a.xml>top b.xml>low"); // also with "hide identical": b.xml is patched
        REQUIRE(one.items("sub", S::no_conflicts) == "eawr/patches/queue.eawpatch>");
        REQUIRE(one.items("top", S::loses) == "a.xml>sub" && one.items("low", S::loses) == "b.xml>sub"); // a.xml twice the same
        REQUIRE(one.items("low", S::loses, {}, false) == "a.xml>top b.xml>sub");
        REQUIRE(one.items("sub", S::wins, "low") == "b.xml>low" && one.items("sub", S::loses).empty());
        REQUIRE(one.pair("sub", "top") == 1 && one.pair("sub", "low") == 1 && one.pair("top", "low") == 1);
        REQUIRE(one.stat("sub", "wins") == 2 && one.stat("top", "used") == 1 && one.stat("low", "used") == 2);
        const auto overview = steam::parse_json('{' + conflict_overview_members(one.index) + '}');
        REQUIRE(!find_row(*overview->member("rows"), "row", "top")->member("nothing_read")->boolean); // its file is read, with a change
        const auto& row = at_path(one.index, "data/a.xml");
        const auto* patched = patched_at(row, 2);
        REQUIRE(patched && patched->features.size() == 1 && patched->features[0].feature == "queue" && patched->features[0].changes == 1);
        REQUIRE(patched->features[0].edits[0].before == "1" && patched->features[0].edits[0].after == "2" && patched->features[0].edits[0].replaces.empty());
        REQUIRE(one.index.merged.at(patched->copy.offset - 1) == "<A><V>2</V><W>1</W></A>" && patched->copy.sha256);
        REQUIRE(patched_at(at_path(one.index, "data/b.xml"), 1)->features[0].changes == 0);
    }
    {
        // Two submods set one value; a third changes another one.
        const PatchedChain clash({{"high", {{at + "h.eawpatch", set_patch("a.xml", "V", "3")}}}, {"mid", {{at + "m.eawpatch", set_patch("a.xml", "W", "2")}}},
            {"weak", {{at + "w.eawpatch", set_patch("a.xml", "V", "2")}}}, {"mod", {{"a.xml", text}}}});
        REQUIRE(clash.items("high", S::wins) == "a.xml>mod a.xml>weak~" && clash.items("mid", S::wins) == "a.xml>mod" && clash.items("weak", S::wins) == "a.xml>mod");
        REQUIRE(clash.items("weak", S::loses) == "a.xml>high~" && clash.items("mid", S::loses).empty() && clash.items("mod", S::loses) == "a.xml>weak a.xml>mid a.xml>high");
        const auto& edit = patched_at(at_path(clash.index, "data/a.xml"), 1)->features[0].edits[0];
        REQUIRE(edit.replaces == (std::vector<FileTake>{{"weak", "w", "2"}}) && edit.before == "2" && edit.after == "3");
        REQUIRE(clash.stat("weak", "used") == 2 && clash.stat("high", "wins") == 2 && clash.stat("weak", "loses") == 1);
    }
    {
        // One change over the values of two submods: both are named, each with its own value.
        const PatchedChain two({{"high", {{at + "h.eawpatch", "<patch><file path=\"a.xml\"><remove sel=\"/A/U\"/></file></patch>"}}},
            {"mid", {{at + "m.eawpatch", set_patch("a.xml", "U/V", "2")}}}, {"weak", {{at + "w.eawpatch", set_patch("a.xml", "U/W", "4")}}},
            {"mod", {{"a.xml", "<A><U><V>1</V><W>1</W></U></A>"}}}});
        const auto& patches = patched_at(at_path(two.index, "data/a.xml"), 1)->features;
        const std::string gone = "<U><V>2</V><W>4</W></U>";
        REQUIRE(patches[0].edits[0].replaces == (std::vector<FileTake>{{"mid", "m", gone}, {"weak", "w", gone}}));
        REQUIRE(file_patches_json(patches) == "[{\"feature\":\"h\",\"changes\":1,\"edits\":[{\"action\":\"remove\",\"place\":\"/A/U\",\"before\":\"" + gone
            + "\",\"after\":\"\",\"replaces\":{\"layer\":\"mid\",\"feature\":\"m\"},\"also_replaces\":[{\"layer\":\"weak\",\"feature\":\"w\",\"before\":\"" + gone + "\"}]}]}]");
    }
    {
        // A stronger full copy hides the patch below it.
        const PatchedChain hidden({{"full", {{"a.xml", "<A/>"}}}, {"sub", {{at + "p.eawpatch", set_patch("a.xml", "V", "2")}}}, {"mod", {{"a.xml", text}}}});
        REQUIRE(hidden.items("full", S::wins) == "a.xml>sub" && hidden.items("sub", S::loses) == "a.xml>full" && hidden.items("mod", S::loses) == "a.xml>sub");
        REQUIRE(hidden.stat("sub", "used") == 1 && hidden.stat("mod", "used") == 0); // only the patch file itself
    }
    {
        // A mod that patches its own copy has one copy of it.
        const PatchedChain own({{"mod", {{"a.xml", text}, {at + "p.eawpatch", set_patch("a.xml", "V", "2")}}}, {"game", {{"a.xml", text}}}});
        REQUIRE(own.items("mod", S::wins) == "a.xml>game" && own.items("mod", S::loses).empty() && own.items("game", S::loses) == "a.xml>mod");
    }
    {
        // A patch that adds an entry to a file list: the file stays read.
        const std::string add = "<patch><file path=\"XML/GameObjectFiles.xml\"><add sel=\"/Game_Object_Files\"><File>b.xml</File></add></file></patch>";
        const std::vector<std::pair<std::string, std::string>> weak{{"XML/GameObjectFiles.xml", list({"a.xml", "b.xml"})}, {"XML/b.xml", "<b/>"}};
        const PatchedChain without({{"mod", {{"XML/GameObjectFiles.xml", list({"a.xml"})}}}, {"game", weak}});
        const PatchedChain with({{"sub", {{at + "p.eawpatch", add}}}, {"mod", {{"XML/GameObjectFiles.xml", list({"a.xml"})}}}, {"game", weak}});
        REQUIRE(at_path(without.index, "data/xml/b.xml").list_cause == "mod" && at_path(with.index, "data/xml/b.xml").list_cause.empty());
    }
}

// What the review of the first version found (game#11471): each case says what it got and goes on.
bool who_lost_contract() {
    const std::string at = "EAWR/Patches/", text = "<A><V>1</V><W>1</W></A>";
    using S = ConflictSection;
    bool good = true;
    const auto same = [&](const std::string& what, const std::string& got, const std::string& wanted) {
        if (got == wanted) return;
        good = false;
        std::cerr << what << ": got \"" << got << "\", expected \"" << wanted << "\"\n";
    };
    const auto body = [](const std::string& changes) { return "<patch><file path=\"a.xml\">" + changes + "</file></patch>"; };
    // A over B over C over a mod, each with one patch file.
    const auto three = [&](const std::string& a, const std::string& b, const std::string& c, const std::string& file) {
        return PatchedChain({{"A", {{at + "a.eawpatch", body(a)}}}, {"B", {{at + "b.eawpatch", body(b)}}}, {"C", {{at + "c.eawpatch", body(c)}}}, {"mod", {{"a.xml", file}}}});
    };
    const std::string set3 = "<set sel=\"/A/V\" value=\"3\"/>", set2 = "<set sel=\"/A/V\" value=\"2\"/>";
    for (const std::string between : {"<replace sel=\"/A/V\"><V>5</V></replace>", "<edit><find>&lt;V>2&lt;/V></find><put>&lt;V>5&lt;/V></put></edit>"}) {
        const auto chain = three(set3, between, set2, text);
        const auto name = between.substr(1, 4) + " between two sets, ";
        same(name + "A wins", chain.items("A", S::wins), "a.xml>mod a.xml>B~");
        same(name + "B loses", chain.items("B", S::loses), "a.xml>A~");
        same(name + "C loses", chain.items("C", S::loses), "a.xml>B~");
    }
    for (const int count : {150, 200, 250}) {
        std::string file = "<A><V>1</V>", sets;
        for (int i = 0; i < count; ++i) {
            const auto tag = "T" + std::to_string(i);
            file += "<" + tag + ">1</" + tag + ">";
            sets += "<set sel=\"/A/" + tag + "\" value=\"2\"/>";
        }
        const PatchedChain chain({{"A", {{at + "a-big.eawpatch", body(sets)}, {at + "z-one.eawpatch", body(set3)}}}, {"C", {{at + "c.eawpatch", body(set2)}}},
            {"mod", {{"a.xml", file + "</A>"}}}});
        same("after a feature with " + std::to_string(count) + " changes, A wins", chain.items("A", S::wins), "a.xml>mod a.xml>C~");
        same("after a feature with " + std::to_string(count) + " changes, C loses", chain.items("C", S::loses), "a.xml>A~");
        same("pair A over C", std::to_string(chain.pair("A", "C")), "1");
    }
    const std::string units = "<A><U Name=\"x\"><B>1</B></U><U Name=\"y\"><B>1</B></U></A>";
    for (const std::string over : {"<set sel=\"/A/U/B\" matches=\"2\" value=\"3\"/>", "<remove sel=\"/A/U\" matches=\"2\"/>", "<replace sel=\"/A/U/B\" matches=\"2\"><B>3</B></replace>"}) {
        const auto chain = three(over, "<set sel=\"/A/U[@Name='x']/B\" value=\"2\"/>", "<set sel=\"/A/U[@Name='y']/B\" value=\"4\"/>", units);
        const auto name = "one " + over.substr(1, over.find(' ') - 1) + " over two submods, ";
        same(name + "A wins", chain.items("A", S::wins), "a.xml>mod a.xml>B~ a.xml>C~");
        same(name + "B loses", chain.items("B", S::loses), "a.xml>A~");
        same(name + "C loses", chain.items("C", S::loses), "a.xml>A~");
    }
    {
        const auto chain = three(set3, "<set sel=\"/A/W\" value=\"3\"/>", set2 + "<set sel=\"/A/W\" value=\"2\"/>", text);
        same("two patches over one, C loses", chain.items("C", S::loses), "a.xml>B~ a.xml>A~"); // the strongest last
        same("C against B", chain.items("C", S::loses, "B"), "a.xml>B~");
        same("the mod against B", chain.items("mod", S::loses, "B"), "a.xml>B");
        same("C's count", std::to_string(chain.stat("C", "loses")), "2");
    }
    return good;
}

// To know whose value a change takes over must cost next to nothing: the game itself mounts the same way. Submods that all set the
// same values against submods that set as many different ones.
bool mount_cost_contract() {
    constexpr int submods = 8, sets = 20, units = 500;
    std::string file = "<L>";
    for (int i = 0; i < units; ++i) file += "<Unit Name=\"Rebel_Star_Cruiser_" + std::to_string(i) + "\"><Health>1000</Health><Speed>2.5</Speed></Unit>\n";
    const auto chain = [&](Fixture& fixture, const bool shared) {
        std::vector<eawr::vfs::MountSpec> mounts;
        for (int m = 0; m <= submods; ++m) {
            const auto name = "m" + std::to_string(m);
            std::string changes;
            for (int i = 0; m < submods && i < sets; ++i)
                changes += "<set sel=\"/L/Unit[@Name='Rebel_Star_Cruiser_" + std::to_string(shared ? i : m * sets + i) + "']/Health\" value=\"" + std::to_string(5000 - m) + "\"/>";
            if (m < submods) fixture.write(fs::path(name) / "EAWR/Patches/p.eawpatch", "<patch><file path=\"a.xml\">" + changes + "</file></patch>");
            else fixture.write(fs::path(name) / "a.xml", file + "</L>");
            mounts.push_back({.layer_id = name, .data_root = fixture.root / name, .loose_logical_prefix = "data", .active_archives = {}});
        }
        return mounts;
    };
    Fixture one, other;
    const auto same = chain(one, true), different = chain(other, false);
    double same_time = 1e9, different_time = 1e9;
    for (int round = 0; round < 3; ++round) {
        for (const bool shared : {true, false}) {
            const auto from = std::chrono::steady_clock::now();
            REQUIRE(eawr::vfs::Vfs::mount(shared ? same : different));
            auto& best = shared ? same_time : different_time;
            best = std::min(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count());
        }
    }
    std::cout << "mount, " << submods << " submods: the same values " << same_time << " ms, different ones " << different_time << " ms\n";
    if (same_time < 1.5 * different_time) return true;
    std::cerr << "submods that set the same values mount much slower\n";
    return false;
}
} // namespace

int main() {
    try {
        chain_contract();
        nothing_read_contract();
        patched_contract();
        const bool named = who_lost_contract(), fast = mount_cost_contract();
        if (!named || !fast) return 1;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
