#include "particle_texture_load.hpp"

#include "bc3_fixture.hpp"
#include "eawr/assets/texture_chain.hpp"
#include "eawr/vfs/vfs.hpp"
#include "particle_texture.hpp"
#include "texture_mip_tail.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// MT-03 (docs/behaviour/texture-mip-upload.md): a particle colour or bump normal texture that stops above 1x1 arrives on the GPU with a full chain. The upload
// bytes below are what GodotParticleBackend::acquire_texture hands to Image::create_from_data, so a one-level upload
// (the build before this change) fails the first case.
namespace {

namespace fs = std::filesystem;
using eawr::presentation::godot_backend::load_authored_particle_texture;
using eawr::presentation::godot_backend::load_particle_texture;
using eawr::presentation::godot_backend::detail::prepare_particle_texture;
using eawr::presentation::godot_backend::detail::texture_mip_tail_bytes;

int failures = 0;

void expect(const bool condition, const std::string_view message) {
    if (condition) return;
    ++failures;
    std::cerr << "FAIL: " << message << '\n';
}

struct Tree final {
    fs::path root;
    Tree() {
        root = fs::temp_directory_path()
            / ("eawr_particle_chain_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(root / "art" / "textures");
    }
    ~Tree() {
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }
    Tree(const Tree&) = delete;
    Tree& operator=(const Tree&) = delete;
    void write(const std::string& name, const std::vector<char>& bytes) const {
        std::ofstream file(root / "art" / "textures" / name, std::ios::binary);
        file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
};

std::uint64_t full_chain_bytes(const eawr::assets::Texture& texture) {
    std::uint64_t total = 0;
    for (std::uint32_t edge = texture.width; ; edge /= 2) {
        const std::uint64_t blocks = (std::max(edge, 1U) + 3U) / 4U;
        total += blocks * blocks * 16U;
        if (edge <= 1U) break;
    }
    return total;
}

void particle_textures_reach_the_upload_with_a_full_chain() {
    constexpr std::uint32_t side = 256;
    const auto single = eawr::testing::single_level_bc3(side);
    auto partial = single;
    {
        auto grown = single;
        eawr::assets::extend_mip_chain(grown, eawr::assets::ChainKind::colour);
        partial.mips.assign(grown.mips.begin(), grown.mips.begin() + 3);
    }
    const auto complete = [&] {
        auto grown = single;
        eawr::assets::extend_mip_chain(grown, eawr::assets::ChainKind::colour);
        return grown;
    }();
    Tree tree;
    tree.write("spark_single.dds", eawr::testing::dds_bc3_bytes(single));
    tree.write("spark_partial.dds", eawr::testing::dds_bc3_bytes(partial));
    tree.write("spark_full.dds", eawr::testing::dds_bc3_bytes(complete));
    const std::array mounts{eawr::vfs::MountSpec{"base", tree.root, "data", {}}};
    auto mounted = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(mounted), "the fixture mounts");
    if (!mounted) return;
    const auto vfs = std::move(mounted).value();

    const auto raw = eawr::assets::load_texture(vfs, "data/art/textures/spark_single.dds");
    expect(raw && raw.value().mips.size() == 1, "the fixture file is single-level on disk");

    // Single level: all nine levels, the authored top level untouched, nothing left for the renderer's tail fill.
    const auto loaded = load_particle_texture(vfs, "data/art/textures/spark_single.dds");
    expect(loaded && loaded.value().mips.size() == 9, "a single-level particle texture loads with all nine levels");
    if (loaded && loaded.value().mips.size() == 9) {
        const auto& texture = loaded.value();
        expect(texture.mips[0].bytes == single.mips[0].bytes, "its top level is the file's, byte for byte");
        expect(texture.mips.back().width == 1 && texture.mips.back().height == 1, "the chain ends at 1 x 1");
        expect(texture.mips[1].bytes == complete.mips[1].bytes, "the levels are the plain box chain (colour kind)");
        expect(texture_mip_tail_bytes(texture) == 0, "the renderer has no tail left to fill in");
        const auto upload = prepare_particle_texture(texture);
        expect(upload && upload.bytes.size() == full_chain_bytes(texture),
            "the bytes handed to the GPU hold the full chain, not one level");
    }

    // Partial chain: completed with real box levels, authored levels unchanged.
    const auto grown = load_particle_texture(vfs, "data/art/textures/spark_partial.dds");
    expect(grown && grown.value().mips.size() == 9, "a partial particle texture is completed to 1 x 1");
    if (grown && grown.value().mips.size() == 9) {
        for (std::size_t level = 0; level < 3; ++level)
            expect(grown.value().mips[level].bytes == partial.mips[level].bytes, "authored levels stay byte for byte");
        expect(texture_mip_tail_bytes(grown.value()) == 0, "no replicated tail remains");
    }

    // A texture that already has its chain is returned exactly as decoded (stock particle textures).
    const auto stock = load_particle_texture(vfs, "data/art/textures/spark_full.dds");
    const auto stock_plain = eawr::assets::load_texture(vfs, "data/art/textures/spark_full.dds");
    expect(stock && stock_plain && stock.value().mips.size() == stock_plain.value().mips.size(), "a full chain keeps its level count");
    if (stock && stock_plain && stock.value().mips.size() == stock_plain.value().mips.size()) {
        bool same = true;
        for (std::size_t level = 0; level < stock.value().mips.size(); ++level)
            same = same && stock.value().mips[level].bytes == stock_plain.value().mips[level].bytes;
        expect(same, "a texture with a full chain is byte-identical to the plain load");
        const auto a = prepare_particle_texture(stock.value());
        const auto b = prepare_particle_texture(stock_plain.value());
        expect(a && b && a.bytes == b.bytes, "and so is its upload");
    }

    expect(!load_particle_texture(vfs, "data/art/textures/missing.dds"), "a missing file still fails as before");
}

} // namespace

// 8308: a bottom-origin uncompressed TGA reaches the mesh upload top row first; a top-origin one and block-compressed data stay as authored.
std::vector<std::byte> tga_2x2(const std::uint8_t descriptor) {
    std::vector<std::byte> bytes(18, std::byte{0});
    bytes[2] = std::byte{2};
    bytes[12] = std::byte{2};
    bytes[14] = std::byte{2};
    bytes[16] = std::byte{32};
    bytes[17] = std::byte{descriptor};
    // Stored rows first to last: row A = blue, red; row B = green, white (BGRA).
    const std::uint8_t pixels[16] = {255, 0, 0, 255, 0, 0, 255, 255, 0, 255, 0, 255, 255, 255, 255, 255};
    for (const std::uint8_t value : pixels) bytes.push_back(std::byte{value});
    return bytes;
}

// #1482 (ANR-01, RGC-122, RGC-123): the authored name picks one file by the shared rule; a file that is found but does not
// decode stays a failure and never becomes the sibling's picture.
void authored_particle_names_pick_one_file() {
    const auto dds = eawr::testing::single_level_bc3(4);
    const auto write_tga = [](const Tree& tree, const std::string& name) {
        const auto bytes = tga_2x2(0x28);
        std::vector<char> raw(bytes.size());
        std::transform(bytes.begin(), bytes.end(), raw.begin(), [](const std::byte b) { return std::to_integer<char>(b); });
        tree.write(name, raw);
    };
    Tree tree;
    tree.write("both.dds", eawr::testing::dds_bc3_bytes(dds));
    write_tga(tree, "both.tga");
    tree.write("only.dds", eawr::testing::dds_bc3_bytes(dds));
    tree.write("source.dds", eawr::testing::dds_bc3_bytes(dds));
    tree.write("broken.tga", {'n', 'o', 't', ' ', 'a', ' ', 't', 'g', 'a'});
    tree.write("broken.dds", eawr::testing::dds_bc3_bytes(dds));
    const std::array mounts{eawr::vfs::MountSpec{"base", tree.root, "data", {}}};
    auto mounted = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(mounted), "the authored-name fixture mounts");
    if (!mounted) return;
    const auto& vfs = mounted.value();
    const auto width = [&](const std::string_view name) {
        const auto loaded = load_authored_particle_texture(vfs, name, "test");
        return loaded ? loaded->width : 0U;
    };
    expect(width("both.tga") == 2U && width("both.dds") == 4U, "with both files present the authored one is loaded");
    expect(width("Only.TGA") == 4U, "a missing .tga finds its .dds");
    expect(width("source.jpg") == 4U, "a source-art suffix takes the dot-token .dds retry");
    expect(width("broken.tga") == 0U, "RGC-123: a found file that does not decode is not replaced by its .dds sibling");
    expect(width("absent.tga") == 0U, "a missing name loads nothing");
}

