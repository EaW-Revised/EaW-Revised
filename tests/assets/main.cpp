#include <utility>
#include "../support/check.hpp"
#include "eawr/assets/assets.hpp"
#include "texture_codec_fixtures.hpp"

#include <bit>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace {
eawr::testing::Checker local_checker;
int& failures = local_checker.failures;
void expect(bool condition,const char* message){
    local_checker.check(condition, message, std::cerr);
}
void u8(std::vector<std::byte>& out,std::uint8_t v){out.push_back(static_cast<std::byte>(v));}
void u16(std::vector<std::byte>& out,std::uint16_t v){u8(out,v&255U);u8(out,(v>>8U)&255U);}
void u32(std::vector<std::byte>& out,std::uint32_t v){for(unsigned s=0;s<32;s+=8)u8(out,(v>>s)&255U);}
void f32(std::vector<std::byte>& out,float v){u32(out,std::bit_cast<std::uint32_t>(v));}
void str(std::vector<std::byte>& out,const char* v){while(*v)u8(out,static_cast<std::uint8_t>(*v++));u8(out,0);}
std::vector<std::byte> chunk(std::uint32_t type,const std::vector<std::byte>& payload,bool group=false){std::vector<std::byte> out;u32(out,type);u32(out,static_cast<std::uint32_t>(payload.size())|(group?0x80000000U:0));out.insert(out.end(),payload.begin(),payload.end());return out;}
void add(std::vector<std::byte>& out,const std::vector<std::byte>& value){out.insert(out.end(),value.begin(),value.end());}
void mini(std::vector<std::byte>& out,std::uint8_t type,const std::vector<std::byte>& payload){u8(out,type);u8(out,static_cast<std::uint8_t>(payload.size()));add(out,payload);}
std::vector<std::byte> integer(std::uint32_t v){std::vector<std::byte> out;u32(out,v);return out;}

