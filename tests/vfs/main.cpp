#include "../support/temp_dir.hpp"
#include "../support/self_test.hpp"
#include "../support/check.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iostream>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace {

eawr::testing::Checker local_checker;
int& failures = local_checker.failures;

void expect(const bool condition, const char* message) {
    if (!condition) local_checker.check(condition, message, std::cerr, "FAIL: ");
}

void append_u16(std::vector<std::byte>& out, const std::uint16_t value) {
    out.push_back(static_cast<std::byte>(value & 0xffU));
    out.push_back(static_cast<std::byte>((value >> 8U) & 0xffU));
}

void append_u32(std::vector<std::byte>& out, const std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8) {
        out.push_back(static_cast<std::byte>((value >> shift) & 0xffU));
    }
}

void write_bytes(const std::filesystem::path& path, const std::span<const std::byte> bytes) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary);
    output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

void write_text(const std::filesystem::path& path, const std::string& text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary);
    output << text;
}

// Original test fixture: this manually lays out MEG-v1 bytes and deliberately is
// not the inverse of the production parser.
std::vector<std::byte> one_entry_meg(
    const std::string& name,
    const std::string& data,
    const std::uint32_t name_index = 0,
    const std::uint32_t offset_adjustment = 0
) {
    const auto payload_offset = static_cast<std::uint32_t>(8 + 2 + name.size() + 20);
    std::vector<std::byte> out;
    append_u32(out, 1); // filename count
    append_u32(out, 1); // entry count
    append_u16(out, static_cast<std::uint16_t>(name.size()));
    for (const char ch : name) out.push_back(static_cast<std::byte>(static_cast<unsigned char>(ch)));
    append_u32(out, 0x12345678U); // CRC is opaque to the portable reader
    append_u32(out, 0); // engine index, also opaque
    append_u32(out, static_cast<std::uint32_t>(data.size()));
    append_u32(out, payload_offset + offset_adjustment);
    append_u32(out, name_index);
    for (const char ch : data) out.push_back(static_cast<std::byte>(static_cast<unsigned char>(ch)));
    return out;
}