void bottom_origin_tga_uploads_top_row_first() {
    using namespace eawr::presentation::godot_backend::detail;
    for (const std::uint8_t descriptor : {std::uint8_t{8}, std::uint8_t{0x28}}) {
        auto loaded = eawr::assets::load_texture(tga_2x2(descriptor), eawr::assets::Source{});
        expect(static_cast<bool>(loaded), "the 2x2 TGA decodes");
        if (!loaded) return;
        const eawr::assets::Texture& texture = loaded.value();
        const bool bottom = descriptor == 8;
        expect(texture_needs_row_flip(texture) == bottom, "only a bottom-origin TGA needs the row flip");
        std::vector<std::byte> upload(texture.mips[0].bytes.size());
        if (texture_needs_row_flip(texture)) copy_mip_rows_top_first(texture.mips[0], upload.data());
        else upload = texture.mips[0].bytes;
        // Row 0 of the upload buffer is the first stored row when top-origin (blue) and the last stored row when bottom-origin (green).
        // Row 1 is the other one. The loader converts the input BGRA pixels to RGBA.
        const auto at = [&](const std::size_t index) { return std::to_integer<int>(upload[index]); };
        const std::size_t row1 = texture.mips[0].row_pitch;
        expect(at(0) == 0 && at(1) == (bottom ? 255 : 0) && at(2) == (bottom ? 0 : 255),
            bottom ? "bottom-origin: the last stored row (green) becomes the top row" : "top-origin: the first stored row (blue) stays on top");
        expect(at(row1) == 0 && at(row1 + 1) == (bottom ? 0 : 255) && at(row1 + 2) == (bottom ? 255 : 0),
            "row 1 is the other stored row");
    }
    eawr::assets::Texture block;
    block.format = eawr::assets::PixelFormat::bc1;
    block.source_origin = eawr::assets::ImageOrigin::bottom_left;
    expect(!texture_needs_row_flip(block), "block-compressed data is never flipped");
}