// Original fixture, manually constructed from the public chunk grammar rather
// than serialized by production code.
std::vector<std::byte> bone_chunk(std::int32_t parent, std::int32_t billboard = -1) {
    std::vector<std::byte> bone, name, data;
    str(name, "ROOT");
    add(bone, chunk(0x203, name));
    u32(data, std::bit_cast<std::uint32_t>(parent));
    u32(data, 1);
    if (billboard >= 0) u32(data, static_cast<std::uint32_t>(billboard));
    for (int i = 0; i < 12; ++i) f32(data, (i == 0 || i == 4 || i == 8) ? 1.0F : 0.0F);
    add(bone, chunk(billboard >= 0 ? 0x206 : 0x205, data));
    return chunk(0x202, bone, true);
}
std::vector<std::byte> model_fixture(std::int32_t parent=-1, std::int32_t billboard=-1){
    std::vector<std::byte> skeleton;
    add(skeleton, chunk(0x201, integer(1)));
    add(skeleton, bone_chunk(parent, billboard));
    std::vector<std::byte> connection_header;mini(connection_header,1,integer(0));mini(connection_header,4,integer(0));std::vector<std::byte> connections;add(connections,chunk(0x601,connection_header));std::vector<std::byte> file;add(file,chunk(0x200,skeleton,true));add(file,chunk(0x600,connections,true));return file;
}
std::vector<std::byte> animation_fixture(){std::vector<std::byte> info;mini(info,1,integer(1));std::vector<std::byte> rate;f32(rate,30.0F);mini(info,2,rate);mini(info,3,integer(0));std::vector<std::byte> root;add(root,chunk(0x1001,info));return chunk(0x1000,root,true);}
// A DXT3 (BC2) file with `declared` levels in its header and `payload` bytes after it.
std::vector<std::byte> bc2_dds(const std::uint32_t edge, const std::uint32_t declared, const std::size_t payload) {
    std::vector<std::byte> out;
    for (const std::uint32_t word : {0x20534444U, 124U, 0xa1007U, edge, edge, edge * edge, 0U, declared}) u32(out, word);
    for (int i = 0; i < 11; ++i) u32(out, 0);
    for (const std::uint32_t word : {32U, 4U, 0x33545844U, 0U, 0U, 0U, 0U, 0U, 0x401008U, 0U, 0U, 0U, 0U}) u32(out, word);
    for (std::size_t i = 0; i < payload; ++i) u8(out, static_cast<std::uint8_t>(i % 251));
    return out;
}
eawr::assets::Source source(std::string path, std::size_t size);
// Bytes after a DDS mip chain belong to no level (#5235: 32x32 DXT3, six levels in 1392 bytes, one more block).
void dds_trailer_contracts() {
    constexpr std::size_t chain = 1392;
    for (const std::size_t extra : {std::size_t{0}, std::size_t{16}, std::size_t{7}, std::size_t{40}}) {
        const auto bytes = bc2_dds(32, 6, chain + extra);
        const auto loaded = load_texture(bytes, source("trailer.dds", bytes.size()));
        const std::string name = std::to_string(extra) + " bytes after the DDS chain: ";
        expect(bool(loaded), (name + "the file loads").c_str());
        if (!loaded) continue;
        const auto& texture = loaded.value();
        expect(texture.mips.size() == 6 && texture.mips.back().width == 1 && texture.mips.back().height == 1,
               (name + "the declared levels only").c_str());
        expect(texture.notices.size() == (extra == 0 ? 0U : 1U)
                   && (extra == 0 || (texture.notices[0].byte_offset == 128 + chain && texture.notices[0].byte_size == extra)),
               (name + "the ignored range is noted").c_str());
    }
    // A header that declares fewer levels than the file holds still gives every whole level.
    const auto under = bc2_dds(32, 1, chain);
    const auto recovered = load_texture(under, source("under.dds", under.size()));
    expect(recovered && recovered.value().mips.size() == 6 && recovered.value().notices.empty(), "undeclared DDS levels are kept");
    // One declared 1024-byte level, then room for a second (256 bytes) and 40 bytes more: no chain, so all of it is ignored.
    const auto junk = bc2_dds(32, 1, 1024 + 256 + 40);
    const auto single = load_texture(junk, source("junk.dds", junk.size()));
    expect(single && single.value().mips.size() == 1 && single.value().notices.size() == 1
               && single.value().notices[0].byte_offset == 128 + 1024 && single.value().notices[0].byte_size == 296,
           "trailing bytes that do not complete a chain are not taken for a level");
    const auto cut = bc2_dds(32, 6, chain - 1);
    expect(!load_texture(cut, source("cut.dds", cut.size())), "a DDS chain that ends inside a declared level is refused");
}
// UA-15: one track per given flag word (none: the clip carries no flag for that bone).
std::vector<std::byte> flagged_animation_fixture(const bool version_two,const std::vector<std::optional<std::uint32_t>>& flags){
    std::vector<std::byte> info;mini(info,1,integer(1));std::vector<std::byte> rate;f32(rate,30.0F);mini(info,2,rate);mini(info,3,integer(static_cast<std::uint32_t>(flags.size())));
    if(version_two)for(const std::uint8_t block:{11,12,13})mini(info,block,integer(0));
    std::vector<std::byte> root;add(root,chunk(0x1001,info));
    std::vector<std::byte> none;for(int i=0;i<3;++i)f32(none,0.0F);std::vector<std::byte> unused;u16(unused,0xffffU);std::vector<std::byte> still;for(const std::uint16_t part:{0,0,0,32767})u16(still,part);
    for(std::uint32_t bone=0;bone<flags.size();++bone){
        std::vector<std::byte> name;str(name,"bone");std::vector<std::byte> track;mini(track,4,name);mini(track,5,integer(bone+1U));
        if(flags[bone])mini(track,10,integer(*flags[bone]));
        for(const std::uint8_t vector:{6,7,8,9})mini(track,vector,none);
        if(version_two){for(const std::uint8_t index:{14,15,16})mini(track,index,unused);mini(track,17,still);}
        add(root,chunk(0x1002,chunk(0x1003,track),true));
    }
    return chunk(0x1000,root,true);
}
std::vector<std::byte> dds_fixture(){std::vector<std::byte> out;u32(out,0x20534444);u32(out,124);u32(out,0x100f);u32(out,1);u32(out,1);u32(out,4);u32(out,0);u32(out,1);for(int i=0;i<11;++i)u32(out,0);u32(out,32);u32(out,0x41);u32(out,0);u32(out,32);u32(out,0x00ff0000);u32(out,0x0000ff00);u32(out,0x000000ff);u32(out,0xff000000);u32(out,0x1000);for(int i=0;i<4;++i)u32(out,0);u8(out,3);u8(out,2);u8(out,1);u8(out,4);return out;}
std::vector<std::byte> tga_fixture(){std::vector<std::byte> out;u8(out,0);u8(out,0);u8(out,10);for(int i=0;i<5;++i)u8(out,0);for(int i=0;i<4;++i)u8(out,0);u16(out,2);u16(out,1);u8(out,24);u8(out,0x20);u8(out,0x81);u8(out,9);u8(out,8);u8(out,7);return out;}
eawr::assets::Source source(std::string path,std::size_t size){return {std::move(path),"fixture","test",eawr::vfs::AssetOrigin::loose,size};}

