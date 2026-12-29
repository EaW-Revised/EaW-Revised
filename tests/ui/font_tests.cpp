// Font provisioning contracts (UI-05 #191): sfnt validation, the font cache
// and the UI-F3 fallback chain. The fonts are synthetic and built here; the
// retail faces are never committed. tests/ui/test_extract_eaw_fonts.py covers
// the extraction tool and the real executable.

#include "eawr/core/sha256.hpp"
#include "eawr/data/ui/sfnt.hpp"
#include "eawr/presentation/ui/font_extract.hpp"
#include "eawr/presentation/ui/fonts.hpp"

#include "eawr/vfs/vfs.hpp"

#include "ui_test_support.hpp"

#include <cmath>
#include <array>
#include <barrier>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace eawr;
namespace fonts = presentation::ui;
using fonts::FaceSource;

using Bytes = std::vector<std::byte>;
using Tables = std::map<std::string, Bytes>;

void expect(const bool condition, const std::string& message) {
    test::ui::expect(condition, message.c_str());
}

void put_u16(Bytes& bytes, const std::uint32_t value) {
    bytes.push_back(static_cast<std::byte>((value >> 8U) & 0xFFU));
    bytes.push_back(static_cast<std::byte>(value & 0xFFU));
}

void put_u32(Bytes& bytes, const std::uint32_t value) {
    put_u16(bytes, value >> 16U);
    put_u16(bytes, value & 0xFFFFU);
}

void set_u32(Bytes& bytes, const std::size_t offset, const std::uint32_t value) {
    Bytes word;
    put_u32(word, value);
    std::copy(word.begin(), word.end(), bytes.begin() + static_cast<std::ptrdiff_t>(offset));
}

std::uint32_t sum(const Bytes& bytes, const std::size_t offset, const std::size_t length) {
    std::uint32_t total = 0U;
    for (std::size_t word = 0U; word < length; word += 4U) {
        std::uint32_t value = 0U;
        for (std::size_t index = 0U; index < 4U; ++index) {
            const std::size_t at = offset + word + index;
            value = (value << 8U) | (word + index < length ? std::to_integer<std::uint32_t>(bytes[at]) : 0U);
        }
        total += value;
    }
    return total;
}

Bytes name_table(const std::map<std::uint32_t, std::string>& names) {
    Bytes records;
    Bytes strings;
    for (const auto& [id, text] : names) {
        put_u16(records, 3U);
        put_u16(records, 1U);
        put_u16(records, 0x409U);
        put_u16(records, id);
        put_u16(records, static_cast<std::uint32_t>(text.size() * 2U));
        put_u16(records, static_cast<std::uint32_t>(strings.size()));
        for (const char character : text) put_u16(strings, static_cast<unsigned char>(character));
    }
    Bytes table;
    put_u16(table, 0U);
    put_u16(table, static_cast<std::uint32_t>(names.size()));
    put_u16(table, static_cast<std::uint32_t>(6U + records.size()));
    table.insert(table.end(), records.begin(), records.end());
    table.insert(table.end(), strings.begin(), strings.end());
    return table;
}

// The tables a TrueType face needs; only head and name carry real content,
// which is all read_sfnt_face looks at beyond the directory and checksums.
Tables face_tables(const std::string& full_name) {
    Tables tables;
    for (const char* tag : {"cmap", "glyf", "hhea", "hmtx", "loca", "maxp", "post"}) {
        tables[tag] = Bytes(12U, static_cast<std::byte>(tag[0]));
    }
    Bytes head;
    put_u32(head, 0x00010000U);
    put_u32(head, 0x00010000U);
    put_u32(head, 0U);
    put_u32(head, 0x5F0F3CF5U);
    head.resize(54U);
    tables["head"] = head;
    tables["name"] = name_table({{1U, full_name + " Family"}, {2U, "Regular"}, {4U, full_name}, {6U, full_name}});
    return tables;
}

// An sfnt with sorted records, 4-byte aligned tables and correct checksums.
Bytes assemble(const Tables& tables) {
    const auto count = static_cast<std::uint32_t>(tables.size());
    std::uint32_t selector = 0U;
    while ((2U << selector) <= count) ++selector;
    Bytes font;
    put_u32(font, 0x00010000U);
    put_u16(font, count);
    put_u16(font, 16U << selector);
    put_u16(font, selector);
    put_u16(font, count * 16U - (16U << selector));
    Bytes data;
    std::size_t offset = 12U + 16U * tables.size();
    std::size_t head_at = 0U;
    for (const auto& [tag, table] : tables) {
        const std::size_t at = offset + data.size();
        if (tag == "head") head_at = at;
        for (const char character : tag) font.push_back(static_cast<std::byte>(character));
        put_u32(font, sum(table, 0U, table.size()));
        put_u32(font, static_cast<std::uint32_t>(at));
        put_u32(font, static_cast<std::uint32_t>(table.size()));
        data.insert(data.end(), table.begin(), table.end());
        data.resize((data.size() + 3U) / 4U * 4U);
    }
    font.insert(font.end(), data.begin(), data.end());
    if (head_at != 0U) set_u32(font, head_at + 8U, 0xB1B0AFBAU - sum(font, 0U, font.size()));
    return font;
}

Bytes face(const std::string& full_name) {
    return assemble(face_tables(full_name));
}

std::size_t table_offset(const Bytes& font, const std::string& tag) {
    const std::size_t count = (std::to_integer<std::size_t>(font[4]) << 8U) | std::to_integer<std::size_t>(font[5]);
    for (std::size_t index = 0U; index < count; ++index) {
        const std::size_t at = 12U + 16U * index;
        std::string name;
        for (std::size_t character = 0U; character < 4U; ++character) {
            name.push_back(static_cast<char>(std::to_integer<unsigned char>(font[at + character])));
        }
        if (name == tag) {
            std::size_t offset = 0U;
            for (std::size_t byte = 8U; byte < 12U; ++byte) {
                offset = (offset << 8U) | std::to_integer<std::size_t>(font[at + byte]);
            }
            return offset;
        }
    }
    return 0U;
}

