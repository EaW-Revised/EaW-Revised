// A ship texture whose smaller levels were generated at load must not keep its copy in main memory after the upload in a
// space battle. The two loaders are the real ones: the ship compose loads the texture (load_texture_chained), and the space
// renderer reads it back for the check (reload_space_texture, which makes the same levels again). A test with a stand-in
// loader that returns the file's levels alone cannot see the two disagree.
#include "../../ui/ui_test_support.hpp"
#include "compose_texture_cache.hpp"
#include "environment_texture.hpp"
#include "texture_recipe.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace eawr;
using namespace eawr::presentation::godot_backend;
using detail::TextureRecipe;
using eawr::test::ui::expect;

constexpr std::string_view path = "data/art/textures/hull.dds";
constexpr std::string_view partial_path = "data/art/textures/lights.dds"; // two levels in the file
constexpr std::uint32_t edge = 16;

void u32(std::vector<std::byte>& out, const std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8) out.push_back(static_cast<std::byte>((value >> shift) & 255U));
}

// A 32-bit DDS with its first `levels` levels; `seed` varies the pixels.
std::vector<std::byte> dds(const std::uint32_t seed, const std::uint32_t levels = 1) {
    std::vector<std::byte> out;
    for (const std::uint32_t value : {0x20534444U, 124U, 0x2100fU, edge, edge, edge * 4U, 0U, levels}) u32(out, value);
    for (int index = 0; index < 11; ++index) u32(out, 0);
    for (const std::uint32_t value : {32U, 0x41U, 0U, 32U, 0x00ff0000U, 0x0000ff00U, 0x000000ffU, 0xff000000U, 0x1000U}) u32(out, value);
    for (int index = 0; index < 4; ++index) u32(out, 0);
    for (std::uint32_t level = 0; level < levels; ++level)
        for (std::uint32_t pixel = 0; pixel < (edge >> level) * (edge >> level); ++pixel)
            u32(out, (pixel * 2654435761U) ^ ((seed + level) * 40503U));
    return out;
}

bool same_levels(const assets::Texture& a, const assets::Texture& b) {
    if (a.mips.size() != b.mips.size()) return false;
    for (std::size_t level = 0; level < a.mips.size(); ++level)
        if (a.mips[level].bytes != b.mips[level].bytes) return false;
    return true;
}

} // namespace