std::vector<std::byte> image_bytes(std::string_view hex) {
    const auto digit = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    std::vector<std::byte> result;
    for (std::size_t index = 0; index < hex.size(); index += 2)
        result.push_back(static_cast<std::byte>((digit(hex[index]) << 4) | digit(hex[index + 1])));
    return result;
}

// Original fixtures built from the public chunk grammar. A mesh with one three-vertex submesh; `texture_value` is the stored
// bytes of the BaseTexture parameter (an empty vector adds no parameter).
std::vector<std::byte> mesh_fixture(const std::vector<std::byte>& texture_value) {
    std::vector<std::byte> name; str(name, "Part");
    std::vector<std::byte> header; u32(header, 1); for (int i = 0; i < 6; ++i) f32(header, 0.0F); u32(header, 0); u32(header, 0); u32(header, 0);
    std::vector<std::byte> shader; { std::vector<std::byte> s; str(s, "MeshGloss.fx"); add(shader, chunk(0x10101, s)); }
    if (!texture_value.empty()) {
        std::vector<std::byte> parameter; std::vector<std::byte> key; str(key, "BaseTexture"); mini(parameter, 1, key); mini(parameter, 2, texture_value);
        add(shader, chunk(0x10105, parameter));
    }
    std::vector<std::byte> counts; u32(counts, 3); u32(counts, 1);
    std::vector<std::byte> format; str(format, "alD3dVertNU2");
    std::vector<std::byte> vertices(3U * 128U, std::byte{0});
    std::vector<std::byte> indices; u16(indices, 0); u16(indices, 1); u16(indices, 2);
    std::vector<std::byte> geometry; add(geometry, chunk(0x10001, counts)); add(geometry, chunk(0x10002, format)); add(geometry, chunk(0x10005, vertices)); add(geometry, chunk(0x10004, indices));
    std::vector<std::byte> mesh; add(mesh, chunk(0x401, name)); add(mesh, chunk(0x402, header)); add(mesh, chunk(0x10100, shader, true)); add(mesh, chunk(0x10000, geometry, true));
    return chunk(0x400, mesh, true);
}
std::vector<std::byte> stored_name(const char* text, std::size_t extra_nuls) {
    std::vector<std::byte> out; str(out, text); for (std::size_t i = 0; i < extra_nuls; ++i) u8(out, 0); return out;
}
std::vector<std::byte> skeleton_chunk() {
    const auto whole = model_fixture();
    // model_fixture() is skeleton (0x200) then connections (0x600); keep the skeleton only.
    const std::size_t skeleton_size = 8U + (std::to_integer<std::size_t>(whole[4]) | std::to_integer<std::size_t>(whole[5]) << 8U);
    return std::vector<std::byte>(whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(skeleton_size));
}
std::vector<std::byte> connections_chunk(std::uint32_t object_count) {
    std::vector<std::byte> header; mini(header, 1, integer(object_count)); mini(header, 4, integer(0));
    std::vector<std::byte> out; add(out, chunk(0x601, header));
    for (std::uint32_t i = 0; i < object_count; ++i) { std::vector<std::byte> fields; mini(fields, 2, integer(i)); mini(fields, 3, integer(0)); add(out, chunk(0x602, fields)); }
    return chunk(0x600, out, true);
}

