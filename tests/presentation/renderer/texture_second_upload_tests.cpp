// A texture that left the card is read from its file again and uploaded a second time (#13160). Both uploads have to give the
// texels of the file: comparing the two with each other alone would not see an error that both make. So every texel here is known
// from the picture that the files are written from, and the levels a file lacks are averaged by this test itself.
//
// The four routes use the real loaders: a ship and a sky in space, a model and a translated material on a land map. The bytes
// compared are the ones the renderer hands to the engine (create_texture), whole and without the top level, as they are when the
// card is full.
#include "../../ui/ui_test_support.hpp"
#include "compose_texture_cache.hpp"
#include "environment_texture.hpp"
#include "eawr/presentation/space/space.hpp"
#include "texture_mip_tail.hpp"
#include "texture_recipe.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace eawr;
using namespace eawr::presentation::godot_backend;
using eawr::test::ui::expect;
using Bytes = std::vector<std::byte>;

// Not square: a picture lying on its side would show. Large enough that levels made after two of the file still have two rows.
constexpr std::uint32_t wide = 16, high = 8;

struct Level final {
    std::uint32_t width{}, height{};
    std::vector<std::array<std::uint8_t, 4>> texels; // red, green, blue, alpha; the top row first
    [[nodiscard]] const std::array<std::uint8_t, 4>& at(const std::uint32_t x, const std::uint32_t y) const { return texels[y * width + x]; }
};

// Every texel, channel and level of the picture differs from its neighbours, and by uneven steps, so that the means need rounding.
Level drawn(const std::uint32_t level) {
    Level out{std::max(1U, wide >> level), std::max(1U, high >> level), {}};
    for (std::uint32_t y = 0; y < out.height; ++y)
        for (std::uint32_t x = 0; x < out.width; ++x) {
            const std::uint32_t at = level * 61U + y * y * 37U + x * x * 5U + x * y * 3U + x;
            out.texels.push_back({static_cast<std::uint8_t>(10U + at), static_cast<std::uint8_t>(70U + at * 3U),
                static_cast<std::uint8_t>(200U - at), static_cast<std::uint8_t>(255U - at)});
        }
    return out;
}
// The next smaller level: each texel is the mean of the texels below it, to the nearest.
Level halved(const Level& from) {
    Level out{std::max(1U, from.width / 2U), std::max(1U, from.height / 2U), {}};
    const std::uint32_t across = from.width / out.width, down = from.height / out.height;
    for (std::uint32_t y = 0; y < out.height; ++y)
        for (std::uint32_t x = 0; x < out.width; ++x) {
            std::array<std::uint32_t, 4> sum{};
            for (std::uint32_t v = 0; v < down; ++v)
                for (std::uint32_t u = 0; u < across; ++u)
                    for (std::size_t c = 0; c < 4U; ++c) sum[c] += from.at(x * across + u, y * down + v)[c];
            std::array<std::uint8_t, 4> mean{};
            for (std::size_t c = 0; c < 4U; ++c) mean[c] = static_cast<std::uint8_t>((sum[c] + across * down / 2U) / (across * down));
            out.texels.push_back(mean);
        }
    return out;
}

void number(Bytes& out, const std::uint32_t value, const unsigned bytes) {
    for (unsigned index = 0; index < bytes; ++index) out.push_back(static_cast<std::byte>((value >> (index * 8U)) & 255U));
}
enum class Texel : std::uint8_t { bgr, bgra, rgba, grey };
void texels(Bytes& out, const Level& level, const Texel kind, const bool bottom_up) {
    for (std::uint32_t row = 0; row < level.height; ++row)
        for (std::uint32_t x = 0; x < level.width; ++x) {
            const auto& [r, g, b, a] = level.at(x, bottom_up ? level.height - 1U - row : row);
            switch (kind) {
            case Texel::bgr: for (const auto part : {b, g, r}) out.push_back(std::byte{part}); break;
            case Texel::bgra: for (const auto part : {b, g, r, a}) out.push_back(std::byte{part}); break;
            case Texel::rgba: for (const auto part : {r, g, b, a}) out.push_back(std::byte{part}); break;
            case Texel::grey: out.push_back(std::byte{r}); break;
            }
        }
}
constexpr unsigned size_of(const Texel kind) { return kind == Texel::grey ? 1U : kind == Texel::bgr ? 3U : 4U; }

