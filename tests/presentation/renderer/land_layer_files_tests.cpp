// A land map's ground layers and the pictures they show (#12877): each picture is there once, every layer finds the one it named,
// and what does not resolve shares one stand-in. No engine.
#include "../../ui/ui_test_support.hpp"
#include "land_layer_files.hpp"

#include <atomic>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace {

using namespace eawr;
using namespace eawr::presentation::godot_backend::land_look;
using eawr::test::ui::expect;
using assets::TerrainMaterial;

// A small picture with a second level, told apart by `mark`.
assets::Texture picture(const unsigned mark, const unsigned last = 0) {
    assets::Texture out;
    out.width = out.height = 2;
    for (std::uint32_t size = 2; size != 0; size /= 2) {
        assets::MipLevel level;
        level.width = level.height = size;
        level.row_pitch = size * 4;
        level.bytes.assign(static_cast<std::size_t>(size) * size * 4, static_cast<std::byte>(mark & 255U));
        level.bytes.front() = static_cast<std::byte>(mark >> 8U);
        out.mips.push_back(std::move(level));
    }
    out.mips.back().bytes.back() = static_cast<std::byte>(last);
    return out;
}

struct Map final {
    std::vector<presentation::terrain::BlendLayer> layers;
    std::vector<TerrainMaterial> materials;
    void add(const std::optional<std::string>& primary, const std::optional<std::string>& secondary = {}) {
        presentation::terrain::BlendLayer layer;
        layer.slot = static_cast<std::uint8_t>(materials.size());
        layers.push_back(layer);
        TerrainMaterial material;
        material.primary_texture = primary;
        material.secondary_texture = secondary;
        materials.push_back(std::move(material));
    }
};

} // namespace

int main() {
    Map map;
    map.add("W_Rock00.tga", "rock_b.tga");  // 0
    map.add("w_grass.tga", "missing_b.tga"); // 1
    map.add("w_rock00.TGA");                // 2: the first file in other letters
    map.add("w_rock00");                    // 3: another name for the first picture
    map.add("w_missing.tga");               // 4
    map.add(std::nullopt);                  // 5
    map.add("");                            // 6
    map.add("w_almost.tga", "rock_b.tga");  // 7: the grass but for the last byte of its smallest level
    map.layers.push_back(map.layers.front()); // 8: a slot without a material
    map.layers.back().slot = 200;

    for (const unsigned threads : {1U, 8U}) {
        std::atomic<int> read{0};
        int asked = 0;
        const auto lookup = [&](const std::string_view name) -> std::optional<assets::Texture> {
            ++read;
            if (core::iequals(name, "w_rock00.tga") || core::iequals(name, "w_rock00")) return picture(1);
            if (name == "w_grass.tga") return picture(2);
            if (name == "w_almost.tga") return picture(2, 9);
            if (name == "rock_b.tga") return picture(3);
            return std::nullopt;
        };
        const auto grey = [&] { ++asked; return picture(99); };
        const LayerFiles colours = layer_files(map.layers, map.materials, &TerrainMaterial::primary_texture, lookup, threads, grey, Sharing::pictures);
        expect(colours.index_of == std::vector<std::uint8_t>{0, 1, 0, 0, 3, 3, 3, 2, 3}, "every layer finds its picture");
        expect(colours.textures.size() == 4 && same_picture(colours.textures[0], picture(1)) && same_picture(colours.textures[1], picture(2))
                && same_picture(colours.textures[2], picture(2, 9)) && same_picture(colours.textures[3], picture(99)),
            "each picture is there once, the stand-in last");
        expect(colours.missing == 4 && asked == 1, "four layers share a stand-in that is made once");
        expect(read == 5, "a file is read once, however many layers name it");

        const LayerFiles reliefs = layer_files(map.layers, map.materials, &TerrainMaterial::secondary_texture, lookup, threads, grey, Sharing::names);
        expect(reliefs.index_of == std::vector<std::uint8_t>{0, 1, 1, 1, 1, 1, 1, 0, 1} && reliefs.textures.size() == 2 && reliefs.missing == 7,
            "the other texture of the materials is looked up the same way");

        // By name alone a picture with two names is there twice. The relief textures need that: with one of them gone, two files that
        // are copied and one that is not would count as one and one, and the set would no longer be compressed.
        const LayerFiles named = layer_files(map.layers, map.materials, &TerrainMaterial::primary_texture, lookup, threads, grey, Sharing::names);
        expect(named.index_of == std::vector<std::uint8_t>{0, 1, 0, 2, 4, 4, 4, 3, 4} && named.textures.size() == 5 && named.missing == 4,
            "sharing by name keeps every name's own copy");
    }

    // As many layers as an index can name, each with a picture of its own: no index wraps, and nobody asks for the stand-in.
    Map full;
    for (unsigned index = 0; index < 255; ++index) full.add("p" + std::to_string(index));
    bool asked = false;
    const LayerFiles all = layer_files(full.layers, full.materials, &TerrainMaterial::primary_texture,
        [](const std::string_view name) { return std::optional(picture(1000U + static_cast<unsigned>(std::stoul(std::string(name.substr(1)))))); },
        4, [&] { asked = true; return picture(0); }, Sharing::pictures);
    bool own = all.textures.size() == 255 && all.index_of.size() == 255;
    for (unsigned index = 0; own && index < 255; ++index)
        own = all.index_of[index] == index && same_picture(all.textures[index], picture(1000U + index));
    expect(own && !asked && all.missing == 0, "255 layers with 255 pictures each keep their own");

    expect(layer_files({}, {}, &TerrainMaterial::primary_texture, [](std::string_view) { return std::optional<assets::Texture>{}; }, 4,
               [] { return picture(0); }, Sharing::pictures).textures.empty(), "no layers, no pictures");
    return eawr::test::ui::failures() == 0 ? 0 : 1;
}