void long_bone_chain_tests() {
    using namespace eawr::assets;
    constexpr std::int32_t count = 200'000;
    for (const bool parent_first : {true, false}) {
        std::vector<std::byte> skeleton;
        add(skeleton, chunk(0x201, integer(count)));
        for (std::int32_t i = 0; i < count; ++i) {
            const auto parent = parent_first ? i - 1 : (i + 1 == count ? -1 : i + 1);
            add(skeleton, bone_chunk(parent));
        }
        auto file = chunk(0x200, skeleton, true);
        add(file, connections_chunk(0));
        const auto model = load_model(file, source("chain.alo", file.size()));
        expect(model && model.value().bones.size() == count,
               parent_first ? "long chain loads with parents first" : "long chain loads with children first");
    }
}

// Retail's model loader dispatches top-level chunks by type and never requires an order (ALO-R1, ALO-R2).
void retail_loader_shape_tests() {
    using namespace eawr::assets;
    const auto load = [](const std::vector<std::byte>& bytes) { return load_model(bytes, source("shape.alo", bytes.size())); };
    auto compose = [](std::initializer_list<std::vector<std::byte>> parts) { std::vector<std::byte> file; for (const auto& part : parts) add(file, part); return file; };
    const auto exact = mesh_fixture(stored_name("W_Crystal.dds", 0));
    const auto padded = mesh_fixture(stored_name("W_Crystal.dds", 1));

    auto plain = load(compose({skeleton_chunk(), exact, connections_chunk(1)}));
    expect(bool(plain), "a mesh with an exactly terminated texture name loads");
    auto trailing = load(compose({skeleton_chunk(), padded, connections_chunk(1)}));
    expect(bool(trailing), "a texture name stored with an extra trailing NUL loads (retail reads the name up to its first NUL)");
    if (trailing && !trailing.value().meshes.empty() && !trailing.value().meshes.front().submeshes.empty()
        && !trailing.value().meshes.front().submeshes.front().parameters.empty()) {
        const auto& parameter = trailing.value().meshes.front().submeshes.front().parameters.front();
        expect(parameter.kind == ParameterKind::texture && std::get<std::string>(parameter.value) == "W_Crystal.dds",
               "the padded texture name equals the exact one");
    } else expect(false, "the padded texture parameter is retained");
    std::vector<std::byte> unterminated; for (const char c : std::string("W_Crystal.dds")) u8(unterminated, static_cast<std::uint8_t>(c));
    expect(!load(compose({skeleton_chunk(), mesh_fixture(unterminated), connections_chunk(1)})), "a texture name with no terminator is still refused");

    // No connections chunk: exactly one mesh is a bare mesh with no bone; anything else has no model.
    auto bare = load(compose({skeleton_chunk(), exact}));
    expect(bool(bare) && bare.value().meshes.size() == 1 && bare.value().meshes.front().bone == -1, "a skeleton and one mesh with no connections loads as a bare mesh with no bone");
    expect(!load(compose({skeleton_chunk(), exact, exact})), "two meshes with no connections have no model");

    // Chunks of a type the reader does not use are skipped wherever they stand; the walk ends at an unreadable header or at a
    // skipped chunk that runs past the end of the file (the trailing junk of a stored model).
    std::vector<std::byte> empty_chunk; u32(empty_chunk, 0); u32(empty_chunk, 0);
    std::vector<std::byte> oversized; u32(oversized, 0x1000000U); u32(oversized, 21626881U); for (int i = 0; i < 24; ++i) u8(oversized, 0x52);
    auto tail = load(compose({skeleton_chunk(), exact, connections_chunk(1), empty_chunk, empty_chunk, oversized}));
    expect(bool(tail) && tail.value().meshes.size() == 1 && tail.value().meshes.front().bone == 0, "empty chunks and an oversized unknown chunk after the connections are ignored");
    auto between = load(compose({skeleton_chunk(), empty_chunk, exact, connections_chunk(1)}));
    expect(bool(between) && between.value().meshes.size() == 1, "an unknown chunk between the skeleton and the objects is skipped");
    std::vector<std::byte> short_header = compose({skeleton_chunk(), exact, connections_chunk(1)}); u32(short_header, 7U);
    expect(bool(load(short_header)), "a trailing fragment shorter than a chunk header ends the walk");
    auto crossing = compose({skeleton_chunk(), exact, connections_chunk(1)}); crossing.resize(crossing.size() - 4U);
    expect(!load(crossing), "a used chunk that crosses the end of the file is still refused");
    // Duplicates of the chunks the reader uses stay refused (no retail evidence on which one would win).
    expect(!load(compose({skeleton_chunk(), exact, connections_chunk(1), connections_chunk(1)})), "a second connections chunk is refused");
    expect(!load(compose({skeleton_chunk(), exact, connections_chunk(1), skeleton_chunk()})), "a second skeleton is refused");
}