int main() {
    eawr::test::ui::TempTree tree("space-texture-release");
    const auto file = tree.root / "art/textures/hull.dds";
    eawr::test::ui::write_bytes(file, dds(1));
    eawr::test::ui::write_bytes(tree.root / "art/textures/lights.dds", dds(1, 2));
    const std::array mounts{vfs::MountSpec{"mod", tree.root, "data", {}}};
    auto mounted = vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(mounted), "the fixture file system mounts");
    if (!mounted) return 1;
    const vfs::Vfs& filesystem = mounted.value();
    // The space renderer's texture loader (EnvironmentView::prepare_renderer).
    const detail::TextureLoader loader = [&filesystem](const assets::Source& source) -> std::optional<assets::Texture> {
        auto loaded = reload_space_texture(filesystem, source);
        if (!loaded) return std::nullopt;
        return std::move(loaded.value());
    };
    const detail::TextureLoader plain_loader = [&filesystem](const assets::Source& source) -> std::optional<assets::Texture> {
        auto loaded = load_environment_texture(filesystem, source.logical_path);
        if (!loaded) return std::nullopt;
        return std::move(loaded.value());
    };
    const auto uploaded_as = [&](const scene::TextureProcessing processing, const std::string_view from = path) {
        auto loaded = load_texture_chained(filesystem, from, processing);
        expect(static_cast<bool>(loaded), "the ship compose loads the fixture");
        return loaded ? std::move(loaded.value()) : assets::Texture{};
    };

    detail::UploadIdentityPool pool(2);
    for (const bool async : {false, true}) {
        TextureRecipe::set_async_verify(async);
        const std::string mode = async ? " (worker check)" : " (check on the uploading thread)";
        for (const auto processing : {scene::TextureProcessing::colour_mip_chain, scene::TextureProcessing::normal_mip_chain,
                                      scene::TextureProcessing::compensated_light_mip_chain}) {
            const assets::Texture ship = uploaded_as(processing);
            expect(ship.source.authored_levels == 1 && ship.mips.size() == 5, "the fixture's chain is generated at load");
            TextureRecipe recipe(ship, loader, detail::texture_item(ship));
            recipe.uploaded(&pool);
            TextureRecipe::settle_all();
            expect(recipe.retained() == nullptr,
                ("a ship texture with a generated chain leaves main memory after its upload" + mode).c_str());
            const auto again = recipe.read();
            expect(again && same_levels(*again, ship), ("a later read gives every uploaded level back" + mode).c_str());
            if (!again) continue;
            const auto item = detail::texture_item(*again);
            expect(item.key == recipe.item().key && item.check == recipe.item().check,
                ("and it is the same texture on the graphics card" + mode).c_str());
        }
        // A glowing surface's levels are brightened. A loader that makes the plain ones cannot give them back: the copy stays.
        const assets::Texture glow = uploaded_as(scene::TextureProcessing::compensated_light_mip_chain);
        TextureRecipe kept(glow, plain_loader, detail::texture_item(glow));
        kept.uploaded(&pool);
        TextureRecipe::settle_all();
        expect(kept.retained() != nullptr, ("a chain the loader does not reproduce keeps its copy" + mode).c_str());
        const auto served = kept.read();
        expect(served && same_levels(*served, glow), ("and that copy is what a later read gives" + mode).c_str());
        // A glowing surface whose file has a few levels of its own gets no others, and none on a later read either.
        const assets::Texture partial = uploaded_as(scene::TextureProcessing::compensated_light_mip_chain, partial_path);
        expect(partial.source.authored_levels == 0 && partial.mips.size() == 2, "the partial chain is drawn as the file has it");
        TextureRecipe as_file(partial, loader, detail::texture_item(partial));
        as_file.uploaded(&pool);
        TextureRecipe::settle_all();
        const auto file_again = as_file.read();
        expect(as_file.retained() == nullptr && file_again && same_levels(*file_again, partial),
            ("a partial chain leaves main memory and comes back as it was" + mode).c_str());
    }

    // Over the card's budget a ship leaves the card and comes back in the frame that asks for it: that frame must not make the
    // levels again. `here` counts the loader calls on this thread, which stands for the frame thread.
    TextureRecipe::set_async_verify(true);
    std::atomic<int> here{0}, elsewhere{0};
    const detail::TextureLoader counted = [&, frame = std::this_thread::get_id()](const assets::Source& source) {
        ++(std::this_thread::get_id() == frame ? here : elsewhere);
        return loader(source);
    };
    const auto wait = [](const TextureRecipe& recipe) {
        for (int turn = 0; turn < 10000 && !recipe.restored(); ++turn) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return recipe.restored();
    };
    for (const auto processing : {scene::TextureProcessing::colour_mip_chain, scene::TextureProcessing::compensated_light_mip_chain}) {
        const assets::Texture ship = uploaded_as(processing);
        {
            TextureRecipe recipe(ship, counted, detail::texture_item(ship));
            recipe.uploaded(&pool);
            TextureRecipe::settle_all();
            here = 0;
            expect(recipe.retained() == nullptr && recipe.read() && here == 1, "a released copy is made again by the thread that reads it");
            here = elsewhere = 0;
            recipe.keep_generated(pool);
            expect(wait(recipe) && here == 0 && elsewhere == 1, "over budget the copy comes back on a worker");
            const auto again = recipe.read();
            expect(again && same_levels(*again, ship) && again.get() == recipe.retained() && here == 0, "and the frame reads that copy");
            recipe.uploaded(&pool);
            TextureRecipe::settle_all();
            expect(recipe.retained() != nullptr, "it stays when the ship is on the card again");
        }
        {
            TextureRecipe recipe(ship, counted, detail::texture_item(ship));
            recipe.keep_generated(pool);
            here = elsewhere = 0;
            recipe.uploaded(&pool);
            TextureRecipe::settle_all();
            expect(recipe.retained() != nullptr && recipe.read() && here == 0 && elsewhere == 0, "a ship uploaded over budget keeps its copy");
        }
        {
            TextureRecipe recipe(ship, counted, detail::texture_item(ship));
            recipe.uploaded(&pool);
            recipe.keep_generated(pool); // the check may still be under way, or done and the copy not yet released
            TextureRecipe::settle_all();
            here = 0;
            expect(wait(recipe) && recipe.retained() != nullptr && recipe.read() && here == 0, "a check under way does not release the copy");
        }
    }
    {
        // Its file has every level it is drawn with: reading it again is cheap, so it is released as before.
        const assets::Texture partial = uploaded_as(scene::TextureProcessing::compensated_light_mip_chain, partial_path);
        TextureRecipe recipe(partial, counted, detail::texture_item(partial));
        recipe.keep_generated(pool);
        recipe.uploaded(&pool);
        TextureRecipe::settle_all();
        expect(recipe.retained() == nullptr && recipe.read(), "a texture without generated levels is released over budget too");
    }

    // A file that changes after the release is refused, not drawn in place of the uploaded pixels.
    const assets::Texture ship = uploaded_as(scene::TextureProcessing::colour_mip_chain);
    TextureRecipe changed(ship, loader, detail::texture_item(ship));
    changed.uploaded(&pool);
    TextureRecipe::settle_all();
    eawr::test::ui::write_bytes(file, dds(2));
    expect(changed.retained() == nullptr && !changed.read(), "a file changed after the release is refused");
    changed.keep_generated(pool);
    expect(wait(changed) && changed.retained() == nullptr && !changed.read(), "and it does not come back over budget either");
    TextureRecipe::set_async_verify(true);
    return eawr::test::ui::failures() == 0 ? 0 : 1;
}