// A 24- or 32-bit DDS (and a BMP) stores blue first; the mesh upload hands Godot red first. Alpha and every other format stay.
void blue_first_texels_upload_red_first() {
    using namespace eawr::presentation::godot_backend::detail;
    using eawr::assets::PixelFormat;
    const auto swapped = [](const PixelFormat format, std::vector<int> values) {
        std::vector<std::byte> bytes;
        for (const int value : values) bytes.push_back(static_cast<std::byte>(value));
        swap_to_red_first(format, bytes);
        for (std::size_t i = 0; i < bytes.size(); ++i) values[i] = std::to_integer<int>(bytes[i]);
        return values;
    };
    expect(swapped(PixelFormat::bgra8, {1, 2, 3, 4, 5, 6, 7, 8}) == std::vector<int>{3, 2, 1, 4, 7, 6, 5, 8},
        "32-bit blue-first texels swap red and blue and keep alpha");
    expect(swapped(PixelFormat::bgr8, {1, 2, 3, 4, 5, 6}) == std::vector<int>{3, 2, 1, 6, 5, 4},
        "24-bit blue-first texels swap red and blue");
    expect(swapped(PixelFormat::rgba8, {1, 2, 3, 4}) == std::vector<int>{1, 2, 3, 4}, "red-first texels stay");
    expect(swapped(PixelFormat::bc1, {1, 2, 3, 4, 5, 6, 7, 8}) == std::vector<int>{1, 2, 3, 4, 5, 6, 7, 8},
        "block-compressed data is never swapped");
}

// A DDS with 8 bits per texel: alpha-only (pixel format flag 0x2) or luminance (0x20000). `texels`: its levels, one after the other.
std::vector<std::byte> dds_8bit(const std::uint32_t edge, const std::uint32_t levels, const std::uint32_t flag, const std::vector<int>& texels) {
    std::vector<std::byte> bytes(128, std::byte{0});
    const auto word = [&](const std::size_t at, const std::uint32_t value) {
        for (std::size_t i = 0; i < 4U; ++i) bytes[at + i] = static_cast<std::byte>(value >> (8U * i));
    };
    word(0, 0x20534444U); word(4, 124U); word(8, 0x1007U); word(12, edge); word(16, edge); word(28, levels);
    word(76, 32U); word(80, flag); word(88, 8U); word(flag == 0x2U ? 104U : 92U, 0xFFU);
    for (const int texel : texels) bytes.push_back(static_cast<std::byte>(texel));
    return bytes;
}

