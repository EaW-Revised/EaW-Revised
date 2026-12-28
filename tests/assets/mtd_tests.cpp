#include <system_error>
#include <utility>
#include <string_view>
#include "../support/check.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/assets/assets.hpp"
#include "eawr/core/prepared_content.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace {
eawr::testing::Checker local_checker;
int& failures = local_checker.failures;
void expect(const bool condition, const char* message) {
    local_checker.check(condition, message, std::cerr);
}
void u8(std::vector<std::byte>& bytes, const std::uint8_t value) {
    bytes.push_back(static_cast<std::byte>(value));
}
void u16(std::vector<std::byte>& bytes, const std::uint16_t value) {
    u8(bytes, static_cast<std::uint8_t>(value & 0xffU));
    u8(bytes, static_cast<std::uint8_t>((value >> 8U) & 0xffU));
}
void u32(std::vector<std::byte>& bytes, const std::uint32_t value) {
    for (unsigned shift = 0U; shift < 32U; shift += 8U) {
        u8(bytes, static_cast<std::uint8_t>((value >> shift) & 0xffU));
    }
}
void entry(std::vector<std::byte>& bytes, const std::string& name,
           const std::uint32_t x, const std::uint32_t y,
           const std::uint32_t width, const std::uint32_t height,
           const bool alpha) {
    for (const char character : name) u8(bytes, static_cast<std::uint8_t>(character));
    for (std::size_t index = name.size(); index < 64U; ++index) u8(bytes, 0U);
    u32(bytes, x); u32(bytes, y); u32(bytes, width); u32(bytes, height);
    u8(bytes, alpha ? 1U : 0U);
}
std::vector<std::byte> fixture() {
    std::vector<std::byte> bytes;
    u32(bytes, 2U);
    entry(bytes, "I_ALPHA.TGA", 1U, 2U, 16U, 8U, true);
    entry(bytes, "I_OPAQUE.TGA", 32U, 4U, 12U, 6U, false);
    return bytes;
}
std::vector<std::byte> duplicate_fixture() {
    std::vector<std::byte> bytes;
    u32(bytes, 2U);
    entry(bytes, "I_SHARED.TGA", 1U, 2U, 3U, 4U, true);
    entry(bytes, "i_shared.tga", 5U, 6U, 7U, 8U, false);
    return bytes;
}
std::vector<std::byte> one_entry_fixture(const std::string& name,
                                         const std::uint32_t x,
                                         const std::uint32_t y,
                                         const std::uint32_t width,
                                         const std::uint32_t height,
                                         const bool alpha = true) {
    std::vector<std::byte> bytes;
    u32(bytes, 1U);
    entry(bytes, name, x, y, width, height, alpha);
    return bytes;
}
std::vector<std::byte> tga_fixture(const std::uint16_t width,
                                   const std::uint16_t height) {
    std::vector<std::byte> bytes;
    u8(bytes, 0U); u8(bytes, 0U); u8(bytes, 2U);
    for (int index = 0; index < 5; ++index) u8(bytes, 0U);
    for (int index = 0; index < 4; ++index) u8(bytes, 0U);
    u16(bytes, width); u16(bytes, height); u8(bytes, 24U); u8(bytes, 0x20U);
    bytes.resize(18U + static_cast<std::size_t>(width) * height * 3U, std::byte{0});
    return bytes;
}
std::vector<std::byte> dds_fixture() {
    std::vector<std::byte> bytes;
    u32(bytes, 0x20534444U); u32(bytes, 124U); u32(bytes, 0x100fU);
    u32(bytes, 1U); u32(bytes, 1U); u32(bytes, 4U); u32(bytes, 0U); u32(bytes, 1U);
    for (int index = 0; index < 11; ++index) u32(bytes, 0U);
    u32(bytes, 32U); u32(bytes, 0x41U); u32(bytes, 0U); u32(bytes, 32U);
    u32(bytes, 0x00ff0000U); u32(bytes, 0x0000ff00U);
    u32(bytes, 0x000000ffU); u32(bytes, 0xff000000U);
    u32(bytes, 0x1000U);
    for (int index = 0; index < 4; ++index) u32(bytes, 0U);
    u8(bytes, 3U); u8(bytes, 2U); u8(bytes, 1U); u8(bytes, 4U);
    return bytes;
}
void write_bytes(const std::filesystem::path& path,
                 const std::span<const std::byte> bytes) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary);
    output.write(reinterpret_cast<const char*>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
}
std::vector<std::byte> read_bytes(const std::filesystem::path& path) {
    const auto size = std::filesystem::file_size(path);
    std::vector<std::byte> bytes(static_cast<std::size_t>(size));
    std::ifstream input(path, std::ios::binary);
    input.read(reinterpret_cast<char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
    if (!input) return {};
    return bytes;
}
struct TempTree final {
    std::filesystem::path root;
    TempTree() {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        root = std::filesystem::temp_directory_path() /
            ("eawr-mtd-" + std::to_string(stamp));
        std::filesystem::create_directories(root);
    }
    ~TempTree() {
        std::error_code ignored;
        std::filesystem::remove_all(root, ignored);
    }
};
eawr::assets::Source source(const std::string& path, const std::size_t size) {
    return {path, "synthetic", "test", eawr::vfs::AssetOrigin::loose, size};
}

// SMP-15 and SMP-16: a submod's own icons go before the sheet.
void loose_icon_contracts() {
    using namespace eawr::assets;
    TempTree tree;
    const auto strong = tree.root / "strong", weak = tree.root / "weak", mod = tree.root / "mod";
    write_bytes(mod / "Art" / "Textures" / "Sheet.MTD", fixture()); // I_ALPHA 16x8, I_OPAQUE 12x6
    write_bytes(mod / "Art" / "Textures" / "Sheet.TGA", tga_fixture(64U, 16U));
    const auto strong_icons = strong / "EAWR" / "Icons", weak_icons = weak / "EAWR" / "Icons";
    const std::array broken{std::byte{'n'}, std::byte{'o'}, std::byte{'p'}, std::byte{'e'}};
    write_bytes(strong_icons / "I_Alpha.tga", tga_fixture(16U, 8U));
    write_bytes(strong_icons / "I_SAME.tga", broken);
    write_bytes(weak_icons / "I_SAME.tga", tga_fixture(3U, 5U));
    write_bytes(strong_icons / "I_NEW.dds", dds_fixture());
    write_bytes(strong_icons / "I_OPAQUE.png", broken);
    write_bytes(strong_icons / "I_TWICE.tga", tga_fixture(2U, 2U));
    write_bytes(strong_icons / "I_TWICE.dds", dds_fixture());
    write_bytes(strong_icons / "notes.txt", broken);
    write_bytes(weak_icons / "I_ALPHA.TGA", tga_fixture(4U, 4U));
    write_bytes(weak_icons / "I_NEW.png", broken);
    write_bytes(weak_icons / "I_WEAK.tga", tga_fixture(3U, 5U));
    const std::array mounts{eawr::vfs::MountSpec{"strong", strong, "data", {}}, eawr::vfs::MountSpec{"weak", weak, "data", {}},
                            eawr::vfs::MountSpec{"mod", mod, "data", {}}};
    auto mounted = eawr::vfs::Vfs::mount(mounts);
    expect(bool(mounted), "the icon fixture mounts");
    if (!mounted) return;
    const auto files = std::make_shared<const eawr::vfs::Vfs>(std::move(mounted.value()));
    const auto atlas = load_mega_texture_atlas(*files, "data/art/textures/sheet.mtd");
    expect(bool(atlas), "a sheet with loose icons beside it loads and binds");
    if (!atlas) return;
    const auto& sheet = atlas.value().directory;
    const auto* own = sheet.loose_icon("I_ALPHA.TGA");
    expect(own && own->path == "data/eawr/icons/i_alpha.tga" && own->layer_id == "strong" && own->width == 16U && own->height == 8U,
           "the icon of the stronger submod replaces the one of the sheet and of a weaker submod");
    expect(sheet.loose_icon("i_alpha") == own && sheet.loose_icon("i_alpha.dds") == own, "case and extension do not count");
    expect(sheet.loose_icon("i_new.tga") && sheet.loose_icon("i_weak.tga"), "new names add icons from every submod");
    expect(!sheet.loose_icon("i_opaque.tga") && sheet.find("i_opaque.tga"), "an unreadable image leaves the icon of the sheet");
    const auto* same = sheet.loose_icon("i_same.tga");
    expect(same && same->layer_id == "weak", "an unreadable icon leaves the weaker submod's icon of the same file name");
    const auto* twice = sheet.loose_icon("i_twice.tga");
    expect(twice && twice->path.ends_with(".tga"), "two images with one name: .tga goes before .dds");
    expect(sheet.entries.size() == 2U, "the sheet itself is unchanged");
    const auto noted = [&](const std::string_view text) {
        for (const auto& note : sheet.loose->notes) if (note.find(text) != std::string::npos) return true;
        return false;
    };
    expect(sheet.loose->notes.size() == 6U && noted("i_same.tga: cannot be read"),
           "the damaged copy is reported once and the selected copy is not reported as unused");
    expect(noted("i_opaque.png: cannot be read") && noted("notes.txt: not an icon") && noted("i_twice.dds (strong) is not used")
               && noted("i_alpha.tga (weak) is not used") && noted("i_new.png (weak) is not used"),
           "every skipped or replaced file is reported");
    expect(loose_icon_size_notes(sheet).empty(), "an icon of the same size is fine");
    expect(loose_icons(*files) == sheet.loose, "the icons are read once per mount");

    // A match agrees on the files it reads. Icons are not part of that, before and after it is closed.
    auto view = eawr::vfs::Vfs::preparation_view(files, {});
    expect(bool(view), "a preparation view opens");
    if (view) {
        const auto before = load_mega_texture(view.value(), "data/art/textures/sheet.mtd");
        const auto agreed = view.value().seal_content();
        expect(before && before.value().loose_icon("i_alpha.tga") && agreed && agreed.value().size() == 1U,
               "only the sheet enters the agreement");
        const auto after = load_mega_texture(view.value(), "data/art/textures/sheet.mtd");
        expect(after && after.value().loose_icon("i_alpha.tga")
                   && load_texture(view.value().display_files(), "data/eawr/icons/i_alpha.tga"),
               "the closed view still shows the icons");
        if (same) {
            const auto image = same->load(view.value());
            expect(image && image.value().source.layer_id == "weak" && image.value().width == 3U && image.value().height == 5U,
                   "drawing after seal reads the selected weaker image even when a stronger file has the same path");
        }
    }

    write_bytes(weak_icons / "I_OPAQUE.tga", tga_fixture(6U, 6U));
    auto again = eawr::vfs::Vfs::mount(mounts);
    const auto sized = again ? load_mega_texture(again.value(), "data/art/textures/sheet.mtd")
                             : eawr::core::Result<MegaTexture>::failure(again.error());
    const auto notes = sized ? loose_icon_size_notes(sized.value()) : std::vector<std::string>{};
    expect(notes.size() == 1U && notes.front().find("is 6x6, the icon it replaces is 12x6") != std::string::npos,
           "a different size is reported, and a weaker submod's icon stands in for an unreadable one");
    expect(!load_mega_texture(fixture(), source("data/art/textures/sheet.mtd", fixture().size())).value().loose_icon("i_alpha"),
           "a directory from bytes has no loose icons");
}
} // namespace