Bytes tga(const Texel kind, const bool bottom_up) {
    Bytes out;
    for (const unsigned value : {0U, 0U, kind == Texel::grey ? 3U : 2U}) number(out, value, 1);
    for (int index = 0; index < 9; ++index) number(out, 0, 1);
    number(out, wide, 2); number(out, high, 2);
    number(out, size_of(kind) * 8U, 1); number(out, (bottom_up ? 0U : 0x20U) | (kind == Texel::bgra ? 8U : 0U), 1);
    texels(out, drawn(0), kind, bottom_up);
    return out;
}
Bytes bmp() {
    Bytes out{std::byte{'B'}, std::byte{'M'}};
    for (const std::uint32_t value : {54U + wide * high * 4U, 0U, 54U, 40U, wide, high}) number(out, value, 4);
    number(out, 1, 2); number(out, 32, 2);
    for (const std::uint32_t value : {0U, wide * high * 4U, 0U, 0U, 0U, 0U}) number(out, value, 4);
    texels(out, drawn(0), Texel::bgra, true);
    return out;
}
Bytes dds(const Texel kind, const std::uint32_t levels) {
    Bytes out;
    for (const std::uint32_t value : {0x20534444U, 124U, 0x2100fU, high, wide, wide * size_of(kind), 0U, levels}) number(out, value, 4);
    for (int index = 0; index < 11; ++index) number(out, 0, 4);
    const bool grey = kind == Texel::grey, red_low = kind == Texel::rgba, alpha = size_of(kind) == 4U;
    for (const std::uint32_t value : {32U, grey ? 0x20000U : alpha ? 0x41U : 0x40U, 0U, size_of(kind) * 8U,
             red_low || grey ? 0xffU : 0xff0000U, grey ? 0U : 0xff00U, grey ? 0U : red_low ? 0xff0000U : 0xffU, alpha ? 0xff000000U : 0U, 0x1000U})
        number(out, value, 4);
    for (int index = 0; index < 4; ++index) number(out, 0, 4);
    for (std::uint32_t level = 0; level < levels; ++level) texels(out, drawn(level), kind, false);
    return out;
}

struct File final {
    std::string name;
    Bytes bytes;
    std::uint32_t levels; // in the file
    bool grey{}, opaque{}; // opaque: the file has no alpha
};

// What the engine has to get: the file's levels, then the made ones down to a single texel.
std::vector<Level> wanted(const File& file, const bool whole) {
    std::vector<Level> out;
    for (std::uint32_t level = 0; level < file.levels; ++level) out.push_back(drawn(level));
    if (whole) while (out.back().width > 1U || out.back().height > 1U) out.push_back(halved(out.back()));
    return out;
}
// Those levels in the byte order of the texture's upload, without the first `drop`.
Bytes as_uploaded(const std::vector<Level>& levels, const File& file, const assets::PixelFormat format, const std::uint32_t drop) {
    Bytes out;
    for (std::size_t level = drop; level < levels.size(); ++level)
        for (const auto& [r, g, b, a] : levels[level].texels) {
            if (format == assets::PixelFormat::l8) { out.push_back(std::byte{r}); continue; }
            for (const auto part : {r, file.grey ? r : g, file.grey ? r : b}) out.push_back(std::byte{part});
            if (format != assets::PixelFormat::bgr8) out.push_back(file.opaque || file.grey ? std::byte{255} : std::byte{a});
        }
    return out;
}
// The bytes create_texture makes of a texture.
Bytes upload(const assets::Texture& texture, const std::uint32_t drop) {
    const auto tail = detail::texture_upload_tail(texture);
    Bytes out(detail::upload_chain_bytes(texture, drop, tail));
    detail::write_upload_chain(texture, drop, tail, out);
    return out;
}

struct Route final {
    std::string name;
    std::function<std::optional<assets::Texture>(const std::string&)> load;
    detail::TextureLoader again;
    bool converts{}; // the first upload is not the file's own bytes: such a texture may keep its copy in main memory
};
template <class Loaded> std::optional<assets::Texture> taken(Loaded loaded) {
    if (!loaded) return std::nullopt;
    return std::move(loaded.value());
}

} // namespace