std::string rejection(const Bytes& font) {
    const auto result = data::ui::read_sfnt_face(font);
    if (result) return {};
    expect(result.error().code == data::ui::diagnostic_codes::sfnt_invalid, "sfnt errors use EAWR-UI-0401");
    return result.error().message;
}

void sfnt_contracts() {
    const Bytes font = face("EmpireAtWar-Bold");
    const auto names = data::ui::read_sfnt_face(font);
    expect(names.has_value(), "a well-formed synthetic face validates");
    if (names) {
        expect(names.value().full_name == "EmpireAtWar-Bold", "full name is name ID 4");
        expect(names.value().family == "EmpireAtWar-Bold Family", "family is name ID 1");
        expect(names.value().subfamily == "Regular", "subfamily is name ID 2");
        expect(names.value().postscript_name == "EmpireAtWar-Bold", "PostScript name is name ID 6");
    }

    expect(names && names.value().win_ascent == 0U && names.value().win_descent == 0U,
           "a face without OS/2 has no GDI cell metrics");
    Tables measured = face_tables("EmpireAtWar-Medium");
    Bytes& head_table = measured["head"];
    head_table[18] = std::byte{0x03};
    head_table[19] = std::byte{0xE8};
    Bytes hhea_table;
    put_u32(hhea_table, 0x00010000U);
    put_u16(hhea_table, 688U);
    put_u16(hhea_table, 0x10000U - 312U);
    hhea_table.resize(36U);
    measured["hhea"] = hhea_table;
    Bytes os2(78U, std::byte{0});
    os2[74] = std::byte{0x03};
    os2[75] = std::byte{0xA9};
    os2[77] = std::byte{0xC9};
    measured["OS/2"] = os2;
    const auto metrics = data::ui::read_sfnt_face(assemble(measured));
    expect(metrics && metrics.value().units_per_em == 1000U && metrics.value().ascender == 688
               && metrics.value().descender == -312 && metrics.value().win_ascent == 937U
               && metrics.value().win_descent == 201U,
           "vertical metrics come from head, hhea and OS/2");

    Bytes changed = font;
    changed[table_offset(changed, "glyf") + 1U] ^= std::byte{0x10};
    expect(rejection(changed) == "table 'glyf' checksum mismatch", "a changed table byte fails its checksum");

    Bytes adjusted = font;
    const std::size_t head = table_offset(adjusted, "head");
    adjusted[head + 11U] ^= std::byte{0x01};
    expect(rejection(adjusted) == "whole-font checksum adjustment mismatch", "the head adjustment is checked");

    Tables partial = face_tables("EmpireAtWar-Bold");
    partial.erase("cmap");
    partial.erase("loca");
    expect(rejection(assemble(partial)) == "required tables missing: cmap, loca", "required tables are named");

    Tables magicless = face_tables("EmpireAtWar-Bold");
    magicless["head"][12] = std::byte{0};
    expect(rejection(assemble(magicless)) == "head table has no magic number", "head needs its magic number");

    Tables nameless = face_tables("EmpireAtWar-Bold");
    nameless["name"] = name_table({{1U, "Only A Family"}});
    expect(rejection(assemble(nameless)) == "name table has no full name", "a face needs a full name");

    expect(rejection(Bytes(font.begin(), font.end() - 16)) == "the font runs past the end of the file",
           "a truncated face is rejected");
    expect(rejection(Bytes(8U)) == "shorter than a TrueType table directory", "a tiny file is rejected");
    Bytes otto = font;
    otto[0] = std::byte{'O'};
    otto[1] = std::byte{'T'};
    otto[2] = std::byte{'T'};
    otto[3] = std::byte{'O'};
    expect(rejection(otto) == "not a TrueType font", "CFF outlines are not accepted");
    Bytes search = font;
    search[7] ^= std::byte{0x10};
    expect(rejection(search) == "table directory search fields disagree with the table count",
           "the directory search fields are checked");
    Bytes unsorted = font;
    std::swap_ranges(unsorted.begin() + 12, unsorted.begin() + 16, unsorted.begin() + 28);
    expect(rejection(unsorted) == "table tags are not sorted", "table tags must be sorted");
    Bytes overlapping = font;
    for (std::size_t byte = 0U; byte < 4U; ++byte) overlapping[28U + 8U + byte] = overlapping[12U + 8U + byte];
    expect(rejection(overlapping).ends_with("overlap"), "overlapping tables are rejected");
}

// The cache directory mounted as the viewer mounts it: a loose layer at fonts/.
vfs::Vfs mount_cache(const std::filesystem::path& directory) {
    const vfs::MountSpec mount{.layer_id = "font-cache", .data_root = directory,
                               .loose_logical_prefix = std::string(fonts::font_cache_prefix),
                               .active_archives = {}};
    auto mounted = vfs::Vfs::mount(std::span<const vfs::MountSpec>(&mount, 1));
    expect(mounted.has_value(), "the cache directory mounts");
    return mounted ? std::move(mounted.value()) : vfs::Vfs{};
}