int main(const int argc, char** argv) {
    using namespace eawr::assets;
    if (argc == 6 && std::string_view(argv[1]) == "--inspect-loose-atlas") {
        const auto mtd_bytes = read_bytes(argv[2]);
        const auto page_bytes = read_bytes(argv[3]);
        auto directory = load_mega_texture(
            mtd_bytes, source(argv[4], mtd_bytes.size()));
        auto page = load_texture(page_bytes, source(argv[5], page_bytes.size()));
        if (!directory || !page) {
            const auto& error = directory ? page.error() : directory.error();
            std::cerr << eawr::core::format_diagnostic(error) << '\n';
            return 2;
        }
        auto bound = bind_mega_texture(
            std::move(directory.value()), std::move(page.value()));
        if (!bound) {
            std::cerr << eawr::core::format_diagnostic(bound.error()) << '\n';
            return 2;
        }
        std::cout << "entries=" << bound.value().directory.entries.size()
                  << " page=" << bound.value().page.width << 'x'
                  << bound.value().page.height << '\n';
        return 0;
    }
    const auto bytes = fixture();
    auto atlas = load_mega_texture(bytes, source("data/art/textures/test.mtd", bytes.size()));
    expect(bool(atlas), "two-entry synthetic MTD loads");
    if (atlas) {
        expect(atlas.value().backing_page_stem == "data/art/textures/test",
               "backing page stem is derived from the MTD path");
        expect(atlas.value().entries.size() == 2U, "both entries are returned");
        expect(atlas.value().entries[0].name == "I_ALPHA.TGA", "entry name is retained");
        expect(atlas.value().entries[0].rectangle == AtlasRectangle{1U, 2U, 16U, 8U},
               "entry rectangle is retained");
        expect(atlas.value().entries[0].has_alpha, "alpha-on record is retained");
        expect(!atlas.value().entries[1].has_alpha, "alpha-off record is retained");
        expect(!atlas.value().entries[0].flip_x && !atlas.value().entries[0].flip_y,
               "top-left MTD coordinates require no derived entry flip");
        expect(atlas.value().find("i_alpha.tga") == &atlas.value().entries[0],
               "name lookup is ASCII case-insensitive");
        expect(atlas.value().find("I_MISSING.TGA") == nullptr,
               "missing name lookup returns null");
    }

    auto truncated = bytes;
    truncated.pop_back();
    auto short_result = load_mega_texture(
        truncated, source("short.mtd", truncated.size()));
    expect(!short_result && short_result.error().code == diagnostic_codes::truncated,
           "truncated entry table is rejected");

    auto trailing = bytes;
    trailing.push_back(std::byte{0});
    auto trailing_result = load_mega_texture(
        trailing, source("trailing.mtd", trailing.size()));
    expect(!trailing_result && trailing_result.error().code == diagnostic_codes::bounds,
           "unexplained trailing bytes are rejected");

    auto malformed_alpha = bytes;
    malformed_alpha[4U + 80U] = std::byte{2};
    auto alpha_result = load_mega_texture(
        malformed_alpha, source("alpha.mtd", malformed_alpha.size()));
    expect(!alpha_result && alpha_result.error().code == diagnostic_codes::mega_texture_entry,
           "non-boolean alpha field is rejected");

    auto unterminated = bytes;
    for (std::size_t index = 4U; index < 68U; ++index) unterminated[index] = std::byte{'A'};
    auto name_result = load_mega_texture(
        unterminated, source("name.mtd", unterminated.size()));
    expect(!name_result && name_result.error().code == diagnostic_codes::mega_texture_entry,
           "unterminated name is rejected");

    auto bad_source = load_mega_texture(bytes, source("test.bin", bytes.size()));
    expect(!bad_source && bad_source.error().code == diagnostic_codes::mega_texture_header,
           "non-MTD provenance path is rejected");

    const auto duplicates = duplicate_fixture();
    auto duplicate_atlas = load_mega_texture(
        duplicates, source("duplicates.mtd", duplicates.size()));
    expect(duplicate_atlas &&
               duplicate_atlas.value().find("I_SHARED.TGA") ==
                   &duplicate_atlas.value().entries[1],
           "final case-insensitive duplicate wins lookup");

    MegaTexture caller_directory;
    caller_directory.source = source("caller.mtd", 0U);
    caller_directory.backing_page_stem = "caller";
    caller_directory.entries.push_back(MegaTextureEntry{
        "I_OVERFLOW.TGA",
        AtlasRectangle{std::numeric_limits<std::uint32_t>::max(), 0U, 2U, 1U},
        true, false, false});
    Texture caller_page;
    caller_page.source = source("caller.tga", 0U);
    caller_page.width = 64U;
    caller_page.height = 64U;
    auto caller_bounds = bind_mega_texture(
        std::move(caller_directory), std::move(caller_page));
    expect(!caller_bounds &&
               caller_bounds.error().code == diagnostic_codes::mega_texture_rectangle,
           "caller-constructed rectangle overflow is rejected without addition");

    TempTree tree;
    const auto texture_root = tree.root / "Art" / "Textures";
    write_bytes(texture_root / "TgaAtlas.MTD", bytes);
    write_bytes(texture_root / "TgaAtlas.TGA", tga_fixture(64U, 16U));
    const auto tiny = one_entry_fixture("I_TINY.TGA", 0U, 0U, 1U, 1U, false);
    write_bytes(texture_root / "DdsAtlas.MTD", tiny);
    write_bytes(texture_root / "DdsAtlas.DDS", dds_fixture());
    write_bytes(texture_root / "Missing.MTD", tiny);
    write_bytes(texture_root / "Bad.MTD", tiny);
    const std::array bad_texture{std::byte{'n'}, std::byte{'o'}, std::byte{'p'}, std::byte{'e'}};
    write_bytes(texture_root / "Bad.TGA", bad_texture);
    const auto outside = one_entry_fixture("I_OUTSIDE.TGA", 63U, 15U, 2U, 2U);
    write_bytes(texture_root / "Outside.MTD", outside);
    write_bytes(texture_root / "Outside.TGA", tga_fixture(64U, 16U));
    write_bytes(texture_root / "Both.MTD", tiny);
    write_bytes(texture_root / "Both.TGA", tga_fixture(1U, 1U));
    write_bytes(texture_root / "Both.DDS", dds_fixture());

    const std::array mounts{eawr::vfs::MountSpec{"fixture", tree.root, "data", {}}};
    auto mounted = eawr::vfs::Vfs::mount(mounts);
    expect(bool(mounted), "synthetic atlas VFS mounts");
    if (mounted) {
        auto tga = load_mega_texture_atlas(
            mounted.value(), "data/art/textures/tgaatlas.mtd");
        expect(bool(tga), "automatic atlas resolution loads an actual TGA page");
        if (tga) {
            expect(tga.value().page.width == 64U && tga.value().page.height == 16U,
                   "decoded TGA dimensions are retained");
            expect(tga.value().directory.entries[0].has_alpha &&
                       !tga.value().directory.entries[1].has_alpha,
                   "bound atlas retains per-entry alpha metadata");
            expect(tga.value().directory.source.logical_path ==
                       "data/art/textures/tgaatlas.mtd" &&
                       tga.value().page.source.logical_path ==
                       "data/art/textures/tgaatlas.tga",
                   "bound atlas retains independent MTD and page logical paths");
            expect(tga.value().directory.source.layer_id == "fixture" &&
                       tga.value().page.source.layer_id == "fixture" &&
                       tga.value().directory.source.origin == eawr::vfs::AssetOrigin::loose &&
                       tga.value().page.source.origin == eawr::vfs::AssetOrigin::loose,
                   "bound atlas retains VFS layer and origin provenance");
            expect(!tga.value().directory.source.source_id.empty() &&
                       !tga.value().page.source.source_id.empty() &&
                       tga.value().directory.source.source_id !=
                           tga.value().page.source.source_id &&
                       tga.value().directory.source.stored_size == bytes.size() &&
                       tga.value().page.source.stored_size == tga_fixture(64U, 16U).size(),
                   "bound atlas retains VFS source identifiers and stored sizes");
        }

        auto dds = load_mega_texture_atlas(
            mounted.value(), "data/art/textures/ddsatlas.mtd");
        expect(dds && dds.value().page.format == PixelFormat::bgra8,
               "automatic atlas resolution continues to support DDS pages");

        auto missing = load_mega_texture_atlas(
            mounted.value(), "data/art/textures/missing.mtd");
        expect(!missing && missing.error().code == diagnostic_codes::mega_texture_page,
               "missing sibling page has a stable atlas-page diagnostic");

        auto bad = load_mega_texture_atlas(
            mounted.value(), "data/art/textures/bad.mtd");
        expect(!bad && bad.error().code == diagnostic_codes::texture_format,
               "invalid sibling texture retains the texture-loader diagnostic");

        auto out_of_page = load_mega_texture_atlas(
            mounted.value(), "data/art/textures/outside.mtd");
        expect(!out_of_page &&
                   out_of_page.error().code == diagnostic_codes::mega_texture_rectangle &&
                   out_of_page.error().message.find("I_OUTSIDE.TGA") != std::string::npos &&
                   out_of_page.error().message.find("64x16") != std::string::npos,
               "out-of-page rectangle has a stable, dimensioned diagnostic");

        auto ambiguous = load_mega_texture_atlas(
            mounted.value(), "data/art/textures/both.mtd");
        expect(!ambiguous && ambiguous.error().code == diagnostic_codes::mega_texture_page,
               "automatic lookup rejects ambiguous DDS/TGA siblings");
        auto explicit_page = load_mega_texture_atlas(
            mounted.value(), "data/art/textures/both.mtd",
            "data/art/textures/both.tga");
        expect(explicit_page && explicit_page.value().page.format == PixelFormat::rgba8,
               "explicit page path resolves an otherwise ambiguous atlas");

        // The split load (#8579): read, decode the page, bind. It must give what load_mega_texture_atlas gives, with
        // the same diagnostics for a missing, corrupt, ambiguous or out-of-page atlas.
        for (const char* path : {"data/art/textures/tgaatlas.mtd", "data/art/textures/ddsatlas.mtd"}) {
            auto whole = load_mega_texture_atlas(mounted.value(), path);
            auto stored = read_mega_texture_atlas(mounted.value(), path);
            expect(bool(whole) && bool(stored), "the whole and the split load both read the atlas");
            if (!whole || !stored) continue;
            expect(!stored.value().page_bytes.empty() &&
                       stored.value().page_bytes.size() == stored.value().page_source.stored_size &&
                       stored.value().page_source.logical_path == whole.value().page.source.logical_path,
                   "the split read keeps the page file's bytes and provenance");
            auto page = decode_page(stored.value());
            expect(bool(page), "the stored page decodes");
            if (!page) continue;
            auto bound = bind_mega_texture(std::move(stored.value().directory), page.value());
            expect(bool(bound), "the split atlas binds");
            if (!bound) continue;
            const auto& split = bound.value();
            const auto& direct = whole.value();
            expect(split.page.width == direct.page.width && split.page.height == direct.page.height &&
                       split.page.format == direct.page.format && split.page.mips.size() == direct.page.mips.size() &&
                       split.page.mips.front().bytes == direct.page.mips.front().bytes,
                   "the split page equals the whole load's page, pixel for pixel");
            expect(split.directory.entries.size() == direct.directory.entries.size() &&
                       split.directory.source.logical_path == direct.directory.source.logical_path,
                   "the split directory equals the whole load's directory");
            for (std::size_t index = 0; index < split.directory.entries.size(); ++index) {
                const auto& left = split.directory.entries[index];
                const auto& right = direct.directory.entries[index];
                expect(left.name == right.name && left.rectangle.x == right.rectangle.x &&
                           left.rectangle.y == right.rectangle.y && left.rectangle.width == right.rectangle.width &&
                           left.rectangle.height == right.rectangle.height && left.has_alpha == right.has_alpha,
                       "the split entries equal the whole load's entries");
            }
        }
        {
            auto missing_split = read_mega_texture_atlas(mounted.value(), "data/art/textures/missing.mtd");
            expect(!missing_split && missing_split.error().code == diagnostic_codes::mega_texture_page,
                   "the split read of a missing page has the same diagnostic");
            auto ambiguous_split = read_mega_texture_atlas(mounted.value(), "data/art/textures/both.mtd");
            expect(!ambiguous_split && ambiguous_split.error().code == diagnostic_codes::mega_texture_page,
                   "the split read of an ambiguous page has the same diagnostic");
            auto corrupt = read_mega_texture_atlas(mounted.value(), "data/art/textures/bad.mtd");
            expect(bool(corrupt), "a corrupt page is read as stored bytes");
            if (corrupt) {
                auto decoded = decode_page(corrupt.value());
                expect(!decoded && decoded.error().code == diagnostic_codes::texture_format,
                       "a corrupt page fails in decode_page with the texture-loader diagnostic");
            }
            auto outside_split = read_mega_texture_atlas(mounted.value(), "data/art/textures/outside.mtd");
            expect(bool(outside_split), "an out-of-page atlas reads");
            if (outside_split) {
                auto page = decode_page(outside_split.value());
                expect(bool(page), "its page decodes");
                if (page) {
                    auto bound = bind_mega_texture(std::move(outside_split.value().directory), page.value());
                    expect(!bound && bound.error().code == diagnostic_codes::mega_texture_rectangle,
                           "binding an out-of-page rectangle fails with the same diagnostic");
                }
            }
        }
    }

    loose_icon_contracts();
    if (failures == 0) std::cout << "MTD tests passed\n";
    return failures == 0 ? 0 : 1;
}