std::string bytes_as_string(const std::vector<std::byte>& bytes) {
    return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

// As one_entry_meg, for several entries.
std::vector<std::byte> meg(const std::vector<std::pair<std::string, std::string>>& entries) {
    std::size_t payload = 8;
    for (const auto& [name, data] : entries) payload += 2 + name.size() + 20;
    std::vector<std::byte> out;
    append_u32(out, static_cast<std::uint32_t>(entries.size()));
    append_u32(out, static_cast<std::uint32_t>(entries.size()));
    for (const auto& [name, data] : entries) {
        append_u16(out, static_cast<std::uint16_t>(name.size()));
        for (const char ch : name) out.push_back(static_cast<std::byte>(static_cast<unsigned char>(ch)));
    }
    for (std::size_t index = 0; index < entries.size(); ++index) {
        append_u32(out, 0);
        append_u32(out, static_cast<std::uint32_t>(index));
        append_u32(out, static_cast<std::uint32_t>(entries[index].second.size()));
        append_u32(out, static_cast<std::uint32_t>(payload));
        append_u32(out, static_cast<std::uint32_t>(index));
        payload += entries[index].second.size();
    }
    for (const auto& [name, data] : entries)
        for (const char ch : data) out.push_back(static_cast<std::byte>(static_cast<unsigned char>(ch)));
    return out;
}

struct TempTree {
    std::filesystem::path root;
    TempTree() {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        root = std::filesystem::temp_directory_path() / ("eawr-vfs-" + std::to_string(stamp));
        std::filesystem::create_directories(root);
    }
    ~TempTree() {
        eawr::testing::remove_temp_directory(root);
    }
};

// A large read must reach the OS in large pieces (#10686): a C++ file stream on Windows splits every read into
// 4095-byte calls, 1000 and more for the 4 MiB here. Counted by the OS, so no slow disk is needed.
void vfs_large_reads() {
    using namespace eawr::vfs;
    TempTree tree;
    constexpr std::size_t mib = 1024 * 1024;
    std::vector<std::byte> data(4 * mib + 123);
    for (std::size_t i = 0; i < data.size(); ++i) data[i] = static_cast<std::byte>(i % 251U);
    write_bytes(tree.root / "Data" / "large.bin", data);
    const std::array specs{MountSpec{"mod", tree.root / "Data", "data", {}}};
    auto files = Vfs::mount(specs);
    expect(static_cast<bool>(files), "large read fixture mounts");
    if (!files) return;
    const auto reads = [] {
#ifdef _WIN32
        IO_COUNTERS counters{};
        GetProcessIoCounters(GetCurrentProcess(), &counters);
        return static_cast<std::uint64_t>(counters.ReadOperationCount);
#else
        return std::uint64_t{0};
#endif
    };
    constexpr std::uint64_t most = 32;
    auto before = reads();
    const auto whole = files.value().open("data/large.bin");
    expect(reads() - before < most, "a whole asset is read in large pieces");
    expect(whole && whole.value() == data, "a whole asset has its bytes");

    const auto record = files.value().stat("data/large.bin");
    std::vector<std::byte> buffer(mib), chunks;
    chunks.reserve(data.size());
    const auto collect = [&](const std::span<const std::byte> piece) { chunks.insert(chunks.end(), piece.begin(), piece.end()); };
    before = reads();
    const auto read = record ? files.value().read_chunks(record.value(), buffer, collect)
                             : eawr::core::Result<void>::failure(record.error());
    expect(reads() - before < most, "a chunked asset read hands each chunk to the OS whole");
    expect(read && chunks == data, "a chunked read has the bytes");

    chunks.clear();
    constexpr std::size_t skip = 4097;
    before = reads();
    const bool ranged = read_file_range(tree.root / "Data" / "large.bin", skip, data.size() - skip, buffer, collect);
    expect(reads() - before < most, "a file range is read in large pieces");
    expect(ranged && std::equal(chunks.begin(), chunks.end(), data.begin() + skip, data.end()), "a file range has its bytes");
    expect(!read_file_range(tree.root / "Data" / "large.bin", skip, data.size(), buffer, collect), "a range past the end fails");
}

void vfs_loose_only_mod() {
    using namespace eawr::vfs;
    TempTree tree;
    const auto leaf = tree.root / "loose-mod" / "Data";
    const auto parent = tree.root / "parent" / "Data";
    const auto base = tree.root / "base";
    write_text(leaf / "Xml/Objects.xml", "<Objects><Unit Name=\"Synthetic\"/></Objects>");
    write_text(parent / "Xml/Parent.xml", "<Objects/>");
    write_text(base / "MegaFiles.xml", "<Mega_Files><File>Base.meg</File></Mega_Files>");
    write_bytes(base / "Base.meg", one_entry_meg("Data/Xml/Fallback.xml", "<Fallback/>"));
    // Without a manifest, an archive named like one of the game's is still mounted; any other is not.
    write_bytes(leaf / "Patch.meg", one_entry_meg("Data/Xml/Slot.xml", "<Slot/>"));
    write_bytes(leaf / "Other.meg", one_entry_meg("Data/Xml/Inactive.xml", "<Inactive/>"));
    auto roots = mod_chain_roots(std::filesystem::path((tree.root / "loose-mod").native() +
        std::filesystem::path(";").native() + (tree.root / "parent").native()));
    roots.emplace_back("base", base);
    std::ostringstream diagnostics;
    auto* previous = std::clog.rdbuf(diagnostics.rdbuf());
    auto chain = resolve_manifest_chain(roots);
    std::clog.rdbuf(previous);
    expect(chain && chain.value().size() == 3, "loose-only mod chain resolves");
    const auto logged = diagnostics.str();
    const std::string code(diagnostic_codes::manifest_absent);
    const auto first = logged.find(code);
    const auto second = first == std::string::npos ? first : logged.find(code, first + code.size());
    expect(first != std::string::npos && second != std::string::npos &&
        logged.find(code, second + code.size()) == std::string::npos,
        "one missing-manifest diagnostic per loose-only mod layer");
    if (!chain) return;
    expect(chain.value()[0].manifest_source_id.empty() &&
        chain.value()[0].declared_archives.empty() && chain.value()[0].missing_archives.empty() &&
        chain.value()[0].mount.active_archives.size() == 1 &&
        chain.value()[0].mount.active_archives[0].source_id == "mod:Data/Patch.meg",
        "a manifest-less layer invents no manifest and mounts only its slot-named archive");
    std::vector<MountSpec> specs;
    for (auto& manifest : chain.value()) specs.push_back(std::move(manifest.mount));
    auto fs = Vfs::mount(specs);
    expect(static_cast<bool>(fs), "loose-only mod mounts");
    if (!fs) return;
    auto bytes = fs.value().open("data/xml/objects.xml");
    expect(bytes && bytes_as_string(bytes.value()) == "<Objects><Unit Name=\"Synthetic\"/></Objects>",
        "mixed-case loose XML is visible through VFS");
    expect(static_cast<bool>(fs.value().open("data/xml/parent.xml")), "loose-only parent supplies XML");
    expect(static_cast<bool>(fs.value().open("data/xml/fallback.xml")), "installation archive fallback remains visible");
    expect(static_cast<bool>(fs.value().open("data/xml/slot.xml")), "manifest-less mod's Patch.meg fills the patch slot");
    expect(!fs.value().open("data/xml/inactive.xml"), "an archive no game name reaches is not mounted");
    for (const auto* id : {"base", "expansion"}) {
        auto required = resolve_manifest_mount(id, leaf);
        expect(!required && required.error().code == diagnostic_codes::manifest_invalid,
            "installation layers still require manifests");
    }
    write_text(leaf / "MegaFiles.xml", "<Mega_Files><File>broken</Mega_Files>");
    expect(!resolve_manifest_mount("mod", leaf), "present malformed mod manifest still fails");
}

void vfs_mod_chain() {
    using namespace eawr::vfs;
    TempTree tree;
    const auto leaf = tree.root / "leaf" / "Data";
    const auto parent = tree.root / "parent" / "Data";
    const auto expansion = tree.root / "expansion";
    const auto base = tree.root / "base";
    for (const auto& root : {leaf, parent, expansion, base})
        std::filesystem::create_directories(root);
    for (const auto& root : {parent, expansion, base})
        write_text(root / "MegaFiles.xml", "<Mega_Files><File>Absent.meg</File></Mega_Files>");
    write_text(leaf / "MegaFiles.xml", "<Mega_Files><File>PARENT.MEG</File><File>Second.meg</File></Mega_Files>");
    write_bytes(parent / "Parent.meg", one_entry_meg("Data/Art/Models/shell.alo", "parent shell"));
    write_bytes(parent / "Second.meg", one_entry_meg("Data/XML/order.xml", "second archive"));
    write_text(parent / "XML/order.xml", "parent loose");
    write_text(expansion / "XML/order.xml", "expansion loose");
    write_text(base / "XML/order.xml", "base loose");
    auto roots = mod_chain_roots(std::filesystem::path((tree.root / "leaf").native() +
        std::filesystem::path(";").native() + (tree.root / "parent").native()));
    roots.emplace_back("expansion", expansion);
    roots.emplace_back("base", base);
    auto chain = resolve_manifest_chain(roots);
    expect(chain && chain.value().size() == 4, "vfs_mod_chain resolves leaf, parent, expansion, base");
    if (!chain) return;
    expect(chain.value()[0].missing_archives.empty(), "leaf declarations resolve parent-only archives");
    expect(chain.value()[0].mount.active_archives.empty(), "parent archives stay in the parent's layer");
    std::vector<MountSpec> specs;
    for (auto& manifest : chain.value()) specs.push_back(std::move(manifest.mount));
    auto fs = Vfs::mount(specs);
    expect(static_cast<bool>(fs), "vfs_mod_chain mounts");
    if (!fs) return;
    auto shell = fs.value().stat("DATA/ART/MODELS/SHELL.ALO");
    expect(shell && shell.value().layer_id == "mod-parent-1" &&
        shell.value().source_id == "mod-parent-1:Data/PARENT.MEG", "inherited shell names its supplying layer");
    auto order = fs.value().open("data/xml/order.xml");
    expect(order && bytes_as_string(order.value()) == "parent loose", "parent loose beats inherited archive and lower layers");
    write_text(leaf / "XML/order.xml", "leaf loose");
    fs = Vfs::mount(specs);
    order = fs.value().open("data/xml/order.xml");
    expect(order && bytes_as_string(order.value()) == "leaf loose", "leaf overrides parent");
    std::filesystem::remove(parent / "XML/order.xml");
    std::filesystem::remove(leaf / "XML/order.xml");
    fs = Vfs::mount(specs);
    order = fs.value().open("data/xml/order.xml");
    expect(order && bytes_as_string(order.value()) == "expansion loose", "a game loose file beats a mod archive");
    std::filesystem::remove(expansion / "XML/order.xml");
    fs = Vfs::mount(specs);
    order = fs.value().open("data/xml/order.xml");
    expect(order && bytes_as_string(order.value()) == "second archive", "a current archive beats a base-game loose file");
    const auto semicolon = tree.root / "leaf;with semicolon";
    std::filesystem::create_directories(semicolon);
    auto single = mod_chain_roots(semicolon);
    expect(mod_data_root(semicolon) == semicolon && mod_data_root({}).empty(), "data-root adapter preserves direct and empty roots");
    expect(mod_data_root(tree.root / "leaf") == leaf, "data-root adapter uses the existing Data child");
    expect(single.size() == 1 && single[0].first == "mod" && single[0].second == semicolon,
        "an existing directory named with ';' is one mod root, not a chain");
    auto invalid = mod_chain_roots(std::filesystem::path("leaf;;parent;"));
    expect(invalid.size() == 4 && invalid[1].second.empty() && invalid[3].second.empty(),
        "empty chain entries are invalid roots, never the working directory");
    const auto folders = mod_chain_folders(std::filesystem::path("leaf;;parent;"));
    expect(folders.size() == 4 && folders[0] == "leaf" && folders[1].empty() && folders[2] == "parent" && folders[3].empty(),
        "chain folders keep every segment in order, empty ones empty");
    const auto one_folder = mod_chain_folders(semicolon);
    expect(one_folder.size() == 1 && one_folder[0] == semicolon && mod_chain_folders({}).empty(),
        "chain folders: a directory named with ';' is one folder, an empty chain has none");
    // A leading ';' makes an empty first segment, and a drive-letter chain splits only at ';' (never at the ':' or the
    // separators of a drive path), on every platform.
    const auto leading = mod_chain_folders(std::filesystem::path(";a"));
    expect(leading.size() == 2 && leading[0].empty() && leading[1] == "a",
        "chain folders: a leading ';' gives an empty first segment, then the folder");
    const auto drives = mod_chain_folders(std::filesystem::path("C:/mods/leaf;D:/mods/parent"));
    expect(drives.size() == 2 && drives[0].generic_string() == "C:/mods/leaf" && drives[1].generic_string() == "D:/mods/parent",
        "chain folders: a drive-letter chain splits at ';' only");
    const auto drive_roots = mod_chain_roots(std::filesystem::path("C:/mods/leaf;D:/mods/parent"));
    expect(drive_roots.size() == 2 && drive_roots[0].first == "mod" && drive_roots[1].first == "mod-parent-1",
        "chain roots: a drive-letter chain names its layers in order");
}

// #12475: a mod's data folder counts in any spelling, as in mod discovery; a case-sensitive disk showed the difference.
void vfs_mod_data_spelling() {
    using namespace eawr::vfs;
    TempTree tree;
    const auto game = tree.root / "game" / "Data";
    write_text(game / "Xml/Order.xml", "game");
    const auto supplied = [&](const std::filesystem::path& mod) {
        auto roots = mod_chain_roots(mod);
        roots.emplace_back("expansion", game);
        std::vector<MountSpec> specs;
        for (const auto& [id, folder] : roots) specs.push_back({id, folder, "data", {}});
        auto files = Vfs::mount(specs);
        if (!files) return std::string("no mount");
        auto order = files.value().open("data/xml/order.xml");
        return order ? bytes_as_string(order.value()) : std::string("no file");
    };
    for (const std::string spelling : {"Data", "data", "DATA", "dAtA"}) {
        const auto mod = tree.root / ("mod-" + spelling);
        write_text(mod / spelling / "Xml/Order.xml", "mod");
        expect(supplied(mod) == "mod", ("a mod folder named " + spelling + " wins over the game's files").c_str());
        std::error_code error;
        expect(std::filesystem::equivalent(mod_data_root(mod), mod / spelling, error),
            ("the data root of a mod is its folder named " + spelling).c_str());
    }
    // The exact spelling is written last, so it also holds where both names are one folder.
    const auto both = tree.root / "mod-both";
    for (const std::string spelling : {"DATA", "data", "Data"}) write_text(both / spelling / "Xml/Order.xml", spelling);
    expect(supplied(both) == "Data", "the exact spelling wins over the others");
    const auto file = tree.root / "mod-file";
    write_text(file / "data", "not a folder");
    write_text(file / "Xml/Order.xml", "direct");
    expect(mod_data_root(file) == file && supplied(file) == "direct", "a file named data is not a data folder");
    expect(mod_data_root(tree.root / "missing") == tree.root / "missing", "a missing mod folder is its own data root");
}

// The game's order across folders (ML-05/07/08/09), as the retail rig runs showed it.
void vfs_game_order() {
    using namespace eawr::vfs;
    TempTree tree;
    const auto mod = tree.root / "mod" / "Data";
    const auto expansion = tree.root / "expansion";
    const auto base = tree.root / "base";
    write_text(base / "MegaFiles.xml", "<Mega_Files><File>Data\\Config.meg</File></Mega_Files>");
    write_bytes(base / "Config.meg", meg({{"DATA/XML/OMITTED.XML", "base omitted"}, {"DATA/XML/BASEARCHIVE.XML", "base archive"}}));
    write_text(base / "XML/basearchive.xml", "base loose");
    write_text(expansion / "MegaFiles.xml",
        "<Mega_Files><File>Data\\Config.meg</File><File>Data\\Maps.meg</File></Mega_Files>");
    write_bytes(expansion / "Config.meg", meg({{"DATA/XML/SHARED.XML", "game config"}, {"DATA/SCRIPTS/ONLY64.LUA", "old chunk"}}));
    write_bytes(expansion / "Maps.meg", meg({{"DATA/XML/OMITTED.XML", "game maps"}, {"DATA/XML/GAMEONLY.XML", "game maps"}}));
    write_bytes(expansion / "Patch.meg", meg({{"DATA/XML/GAMEPATCH.XML", "game patch"}}));
    write_bytes(expansion / "64Patch.meg", meg({{"DATA/SCRIPTS/MANIFEST.LUA", "game 64"}, {"DATA/SCRIPTS/PATCH.LUA", "game 64"},
        {"DATA/SCRIPTS/PATCH2.LUA", "game 64"}, {"DATA/SCRIPTS/LOOSE.LUA", "game 64"}, {"DATA/SCRIPTS/ONLY64.LUA", "game 64"}}));
    write_text(expansion / "XML/gameloose.xml", "game loose");
    write_text(mod / "MegaFiles.xml", "<Mega_Files><File>Data\\Config.meg</File><File>Data\\Mod.meg</File></Mega_Files>");
    write_bytes(mod / "Mod.meg", meg({{"DATA/SCRIPTS/MANIFEST.LUA", "mod meg"}, {"DATA/XML/SHARED.XML", "mod meg"},
        {"DATA/XML/PATCHSLOT.XML", "mod meg"}, {"DATA/XML/GAMELOOSE.XML", "mod meg"}, {"DATA/SCRIPTS/LOOSE.LUA", "mod meg"}}));
    write_bytes(mod / "Patch.meg", meg({{"DATA/SCRIPTS/PATCH.LUA", "mod patch"}, {"DATA/XML/PATCHSLOT.XML", "mod patch"}}));
    write_bytes(mod / "Patch2.meg", meg({{"DATA/SCRIPTS/PATCH2.LUA", "mod patch2"}}));
    write_text(mod / "Scripts/loose.lua", "mod loose");

    const std::vector<LayerRoot> roots{{"mod", mod}, {"expansion", expansion}, {"base", base}};
    const auto mount = [](const std::vector<LayerRoot>& from) {
        auto chain = resolve_manifest_chain(from);
        expect(static_cast<bool>(chain), "game order resolves");
        std::vector<MountSpec> specs;
        if (chain) for (auto& manifest : chain.value()) specs.push_back(std::move(manifest.mount));
        return Vfs::mount(specs);
    };
    const auto read = [](const Vfs& files, const std::string_view path) {
        const auto bytes = files.open(path);
        return bytes ? bytes_as_string(bytes.value()) : std::string("(absent)");
    };
    auto fs = mount(roots);
    expect(static_cast<bool>(fs), "game order mounts");
    if (!fs) return;
    const auto& files = fs.value();
    expect(read(files, "data/scripts/manifest.lua") == "game 64", "the game's 64Patch beats a mod's manifest archive");
    expect(read(files, "data/scripts/patch.lua") == "game 64", "the game's 64Patch beats a mod's Patch.meg");
    expect(read(files, "data/scripts/patch2.lua") == "game 64", "the game's 64Patch beats a mod's Patch2.meg");
    expect(read(files, "data/scripts/loose.lua") == "mod loose", "a mod loose file beats every archive");
    expect(read(files, "data/xml/gameloose.xml") == "game loose", "a game loose file beats a mod archive");
    expect(read(files, "data/xml/shared.xml") == "mod meg", "a later manifest entry beats an earlier one");
    expect(read(files, "data/xml/patchslot.xml") == "mod patch", "a patch slot beats the manifest");
    expect(read(files, "data/xml/gameonly.xml") == "(absent)", "a game archive the mod's manifest omits is not mounted");
    expect(read(files, "data/xml/omitted.xml") == "base omitted", "so the base game's copy is read instead");
    expect(read(files, "data/xml/gamepatch.xml") == "(absent)", "a mod's Patch.meg replaces the game's");
    expect(read(files, "data/xml/basearchive.xml") == "base archive", "base-game loose files come last");
    const auto winner = files.stat("data/scripts/manifest.lua");
    expect(winner && winner.value().layer_id == "expansion" && winner.value().source_id == "expansion:Data/64Patch.meg",
        "the winner names the layer and archive that supplied it");
    const auto all = files.candidates("data/scripts/manifest.lua");
    expect(all && all.value().size() == 2 && all.value()[1].source_id == "mod:Data/Mod.meg", "shadowed copies stay listed in order");

    // A mod's own 64Patch.meg takes the slot: the game's is not mounted at all.
    write_bytes(mod / "64Patch.meg", meg({{"DATA/SCRIPTS/OWN.LUA", "mod 64"}}));
    fs = mount(roots);
    expect(fs && read(fs.value(), "data/scripts/own.lua") == "mod 64" &&
        read(fs.value(), "data/scripts/only64.lua") == "old chunk" &&
        read(fs.value(), "data/scripts/manifest.lua") == "mod meg", "a mod's 64Patch replaces the game's");
    std::filesystem::remove(mod / "64Patch.meg");

    // A parent's manifest takes no part: only the first root's does. Its slot-named archives still do.
    const auto parent = tree.root / "parent" / "Data";
    write_text(parent / "MegaFiles.xml", "<Mega_Files><File>Data\\Parent.meg</File></Mega_Files>");
    write_bytes(parent / "Parent.meg", meg({{"DATA/XML/PARENT.XML", "parent meg"}}));
    write_bytes(parent / "Maps.meg", meg({{"DATA/XML/GAMEONLY.XML", "parent maps"}}));
    const std::vector<LayerRoot> chained{{"mod", mod}, {"mod-parent-1", parent}, {"expansion", expansion}, {"base", base}};
    fs = mount(chained);
    expect(fs && read(fs.value(), "data/xml/parent.xml") == "(absent)" && read(fs.value(), "data/xml/gameonly.xml") == "(absent)",
        "a later root's manifest is not read");
    write_text(mod / "MegaFiles.xml",
        "<Mega_Files><File>Data\\Config.meg</File><File>Data\\Maps.meg</File><File>Data\\Mod.meg</File></Mega_Files>");
    fs = mount(chained);
    expect(fs && read(fs.value(), "data/xml/gameonly.xml") == "parent maps", "the first root holding a declared name supplies it");
    write_text(parent / "XML/shared.xml", "parent loose");
    fs = mount(chained);
    expect(fs && read(fs.value(), "data/xml/shared.xml") == "parent loose", "a parent mod's loose file beats the leaf's archive");

    // A patch slot the manifest also lists still ranks at the slot's place; a repeated plain entry stays put.
    write_text(mod / "MegaFiles.xml",
        "<Mega_Files><File>Data\\64Patch.meg</File><File>Data\\Patch.meg</File><File>Data\\One.meg</File>"
        "<File>Data\\Mod.meg</File><File>Data\\Two.meg</File><File>Data\\One.meg</File></Mega_Files>");
    write_bytes(mod / "64Patch.meg", meg({{"DATA/SCRIPTS/PATCH.LUA", "mod 64"}}));
    write_bytes(mod / "One.meg", meg({{"DATA/XML/REPEAT.XML", "one"}}));
    write_bytes(mod / "Two.meg", meg({{"DATA/XML/REPEAT.XML", "two"}}));
    fs = mount(roots);
    expect(fs && read(fs.value(), "data/scripts/patch.lua") == "mod 64", "a listed 64Patch still beats a listed Patch.meg");
    expect(fs && read(fs.value(), "data/xml/patchslot.xml") == "mod patch", "a listed Patch.meg still beats later entries");
    expect(fs && read(fs.value(), "data/xml/repeat.xml") == "two", "a repeated manifest entry keeps its first place");
}

// SPA-01..03: a 2007 installation with the patch archives of the player's Steam installation.
// SHF-01..03: an installation with the two patch archives and one without them mount the same files.
void vfs_shared_files() {
    using namespace eawr::vfs;
    TempTree tree;
    const auto mod = tree.root / "mod" / "Data";
    const auto layers = [&](const std::string& edition) {
        return std::vector<LayerRoot>{{"expansion", tree.root / edition / "expansion"}, {"base", tree.root / edition / "base"}};
    };
    for (const std::string edition : {"old", "patched"}) {
        for (const auto& [id, data] : layers(edition)) {
            write_text(data / "MegaFiles.xml", "<Mega_Files><File>Data\\Config.meg</File></Mega_Files>");
            write_bytes(data / "Config.meg", meg({{"DATA/XML/" + id + ".XML", "first"}, {"DATA/XML/PLAIN.XML", id},
                {"DATA/SCRIPTS/" + id + ".LUA", "chunk"}, {"DATA/SCRIPTS/BOTH.LUA", "chunk " + id}}));
            if (edition == "old") continue;
            write_bytes(data / "Patch2.meg", meg({{"DATA/XML/" + id + ".XML", "second"}}));
            write_bytes(data / "64Patch.meg", meg({{"DATA/SCRIPTS/" + id + ".LUA", "text"}, {"DATA/SCRIPTS/BOTH.LUA", "text " + id}}));
        }
    }
    const auto mount = [](const std::vector<LayerRoot>& from) {
        auto chain = resolve_manifest_chain(from);
        std::vector<MountSpec> specs;
        if (chain) for (auto& manifest : chain.value()) specs.push_back(std::move(manifest.mount));
        return Vfs::mount(specs);
    };
    const auto read = [](const eawr::core::Result<Vfs>& files, const std::string_view path) {
        if (!files) return std::string("(no mount)");
        const auto bytes = files.value().open(path);
        return bytes ? bytes_as_string(bytes.value()) : std::string("(absent)");
    };
    const auto paths = {"data/xml/base.xml", "data/xml/expansion.xml", "data/xml/plain.xml", "data/scripts/base.lua",
        "data/scripts/expansion.lua", "data/scripts/both.lua", "data/scripts/modonly.lua", "data/xml/mod.xml"};
    const auto equal = [&](const eawr::core::Result<Vfs>& left, const eawr::core::Result<Vfs>& right) {
        if (!left || !right) return false;
        return std::all_of(paths.begin(), paths.end(), [&](const std::string_view path) {
            const auto a = left.value().candidates(path), b = right.value().candidates(path);
            return static_cast<bool>(a) == static_cast<bool>(b) && (!a || a.value() == b.value()) && read(left, path) == read(right, path);
        });
    };

    const auto patched = layers("patched"), old = layers("old");
    expect(read(mount(patched), "data/xml/expansion.xml") == "second", "the patch counts as installed");
    expect(static_cast<bool>(use_shared_files(true)), "shared files on");
    const auto shared = mount(patched);
    expect(read(shared, "data/xml/expansion.xml") == "first" && read(shared, "data/scripts/base.lua") == "chunk", "the patch is left out");
    expect(equal(shared, mount(old)), "both installations mount the same records and bytes");
    expect(!use_steam_patches(patched[0].second, patched[1].second), "not together with Steam's patch");

    // A mod that brings its own Config.meg, so the game's is not mounted, and its own Patch2.meg.
    write_text(mod / "MegaFiles.xml", "<Mega_Files><File>Data\\Config.meg</File></Mega_Files>");
    write_bytes(mod / "Config.meg", meg({{"DATA/SCRIPTS/EXPANSION.LUA", "mod"}, {"DATA/SCRIPTS/MODONLY.LUA", "mod"}, {"DATA/XML/EXPANSION.XML", "mod"}}));
    write_bytes(mod / "Patch2.meg", meg({{"DATA/XML/MOD.XML", "mod patch"}, {"DATA/SCRIPTS/BOTH.LUA", "mod patch"}}));
    const auto with_mod = [&](std::vector<LayerRoot> roots) { roots.insert(roots.begin(), LayerRoot{"mod", mod}); return mount(roots); };
    const auto modded = with_mod(patched);
    expect(read(modded, "data/xml/mod.xml") == "mod patch", "a mod's own patch archive is mounted");
    expect(equal(modded, with_mod(old)), "both installations mount the same with a mod");
    expect(static_cast<bool>(use_shared_files(false)), "shared files off");
    // The game's scripts win over a mod's archives in every edition, as text from the patch or compiled without it.
    const auto whole = with_mod(patched), without = with_mod(old);
    for (const std::string name : {"expansion", "both"}) {
        const auto path = "data/scripts/" + name + ".lua";
        const auto winner = [&](const eawr::core::Result<Vfs>& files) {
            const auto records = files ? files.value().candidates(path) : decltype(files.value().candidates(path))::failure({});
            return records ? records.value().front().layer_id : std::string("(none)");
        };
        expect(winner(whole) == "expansion" && winner(without) == "expansion" && winner(modded) == "expansion", "the game's script wins");
    }
    expect(read(without, "data/scripts/both.lua") == "chunk expansion" && read(without, "data/scripts/modonly.lua") == "mod",
        "compiled from the game's own archive; a script only the mod has is the mod's");
    expect(read(without, "data/xml/expansion.xml") == "mod" && read(without, "data/xml/plain.xml") == "base",
        "nothing but the scripts of that archive comes back");

    // With the game's Config.meg mounted in its own place each script is one record, not two.
    std::filesystem::remove(mod / "Config.meg");
    std::filesystem::remove(mod / "MegaFiles.xml");
    const auto once = with_mod(old);
    const auto records = once ? once.value().candidates("data/scripts/expansion.lua") : mount(old).value().candidates("none");
    expect(records && records.value().size() == 1 && read(once, "data/xml/expansion.xml") == "first", "an archive entry counts once");
    write_text(mod / "Scripts/both.lua", "mod loose");
    expect(read(with_mod(old), "data/scripts/both.lua") == "mod loose", "a mod's loose script wins as ever");

    expect(static_cast<bool>(use_steam_patches(patched[0].second, patched[1].second)), "Steam's patch on");
    expect(!use_shared_files(true), "and then no shared files");
    expect(static_cast<bool>(use_steam_patches({}, {})), "cleared");
}

void vfs_steam_patches() {
    using namespace eawr::vfs;
    TempTree tree;
    const auto old_base = tree.root / "old" / "base", old_expansion = tree.root / "old" / "expansion";
    const auto steam_base = tree.root / "steam" / "base", steam_expansion = tree.root / "steam" / "expansion";
    const auto mod = tree.root / "mod" / "Data";
    for (const auto& data : {old_base, old_expansion, steam_base, steam_expansion}) {
        write_text(data / "MegaFiles.xml", "<Mega_Files><File>Data\\Config.meg</File></Mega_Files>");
        write_bytes(data / "Config.meg", meg({{"DATA/XML/" + data.filename().string() + ".XML", "first"},
            {"DATA/SCRIPTS/" + data.filename().string() + ".LUA", "chunk"}}));
    }
    for (const auto& data : {steam_base, steam_expansion}) {
        write_bytes(data / "patch2.meg", meg({{"DATA/XML/" + data.filename().string() + ".XML", "second"}}));
        write_text(data / "XML/steamloose.xml", "not mounted");
    }
    write_bytes(steam_base / "64Patch.meg", meg({{"DATA/SCRIPTS/BASE.LUA", "text"}}));

    const auto mount = [](const std::vector<LayerRoot>& from) {
        auto chain = resolve_manifest_chain(from);
        std::vector<MountSpec> specs;
        if (chain) for (auto& manifest : chain.value()) specs.push_back(std::move(manifest.mount));
        return Vfs::mount(specs);
    };
    const auto read = [](const eawr::core::Result<Vfs>& files, const std::string_view path) {
        if (!files) return std::string("(no mount)");
        const auto bytes = files.value().open(path);
        return bytes ? bytes_as_string(bytes.value()) : std::string("(absent)");
    };
    const std::vector<LayerRoot> old{{"expansion", old_expansion}, {"base", old_base}};
    const std::vector<LayerRoot> steam{{"expansion", steam_expansion}, {"base", steam_base}};

    expect(!use_steam_patches(steam_expansion, steam_base), "a Steam folder without one of the archives is refused");
    expect(read(mount(old), "data/xml/base.xml") == "first", "and nothing is set");
    write_bytes(steam_expansion / "64Patch.meg", meg({{"DATA/SCRIPTS/EXPANSION.LUA", "text"}}));
    expect(static_cast<bool>(use_steam_patches(steam_expansion, steam_base)), "both folders with both archives are taken");
    const auto patched = mount(old), whole = mount(steam);
    for (const std::string name : {"base", "expansion"}) {
        for (const auto& path : {"data/xml/" + name + ".xml", "data/scripts/" + name + ".lua"}) {
            expect(read(patched, path) == read(whole, path) && read(patched, path) != "first" && read(patched, path) != "chunk",
                "the same bytes as Steam's installation");
            const auto left = patched ? patched.value().candidates(path) : whole.value().candidates("none");
            const auto right = whole.value().candidates(path);
            expect(left && right && left.value() == right.value(), "the same records as Steam's installation");
        }
    }
    expect(read(patched, "data/xml/steamloose.xml") == "(absent)", "nothing else of the Steam folder is mounted");
    const auto alone = mount({{"base", old_base}});
    expect(read(alone, "data/xml/base.xml") == "second", "the base game alone is patched too");

    write_bytes(mod / "Patch2.meg", meg({{"DATA/XML/MOD.XML", "mod"}}));
    const auto modded = mount({{"mod", mod}, {"expansion", old_expansion}, {"base", old_base}});
    expect(read(modded, "data/xml/mod.xml") == "mod" && read(modded, "data/xml/expansion.xml") == "first"
            && read(modded, "data/xml/base.xml") == "second", "a mod's Patch2.meg takes the place of the expansion's, as on Steam");
    write_bytes(old_expansion / "Patch2.meg", meg({{"DATA/XML/EXPANSION.XML", "own"}}));
    expect(read(mount(old), "data/xml/expansion.xml") == "own", "a game folder's own archive is kept");
    std::filesystem::remove(old_expansion / "Patch2.meg");

    expect(static_cast<bool>(use_steam_patches({}, {})), "empty paths clear it");
    expect(read(mount(old), "data/xml/expansion.xml") == "first", "then the 2007 files are read again");
}

} // namespace