void cache_contracts() {
    expect(fonts::font_cache_path("EmpireAtWar-Bold") == "fonts/EmpireAtWar-Bold.ttf",
           "cache files are fonts/<face>.ttf");
    test::ui::TempTree tree("fonts");
    const std::filesystem::path& root = tree.root;
    test::ui::write_bytes(root / "EmpireAtWar-Bold.ttf", face("EmpireAtWar-Bold"));
    // Light holds another face's font, Medium is spelled in lower case inside
    // and on disk, Stencil is garbage; the manifest is ignored.
    test::ui::write_bytes(root / "EmpireAtWar-Light.ttf", face("EmpireAtWar-Bold"));
    test::ui::write_bytes(root / "empireatwar-medium.TTF", face("empireatwar-medium"));
    const Bytes garbage(64U, std::byte{0x5A});
    test::ui::write_bytes(root / "EmpireAtWar-Stencil.ttf", garbage);
    test::ui::write_text(root / "fonts.json", "{}");

    const fonts::FontCache cache = fonts::load_font_cache(mount_cache(root), "out/fonts");
    expect(cache.directory == "out/fonts", "the cache keeps its directory label");
    expect(cache.faces.size() == 2U, "two cached faces are valid");
    const fonts::CachedFace* bold = cache.find("empireatwar-BOLD");
    expect(bold != nullptr && bold->face == "EmpireAtWar-Bold", "cached faces are found case-insensitively");
    if (bold != nullptr) {
        expect(bold->bytes == face("EmpireAtWar-Bold"), "a cached face keeps its bytes");
        expect(bold->logical_path == "fonts/EmpireAtWar-Bold.ttf", "a cached face records its logical path");
        expect(bold->sha256.size() == 64U, "a cached face records its SHA-256");
        expect(bold->names.full_name == "EmpireAtWar-Bold", "a cached face records its names");
    }
    expect(cache.find("EmpireAtWar-Medium") != nullptr, "the name check ignores case");
    expect(cache.find("EmpireAtWar-Light") == nullptr, "a file holding another face is left out");
    expect(cache.find("EmpireAtWar-Stencil") == nullptr, "an invalid file is left out");
    expect(cache.diagnostics.size() == 2U, "one warning per left-out face");
    for (const core::Diagnostic& diagnostic : cache.diagnostics) {
        expect(diagnostic.code == fonts::diagnostic_codes::font_cache_face
                   && diagnostic.severity == core::Severity::warning, "cache problems are EAWR-UI-0402 warnings");
    }
    if (cache.diagnostics.size() == 2U) {
        expect(cache.diagnostics[0].message == "EmpireAtWar-Light cache file holds EmpireAtWar-Bold",
               "the mismatch names the face found");
        expect(cache.diagnostics[1].message.starts_with("EmpireAtWar-Stencil cache file is not a valid TrueType font"),
               "the invalid file says why");
    }

    // Remove a mounted file so the read fails after the cache lookup succeeds.
    const auto mounted = mount_cache(root);
    std::filesystem::remove(root / "EmpireAtWar-Bold.ttf");
    const auto unreadable = fonts::load_font_cache(mounted);
    expect(!unreadable.diagnostics.empty()
               && unreadable.diagnostics.front().message == "Could not read fonts/EmpireAtWar-Bold.ttf",
           "a cache read failure names only the logical font file");

    const fonts::FontCache empty = fonts::load_font_cache(vfs::Vfs{});
    expect(empty.faces.empty() && empty.diagnostics.size() == 4U, "an unmounted cache gives four warnings");
    if (!empty.diagnostics.empty()) {
        expect(empty.diagnostics[0].message
                   == "EmpireAtWar-Bold is not in the font cache; run tools/fonts/extract_eaw_fonts.py",
               "a missing face points at the extraction tool");
    }
}

void system_face_contracts() {
    const std::vector<std::string> families{"Arial", "Arial Black", "Arial Rounded MT Bold", "DejaVu Sans"};
    using fonts::SystemFace;
    expect(fonts::match_system_face("Arial", families) == SystemFace{"Arial", false}, "a family matches as a whole");
    expect(fonts::match_system_face("arial   black", families) == std::nullopt, "inner spaces are not folded");
    expect(fonts::match_system_face("ARIAL BLACK", families) == SystemFace{"Arial Black", false},
           "family names match case-insensitively");
    expect(fonts::match_system_face("Arial Bold", families) == SystemFace{"Arial", true},
           "a trailing Bold is the bold weight of the family");
    expect(fonts::match_system_face("Arial Rounded MT Bold", families) == SystemFace{"Arial Rounded MT Bold", false},
           "a family whose name ends in Bold is taken whole");
    expect(fonts::match_system_face("Arial Unicode MS", families) == std::nullopt, "an absent family has no match");
    expect(fonts::match_system_face("Arial Medium", families) == std::nullopt, "other styles are not families");
    expect(fonts::match_system_face(" Bold", families) == std::nullopt, "a bare style is no face");
    const std::vector<std::string> base_only{"Arial", "DejaVu Sans"};
    expect(fonts::match_system_face("Arial Black", base_only) == SystemFace{"Arial", true},
           "a host listing only the base family has Arial Black as its heaviest weight (legacy #6681)");
    expect(fonts::match_system_face("Arial Black", families) == SystemFace{"Arial Black", false},
           "a host that lists Arial Black whole is taken whole");
    expect(fonts::match_system_face("Comic Black", base_only) == std::nullopt && fonts::match_system_face(" Black", base_only) == std::nullopt,
           "an absent stem or a bare Black has no match");
    const std::vector<std::string> linux_host{"DejaVu Sans", "Liberation Sans", "Arimo"};
    expect(fonts::match_system_face("Arial", linux_host) == SystemFace{"Liberation Sans", false},
           "UI-F6: a host without Arial draws it with Liberation Sans first");
    expect(fonts::match_system_face("arial bold", std::vector<std::string>{"Arimo"}) == SystemFace{"Arimo", true},
           "UI-F6: then Arimo, in the weight asked");
    expect(fonts::match_system_face("Arial Black", linux_host) == SystemFace{"Liberation Sans", true},
           "UI-F6: Arial Black takes the substitute's bold");
    expect(fonts::match_system_face("Arial Unicode MS", linux_host) == std::nullopt
               && fonts::match_system_face("Arial Medium", linux_host) == std::nullopt,
           "UI-F6: the Unicode face and other Arial styles get no substitute");
    expect(fonts::match_system_face("Arial", std::vector<std::string>{"Arial", "Liberation Sans"}) == SystemFace{"Arial", false},
           "UI-F6: a host with Arial keeps it");
    expect(fonts::match_system_face("Arial", std::vector<std::string>{"DejaVu Sans"}) == std::nullopt,
           "UI-F6: a face not made to Arial's metrics is no substitute");
}