// #13161: an alpha-only file reaches Godot as luminance and alpha, two bytes per texel: black on models at every level, white in
// the user interface. Colour and alpha are checked apart, so a failure says which one is wrong.
void alpha_only_texels_are_black_on_models_and_white_in_the_interface() {
    using namespace eawr::presentation::godot_backend::detail;
    using eawr::assets::PixelFormat;
    using Values = std::vector<int>;
    const auto values = [](const std::vector<std::byte>& bytes) {
        Values result;
        for (const auto byte : bytes) result.push_back(std::to_integer<int>(byte));
        return result;
    };
    const auto upload = [&](const eawr::assets::Texture& texture, const std::uint32_t drop) {
        const auto tail = texture_upload_tail(texture);
        std::vector<std::byte> bytes(upload_chain_bytes(texture, drop, tail));
        write_upload_chain(texture, drop, tail, bytes);
        return values(bytes);
    };
    const auto pairs = [](const Values& bytes, const int colour, const Values& alpha, const std::string& what) {
        expect(bytes.size() == alpha.size() * 2U, what + ": two bytes per texel");
        Values colours, alphas;
        for (std::size_t at = 0; at < bytes.size(); ++at) (at % 2U == 0U ? colours : alphas).push_back(bytes[at]);
        expect(colours == Values(alpha.size(), colour), what + (colour == 0 ? ": the colour is black" : ": the colour is white"));
        expect(alphas == alpha, what + ": the alpha is the stored one");
    };
    const auto model = [&](const eawr::assets::Texture& texture, const std::uint32_t drop, const Values& alpha, const std::string& what) {
        pairs(upload(texture, drop), 0, alpha, "model, " + what);
    };
    const auto decoded = [](const std::vector<std::byte>& file) {
        auto loaded = eawr::assets::load_texture(file, eawr::assets::Source{});
        expect(static_cast<bool>(loaded), "the 8-bit DDS decodes");
        return loaded ? std::move(loaded).value() : eawr::assets::Texture{};
    };
    const Values top{0, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100, 110, 120, 130, 140, 255}, middle{10, 20, 30, 41};
    const auto joined = [](Values first, const Values& second) { first.insert(first.end(), second.begin(), second.end()); return first; };

    auto single = decoded(dds_8bit(2, 1, 0x2U, {0, 85, 170, 255}));
    expect(single.format == PixelFormat::a8, "the file is alpha-only");
    model(single, 0, {0, 85, 170, 255}, "a single level");
    expect(values(single.mips.at(0).bytes) == Values{0, 85, 170, 255}, "the decoded bytes stay one per texel");
    single.source_origin = eawr::assets::ImageOrigin::bottom_left;
    model(single, 0, {170, 255, 0, 85}, "bottom-left rows");

    const auto authored = decoded(dds_8bit(4, 3, 0x2U, joined(joined(top, middle), {7})));
    expect(authored.mips.size() == 3U, "the file has three levels");
    model(authored, 0, joined(joined(top, middle), {7}), "a chain of the file");
    model(authored, 1, joined(middle, {7}), "a chain of the file without its top level");
    const auto partial = decoded(dds_8bit(4, 2, 0x2U, joined(top, middle)));
    model(partial, 0, joined(joined(top, middle), {25}), "a generated tail");
    model(partial, 1, joined(middle, {25}), "a generated tail without the top level");

    // The user interface uploads the first level alone, through the same step with the other colour.
    const Values shown{0, 85, 170, 255};
    std::vector<std::byte> picture(static_cast<std::size_t>(texture_upload_bytes(PixelFormat::a8, shown.size())));
    for (std::size_t at = 0; at < shown.size(); ++at) picture[at] = static_cast<std::byte>(shown[at]);
    to_upload_texels(PixelFormat::a8, AlphaOnlyColour::interface_white, picture);
    pairs(values(picture), 255, shown, "user interface");
    for (const auto side : {AlphaOnlyColour::model_black, AlphaOnlyColour::interface_white}) {
        std::vector<std::byte> grey_row{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
        to_upload_texels(PixelFormat::l8, side, grey_row);
        expect(values(grey_row) == Values{1, 2, 3, 4}, "the choice counts for alpha-only texels alone");
    }

    // What was right before stays byte for byte.
    const auto grey = decoded(dds_8bit(4, 2, 0x20000U, joined(top, middle)));
    expect(grey.format == PixelFormat::l8 && upload(grey, 0) == joined(joined(top, middle), {25}), "luminance stays one byte per texel");
    eawr::assets::Texture colour;
    colour.format = PixelFormat::bgra8; colour.width = 2; colour.height = 1;
    colour.mips.push_back({2, 1, 8, {std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}, std::byte{5}, std::byte{6}, std::byte{7}, std::byte{8}}});
    expect(upload(colour, 0) == Values{3, 2, 1, 4, 7, 6, 5, 8}, "BGRA swaps red and blue only");
    const auto blocks = eawr::testing::single_level_bc3(4);
    expect(upload(blocks, 0) == values(blocks.mips.at(0).bytes), "BC3 blocks are copied");
    expect(texture_device_bytes(PixelFormat::a8, 16) == 32U && texture_device_bytes(PixelFormat::l8, 16) == 16U
            && texture_device_bytes(PixelFormat::bgra8, 16) == 16U && texture_device_bytes(PixelFormat::bc3, 16) == 16U
            && texture_device_bytes(PixelFormat::bgr8, 12) == 16U && texture_upload_bytes(PixelFormat::bgr8, 12) == 12U,
        "only alpha-only data grows for the upload, and three channels take four on the device");
}

int main() {
    particle_textures_reach_the_upload_with_a_full_chain();
    authored_particle_names_pick_one_file();
    bottom_origin_tga_uploads_top_row_first();
    blue_first_texels_upload_red_first();
    alpha_only_texels_are_black_on_models_and_white_in_the_interface();
    if (failures != 0) {
        std::cerr << failures << " particle_texture_load check(s) failed\n";
        return 1;
    }
    std::cout << "particle_texture_load_tests ok\n";
    return 0;
}