int main(const int argc, char** argv) {
    if (!eawr::testing::support_contract_self_test()) {
        std::cerr << "FAIL: shared check/require self-test\n";
        return 1;
    }
    using namespace eawr::vfs;

    if (argc == 4 && std::string_view(argv[1]) == "--inspect-meg") {
        const std::filesystem::path archive(argv[2]);
        const auto root = archive.parent_path();
        const std::array specs{MountSpec{"inspection", root, "data", {ArchiveSpec{archive, "inspection:archive", {}}}}};
        auto inspection = Vfs::mount(specs);
        if (!inspection) {
            std::cerr << eawr::core::format_diagnostic(inspection.error()) << '\n';
            return 2;
        }
        auto bytes = inspection.value().open(argv[3]);
        if (!bytes) {
            std::cerr << eawr::core::format_diagnostic(bytes.error()) << '\n';
            return 2;
        }
        std::cout << "size=" << bytes.value().size() << " header=";
        const auto count = std::min<std::size_t>(4, bytes.value().size());
        constexpr char hex[] = "0123456789abcdef";
        for (std::size_t i = 0; i < count; ++i) {
            const auto value = std::to_integer<unsigned char>(bytes.value()[i]);
            std::cout << hex[value >> 4U] << hex[value & 0x0fU];
        }
        std::cout << '\n';
        return 0;
    }

    auto canonical = canonicalize("Data\\XML/./Units.XML");
    expect(canonical && canonical.value() == "data/xml/units.xml", "slashes, dot, and ASCII case normalize");
    expect(!canonicalize("../secret.xml"), "traversal above the mount is rejected");
    expect(!canonicalize("C:\\game\\data.xml"), "drive-qualified paths are rejected");
    auto non_ascii = canonicalize("DATA/Ä/FILE.XML");
    expect(non_ascii && non_ascii.value() == "data/Ä/file.xml", "non-ASCII bytes are preserved without locale folding");

    TempTree fixture;
    const auto base = fixture.root / "base";
    const auto expansion = fixture.root / "expansion";
    const auto mod = fixture.root / "mod";
    std::filesystem::create_directories(base);
    std::filesystem::create_directories(expansion / "XML");
    std::filesystem::create_directories(mod / "XML");
    write_bytes(base / "base.meg", one_entry_meg("DATA\\XML\\SHARED.XML", "base-archive"));
    write_text(expansion / "XML" / "Shared.xml", "expansion-loose");
    write_bytes(mod / "mod.meg", one_entry_meg("DATA\\XML\\SHARED.XML", "mod-archive"));
    write_bytes(mod / "low.meg", one_entry_meg("DATA\\XML\\ORDER.XML", "low"));
    write_bytes(mod / "high.meg", one_entry_meg("DATA\\XML\\ORDER.XML", "high"));
    write_bytes(mod / "loose.meg", one_entry_meg("DATA\\XML\\LOOSE.XML", "archive"));
    write_text(mod / "XML" / "Loose.xml", "loose");

    std::vector<MountSpec> mounts{
        MountSpec{"mod", mod, "data", {
            ArchiveSpec{mod / "low.meg", "mod:low", {}},
            ArchiveSpec{mod / "high.meg", "mod:high", {}},
            ArchiveSpec{mod / "mod.meg", "mod:main", {}},
            ArchiveSpec{mod / "loose.meg", "mod:loose-archive", {}},
        }},
        MountSpec{"expansion", expansion, "data", {}},
        MountSpec{"base", base, "data", {ArchiveSpec{base / "base.meg", "base:main", {}}}},
    };
    auto mounted = Vfs::mount(mounts);
    expect(static_cast<bool>(mounted), "valid layers mount");
    if (mounted) {
        auto shared = mounted.value().open("DATA/XML/shared.xml");
        expect(shared && bytes_as_string(shared.value()) == "mod-archive", "stronger layer archive beats weaker loose file");
        auto loose = mounted.value().open("data\\xml\\LOOSE.xml");
        expect(loose && bytes_as_string(loose.value()) == "loose", "same-layer loose file beats archives");
        auto order = mounted.value().open("data/xml/order.xml");
        expect(order && bytes_as_string(order.value()) == "high", "later active archive wins within a layer");
        auto all = mounted.value().candidates("data/xml/shared.xml");
        expect(all && all.value().size() == 3, "candidate chain exposes all shadowed records");
        if (all && all.value().size() == 3) {
            expect(all.value()[0].layer_id == "mod", "candidate precedence starts at strongest layer");
            expect(all.value()[1].layer_id == "expansion", "candidate precedence retains middle layer");
            expect(all.value()[2].layer_id == "base", "candidate precedence ends at base layer");
        }
        auto xml = mounted.value().enumerate("DATA/XML", "XML");
        expect(xml && std::is_sorted(xml.value().begin(), xml.value().end(), [](const auto& a, const auto& b) {
            return a.canonical_path < b.canonical_path;
        }), "effective enumeration is deterministic and sorted");
        expect(!mounted.value().open("data/xml/missing.xml"), "missing asset returns an error");
        // #5197: a prefix read returns the first bytes of the same effective winner, loose or archived, whole when short.
        auto loose_prefix = mounted.value().open_prefix("data/xml/LOOSE.xml", 3);
        expect(loose_prefix && bytes_as_string(loose_prefix.value()) == "loo", "loose prefix is the first bytes");
        auto archive_prefix = mounted.value().open_prefix("DATA/XML/shared.xml", 4);
        expect(archive_prefix && bytes_as_string(archive_prefix.value()) == "mod-", "archive prefix is the winner's first bytes");
        auto whole_prefix = mounted.value().open_prefix("data/xml/order.xml", 4096);
        expect(whole_prefix && bytes_as_string(whole_prefix.value()) == "high", "a prefix longer than the asset is the whole asset");
        auto empty_prefix = mounted.value().open_prefix("data/xml/order.xml", 0);
        expect(empty_prefix && empty_prefix.value().empty(), "a zero-byte prefix is empty");
        expect(!mounted.value().open_prefix("data/xml/missing.xml", 4), "a missing asset has no prefix");

        // L1.2: the particle lane decodes assets lazily on a thread other than the one that mounted the VFS, through the
        // same const API the load workers use, while the mounting thread keeps reading. Every answer must equal the
        // mounting thread's, and no reader may fail.
        const Vfs& shared_vfs = mounted.value();
        const std::array<std::string_view, 4> lane_paths{"DATA/XML/shared.xml", "data/xml/LOOSE.xml", "data/xml/order.xml",
            "data/xml/missing.xml"};
        std::array<std::string, 4> expected_bytes;
        std::array<bool, 4> expected_found{};
        for (std::size_t index = 0; index < lane_paths.size(); ++index) {
            auto bytes = shared_vfs.open(lane_paths[index]);
            expected_found[index] = static_cast<bool>(bytes);
            if (bytes) expected_bytes[index] = bytes_as_string(bytes.value());
        }
        std::atomic<unsigned> lane_mismatches{0};
        const auto read_all = [&] {
            for (unsigned round = 0; round < 200; ++round) {
                for (std::size_t index = 0; index < lane_paths.size(); ++index) {
                    auto bytes = shared_vfs.open(lane_paths[index]);
                    auto located = shared_vfs.stat(lane_paths[index]);
                    auto prefix = shared_vfs.open_prefix(lane_paths[index], 3);
                    const bool found = static_cast<bool>(bytes);
                    if (found != expected_found[index] || static_cast<bool>(located) != found
                        || static_cast<bool>(prefix) != found
                        || (found && (bytes_as_string(bytes.value()) != expected_bytes[index]
                                       || bytes_as_string(prefix.value()) != expected_bytes[index].substr(0, 3)))) {
                        lane_mismatches.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            }
        };
        {
            std::thread lane_thread(read_all);
            std::thread second_thread(read_all);
            read_all();
            lane_thread.join();
            second_thread.join();
        }
        expect(lane_mismatches.load() == 0, "open/stat/open_prefix on worker threads equal the mounting thread's answers");
    }

    write_bytes(fixture.root / "truncated.meg", std::array<std::byte, 3>{});
    auto bad_index = one_entry_meg("DATA\\BAD.XML", "x", 1);
    write_bytes(fixture.root / "bad-index.meg", bad_index);
    auto bad_bounds = one_entry_meg("DATA\\BAD.XML", "x", 0, 100);
    write_bytes(fixture.root / "bad-bounds.meg", bad_bounds);
    auto truncated = probe_meg_archive(fixture.root / "truncated.meg", "fixture:truncated");
    auto invalid_index = probe_meg_archive(fixture.root / "bad-index.meg", "fixture:bad-index");
    auto invalid_bounds = probe_meg_archive(fixture.root / "bad-bounds.meg", "fixture:bad-bounds");
    expect(!truncated && truncated.error().code == diagnostic_codes::truncated_archive, "truncated archive has stable diagnostic");
    expect(!invalid_index && invalid_index.error().code == diagnostic_codes::archive_index, "bad name index has stable diagnostic");
    expect(!invalid_bounds && invalid_bounds.error().code == diagnostic_codes::archive_bounds, "bad entry bounds have stable diagnostic");
    for (const auto flags : {std::byte{0xff}, std::byte{0x8f}}) {
        std::vector<std::byte> newer(64);
        newer[0] = newer[1] = newer[2] = std::byte{0xff};
        newer[3] = flags;
        newer[4] = std::byte{0xa4}; newer[5] = std::byte{0x70}; newer[6] = std::byte{0x7d}; newer[7] = std::byte{0x3f};
        write_bytes(fixture.root / "newer.meg", newer);
        const auto refused = probe_meg_archive(fixture.root / "newer.meg", "fixture:newer");
        expect(!refused && refused.error().code == diagnostic_codes::archive_format
                && refused.error().message.find("newer.meg") != std::string::npos
                && refused.error().message.find("repair") == std::string::npos,
            "a MEG format 2 or 3 archive is named as unsupported, not as damaged");
    }

    const auto manifest_root = fixture.root / "manifest";
    std::filesystem::create_directories(manifest_root / "Audio" / "SFX");
    write_text(manifest_root / "MegaFiles.xml", "<Mega_Files><File>Data\\Base.meg</File></Mega_Files>");
    write_bytes(manifest_root / "Base.meg", one_entry_meg("DATA\\BASE.XML", "base"));
    write_bytes(manifest_root / "Patch.meg", one_entry_meg("DATA\\PATCH.XML", "patch"));
    write_bytes(manifest_root / "Patch2.meg", one_entry_meg("DATA\\PATCH.XML", "patch2"));
    write_bytes(manifest_root / "Inactive.meg", one_entry_meg("DATA\\NO.XML", "no"));
    write_bytes(manifest_root / "Audio" / "SFX" / "SFX2D_English.meg", one_entry_meg("VOICE.WAV", "voice"));
    auto resolved = resolve_manifest_mount("fixture", manifest_root);
    expect(resolved && resolved.value().mount.active_archives.size() == 4, "manifest plus exact conventional archives resolve");
    if (resolved) {
        const auto& active = resolved.value().mount.active_archives;
        expect(active[0].source_id.ends_with("Base.meg"), "manifest order is retained");
        expect(active[1].source_id.ends_with("SFX2D_English.meg"), "exact SFX convention follows manifest");
        expect(active[2].source_id.ends_with("Patch.meg") && active[3].source_id.ends_with("Patch2.meg"),
               "patch slots are appended in evidenced order");
        expect(std::none_of(active.begin(), active.end(), [](const auto& archive) {
            return archive.source_id.ends_with("Inactive.meg");
        }), "unlisted archives are not activated by discovery");
    }

    write_text(
        manifest_root / "MegaFiles.xml",
        "<?xml version=\"1.0\"?><Mega_Files>"
        "<!-- <File>Comment.meg</File> -->"
        "<?ignored <File>Instruction.meg</File>?>"
        "<![CDATA[<File>RootCdata.meg</File>]]>"
        "<File>Entity&amp;Name.meg</File>"
        "<File>Split<!-- ignored --><?ignored value?><![CDATA[Name]]>.meg</File>"
        "</Mega_Files>");
    auto structured = resolve_manifest_mount("fixture", manifest_root);
    expect(structured && structured.value().declared_archives == std::vector<std::string>{
        "Data/Entity&Name.meg", "Data/SplitName.meg"},
        "comments, processing instructions and root CDATA do not activate entries; entities and File CDATA decode");

    write_text(
        manifest_root / "MegaFiles.xml",
        "<Mega_Files><Group><File>Nested.meg</File></Group>"
        "<file>WrongCase.meg</file><File>Direct.meg</File></Mega_Files>");
    auto direct_only = resolve_manifest_mount("fixture", manifest_root);
    expect(direct_only && direct_only.value().declared_archives == std::vector<std::string>{"Data/Direct.meg"},
           "only case-sensitive direct File children of Mega_Files are declarations");

    write_text(manifest_root / "MegaFiles.xml", "<Mega_Files><File>Broken.meg</Mega_Files>");
    auto malformed_manifest = resolve_manifest_mount("fixture", manifest_root);
    expect(!malformed_manifest && malformed_manifest.error().code == diagnostic_codes::manifest_invalid,
           "malformed manifest fails with the stable manifest diagnostic");

    write_text(manifest_root / "MegaFiles.xml",
               "<Mega_Files><File>../" + std::string(250000, 'x') + ".meg</File></Mega_Files>");
    auto traversal = resolve_manifest_mount("fixture", manifest_root);
    expect(!traversal && traversal.error().code == diagnostic_codes::manifest_invalid &&
               traversal.error().logical_path && traversal.error().logical_path->starts_with("../xxx") &&
               traversal.error().logical_path->ends_with("...") &&
               eawr::core::format_diagnostic(traversal.error()).size() < 512,
           "a rejected manifest path leaves only a short preview in the log");

    write_text(manifest_root / "MegaFiles.xml", "<Other><File>WrongRoot.meg</File></Other>");
    auto wrong_root = resolve_manifest_mount("fixture", manifest_root);
    expect(!wrong_root && wrong_root.error().code == diagnostic_codes::manifest_invalid,
           "manifest requires the intended Mega_Files root");

    write_text(manifest_root / "MegaFiles.xml", "<Mega_Files><File>Bad<Part/>.meg</File></Mega_Files>");
    auto nested_content = resolve_manifest_mount("fixture", manifest_root);
    expect(!nested_content && nested_content.error().code == diagnostic_codes::manifest_invalid,
           "File entries with element children are rejected instead of flattened");

    write_text(
        manifest_root / "MegaFiles.xml",
        "<!DOCTYPE Mega_Files SYSTEM \"https://invalid.example/eawr.dtd\">"
        "<Mega_Files><File>Direct.meg</File></Mega_Files>");
    auto external_doctype = resolve_manifest_mount("fixture", manifest_root);
    expect(!external_doctype && external_doctype.error().code == diagnostic_codes::manifest_invalid,
           "document types are rejected without external entity or network resolution");

    const auto collision = fixture.root / "collision";
    std::filesystem::create_directories(collision);
    write_text(collision / "Case.XML", "a");
    expect(std::filesystem::is_regular_file(collision / "Case.XML"), "case-sensitivity probe file exists");
    std::error_code probe_error;
    const bool case_insensitive = std::filesystem::exists(collision / "case.xml", probe_error);
    expect(!probe_error, "case-sensitivity probe succeeds");
    if (case_insensitive) {
        std::cout << "SKIP: same-layer loose case collision requires a case-sensitive filesystem\n";
    } else if (!probe_error) {
        write_text(collision / "case.xml", "b");
        const std::array collision_mounts{MountSpec{"collision", collision, "data", {}}};
        auto collision_result = Vfs::mount(collision_mounts);
        expect(!collision_result && collision_result.error().code == diagnostic_codes::loose_case_collision,
               "same-layer loose case collision fails deterministically");
    }

    // An unavailable native source remains a typed I/O failure with enough
    // information for a player to locate and repair it.
    const auto unavailable = fixture.root / "unavailable/Config.meg";
    const auto missing_probe = probe_meg_archive(unavailable, "fixture:Config.meg");
    expect(!missing_probe && missing_probe.error().code == diagnostic_codes::native_io,
           "missing archive is a typed native I/O error");
    if (!missing_probe) {
        expect(missing_probe.error().message.find("Config.meg") != std::string::npos &&
               missing_probe.error().message.find("read permissions") != std::string::npos &&
               missing_probe.error().message.find("repair") != std::string::npos,
               "archive I/O error names the source and explains permissions/repair");
    }
#ifdef _WIN32
    const auto denied_root = fixture.root / "unreadable";
    const auto denied_archive = denied_root / "Config.meg";
    write_bytes(denied_archive, one_entry_meg("DATA/XML/required.xml", "required"));
    const std::array denied_mounts{MountSpec{"fixture", denied_root, "data",
        {ArchiveSpec{denied_archive, "fixture:Config.meg", {}}}}};
    // A share-denied handle exercises the same native open failure as an ACL
    // without changing permissions or requiring administrator privileges.
    const HANDLE locked = CreateFileW(denied_archive.c_str(), GENERIC_READ, 0, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    expect(locked != INVALID_HANDLE_VALUE, "scratch archive can be locked against readers");
    if (locked != INVALID_HANDLE_VALUE) {
        const auto denied_probe = probe_meg_archive(denied_archive, "fixture:Config.meg");
        const auto denied_mount = Vfs::mount(denied_mounts);
        expect(!denied_probe && denied_probe.error().code == diagnostic_codes::native_io,
               "unreadable archive probe returns typed I/O error");
        expect(!denied_mount && denied_mount.error().code == diagnostic_codes::native_io &&
               denied_mount.error().message.find("Config.meg") != std::string::npos,
               "mount of unreadable archive preserves the file diagnostic");
        CloseHandle(locked);
    }
    const auto recovered = Vfs::mount(denied_mounts);
    expect(static_cast<bool>(recovered), "archive mounts after read access is restored");
#endif

    {
        const auto player = fixture.root / "player";
        const auto layer = player / "Revised" / "Data";
        const auto revised_mod = fixture.root / "revised-mod";
        const auto stock = fixture.root / "revised-stock";
        write_text(layer / "XML" / "item.xml", "revised");
        write_text(revised_mod / "XML" / "item.xml", "mod");
        write_text(stock / "XML" / "item.xml", "stock");
        std::vector<LayerRoot> roots{{"mod", revised_mod}, {"expansion", stock}};
        expect(insert_revised_layer(roots, true, player), "packaged Revised layer exists");
        expect(roots.size() == 3 && roots[1].first == revised_layer_id, "Revised sits below mod and above expansion");
        std::vector<MountSpec> revised_mounts;
        for (const auto& [id, path] : roots) revised_mounts.push_back({id, path, "data", {}});
        auto files = Vfs::mount(revised_mounts);
        expect(files && files.value().stat("data/xml/item.xml").value().layer_id == "mod", "mod overrides Revised");
        roots.erase(roots.begin());
        revised_mounts.clear();
        for (const auto& [id, path] : roots) revised_mounts.push_back({id, path, "data", {}});
        files = Vfs::mount(revised_mounts);
        expect(files && files.value().stat("data/xml/item.xml").value().layer_id == revised_layer_id, "Revised overrides stock");
        std::vector<LayerRoot> off{{"expansion", stock}};
        expect(insert_revised_layer(off, false, player) && off.size() == 1, "disabled layer is absent");
        expect(!insert_revised_layer(off, true, fixture.root / "missing") && off.size() == 1, "missing layer leaves chain unchanged");
        expect(insert_revised_layer(off, true, {}, player / "Revised") && off.size() == 2, "development override mounts");
        std::vector<LayerRoot> relative{{"expansion", stock}};
        expect(insert_revised_layer(relative, true, player, "relative") && relative.size() == 2
            && relative.front().second == layer, "relative override falls back to packaged Revised");
    }

    vfs_loose_only_mod();
    vfs_mod_chain();
    vfs_mod_data_spelling();
    vfs_game_order();
    vfs_steam_patches();
    vfs_shared_files();
    vfs_large_reads();

    if (failures == 0) std::cout << "vfs contracts passed\n";
    return failures == 0 ? 0 : 1;
}