fonts::FontCache cache_with(const std::vector<std::string>& faces) {
    fonts::FontCache cache;
    for (const std::string& name : faces) {
        fonts::CachedFace cached;
        cached.face = name;
        cache.faces.push_back(cached);
    }
    return cache;
}

struct ChainCase final {
    const char* label;
    std::string face;
    std::int32_t point_size;
    std::string language;
    std::vector<std::string> cached;
    std::vector<std::string> system;
    std::string expected_face;
    FaceSource expected_source;
    std::int32_t expected_size;
    bool substituted;
    std::vector<std::string> unavailable;
};

void fallback_contracts() {
    const std::vector<std::string> all{"EmpireAtWar-Bold", "EmpireAtWar-Light", "EmpireAtWar-Medium",
                                       "EmpireAtWar-Stencil"};
    const std::vector<std::string> windows{"Arial", "Arial Black", "Arial Unicode MS"};
    const std::vector<ChainCase> cases{
        {"a cached face is used as is", "EmpireAtWar-Bold", 10, "ENGLISH", all, windows,
         "EmpireAtWar-Bold", FaceSource::cache, 10, false, {}},
        {"a face spelled in another case is the cached face", "EmpireAtWar-light", 7, "ENGLISH", all, {},
         "EmpireAtWar-Light", FaceSource::cache, 7, false, {}},
        {"a system face is used as is", "Arial Bold", 8, "ENGLISH", all, {"Arial Bold"},
         "Arial Bold", FaceSource::system, 8, false, {}},
        {"a missing face falls back to the Unicode face", "Arial Medium", 14, "ENGLISH", all, windows,
         "Arial Unicode MS", FaceSource::system, 14, true, {"Arial Medium"}},
        {"then to EaW-Medium", "Arial", 7, "ENGLISH", all, {},
         "EmpireAtWar-Medium", FaceSource::cache, 7, true, {"Arial", "Arial Unicode MS"}},
        {"a missing embedded face falls back the same way", "EmpireAtWar-Stencil", 12, "ENGLISH",
         {"EmpireAtWar-Medium"}, {}, "EmpireAtWar-Medium", FaceSource::cache, 12, true,
         {"EmpireAtWar-Stencil", "Arial Unicode MS"}},
        {"embedded faces never come from the system", "EmpireAtWar-Bold", 10, "ENGLISH", {"EmpireAtWar-Medium"},
         {"EmpireAtWar-Bold"}, "EmpireAtWar-Medium", FaceSource::cache, 10, true,
         {"EmpireAtWar-Bold", "Arial Unicode MS"}},
        {"nothing available leaves the engine default", "EmpireAtWar-Bold", 24, "ENGLISH", {}, {},
         "", FaceSource::engine_default, 24, true, {"EmpireAtWar-Bold", "Arial Unicode MS", "EmpireAtWar-Medium"}},
        {"EaW-Medium itself is tried once", "EmpireAtWar-Medium", 7, "ENGLISH", {}, {},
         "", FaceSource::engine_default, 7, true, {"EmpireAtWar-Medium", "Arial Unicode MS"}},
        {"Russian always uses the Unicode face and raises the size", "EmpireAtWar-Bold", 5, "RUSSIAN", all, windows,
         "Arial Unicode MS", FaceSource::system, 7, true, {}},
        {"Russian keeps larger sizes", "EmpireAtWar-Bold", 10, "russian", all, windows,
         "Arial Unicode MS", FaceSource::system, 10, true, {}},
        {"Russian without the Unicode face takes EaW-Medium", "Arial", 6, "Russian", all, {"Arial"},
         "EmpireAtWar-Medium", FaceSource::cache, 7, true, {"Arial Unicode MS"}},
        {"Japanese always uses the Unicode face at its size", "EmpireAtWar-Medium", 5, "JAPANESE", all, windows,
         "Arial Unicode MS", FaceSource::system, 5, true, {}},
        {"UI-F5: an absent system face is Arial where the host has no Unicode face", "Courier Fancy", 8, "ENGLISH", all, {"Arial"},
         "Arial", FaceSource::system, 8, true, {"Courier Fancy", "Arial Unicode MS"}},
        {"UI-F5: a bold request gets Arial Bold", "Courier Fancy Bold", 8, "ENGLISH", all, {"Arial"},
         "Arial Bold", FaceSource::system, 8, true, {"Courier Fancy Bold", "Arial Unicode MS"}},
        {"UI-F5: a black request gets Arial Bold", "Wide Black", 10, "ENGLISH", all, {"Arial"},
         "Arial Bold", FaceSource::system, 10, true, {"Wide Black", "Arial Unicode MS"}},
        {"UI-F5: the Unicode face still wins when the host has it", "Courier Fancy", 8, "ENGLISH", all, {"Arial", "Arial Unicode MS"},
         "Arial Unicode MS", FaceSource::system, 8, true, {"Courier Fancy"}},
        {"UI-F5: a host without Arial falls to EaW-Medium", "Courier Fancy", 8, "ENGLISH", all, {},
         "EmpireAtWar-Medium", FaceSource::cache, 8, true, {"Courier Fancy", "Arial Unicode MS", "Arial"}},
        {"UI-F5: Russian is not given Arial", "Courier Fancy", 8, "RUSSIAN", all, {"Arial"},
         "EmpireAtWar-Medium", FaceSource::cache, 8, true, {"Arial Unicode MS"}},
        {"UI-F6: a host without Arial draws Arial with its metric twin", "Arial", 7, "ENGLISH", all, {"Liberation Sans"},
         "Arial", FaceSource::system, 7, false, {}},
        {"UI-F6: an absent face still becomes Arial on such a host", "Courier Fancy", 8, "ENGLISH", all, {"Arimo"},
         "Arial", FaceSource::system, 8, true, {"Courier Fancy", "Arial Unicode MS"}},
        {"a request for the Unicode face is not substituted", "Arial Unicode MS", 5, "JAPANESE", all, windows,
         "Arial Unicode MS", FaceSource::system, 5, false, {}},
        {"other languages keep the requested face", "EmpireAtWar-Bold", 5, "GERMAN", all, windows,
         "EmpireAtWar-Bold", FaceSource::cache, 5, false, {}},
    };
    for (const ChainCase& test : cases) {
        const fonts::FontCache cache = cache_with(test.cached);
        const std::vector<std::string> system = test.system;
        const fonts::SystemFaceProbe probe = [&](const std::string_view face) {
            return fonts::match_system_face(face, system).has_value();
        };
        const fonts::ResolvedFont resolved = fonts::resolve_font({test.face, test.point_size}, test.language,
                                                                 cache, probe);
        const std::string label = std::string("UI-F3: ") + test.label;
        expect(resolved.face == test.expected_face, label + " (face " + resolved.face + ")");
        expect(resolved.source == test.expected_source,
               label + " (source " + std::string(fonts::to_string(resolved.source)) + ")");
        expect(resolved.point_size == test.expected_size,
               label + " (size " + std::to_string(resolved.point_size) + ")");
        expect(resolved.substituted == test.substituted, label + " (substituted)");
        expect(resolved.unavailable == test.unavailable, label + " (unavailable chain)");
    }
    const fonts::ResolvedFont no_probe = fonts::resolve_font({"Arial", 7}, "ENGLISH", cache_with({}), {});
    expect(no_probe.source == FaceSource::engine_default, "UI-F3: without a system probe no system face exists");
}