int main() {
    const std::vector<File> files{
        {"bottom-up-bgr.tga", tga(Texel::bgr, true), 1U, false, true}, {"bottom-up-bgra.tga", tga(Texel::bgra, true), 1U},
        {"top-down-bgra.tga", tga(Texel::bgra, false), 1U}, {"bottom-up-grey.tga", tga(Texel::grey, true), 1U, true, true},
        {"bottom-up-bgra.bmp", bmp(), 1U}, {"bgr.dds", dds(Texel::bgr, 1U), 1U, false, true}, {"bgra.dds", dds(Texel::bgra, 1U), 1U},
        {"rgba.dds", dds(Texel::rgba, 1U), 1U}, {"grey.dds", dds(Texel::grey, 1U), 1U, true, true},
        {"bgr-two-levels.dds", dds(Texel::bgr, 2U), 2U, false, true}, {"bgra-two-levels.dds", dds(Texel::bgra, 2U), 2U},
        {"rgba-two-levels.dds", dds(Texel::rgba, 2U), 2U}, {"grey-two-levels.dds", dds(Texel::grey, 2U), 2U, true, true},
        {"bgra-all-levels.dds", dds(Texel::bgra, 5U), 5U}, {"grey-all-levels.dds", dds(Texel::grey, 5U), 5U, true, true}};
    eawr::test::ui::TempTree tree("texture-second-upload");
    for (const auto& file : files) eawr::test::ui::write_bytes(tree.root / "art/textures" / file.name, file.bytes);
    const std::array mounts{vfs::MountSpec{"mod", tree.root, "data", {}}};
    auto mounted = vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(mounted), "the fixture file system mounts");
    if (!mounted) return 1;
    const vfs::Vfs& filesystem = mounted.value();

    const detail::TextureLoader space_again = [&](const assets::Source& source) { return taken(reload_space_texture(filesystem, source)); };
    const detail::TextureLoader land_again = [&](const assets::Source& source) { return taken(reload_land_texture(filesystem, source)); };
    const std::vector<Route> routes{
        {"ship", [&](const std::string& path) { return taken(load_texture_chained(filesystem, path, scene::TextureProcessing::colour_mip_chain)); }, space_again},
        {"sky", [&](const std::string& path) { return taken(load_environment_texture(filesystem, path)); }, space_again},
        {"land model", [&](const std::string& path) { return taken(assets::load_texture(filesystem, path)); }, land_again},
        // resolve_shader_texture (shader_activation_owner.cpp) for a map
        {"translated land material", [&](const std::string& path) -> std::optional<assets::Texture> {
            auto loaded = taken(assets::load_texture(filesystem, path));
            if (!loaded) return std::nullopt;
            auto normal = presentation::space::normalize_texture(*loaded);
            auto texture = normal ? std::move(normal.value()) : std::move(*loaded);
            name_missing_levels(texture);
            return texture;
        }, land_again, true}};

    detail::UploadIdentityPool pool(2);
    std::size_t compared = 0, released = 0, made_later = 0;
    for (const auto& route : routes) {
        for (const auto& file : files) {
            const std::string label = route.name + ", " + file.name + ": ";
            const auto say = [&label](const std::string& text) { return label + text; };
            const auto first = route.load("data/art/textures/" + file.name);
            expect(first.has_value(), say("loads").c_str());
            if (!first) continue;
            // One upload against the picture, whole and without its top level.
            const auto right = [&](const assets::Texture& texture, const std::string& which) {
                const bool whole = texture.mips.size() + (detail::texture_upload_tail(texture).empty() ? 0U : 1U) > 1U;
                const auto levels = wanted(file, whole);
                // as_uploaded leaves out what the format cannot hold, so the format may not lose what the file has.
                expect((texture.format != assets::PixelFormat::l8 || file.grey) && (texture.format != assets::PixelFormat::bgr8 || file.opaque),
                    say(which + " keeps every channel of the file").c_str());
                bool sized = !texture.mips.empty() && texture.mips.size() <= levels.size() && texture.width == wide && texture.height == high;
                for (std::size_t level = 0; sized && level < texture.mips.size(); ++level)
                    sized = texture.mips[level].width == levels[level].width && texture.mips[level].height == levels[level].height;
                expect(sized, say(which + " has the sizes of the file's levels").c_str());
                if (!sized) return;
                for (std::uint32_t drop = 0; drop < std::min<std::size_t>(2U, texture.mips.size()); ++drop, ++compared)
                    expect(upload(texture, drop) == as_uploaded(levels, file, texture.format, drop),
                        say(which + (drop ? " without the top level" : "") + " has the texels of the file").c_str());
            };
            right(*first, "the first upload");
            detail::TextureRecipe recipe(*first, route.again, detail::texture_item(*first));
            const auto reads_ahead = recipe.reader(); // a worker that was asked before the copy went
            recipe.uploaded(&pool);
            detail::TextureRecipe::settle_all();
            released += recipe.retained() == nullptr;
            expect(route.converts || recipe.retained() == nullptr, say("the copy leaves main memory after the upload").c_str());
            const auto demanded = recipe.read();
            const auto worker = recipe.reader();
            const std::array<std::pair<std::string, std::shared_ptr<const assets::Texture>>, 3> reads{{{"the second upload", demanded},
                {"the second upload by a worker", worker ? worker() : nullptr}, {"an upload by a worker asked earlier", reads_ahead ? reads_ahead() : nullptr}}};
            for (const auto& [which, texture] : reads) {
                expect(texture != nullptr, say(which + " finds the file").c_str());
                if (!texture) continue;
                expect(texture->mips.size() == first->mips.size() && texture->format == first->format, say(which + " has the same levels and format").c_str());
                right(*texture, which);
                // The levels that a worker makes after the upload (chain_start): there after the second upload as after the first.
                if (!first->source.chain_wanted) continue;
                auto completed = *texture;
                expect(texture->source.chain_wanted && assets::extend_mip_chain(completed, texture->source.generated_chain)
                        && completed.mips.back().width == 1U && completed.mips.back().height == 1U, say(which + " gets its missing levels made").c_str());
                right(completed, which + " with the made levels");
                ++made_later;
            }
        }
    }
    expect(released != 0U && made_later != 0U, "the copy goes and the levels are made later at least once");
    std::cout << "second upload: " << routes.size() << " routes, " << files.size() << " files, " << compared << " uploads compared with the picture, "
              << released << " copies released, " << made_later << " with levels made later\n";
    return eawr::test::ui::failures() == 0 ? 0 : 1;
}