void image_codec_tests() {
    using namespace eawr::assets;
    using namespace texture_codec_fixtures;
    const auto rgba = image_bytes(rgba_png);
    for (const std::string path : {"color.png", "color.tga", "color.dds", "color.bin"}) {
        auto image = load_texture(rgba, source(path, rgba.size()));
        expect(bool(image), "PNG is selected by bytes, including PNG data named TGA");
        if (!image) continue;
        expect(image.value().width == 2 && image.value().height == 2 && image.value().has_alpha,
               "PNG dimensions and authored alpha are retained");
        expect(image.value().format == PixelFormat::rgba8 && image.value().source_origin == ImageOrigin::top_left,
               "PNG produces top-left RGBA8 pixels");
        const auto& mip = image.value().mips.front();
        expect(mip.row_pitch == 8 && mip.bytes.size() == 16, "PNG has one tightly packed mip");
        const std::vector<std::byte> pixels{std::byte{220},std::byte{15},std::byte{30},std::byte{80},
            std::byte{15},std::byte{210},std::byte{40},std::byte{255},
            std::byte{10},std::byte{20},std::byte{230},std::byte{0},
            std::byte{200},std::byte{180},std::byte{15},std::byte{128}};
        expect(mip.bytes == pixels, "PNG preserves row order, RGB and partial/zero alpha exactly");
    }
    for (const auto encoded : {rgb_png, gray_png, gray_alpha_png}) {
        const auto bytes = image_bytes(encoded);
        auto image = load_texture(bytes, source("synthetic.png", bytes.size()));
        expect(bool(image), "RGB and grayscale PNG layouts decode");
        if (!image) continue;
        expect(image.value().width == 2 && image.value().height == 1, "PNG layout dimensions retained");
        expect(image.value().has_alpha == (encoded == gray_alpha_png), "PNG alpha metadata follows source channels");
        const auto& pixels = image.value().mips.front().bytes;
        if (encoded == rgb_png) {
            expect(pixels[0] == std::byte{220} && pixels[3] == std::byte{255}, "RGB PNG receives opaque alpha");
        } else {
            expect(pixels[0] == std::byte{31} && pixels[1] == std::byte{31} && pixels[2] == std::byte{31},
                   "grayscale PNG expands equally to RGB");
            expect(pixels[3] == (encoded == gray_alpha_png ? std::byte{80} : std::byte{255}),
                   "grayscale PNG retains alpha or receives opaque alpha");
        }
    }
    const auto jpeg = image_bytes(rgb_jpeg);
    auto photograph = load_texture(jpeg, source("synthetic.tga", jpeg.size()));
    expect(bool(photograph), "JPEG is decoded by bytes with a different suffix");
    if (photograph) {
        expect(photograph.value().width == 8 && photograph.value().height == 8 && !photograph.value().has_alpha,
               "JPEG dimensions and opaque source metadata retained");
        const auto& pixels = photograph.value().mips.front().bytes;
        expect(pixels.size() == 8 * 8 * 4 && photograph.value().source_origin == ImageOrigin::top_left,
               "JPEG produces tightly packed top-left RGBA8");
        for (std::size_t index = 0; index < pixels.size(); index += 4) {
            const auto r = std::to_integer<int>(pixels[index]);
            const auto g = std::to_integer<int>(pixels[index + 1]);
            const auto b = std::to_integer<int>(pixels[index + 2]);
            expect(r >= 221 && r <= 227 && g >= 29 && g <= 35 && b >= 45 && b <= 51
                && pixels[index + 3] == std::byte{255}, "JPEG decodes the invented colour within compression tolerance");
        }
    }
    const auto cmyk = image_bytes(cmyk_jpeg);
    auto print_image = load_texture(cmyk, source("synthetic-cmyk.jpg", cmyk.size()));
    expect(bool(print_image), "four-component CMYK JPEG decodes");
    if (print_image) {
        expect(!print_image.value().has_alpha, "CMYK colour components are not an alpha channel");
        const auto& pixels = print_image.value().mips.front().bytes;
        expect(pixels.size() == 8 * 8 * 4, "CMYK JPEG expands to RGBA8");
        for (std::size_t index = 3; index < pixels.size(); index += 4)
            expect(pixels[index] == std::byte{255}, "CMYK JPEG output pixels are opaque");
    }
    for (auto bytes : {rgba, jpeg}) {
        bytes.resize(12);
        auto invalid = load_texture(bytes, source("truncated.tga", bytes.size()));
        expect(!invalid && invalid.error().code == diagnostic_codes::texture_format, "truncated image headers fail closed");
    }
    auto oversized = rgba;
    // IHDR is big endian. 8193 squared exceeds the existing pixel budget;
    // the preflight must reject this before allocating or decoding a plane.
    for (const std::size_t offset : {16U, 20U}) {
        oversized[offset] = std::byte{0}; oversized[offset + 1] = std::byte{0};
        oversized[offset + 2] = std::byte{0x20}; oversized[offset + 3] = std::byte{1};
    }
    auto limited = load_texture(oversized, source("oversized.png", oversized.size()));
    expect(!limited && limited.error().code == diagnostic_codes::limit, "PNG dimensions are bounded before image allocation");
    auto corrupt = rgba;
    std::fill(corrupt.begin() + 41, corrupt.end(), std::byte{0});
    expect(!load_texture(corrupt, source("corrupt.png", corrupt.size())), "invalid PNG image data is rejected");
    expect(!load_texture(rgba, source("size.png", rgba.size() + 1)), "PNG retains the source-size provenance check");
}