void retail_text_pass_contracts() {
    using fonts::TextPass;
    // GHUD-S66: a plain line without an outline is just the ink.
    expect(fonts::text_passes(false, false) == std::vector<TextPass>{TextPass{0, 0, false}}, "a plain line is one ink pass");
    // A bold request on a lighter face draws the ink a pixel to the right as well, never a pixel down or up.
    expect(fonts::text_passes(false, true) == (std::vector<TextPass>{TextPass{0, 0, false}, TextPass{1, 0, false}}),
           "a smeared line is two ink passes one pixel apart");
    // The outline is the eight one-pixel neighbours of the ink, drawn under it.
    const auto outlined = fonts::text_passes(true, false);
    expect(outlined.size() == 9, "an outlined plain line has eight outline passes and one ink pass");
    for (std::size_t index = 0; index < outlined.size(); ++index) {
        const bool last = index + 1 == outlined.size();
        expect(outlined[index].outline != last, "the ink is drawn last, over every outline pass");
        if (!last) expect(std::abs(outlined[index].dx) <= 1 && std::abs(outlined[index].dy) <= 1
                              && (outlined[index].dx != 0 || outlined[index].dy != 0),
                          "an outline pass is a one-pixel neighbour of the ink");
    }
    // With the smear the outline covers every neighbour of either ink pass, and no ink position.
    const auto both = fonts::text_passes(true, true);
    std::size_t outline_passes = 0;
    for (const TextPass& pass : both) {
        if (!pass.outline) continue;
        ++outline_passes;
        expect(!(pass.dy == 0 && (pass.dx == 0 || pass.dx == 1)), "an outline pass never lands on an ink pass");
        expect(pass.dy >= -1 && pass.dy <= 1 && pass.dx >= -1 && pass.dx <= 2, "the outline stays one pixel around the ink");
    }
    expect(outline_passes == 10 && both.size() == 12, "a smeared, outlined line has ten outline passes and two ink passes");
    expect(!both[both.size() - 2].outline && !both.back().outline, "both ink passes come after the outline");
}

void command_label_cell_contracts() {
    // EmpireAtWar-Medium at 11 px in an 18 px band: GDI cell is 10 + 2 px after rounding the win metrics.
    const fonts::TextCell medium{static_cast<std::int32_t>(std::lround(0.937 * 11)),
                                 static_cast<std::int32_t>(std::lround(0.201 * 11))};
    expect(medium.ascent == 10 && medium.descent == 2, "the 11 px Medium cell is 10 + 2");
    expect(fonts::centred_cell_baseline(100.0, 18.0, medium) == 100.0 + 3.0 + 10.0,
           "a command label's baseline is its band top + half the free height + usWinAscent");
    // The cell is centred: equal room above the cell top and below the cell bottom (to the rounded half).
    const double baseline = fonts::centred_cell_baseline(0.0, 20.0, medium);
    const double cell_top = baseline - medium.ascent;
    const double cell_bottom = baseline + medium.descent;
    expect(std::abs(cell_top - (20.0 - cell_bottom)) <= 0.5, "the glyph cell is vertically centred in the band");
    expect(fonts::centred_cell_baseline(7.0, 4.0, medium) == 13.0,
           "a band shorter than the cell centres the overflow");
    const fonts::FontCache empty;
    fonts::ResolvedFont engine;
    expect(fonts::gdi_text_cell(empty, engine, 11).ascent == 0, "a face outside the cache has no GDI cell");
}

// #3963: native extraction from a synthetic "executable" that embeds four synthetic faces.
std::string as_text(const Bytes& bytes) {
    return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

std::string sha_of(const std::string& text) {
    return core::sha256_hex(
        std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
}

std::string synthetic_executable(const std::vector<std::string>& names, const bool damage_first = false) {
    std::string exe(0x80U, '\0');
    exe[0] = 'M';
    exe[1] = 'Z';
    exe[0x3C] = 0x40;
    exe.replace(0x40U, 4U, std::string("PE\0\0", 4U));
    for (const std::string& name : names) {
        exe += std::string(13U, '\x7f'); // unaligned filler, as in a real image
        Bytes font = face(name);
        if (damage_first && name == names.front()) font[table_offset(font, "glyf") + 1U] ^= std::byte{0x10};
        exe += as_text(font);
    }
    exe += std::string(64U, '\0');
    return exe;
}

void write_text(const std::filesystem::path& path, const std::string& text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary).write(text.data(), static_cast<std::streamsize>(text.size()));
}

std::string read_text(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
}

void extraction_contracts() {
    namespace fs = std::filesystem;
    const std::vector<std::string> names(fonts::embedded_faces.begin(), fonts::embedded_faces.end());
    // Two runs on one host share %TEMP%: an unseeded std::rand() gave every run the same folder.
    const fs::path root = fs::temp_directory_path() / ("eawr-font-extract-" + std::to_string(std::random_device{}()));
    fs::remove_all(root);
    const fs::path game = root / "Game";
    const fs::path cache = root / "user" / "fonts";
    const std::string exe = synthetic_executable(names);
    write_text(game / "Corruption" / "STARWARSG.EXE", exe);

    expect(!fonts::locate_foc_executable(game).empty(), "the executable is found whatever the folder's case");
    expect(!fonts::locate_foc_executable(game / "Corruption").empty(),
           "a corruption folder is also accepted");
    expect(fonts::locate_foc_executable(root / "nowhere").empty(), "a missing install has no executable");

    // The viewer prints these failures to a log that players share publicly.
    const std::string private_folder = root.filename().string();
    const auto absent = fonts::ensure_font_cache(root / "nowhere", cache, false);
    expect(absent.failure == fonts::FontExtractFailure::unreadable
               && absent.message.find(private_folder) == std::string::npos,
           "a missing install does not expose the game path");

    // An unpinned build is refused with a readable message that names the opt-in.
    const auto refused = fonts::ensure_font_cache(game, cache, false);
    expect(refused.status == fonts::FontExtractStatus::failed
               && refused.failure == fonts::FontExtractFailure::unknown_build,
           "an unverified build is refused");
    expect(refused.message.find("--eawr-allow-unknown-build") != std::string::npos
               && refused.message.find(sha_of(exe)) != std::string::npos,
           "the refusal names the build and the opt-in");
    expect(refused.message.find(private_folder) == std::string::npos,
           "an unknown build does not expose the executable path");
    expect(!fs::exists(cache), "a refused build writes nothing");

    // A synthetic policy that knows this build and its faces.
    const std::string digest = sha_of(exe);
    std::vector<std::string> face_hashes;
    for (const std::string& name : names) face_hashes.push_back(sha_of(as_text(face(name))));
    const std::vector<fonts::KnownFontBuild> builds{{digest, "synthetic build"}};
    std::vector<fonts::PinnedFontFace> pins;
    for (std::size_t index = 0; index < names.size(); ++index) {
        pins.push_back({fonts::embedded_faces[index], face(names[index]).size(), face_hashes[index]});
    }
    const fonts::FontExtractPolicy policy{builds, pins};

    // A regular file in place of a parent blocks creation even with elevated permissions.
    write_text(root / "blocked", "file");
    const auto blocked = fonts::ensure_font_cache(game, root / "blocked" / "fonts", false, policy);
    expect(blocked.failure == fonts::FontExtractFailure::output
               && blocked.message.find("font cache") != std::string::npos
               && blocked.message.find(private_folder) == std::string::npos,
           "a cache creation failure identifies the cache without exposing its path");

    // Several first launches can provision the same shared cache at once. One round rarely meets the window where
    // one instance replaces a file another is reading, so repeat it, each round in a cache of its own.
    constexpr std::size_t concurrent_count = 4;
    constexpr int concurrent_rounds = 100;
    bool concurrent_ok = true;
    for (int round = 0; round < concurrent_rounds && concurrent_ok; ++round) {
        const fs::path shared = root / "user" / ("shared-" + std::to_string(round));
        std::barrier start(static_cast<std::ptrdiff_t>(concurrent_count));
        std::array<fonts::FontExtractResult, concurrent_count> results{};
        std::array<std::thread, concurrent_count> workers;
        for (std::size_t i = 0; i < concurrent_count; ++i) {
            workers[i] = std::thread([&, i] {
                start.arrive_and_wait();
                results[i] = fonts::ensure_font_cache(game, shared, false, policy);
            });
        }
        for (auto& worker : workers) worker.join();
        for (const auto& result : results) {
            concurrent_ok = concurrent_ok && result.status != fonts::FontExtractStatus::failed;
            expect(result.status != fonts::FontExtractStatus::failed,
                   "concurrent first extraction succeeds (round " + std::to_string(round) + "): " + result.message);
        }
        expect(fonts::ensure_font_cache(game, shared, false, policy).status == fonts::FontExtractStatus::cached,
               "concurrent extraction leaves a valid cache");
    }

    const auto first = fonts::ensure_font_cache(game, cache, false, policy);
    expect(first.status == fonts::FontExtractStatus::extracted && first.build == "synthetic build"
               && first.executable_sha256 == digest && first.warnings.empty(),
           "a pinned build extracts");
    for (const std::string& name : names) {
        expect(read_text(cache / (name + ".ttf")) == as_text(face(name)),
               "an extracted face is byte-identical to the embedded one");
    }
    const std::string manifest = read_text(cache / "fonts.json");
    expect(manifest.find("eawr-font-cache/1") != std::string::npos && manifest.find(digest) != std::string::npos
               && manifest.find("\"pinned\": true") != std::string::npos,
           "the manifest records the schema, the source digest and the pins");

    // A valid cache for this executable is reused; a damaged face is replaced.
    expect(fonts::ensure_font_cache(game, cache, false, policy).status == fonts::FontExtractStatus::cached,
           "valid fonts already in the cache are not extracted again");
    write_text(cache / "EmpireAtWar-Light.ttf", "not a font");
    expect(fonts::ensure_font_cache(game, cache, false, policy).status == fonts::FontExtractStatus::extracted
               && read_text(cache / "EmpireAtWar-Light.ttf") == as_text(face("EmpireAtWar-Light")),
           "a damaged cache is rebuilt from the executable");
    fs::remove(cache / "fonts.json");
    expect(fonts::ensure_font_cache(game, cache, false, policy).status == fonts::FontExtractStatus::extracted,
           "a cache without its manifest is not trusted");

    // Another program that holds the pinned faces needs no opt-in, and its cache is reused.
    write_text(game / "corruption" / "STARWARSG.EXE", exe + "tail");
    const auto same_faces = fonts::ensure_font_cache(game, cache, false, policy);
    expect(same_faces.status == fonts::FontExtractStatus::extracted && same_faces.build.empty() && same_faces.warnings.empty(),
           "another program with the pinned faces extracts");
    expect(fonts::ensure_font_cache(game, cache, false, policy).status == fonts::FontExtractStatus::cached,
           "and its cache is reused");
    // With one face changed it is refused; the opt-in still extracts from it.
    std::vector<fonts::PinnedFontFace> other_pins = pins;
    const std::string other_hash(64U, '0');
    other_pins[0].sha256 = other_hash;
    const fonts::FontExtractPolicy other_policy{builds, other_pins};
    const auto changed = fonts::ensure_font_cache(game, cache, false, other_policy);
    expect(changed.failure == fonts::FontExtractFailure::unknown_build
               && changed.message.find("differs from the pinned face") != std::string::npos,
           "another program with a different face is refused, also with a cache");
    fs::remove_all(cache);
    const auto opted = fonts::ensure_font_cache(game, cache, true, other_policy);
    expect(opted.status == fonts::FontExtractStatus::extracted && !opted.warnings.empty(),
           "the opt-in extracts from an unverified build with a warning");

    // An unpinned build's cache is reused only while each face still matches the digest the manifest recorded:
    // a different but valid face of the right name is replaced, not taken.
    expect(fonts::ensure_font_cache(game, cache, true, policy).status == fonts::FontExtractStatus::cached,
           "valid fonts for an opted-in unknown build are reused");
    Tables altered = face_tables("EmpireAtWar-Light");
    altered["glyf"] = Bytes(16U, std::byte{0x5A});
    const std::string swapped = as_text(assemble(altered));
    expect(swapped != as_text(face("EmpireAtWar-Light")), "the swapped face differs");
    write_text(cache / "EmpireAtWar-Light.ttf", swapped);
    expect(fonts::ensure_font_cache(game, cache, true, policy).status == fonts::FontExtractStatus::extracted
               && read_text(cache / "EmpireAtWar-Light.ttf") == as_text(face("EmpireAtWar-Light")),
           "a valid face that differs from the recorded digest is re-extracted");

    // Faces that are missing, damaged or not an executable fail with a message and write nothing.
    const fs::path other_game = root / "Other";
    const fs::path other_cache = root / "other-cache";
    std::vector<std::string> three = names;
    three.pop_back();
    write_text(other_game / "corruption" / "StarWarsG.exe", synthetic_executable(three));
    const auto missing = fonts::ensure_font_cache(other_game, other_cache, true);
    expect(missing.failure == fonts::FontExtractFailure::faces
               && missing.message.find("missing faces: EmpireAtWar-Stencil") != std::string::npos,
           "a missing face is reported by name");
    write_text(other_game / "corruption" / "StarWarsG.exe", synthetic_executable(names, true));
    const auto damaged = fonts::ensure_font_cache(other_game, other_cache, true);
    expect(damaged.failure == fonts::FontExtractFailure::faces
               && damaged.message.find("failed validation") != std::string::npos,
           "a face failing its checksums is rejected and counted");
    write_text(other_game / "corruption" / "StarWarsG.exe", "MZ not a pe");
    const auto invalid = fonts::ensure_font_cache(other_game, other_cache, true);
    expect(invalid.failure == fonts::FontExtractFailure::unreadable
               && invalid.message.find("StarWarsG.exe") != std::string::npos
               && invalid.message.find(private_folder) == std::string::npos,
           "an invalid executable is identified by file name without its path");
    expect(!fs::exists(other_cache), "failures leave no cache directory behind");

    // A face that differs from a pinned build's pins is an error.
    std::vector<fonts::PinnedFontFace> wrong = pins;
    wrong[0].sha256 = "00";
    const fonts::FontExtractPolicy wrong_policy{builds, wrong};
    write_text(game / "corruption" / "STARWARSG.EXE", exe);
    fs::remove_all(cache);
    const auto mismatch = fonts::ensure_font_cache(game, cache, false, wrong_policy);
    expect(mismatch.failure == fonts::FontExtractFailure::faces
               && mismatch.message.find("differs from the pinned face") != std::string::npos,
           "a pinned build must reproduce its pinned faces");
    // Something else on the host can still hold one of the many files just written; leaving it is not a failure.
    eawr::testing::remove_temp_directory(root);
}

// SGC-17: the authored device widths of one pixel size; other sizes and damaged files give none.
void device_width_contracts() {
    std::vector<std::byte> file;
    const auto put = [&](const std::uint32_t value, const int bytes) {
        for (int shift = (bytes - 1) * 8; shift >= 0; shift -= 8) file.push_back(static_cast<std::byte>(value >> shift));
    };
    put(0x00010000U, 4); put(1U, 2); put(0U, 6);
    put(0x68646D78U, 4); put(0U, 4); put(28U, 4); put(16U, 4);
    put(0U, 2); put(1U, 2); put(8U, 4);
    put(11U, 1); put(9U, 1); put(7U, 1); put(3U, 1); put(9U, 1); put(0U, 3);
    const auto widths = fonts::device_widths(file, 11);
    expect(widths.size() == 6U && widths[0] == 7U && widths[1] == 3U && widths[2] == 9U, "device widths are read by glyph");
    expect(fonts::device_widths(file, 12).empty(), "a size the face does not author has no device widths");
    file.resize(file.size() - 4U);
    expect(fonts::device_widths(file, 11).empty(), "a truncated table has no device widths");
}

// TCR-07: a font asked for by its line cell. The numbers are Arial Bold's and what Windows gives for them.
void device_size_contracts() {
    std::vector<std::byte> head(20), os2(78), vdmx;
    const auto word = [](std::vector<std::byte>& out, const std::size_t at, const int value) {
        out[at] = static_cast<std::byte>(static_cast<unsigned>(value) >> 8U & 255U);
        out[at + 1U] = static_cast<std::byte>(static_cast<unsigned>(value) & 255U);
    };
    word(head, 18, 2048);
    word(os2, 2, 980); word(os2, 74, 1854); word(os2, 76, 434);
    // Two ratios, wide pixels first; the second one's group holds the rows. The rows below size 31 are made up, not
    // Arial's: two sizes share a cell of 24, two one of 27 and three one of 30.
    constexpr std::array<std::array<int, 3>, 14> rows{{{19, 18, -4}, {20, 19, -5}, {21, 19, -5}, {22, 20, -5}, {23, 21, -6}, {24, 21, -6},
        {25, 24, -6}, {26, 24, -6}, {27, 24, -6}, {31, 29, -7}, {44, 40, -11}, {51, 48, -12}, {57, 53, -13}, {58, 54, -13}}};
    vdmx.resize(18U + 4U + rows.size() * 6U);
    word(vdmx, 4, 2);
    word(vdmx, 6, 0x0102); word(vdmx, 8, 0x0101); // 2:1
    word(vdmx, 10, 0x0101); word(vdmx, 12, 0x0101); // 1:1
    word(vdmx, 14, 0); word(vdmx, 16, 18);
    word(vdmx, 18, static_cast<int>(rows.size()));
    for (std::size_t row = 0; row < rows.size(); ++row)
        for (std::size_t part = 0; part < 3U; ++part) word(vdmx, 22U + row * 6U + part * 2U, rows[row][part]);
    const auto file = [&](const bool with_rows) {
        std::vector<std::byte> out(12U + 3U * 16U);
        word(out, 4, with_rows ? 3 : 2);
        std::size_t record = 12;
        const auto add = [&](const int high, const int low, const std::vector<std::byte>& table) {
            word(out, record, high); word(out, record + 2U, low);
            word(out, record + 10U, static_cast<int>(out.size())); word(out, record + 14U, static_cast<int>(table.size()));
            out.insert(out.end(), table.begin(), table.end());
            record += 16U;
        };
        add(0x6865, 0x6164, head); add(0x4F53, 0x2F32, os2);
        if (with_rows) add(0x5644, 0x4D58, vdmx);
        return out;
    };
    const auto arial = file(true);
    const auto plain = fonts::device_size(arial, 66);
    expect(plain && plain->pixels == 57 && plain->across == 57.0 && plain->cell.ascent == 53 && plain->cell.descent == 13,
           "a line cell of 66 pixels holds the 57 pixel size, not the 59 of the plain proportion");
    // Line height and size: the first of the sizes whose cell is exactly that high. One size alone, or a height without an exact
    // cell, still takes the largest that is not higher.
    constexpr std::array<std::array<int, 2>, 11> picks{{{24, 20}, {30, 25}, {27, 23}, {22, 19}, {25, 22}, {26, 22}, {28, 24}, {31, 27}, {36, 31},
        {51, 44}, {66, 57}}};
    for (const auto& [height, pixels] : picks) {
        const auto size = fonts::device_size(arial, height);
        expect(size && size->pixels == pixels, "the first size with an exact cell wins, else the largest one below");
    }
    const auto body = fonts::device_size(arial, 52);
    expect(body && body->pixels == 44 && body->cell.ascent + body->cell.descent == 51 && body->average == 21,
           "a cell that no size fills takes the next lower one");
    const auto stretched = fonts::device_size(arial, 36, 21);
    expect(stretched && stretched->pixels == 31 && std::abs(stretched->across - 42.22) < 0.01 && stretched->average == 20,
           "an asked letter width widens the letters and leaves their height");
    const auto tall = fonts::device_size(arial, 200), rowless = fonts::device_size(file(false), 66);
    expect(tall && tall->pixels == 179 && rowless && rowless->pixels == 59, "without a row the size is the plain proportion");
    expect(!fonts::device_size(arial, 0) && !fonts::device_size(std::span(arial).first(100), 66),
           "no height and a damaged file have no size");
}

} // namespace

void font_contracts() {
    device_width_contracts();
    device_size_contracts();
    sfnt_contracts();
    cache_contracts();
    system_face_contracts();
    fallback_contracts();
    command_label_cell_contracts();
    retail_text_pass_contracts();
    extraction_contracts();
}