// A version 1 clip whose tracks carry no per-frame payload: a few hundred bytes for any frame count.
std::vector<std::byte> static_tracks_fixture(const std::uint32_t frames, const std::uint32_t tracks) {
    std::vector<std::byte> info, rate, root;
    f32(rate, 30.0F);
    mini(info, 1, integer(frames));
    mini(info, 2, rate);
    mini(info, 3, integer(tracks));
    add(root, chunk(0x1001, info));
    for (std::uint32_t track = 0; track < tracks; ++track) {
        std::vector<std::byte> name, vec, header;
        str(name, "BONE");
        for (int i = 0; i < 3; ++i) f32(vec, 1.0F);
        mini(header, 4, name);
        mini(header, 5, integer(track));
        for (const std::uint8_t type : {std::uint8_t{6}, std::uint8_t{7}, std::uint8_t{8}, std::uint8_t{9}}) mini(header, type, vec);
        add(root, chunk(0x1002, chunk(0x1003, header), true));
    }
    return chunk(0x1000, root, true);
}

// #6493: the sample budget covers frames times tracks, not each count alone.
void animation_sample_budget() {
    using namespace eawr::assets;
    const auto small = static_tracks_fixture(100, 2);
    const auto loaded = load_animation(small, source("static.ala", small.size()));
    expect(loaded && loaded.value().tracks.size() == 2 && loaded.value().tracks[1].samples.size() == 100,
           "tracks without per-frame payload load at any ordinary length");
    const auto huge = static_tracks_fixture(8U * 1024U * 1024U + 1U, 2);
    const auto refused = load_animation(huge, source("huge.ala", huge.size()));
    expect(!refused && refused.error().code == diagnostic_codes::limit, "a small file cannot ask for more samples than the limit");
}
}
int main(){using namespace eawr::assets;
    image_codec_tests();
    animation_sample_budget();
    auto mb=model_fixture();auto model=load_model(mb,source("data/art/models/test.alo",mb.size()));expect(bool(model),"valid minimal ALO loads");if(model){expect(model.value().bones.size()==1,"ALO retains bone");expect(model.value().bones[0].relative_transform[4]==1.0F,"ALO retains source float transform");}
    for(const int mode : {0,1,2,3,6,7}){auto encoded=model_fixture(-1,mode);auto decoded=load_model(encoded,source("billboard.alo",encoded.size()));expect(decoded&&decoded.value().bones[0].billboard==static_cast<std::uint32_t>(mode),"0x206 bone retains authored billboard mode");}
    auto cycle=model_fixture(0);auto bad_cycle=load_model(cycle,source("cycle.alo",cycle.size()));expect(!bad_cycle&&bad_cycle.error().code==diagnostic_codes::hierarchy_cycle,"bone self-cycle is rejected");
    long_bone_chain_tests();
    auto truncated=mb;truncated.pop_back();auto bad_bounds=load_model(truncated,source("short.alo",truncated.size()));expect(!bad_bounds,"truncated chunk is rejected");
    {
        const std::vector<std::optional<std::uint32_t>> flags{1U,0U,std::nullopt,2U,3U};
        for(const bool version_two:{true,false}){
            const auto bytes=flagged_animation_fixture(version_two,flags);const auto flagged=load_animation(bytes,source("flagged.ala",bytes.size()));
            expect(bool(flagged)&&flagged.value().tracks.size()==flags.size(),"an ALA with bone flags loads");if(!flagged)continue;
            for(std::size_t track=0;track<flags.size();++track)
                expect(flagged.value().tracks[track].rests_in_base_pose==(track==0||track==4),
                       "only the lowest flag bit marks a resting bone in either clip version");
        }
    }
    auto ab=animation_fixture();auto animation=load_animation(ab,source("test.ala",ab.size()));expect(bool(animation),"valid minimal ALA loads");if(animation){expect(animation.value().stored_frame_count==1,"ALA preserves stored terminal frame");expect(animation.value().playable_frame_count==0,"ALA exposes duplicate-terminal convention");expect(animation.value().duration_seconds==0.0F,"ALA exposes deterministic playable duration");}
    dds_trailer_contracts();
    auto db=dds_fixture();auto dds=load_texture(db,source("test.dds",db.size()));expect(bool(dds),"valid uncompressed DDS loads");if(dds){expect(dds.value().format==PixelFormat::bgra8,"DDS channel masks retained");expect(dds.value().mips[0].bytes.size()==4,"DDS mip payload retained");}
    auto volume=db;volume[24]=std::byte{2};auto volume_result=load_texture(volume,source("volume.dds",volume.size()));expect(!volume_result&&volume_result.error().code==diagnostic_codes::limit&&volume_result.error().message.find("volume")!=std::string::npos,"volume DDS has a specific representation-limit diagnostic");
    auto tb=tga_fixture();auto tga=load_texture(tb,source("test.tga",tb.size()));expect(bool(tga),"valid RLE TGA loads");if(tga){expect(tga.value().format==PixelFormat::rgba8,"TGA decodes to RGBA8");expect(tga.value().mips[0].bytes[0]==std::byte{7}&&tga.value().mips[0].bytes[3]==std::byte{0xff},"TGA BGR conversion and opaque alpha");}
    auto legacy=tb;const auto extension_offset=static_cast<std::uint32_t>(legacy.size());for(int i=0;i<10;++i)u8(legacy,0);u32(legacy,extension_offset);u32(legacy,0);for(const char ch:std::string("TRUEVISION-XFILE."))u8(legacy,static_cast<std::uint8_t>(ch));auto legacy_tga=load_texture(legacy,source("legacy.tga",legacy.size()));expect(bool(legacy_tga)&&legacy_tga.value().notices.size()==1,"bounded legacy 25-byte TGA footer loads with notice");
    auto overrun=tb;overrun[18]=std::byte{0x82};auto bad_rle=load_texture(overrun,source("bad.tga",overrun.size()));expect(!bad_rle&&bad_rle.error().code==diagnostic_codes::bounds,"TGA RLE overrun is rejected");
    retail_loader_shape_tests();
    if(failures==0)std::cout<<"asset tests passed\n";
    return failures==0?0:1;
}
