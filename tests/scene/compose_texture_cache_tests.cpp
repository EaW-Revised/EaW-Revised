#include "compose_texture_cache.hpp"
#include "family_textures.hpp"
#include "missing_texture.hpp"
#include "surface_texture_plan.hpp"

#include "bc3_fixture.hpp"
#include "environment_texture.hpp"
#include "texture_prefetch_policy.hpp"
#include "eawr/assets/texture_chain.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/scene/texture_prefetch.hpp"
#include "eawr/vfs/vfs.hpp"
#include "gpu_memory_ledger.hpp"
#include "texture_mip_tail.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

using eawr::presentation::godot_backend::ComposeTextureCache;

int failures = 0;

void expect(const bool condition, const std::string_view message) {
    if (condition) return;
    ++failures;
    std::cerr << "FAIL: " << message << '\n';
}

constexpr std::uint64_t kib = 1ULL << 10U;
constexpr std::uint64_t mib = 1ULL << 20U;

eawr::assets::Texture texture_of(const std::uint64_t bytes) {
    eawr::assets::Texture texture;
    texture.width = 4;
    texture.height = 4;
    eawr::assets::MipLevel level;
    level.width = 4;
    level.height = 4;
    level.bytes.assign(static_cast<std::size_t>(bytes), std::byte{7});
    texture.mips.push_back(std::move(level));
    return texture;
}

// Mirrors the call in upload_surface; the loader counts its own invocations.
std::shared_ptr<const eawr::assets::Texture> fetch(ComposeTextureCache& cache, const std::string& path,
    const std::uint64_t bytes, std::uint64_t& loader_calls) {
    return cache.get(path, [&]() -> std::optional<eawr::assets::Texture> {
        ++loader_calls;
        return texture_of(bytes);
    });
}

void menu_plan_preserves_needed_pixels_within_budget() {
    using Processing = eawr::scene::TextureProcessing;
    constexpr auto colour = Processing::colour_mip_chain;
    constexpr auto normal = Processing::normal_mip_chain;
    const auto key = [](const std::string& path, const Processing processing) {
        return ComposeTextureCache::key(path, processing);
    };
    ComposeTextureCache cache(128);
    cache.plan_use("Hull.DDS", colour, 0);
    cache.plan_use("body.dds", colour, 1);
    cache.plan_use("wing.dds", colour, 2);
    cache.plan_use("HULL.dds", colour, 3);
    std::uint64_t calls = 0;
    cache.begin_decision(0);
    const auto shared = fetch(cache, key("Hull.DDS", colour), 64, calls);
    cache.begin_decision(1);
    fetch(cache, key("body.dds", colour), 64, calls);
    cache.begin_decision(2);
    fetch(cache, key("wing.dds", colour), 64, calls);
    cache.begin_decision(3);
    expect(fetch(cache, key("hull.dds", colour), 64, calls) == shared && calls == 3,
        "an older texture needed later survives an intervening one-use upload, independent of path case");
    expect(cache.stats().peak_held_bytes == 128 && cache.stats().evictions == 1, "the menu plan obeys the same cap");
    expect(fetch(cache, key("Hull.DDS", normal), 64, calls) != shared && calls == 4,
        "different processing of the same path still loads independently");
    fetch(cache, key("body.dds", colour), 64, calls);
    expect(calls == 5 && cache.stats().redecodes == 1, "an unexpected later request still decodes an evicted texture");
    fetch(cache, "large", 192, calls);
    expect(cache.stats().held_bytes == 192, "one oversized texture may still stand alone");
    fetch(cache, "next", 16, calls);
    expect(cache.stats().held_bytes == 16, "the next request replaces the oversized texture");

    ComposeTextureCache ordinary(128);
    const auto first = fetch(ordinary, "Hull.DDS", 64, calls);
    expect(fetch(ordinary, "hull.dds", 64, calls) != first, "caches without a menu plan keep exact keys");
}

void menu_releases_completed_holds_before_the_budget_fills() {
    constexpr auto raw = eawr::scene::TextureProcessing::none;
    ComposeTextureCache cache(512);
    cache.plan_use("shared", raw, 9);
    cache.plan_use("finished", raw, 1);
    cache.plan_use("current", raw, 8);
    std::uint64_t calls = 0;
    cache.begin_decision(1);
    const auto unplanned = fetch(cache, "turret", 96, calls);
    const auto shared = fetch(cache, "shared", 32, calls);
    const auto finished = fetch(cache, "finished", 128, calls);
    const auto current = fetch(cache, "current", 16, calls);
    const auto attachment = fetch(cache, "extra", 16, calls);
    cache.begin_decision(8);
    expect(cache.stats().held_bytes == 160 && cache.stats().evictions == 1,
        "the plan releases completed pixels even below the hard cap");
    expect(fetch(cache, "SHARED", 32, calls) == shared && fetch(cache, "current", 16, calls) == current
        && fetch(cache, "extra", 16, calls) == attachment && fetch(cache, "turret", 96, calls) == unplanned
        && calls == 5, "current and future consumers and unplanned attachments survive");
    expect(finished->mips.front().bytes.size() == 128 && fetch(cache, "finished", 128, calls) != finished
        && cache.stats().redecodes == 1, "an outstanding upload remains valid and an unexpected use reloads");

    ComposeTextureCache ordinary(512);
    fetch(ordinary, "ordinary", 128, calls);
    ordinary.begin_decision(8);
    expect(ordinary.stats().held_bytes == 128, "the release pass requires a menu plan");
}

void failed_base_does_not_replace_a_flat_normal() {
    using namespace eawr::presentation::godot_backend;
    using eawr::scene::TextureProcessing;
    ComposeTextureCache cache; // an ordinary arrival without read-ahead or translation
    const std::string path = "data/art/textures/broken.dds";
    const auto base = cache.get(cache.adapter_key(path, TextureProcessing::colour_mip_chain),
        [] { return std::optional{missing_texture()}; });
    expect(base && base->width > 1, "an unreadable base uses the checkerboard");

    eawr::presentation::MaterialDescription material{};
    material.bindings.push_back({"NormalTexture", path});
    constexpr auto flat = legacy::TexturePlaceholder::flat_normal;
    const std::array sampled{legacy::TextureBinding{"NormalTexture", flat}};
    bool attempted = false;
    const auto bound = family_binding_textures(material, sampled, [&](std::string_view name) {
        return cache.get(cache.adapter_key(std::string(name), TextureProcessing::normal_mip_chain),
            [&]() -> std::optional<eawr::assets::Texture> {
                attempted = true;
                return std::nullopt;
            });
    });
    const auto normal = family_placeholder_texture(flat);
    expect(attempted && bound.size() == 1 && !bound.front().cached
        && bound.front().image().mips.front().bytes == normal.mips.front().bytes,
        "an unreadable normal at the same path uses its own flat normal");
}

void shared_binding_survives_eviction() {
    using namespace eawr::presentation::godot_backend;
    ComposeTextureCache cache(64);
    std::uint64_t calls = 0;
    auto first = fetch(cache, "normal", 64, calls);
    const std::weak_ptr<const eawr::assets::Texture> weak = first;
    eawr::presentation::MaterialDescription material{};
    material.bindings.push_back({"NormalTexture", std::string("normal")});
    material.bindings.push_back({"GlossTexture", std::string("missing")});
    const std::array sampled{legacy::TextureBinding{"NormalTexture"}, legacy::TextureBinding{"GlossTexture"}};
    {
        const auto bound = family_binding_textures(material, sampled, [&](std::string_view name) {
            return name == "normal" ? first : std::shared_ptr<const eawr::assets::Texture>{};
        });
        expect(bound.size() == 2, "both authored samplers have a binding");
        if (bound.size() != 2) return;
        expect(&bound.front().image() == first.get(), "family upload references the exact cached texture");
        expect(!bound.back().cached && bound.back().image().width == 1, "failed lookup retains the placeholder");
        first.reset();
        fetch(cache, "other", 64, calls);
        expect(cache.stats().evictions == 1 && !weak.expired() && bound.front().image().mips.front().bytes.size() == 64,
               "the in-progress upload owns the original pixels across eviction");
    }
    expect(weak.expired(), "the evicted pixels are released after the upload");
}

void unbounded_holds_everything() {
    ComposeTextureCache cache; // the behaviour of earlier builds
    std::uint64_t calls = 0;
    for (int index = 0; index < 100; ++index) fetch(cache, "t" + std::to_string(index), 64 * kib, calls);
    const auto& stats = cache.stats();
    expect(calls == 100 && stats.decodes == 100, "an unbounded cache decodes each path once");
    expect(stats.evictions == 0 && stats.redecodes == 0, "an unbounded cache never evicts");
    expect(stats.held_bytes == 100 * 64 * kib && stats.peak_held_bytes == 100 * 64 * kib,
        "an unbounded cache holds every texture");
    fetch(cache, "t0", 64 * kib, calls);
    expect(calls == 100 && cache.stats().hits == 1, "a held path is served without a decode");
}

void bounded_release_keeps_the_budget() {
    // A scene of 200 models, each with 4 textures used back to back (three surfaces per texture), 512 KiB per texture.
    constexpr std::uint64_t texture_bytes = 512 * kib;
    constexpr std::uint64_t budget = 4 * mib; // eight textures
    ComposeTextureCache cache(budget);
    std::uint64_t calls = 0;
    for (int model = 0; model < 200; ++model) {
        for (int surface = 0; surface < 3; ++surface)
            for (int texture = 0; texture < 4; ++texture)
                fetch(cache, "m" + std::to_string(model) + "_" + std::to_string(texture), texture_bytes, calls);
    }
    const auto& stats = cache.stats();
    expect(stats.peak_held_bytes <= budget, "the held bytes never pass the budget");
    expect(stats.held_bytes <= budget, "the held bytes at the end are within the budget");
    expect(stats.decodes == 800 && calls == 800, "back-to-back reuse inside a model costs no repeat decode");
    expect(stats.redecodes == 0, "no path is decoded twice");
    expect(stats.evictions == 800 - 8, "everything over the budget leaves, oldest first");
    expect(stats.hits == 800 * 2, "the other two surfaces of every texture hit");
}

void least_recently_used_leaves_first() {
    ComposeTextureCache cache(3 * 64 * kib);
    std::uint64_t calls = 0;
    fetch(cache, "a", 64 * kib, calls);
    fetch(cache, "b", 64 * kib, calls);
    fetch(cache, "c", 64 * kib, calls);
    fetch(cache, "a", 64 * kib, calls);  // a is now the most recent; b is the oldest
    fetch(cache, "d", 64 * kib, calls);  // evicts b
    expect(cache.stats().evictions == 1, "one entry left for the fourth texture");
    const auto before = calls;
    fetch(cache, "a", 64 * kib, calls);
    fetch(cache, "c", 64 * kib, calls);
    fetch(cache, "d", 64 * kib, calls);
    expect(calls == before, "a, c and d are still held");
    fetch(cache, "b", 64 * kib, calls);
    expect(calls == before + 1 && cache.stats().redecodes == 1, "the evicted path decodes again and is counted");
}

void oversized_texture_is_held_until_the_next_request() {
    ComposeTextureCache cache(64 * kib);
    std::uint64_t calls = 0;
    const auto big = fetch(cache, "big", 256 * kib, calls);
    expect(big && cache.stats().held_bytes == 256 * kib, "a texture over the budget stays while it is the newest");
    fetch(cache, "big", 256 * kib, calls);
    expect(calls == 1, "and serves its next surface without a decode");
    fetch(cache, "small", 16 * kib, calls);
    expect(cache.stats().held_bytes == 16 * kib && cache.stats().evictions == 1, "the next request releases it");
    expect(big->mips.front().bytes.size() == 256 * kib, "a caller keeps a valid texture after the eviction");
}

void zero_budget_holds_only_the_newest() {
    ComposeTextureCache cache(0);
    std::uint64_t calls = 0;
    fetch(cache, "a", kib, calls);
    fetch(cache, "b", kib, calls);
    expect(cache.stats().held_bytes == kib && cache.stats().evictions == 1, "a zero budget keeps one entry");
}

void failed_loads_are_not_held() {
    ComposeTextureCache cache(mib);
    std::uint64_t calls = 0;
    const auto missing = cache.get("gone", [&]() -> std::optional<eawr::assets::Texture> {
        ++calls;
        return std::nullopt;
    });
    expect(!missing && cache.stats().decodes == 0 && cache.stats().held_bytes == 0, "a failed decode holds nothing");
    static_cast<void>(cache.get("gone", [&]() -> std::optional<eawr::assets::Texture> {
        ++calls;
        return std::nullopt;
    }));
    expect(calls == 2, "the next request tries again");
}

void budget_can_change_between_requests() {
    ComposeTextureCache cache;
    std::uint64_t calls = 0;
    fetch(cache, "a", 64 * kib, calls);
    fetch(cache, "b", 64 * kib, calls);
    cache.set_budget(64 * kib);
    fetch(cache, "c", 64 * kib, calls);
    expect(cache.stats().held_bytes == 64 * kib && cache.stats().evictions == 2, "a lower budget applies on the next request");
}

// #5989: the single-level BC3 texture of a MeshAdditive surface reaches the renderer's upload with a full chain, built by
// the read-ahead; anything else, and everything composed without a read-ahead, arrives as it was decoded.
namespace fs = std::filesystem;

struct LightTree final {
    fs::path root;
    LightTree() {
        root = fs::temp_directory_path()
            / ("eawr_compose_chain_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(root / "art" / "textures");
    }
    ~LightTree() {
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }
    LightTree(const LightTree&) = delete;
    LightTree& operator=(const LightTree&) = delete;
    void write(const std::string& name, const std::vector<char>& bytes) const {
        std::ofstream file(root / "art" / "textures" / name, std::ios::binary);
        file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
};

void repeated_placements_plan_only_the_first_surface_upload() {
    using eawr::presentation::godot_backend::SurfaceTexturePlan;
    SurfaceTexturePlan plan;
    eawr::scene::Surface surface;
    surface.effect_missing = true;
    expect(!plan.needs_textures("shared", surface, false), "missing effects do not claim an upload");
    surface.effect_missing = false;
    surface.mesh_name = "STEALTH";
    surface.shader = "MeshShield.fx";
    expect(!plan.needs_textures("shared", surface, true), "a cloak shell leaves the ordinary upload unclaimed");
    unsigned requests = 0;
    for (unsigned placement = 0; placement < 4096; ++placement) {
        if (plan.needs_textures("shared", surface, false)) ++requests;
    }
    expect(requests == 1, "all placements sharing the same upload offer its textures once");
    expect(plan.needs_textures("other", surface, false), "the same indices on another model are a different upload");
    ++surface.mesh_index;
    expect(plan.needs_textures("shared", surface, false), "a new mesh still plans its textures");
    ++surface.submesh_index;
    expect(plan.needs_textures("shared", surface, false), "a new submesh still plans its textures");
    plan.clear();
    expect(plan.needs_textures("shared", surface, false), "a fresh batch has its own uploads");
}

void ship_materials_choose_their_chain() {
    using eawr::presentation::godot_backend::texture_processing_for;
    using eawr::scene::TextureProcessing;
    std::size_t opaque = 0, transparent = 0;
    for (const auto& selector : eawr::scene::legacy_selectors()) {
        const bool additive = selector.program == "MeshAdditive.fx" || selector.program == "MeshAdditive2x.fx"
            || selector.program == "MeshAdditiveOffset.fx" || selector.program == "MeshAdditiveVColor.fx"
            || selector.program == "RSkinAdditive.fx";
        const auto want = additive ? TextureProcessing::compensated_light_mip_chain
            : selector.transparent ? TextureProcessing::none : TextureProcessing::colour_mip_chain;
        expect(texture_processing_for(selector) == want, "each material selects its chain: " + std::string(selector.program));
        (selector.transparent ? transparent : opaque) += 1;
    }
    expect(opaque > 0 && transparent > 0, "the selector table has both kinds");
    // Additive lights receive compensated chains by default.
    for (const char* program : {"MeshAdditive.fx", "MeshAdditive2x.fx", "MeshAdditiveOffset.fx", "MeshAdditiveVColor.fx", "RSkinAdditive.fx"}) {
        const auto* selector = eawr::scene::find_legacy_selector(program);
        if (selector != nullptr) expect(texture_processing_for(*selector) == TextureProcessing::compensated_light_mip_chain, std::string(program) + " asks for compensated chains");
    }
    const auto* hull = eawr::scene::find_legacy_selector("MeshGloss.fx");
    expect(hull != nullptr && texture_processing_for(*hull) == TextureProcessing::colour_mip_chain, "MeshGloss.fx asks for a chain");
    expect(ComposeTextureCache::key("data/a.dds", TextureProcessing::none) == "data/a.dds"
               && ComposeTextureCache::key("data/a.dds", TextureProcessing::colour_mip_chain) != "data/a.dds"
               && ComposeTextureCache::key("data/a.dds", TextureProcessing::normal_mip_chain) != "data/a.dds"
               && ComposeTextureCache::key("data/a.dds", TextureProcessing::normal_mip_chain)
                   != ComposeTextureCache::key("data/a.dds", TextureProcessing::colour_mip_chain),
           "the held key tells the three forms of one file apart");
}

// #6725: the alpha-blended base textures and every sampled family binding besides the normal maps are chained too.
void other_bindings_and_alpha_blended_textures_choose_their_chain() {
    using eawr::presentation::godot_backend::binding_processing_for;
    using eawr::presentation::godot_backend::sampled_bindings;
    using eawr::presentation::godot_backend::space_base_processing_for;
    using eawr::presentation::godot_backend::texture_processing_for;
    using eawr::scene::TextureProcessing;
    std::size_t blended = 0;
    for (const auto& selector : eawr::scene::legacy_selectors()) {
        const bool additive = selector.program == "MeshAdditive.fx" || selector.program == "MeshAdditive2x.fx"
            || selector.program == "MeshAdditiveOffset.fx" || selector.program == "MeshAdditiveVColor.fx"
            || selector.program == "RSkinAdditive.fx";
        if (selector.transparent && !additive) {
            ++blended;
            expect(space_base_processing_for(selector) == TextureProcessing::colour_mip_chain,
                   "an alpha-blended material's base texture gets the plain chain in the space compose: " + std::string(selector.program));
            expect(texture_processing_for(selector) == TextureProcessing::none,
                   "the shared policy the galaxy scene uses keeps no chain for it: " + std::string(selector.program));
        }
    }
    expect(blended > 0, "the selector table has alpha-blended materials");
    // A row without a shader would leave its surfaces undrawn. The three oldest programs have theirs in the renderer itself.
    for (const auto& selector : eawr::scene::legacy_selectors()) {
        const bool older = selector.program == "MeshGloss.fx" || selector.program == "RSkinGloss.fx" || selector.program == "MeshAlpha.fx";
        const auto* family = eawr::presentation::godot_backend::legacy::find_family(selector.program, selector.technique);
        expect((family != nullptr) != older, "a shader of ours stands behind the row: " + std::string(selector.program));
        expect(family == nullptr || (family->pass_name == selector.pass && (selector.transparent ? family->transparent : family->opaque)),
               "and draws the row's pass: " + std::string(selector.program));
    }
    expect(binding_processing_for(true) == TextureProcessing::normal_mip_chain, "a normal map gets the normal chain");
    expect(binding_processing_for(false) == TextureProcessing::colour_mip_chain, "any other sampled texture gets the plain chain");
    std::size_t gloss_like = 0, normals = 0;
    for (const auto& selector : eawr::scene::legacy_selectors()) {
        for (const auto& binding : sampled_bindings(selector)) {
            (binding.normal ? normals : gloss_like) += 1;
        }
    }
    expect(gloss_like > 0, "some family samples a gloss, specular, wave or distortion texture besides the normal maps");
    expect(normals > 0, "some family samples a normal map");
    const auto* gloss = eawr::scene::find_legacy_selector("MeshGlossColorize.fx");
    expect(gloss != nullptr && sampled_bindings(*gloss).size() == 1 && !sampled_bindings(*gloss)[0].normal
               && sampled_bindings(*gloss)[0].name == "GlossTexture",
           "the gloss family's GlossTexture is a non-normal sampled binding");
}

void hull_textures_reach_the_renderer_with_a_full_chain() {
    using eawr::presentation::godot_backend::texture_processing_for;
    using eawr::scene::TextureProcessing;
    constexpr std::uint32_t side = 256;
    const auto colour = eawr::testing::single_level_bc3(side);
    const auto normal = eawr::testing::single_level_bc3_of(side, eawr::testing::normal_texels(side));
    LightTree tree;
    tree.write("hull.dds", eawr::testing::dds_bc3_bytes(colour));
    tree.write("hull_normal.dds", eawr::testing::dds_bc3_bytes(normal));
    const std::array mounts{eawr::vfs::MountSpec{"base", tree.root, "data", {}}};
    auto mounted = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(mounted), "the fixture mounts");
    if (!mounted) return;
    const auto vfs = std::move(mounted).value();
    const std::string base_path = "data/art/textures/hull.dds";
    const std::string normal_path = "data/art/textures/hull_normal.dds";
    const auto* hull = eawr::scene::find_legacy_selector("MeshGloss.fx");
    const auto* light = eawr::scene::find_legacy_selector("MeshAdditive.fx");
    expect(hull != nullptr && light != nullptr, "both selectors exist");
    if (hull == nullptr || light == nullptr) return;
    const auto on_disk = eawr::assets::load_texture(vfs, base_path);
    expect(on_disk && on_disk.value().mips.size() == 1, "the fixture texture is single-level on disk");

    // The same calls upload_surface makes, with the read-ahead the initial compose starts.
    const auto upload_texture = [&](ComposeTextureCache& cache, const std::string& path, const TextureProcessing processing) {
        return cache.get(cache.adapter_key(path, processing), [&]() -> std::optional<eawr::assets::Texture> {
            auto decoded = cache.decode(vfs, path, processing);
            return decoded ? std::optional<eawr::assets::Texture>(std::move(decoded.value())) : std::nullopt;
        });
    };
    {
        // The hull's family reads its normal first. The translated effect overrides the
        // default for that slot and reads a second texture absent from the family.
        eawr::scene::TexturePrefetchOptions options;
        options.fixed_readers = 1;
        eawr::scene::TexturePrefetch prefetch(vfs, options);
        ComposeTextureCache cache;
        cache.set_prefetch(&prefetch);
        const std::array bindings{eawr::scene::TextureBinding{"NormalTexture", "Hull_Normal.tga", normal_path}};
        cache.plan_use(normal_path, TextureProcessing::normal_mip_chain, 0);
        prefetch.offer(normal_path, 0, TextureProcessing::normal_mip_chain);
        const auto extra = cache.plan_shader_sampler(vfs, bindings, "NormalTexture", "hull.dds", 0);
        const auto detail = cache.plan_shader_sampler(vfs, bindings, "DetailTexture", "hull.dds", 0);
        expect(detail == base_path, "an effect-only default is offered before the first upload");
        expect(cache.plan_shader_sampler(vfs, bindings, "Unset", "", 0).empty(), "an unset texel has no file");
        // The count of what a battle needs asks for the same files without starting a read.
        expect(ComposeTextureCache::shader_file(vfs, bindings, "NormalTexture", "hull.dds") == normal_path
            && ComposeTextureCache::shader_file(vfs, bindings, "DetailTexture", "hull.dds") == base_path
            && ComposeTextureCache::shader_file(vfs, {}, "NormalTexture", "hull.dds") == base_path
            && ComposeTextureCache::shader_file(vfs, bindings, "Unset", "").empty(), "the model's file wins over the default of the effect");
        const auto family = upload_texture(cache, normal_path, TextureProcessing::normal_mip_chain);
        const auto translated = cache.shader_texture(vfs, ComposeTextureCache::shader_path(vfs, bindings[0].declared));
        const auto sampled = cache.shader_texture(vfs, base_path);
        prefetch.finish();
        const auto counts = prefetch.stats();
        expect(family && translated && sampled && counts.unplanned == 0,
               "every file the translated surface reads has the right processing in the plan");
        if constexpr (!eawr::assets::renormalize_normal_chains) {
            expect(extra.empty() && translated == family && counts.planned == 2 && cache.stats().decodes == 2,
                   "one read-ahead key and one decoded image per file for identical box filters");
        } else {
            expect(extra == normal_path && translated != family && counts.planned == 3,
                   "a renormalizing family filter cannot replace a plain colour chain");
        }
    }
    {
        eawr::scene::TexturePrefetchOptions options;
        options.fixed_readers = 1;
        eawr::scene::TexturePrefetch prefetch(vfs, options);
        ComposeTextureCache cache;
        cache.set_prefetch(&prefetch);
        prefetch.offer(base_path, 0, texture_processing_for(*hull));
        prefetch.offer(normal_path, 0, TextureProcessing::normal_mip_chain);
        prefetch.offer(base_path, 1, texture_processing_for(*light));
        for (int i = 0; i < 500 && prefetch.stats().decoded < 3; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        expect(prefetch.stats().decoded == 3, "the reader decodes all three entries before the compose asks");
        const auto base = upload_texture(cache, base_path, texture_processing_for(*hull));
        expect(base && base->mips.size() == 9, "the single-level base texture of an opaque material reaches the upload with all nine levels");
        expect(cache.for_mount(vfs) == &cache && cache.shader_texture(vfs, base_path) == base,
               "a translated sampler shares the adapter's immutable colour chain");
        expect(cache.stats().decodes == 1, "the shared sampler does not decode twice");
        if (base && base->mips.size() == 9) {
            expect(base->mips[0].bytes == colour.mips[0].bytes, "its top level is the file's, byte for byte");
            expect(eawr::presentation::godot_backend::detail::texture_mip_tail_bytes(*base) == 0, "the renderer has no tail left to fill in");
            expect(base->mips.back().width == 1 && base->mips.back().height == 1, "the chain ends at 1 x 1");
        }
        const auto normals = upload_texture(cache, normal_path, TextureProcessing::normal_mip_chain);
        expect(normals && normals->mips.size() == 9, "its normal map reaches the upload with all nine levels");
        if (normals && normals->mips.size() == 9) {
            const auto coarse = eawr::assets::decode_blocks(eawr::assets::PixelFormat::bc3, normals->mips[4].bytes, normals->mips[4].width,
                                                            normals->mips[4].height);
            double length = 0.0;
            for (std::size_t i = 0; i + 3 < coarse.size(); i += 4) {
                double sum = 0.0;
                for (std::size_t c = 0; c < 3; ++c) sum += std::pow((static_cast<double>(coarse[i + c]) - 127.5) / 127.5, 2.0);
                length += std::sqrt(sum);
            }
            length /= static_cast<double>(coarse.size() / 4U);
            if (eawr::assets::renormalize_normal_chains) expect(length > 0.92 && length < 1.08, "and its coarse levels still hold unit normals (" + std::to_string(length) + ")");
            else expect(length < 0.9, "and its coarse levels are the plain box average, shorter than unit (" + std::to_string(length) + ")");
        }
        const auto lights = upload_texture(cache, base_path, texture_processing_for(*light));
        expect(lights && lights->mips.size() == 9 && lights->mips[0].bytes == colour.mips[0].bytes,
               "the same file under an additive effect receives a chain and keeps its authored level");
        prefetch.finish();
        const auto stats = prefetch.stats();
        expect(stats.chained == 3 && stats.chained_by_loader == 0, "all chains were built by a reader, not the loader");
        expect(stats.chain_added_bytes == 2 * eawr::assets::mip_chain_added_bytes(colour) + eawr::assets::mip_chain_added_bytes(normal),
               "and added the bytes the model predicts");
    }
    {
        // One live ship, many surfaces. Count actual full hash passes, including the first decode.
        namespace profile = eawr::core::load_profile;
        auto reference = colour;
        eawr::assets::want_mip_chain(reference, eawr::assets::ChainKind::colour);
        const auto expected = eawr::assets::compute_texture_digest(reference);
        profile::Recording costs;
        auto* previous = std::exchange(profile::active, &costs);
        ComposeTextureCache cache;
        for (unsigned surface = 0; surface < 12; ++surface) {
            const auto texture = upload_texture(cache, base_path, TextureProcessing::colour_mip_chain);
            if (!texture) break;
            const auto item = eawr::presentation::godot_backend::detail::texture_item(*texture);
            expect(item.key == expected.key && item.check == expected.check, "the cached identity includes the pending chain");
        }
        profile::active = previous;
        expect(cache.stats().decodes == 1 && cache.stats().hits == 11
                && costs.costs[static_cast<std::size_t>(profile::Phase::texture_hash)].calls == 1,
               "a live texture shared by twelve surfaces is hashed only once");
    }
    {
        // No read-ahead (a ship composed during the battle): as decoded, no generation on the loader.
        ComposeTextureCache cache;
        const auto base = upload_texture(cache, base_path, texture_processing_for(*hull));
        expect(base && base->mips.size() == 1, "without a read-ahead the texture is returned as decoded");
        // #12680: it names the chain it is to get, and a worker that makes it later gets the read-ahead's texture exactly.
        const auto kind_of = [&](const TextureProcessing processing, const std::string& path) {
            eawr::scene::TexturePrefetchOptions options;
            options.fixed_readers = 1;
            eawr::scene::TexturePrefetch prefetch(vfs, options);
            ComposeTextureCache ahead, cold;
            ahead.set_prefetch(&prefetch);
            const auto prepared = upload_texture(ahead, path, processing);
            const auto arrival = upload_texture(cold, path, processing);
            prefetch.finish();
            expect(prepared && arrival, "both ships get the texture");
            if (!prepared || !arrival) return eawr::assets::TextureDigest{};
            expect(prepared->mips.size() == 9 && arrival->mips.size() == 1, "only the read-ahead has made the chain before the upload");
            expect(arrival->source.chain_wanted && arrival->source.authored_levels == 0 && !prepared->source.chain_wanted,
                   "the arrival still wants its chain");
            expect(arrival->content_digest == eawr::assets::compute_texture_digest(*arrival),
                   "the arrival carries the identity for its specific chain policy");
            const auto same = [](const eawr::assets::Texture& a, const eawr::assets::Texture& b) {
                return a.mips.size() == b.mips.size() && std::ranges::equal(a.mips, b.mips, [](const auto& x, const auto& y) {
                    return x.width == y.width && x.height == y.height && x.row_pitch == y.row_pitch && x.bytes == y.bytes;
                });
            };
            // What the renderer reads again later still names the chain, and is the same texture to it.
            const auto again = eawr::presentation::godot_backend::reload_space_texture(vfs, arrival->source);
            expect(again && again.value().source.chain_wanted && same(again.value(), *arrival)
                && eawr::assets::compute_texture_digest(again.value()) == eawr::assets::compute_texture_digest(*arrival),
                "reading the file again changes nothing");
            auto whole = *arrival;
            std::thread worker([&] { eawr::assets::extend_mip_chain(whole, arrival->source.generated_chain); });
            worker.join();
            expect(same(whole, *prepared) && !whole.source.chain_wanted, "the worker's chain is the read-ahead's, level by level");
            expect(!whole.content_digest, "the worker discarded the identity of the shorter chain");
            expect(eawr::assets::compute_texture_digest(whole) == eawr::assets::compute_texture_digest(*prepared),
                   "and is the same texture to the renderer");
            return eawr::assets::compute_texture_digest(*arrival);
        };
        const auto as_hull = kind_of(texture_processing_for(*hull), base_path);
        const auto as_light = kind_of(texture_processing_for(*light), base_path);
        static_cast<void>(kind_of(TextureProcessing::normal_mip_chain, normal_path));
        expect(!(as_hull == as_light) && on_disk && !(as_hull == eawr::assets::compute_texture_digest(on_disk.value())),
               "one file with two chains to come, or none, is kept apart");
        const auto plain = cache.decode(vfs, base_path, TextureProcessing::none);
        expect(plain && !plain.value().source.chain_wanted, "a surface without a chain wants none");
        expect(plain && plain.value().content_digest == eawr::assets::compute_texture_digest(plain.value()),
               "a plain live texture carries only the identity of its authored levels");
        auto finished = *base;
        expect(eawr::assets::extend_mip_chain(finished, eawr::assets::ChainKind::colour)
            && !eawr::assets::want_mip_chain(finished, eawr::assets::ChainKind::colour) && !finished.source.chain_wanted,
            "a complete texture wants nothing");
        expect(cache.for_mount(vfs) == &cache, "the composition borrows its own mount");
        const auto shader = cache.shader_texture(vfs, base_path);
        expect(shader && shader->mips.size() == 1 && shader->source.chain_wanted
                && shader->source.generated_chain == eawr::assets::ChainKind::colour,
            "a translated shader makes no chain on the calling thread during play and still gets one");
        expect(shader == base && cache.stats().decodes == 1, "it shares the texture of the ordinary arrival");
        expect(cache.shader_texture(vfs, base_path) == shader && upload_texture(cache, base_path, texture_processing_for(*hull)) == base,
               "whichever asks again");

        // --eawr-texture-stream off and --eawr-texture-share off: no worker completes a chain, so each route does what it did
        // before there was one. The shader has the whole chain made here, the ordinary arrival keeps the file's levels.
        for (const bool stream : {false, true}) {
            auto& enabled = eawr::presentation::godot_backend::texture_stream_enabled();
            auto& shared = eawr::presentation::godot_backend::detail::texture_sharing();
            (stream ? shared = false : static_cast<bool>(enabled = false));
            ComposeTextureCache alone;
            expect(alone.for_mount(vfs) == &alone, "the composition borrows its own mount");
            const auto arrival = upload_texture(alone, base_path, texture_processing_for(*hull));
            const auto whole = alone.shader_texture(vfs, base_path);
            ComposeTextureCache elsewhere;
            const auto unheld = elsewhere.shader_texture(vfs, base_path); // a cache of no mount
            enabled = true;
            shared = true;
            expect(arrival && arrival->mips.size() == 1 && !arrival->source.chain_wanted, "nobody is asked for a chain that nobody makes");
            expect(whole && whole->mips.size() == 9 && !whole->source.chain_wanted && unheld && unheld->mips.size() == 9,
                   stream ? "without shared textures a translated shader still gets its whole chain"
                          : "without the stream a translated shader still gets its whole chain");
        }

        LightTree replacement;
        replacement.write("hull.dds", eawr::testing::dds_bc3_bytes(normal));
        const std::array patched{eawr::vfs::MountSpec{"patch", replacement.root, "data", {}}, mounts.front()};
        auto remounted = eawr::vfs::Vfs::mount(patched);
        expect(static_cast<bool>(remounted), "the submod mounts over the same base path");
        if (remounted) {
            const auto& other = remounted.value();
            expect(!cache.for_mount(other), "a different mount cannot borrow this cache");
            const auto changed = cache.shader_texture(other, base_path);
            expect(changed && changed->mips.size() == 1 && changed->source.chain_wanted && changed->mips.front().bytes == normal.mips.front().bytes
                && changed != shader, "the replacement supplies its own pixels at the same path");
            expect(cache.shader_texture(vfs, base_path) == shader, "the original batch still has its original pixels");
        }
    }
    {
        // #6725 shield and cloak shells: nobody offered the texture, so the read-ahead's loader builds the chain.
        eawr::scene::TexturePrefetchOptions options;
        options.fixed_readers = 1;
        eawr::scene::TexturePrefetch prefetch(vfs, options);
        ComposeTextureCache cache;
        cache.set_prefetch(&prefetch);
        const auto shell = cache.decode(vfs, base_path, TextureProcessing::colour_mip_chain);
        expect(shell && shell.value().content_digest == eawr::assets::compute_texture_digest(shell.value()),
               "a fallback decode carries the final mip chain digest");
        expect(shell && shell.value().mips.size() == 9 && shell.value().mips[0].bytes == colour.mips[0].bytes,
               "an unplanned shell texture arrives with a full chain and its authored top level");
        prefetch.finish();
        expect(prefetch.stats().chained_by_loader == 1, "and the loader built it");
    }
    {
        // #6725 fog-of-war unit surfaces: the compose without a read-ahead completes the chain itself, load time only.
        using eawr::presentation::godot_backend::load_texture_chained;
        const auto plain = load_texture_chained(vfs, base_path, TextureProcessing::colour_mip_chain);
        expect(plain && plain.value().mips.size() == 9 && plain.value().mips[0].bytes == colour.mips[0].bytes,
               "the fog-unit load gives a single-level base texture all nine levels, top level byte for byte");
        const auto lit = load_texture_chained(vfs, base_path, TextureProcessing::compensated_light_mip_chain);
        expect(lit && lit.value().mips.size() == 9, "the compensated chain kind is built too");
        const auto norm = load_texture_chained(vfs, normal_path, TextureProcessing::normal_mip_chain);
        expect(norm && norm.value().mips.size() == 9, "a normal map gets the normal chain");
        const auto none = load_texture_chained(vfs, base_path, TextureProcessing::none);
        expect(none && none.value().mips.size() == 1, "without processing the texture stays as decoded");
        expect(!load_texture_chained(vfs, "data/art/textures/missing.dds", TextureProcessing::colour_mip_chain),
               "a missing texture is an error, not a chain");
    }
}

// MT-04 on land: grass and bushes are see-through effects, and many mods ship their textures as one level.
void a_see_through_land_texture_gets_only_its_missing_levels() {
    using eawr::presentation::godot_backend::load_texture_chained;
    using eawr::presentation::godot_backend::space_base_processing_for;
    constexpr std::uint32_t side = 256;
    const auto single = eawr::testing::single_level_bc3(side);
    // A full chain whose lower levels are not what a chain made here would hold, so that a replaced level shows.
    auto full = single;
    for (std::uint32_t edge = side / 2; edge > 0; edge /= 2) {
        eawr::assets::MipLevel level;
        level.width = level.height = edge;
        const std::size_t blocks = static_cast<std::size_t>((edge + 3) / 4) * ((edge + 3) / 4);
        level.bytes.assign(blocks * 16, static_cast<std::byte>(edge % 251 + 1));
        full.mips.push_back(std::move(level));
    }
    LightTree tree;
    tree.write("one.dds", eawr::testing::dds_bc3_bytes(single));
    tree.write("all.dds", eawr::testing::dds_bc3_bytes(full));
    const std::array mounts{eawr::vfs::MountSpec{"base", tree.root, "data", {}}};
    auto mounted = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(mounted), "the fixture mounts");
    if (!mounted) return;
    const auto vfs = std::move(mounted).value();
    for (const std::string_view effect : {"Grass.fx", "BatchMeshAlpha.fx"}) {
        const auto* selector = eawr::scene::find_legacy_selector(effect);
        expect(selector != nullptr && selector->transparent, "a see-through effect of the land map: " + std::string(effect));
        if (selector == nullptr) continue;
        const auto processing = space_base_processing_for(*selector);
        const auto one = load_texture_chained(vfs, "data/art/textures/one.dds", processing);
        expect(one && one.value().mips.size() == 9 && one.value().mips[0].bytes == single.mips[0].bytes,
               "one level becomes a full chain, the authored one byte for byte: " + std::string(effect));
        const auto all = load_texture_chained(vfs, "data/art/textures/all.dds", processing);
        bool same = all && all.value().mips.size() == full.mips.size();
        for (std::size_t level = 0; same && level < full.mips.size(); ++level)
            same = all.value().mips[level].bytes == full.mips[level].bytes;
        expect(same, "a full chain stays as its file has it, every level byte for byte: " + std::string(effect));
    }
    // A translated material on a land map or in the unit preview: the missing levels are named here and made by a worker.
    using eawr::presentation::godot_backend::name_missing_levels;
    using eawr::presentation::godot_backend::reload_land_texture;
    auto one = eawr::assets::load_texture(vfs, "data/art/textures/one.dds");
    auto all = eawr::assets::load_texture(vfs, "data/art/textures/all.dds");
    expect(one && all, "both files load");
    if (!one || !all) return;
    const auto as_in_the_file = eawr::assets::compute_texture_digest(one.value());
    name_missing_levels(one.value());
    name_missing_levels(all.value());
    expect(one.value().source.chain_wanted && one.value().source.generated_chain == eawr::assets::ChainKind::colour, "the missing levels are named");
    expect(one.value().mips.size() == 1, "and none is made on the calling thread");
    expect(!all.value().source.chain_wanted && all.value().mips.size() == full.mips.size(), "a full chain names nothing");
    const auto named = eawr::assets::compute_texture_digest(one.value());
    expect(named.key != as_in_the_file.key, "with its levels to come it is another texture on the card");
    const auto again = reload_land_texture(vfs, one.value().source);
    expect(again && eawr::assets::compute_texture_digest(again.value()).key == named.key && again.value().mips.size() == 1,
           "read again after it left the card, it names them again");
    auto whole = one.value();
    expect(eawr::assets::extend_mip_chain(whole, whole.source.generated_chain) && whole.mips.size() == 9, "the worker then makes all of them");
    const auto authored = reload_land_texture(vfs, whole.source);
    expect(authored && authored.value().mips.size() == 1 && !authored.value().source.chain_wanted,
           "levels made while the map loaded do not come back in a frame of the battle");
}

} // namespace

void budget_evicts_the_texture_needed_furthest_ahead() {
    using Processing = eawr::scene::TextureProcessing;
    constexpr auto colour = Processing::colour_mip_chain;
    const auto key = [](const std::string& path) { return ComposeTextureCache::key(path, colour); };
    ComposeTextureCache cache(128);
    cache.plan_use("a.dds", colour, 0);
    cache.plan_use("b.dds", colour, 1);
    cache.plan_use("c.dds", colour, 2);
    cache.plan_use("a.dds", colour, 3);
    cache.plan_use("b.dds", colour, 9);
    std::uint64_t calls = 0;
    cache.begin_decision(0);
    const auto a = fetch(cache, key("a.dds"), 64, calls);
    cache.begin_decision(1);
    fetch(cache, key("b.dds"), 64, calls);
    cache.begin_decision(2);
    fetch(cache, key("c.dds"), 64, calls); // over the budget: both held textures have a later use, b.dds is needed last
    cache.begin_decision(3);
    expect(fetch(cache, key("a.dds"), 64, calls) == a && calls == 3, "the texture needed next stays, although it is the oldest");
    fetch(cache, key("b.dds"), 64, calls);
    expect(calls == 4 && cache.stats().redecodes == 1, "the one needed furthest ahead was the one evicted");
}

// The surfaces, damage decals and attached weapon models of one placement name its hull textures again and again; only the
// first ask is in the plan's order. Evicting them as finished while their own placement is composed decodes them twice.
void budget_keeps_what_the_current_decision_draws() {
    constexpr auto raw = eawr::scene::TextureProcessing::none;
    ComposeTextureCache cache(256);
    cache.plan_use("later.dds", raw, 5);
    cache.plan_use("hull.dds", raw, 1);
    cache.plan_use("wing.dds", raw, 1);
    std::uint64_t calls = 0;
    cache.begin_decision(0);
    fetch(cache, "later.dds", 64, calls);
    cache.begin_decision(1);
    const auto kept = fetch(cache, "hull.dds", 64, calls);
    fetch(cache, "wing.dds", 64, calls);
    fetch(cache, "turret.dds", 64, calls);
    fetch(cache, "turret-normal.dds", 64, calls); // over the budget: "later.dds" leaves, not the current placement's
    expect(fetch(cache, "hull.dds", 64, calls) == kept && calls == 5 && cache.stats().redecodes == 0,
        "the current placement's textures stay, a later placement's texture leaves");
}

// The shield textures: named by most ship types, listed by the plan for none of them.
void texture_shared_outside_the_plan_outlives_a_finished_one() {
    constexpr auto raw = eawr::scene::TextureProcessing::none;
    ComposeTextureCache cache(192);
    for (std::size_t decision = 0; decision < 6; ++decision) cache.plan_use("hull" + std::to_string(decision) + ".dds", raw, decision);
    std::uint64_t calls = 0;
    std::shared_ptr<const eawr::assets::Texture> shield;
    for (std::size_t decision = 0; decision < 6; ++decision) {
        cache.begin_decision(decision, false);
        const auto hull = "hull" + std::to_string(decision) + ".dds";
        for (int surface = 0; surface < 3; ++surface) fetch(cache, hull, 64, calls); // many surfaces, one use
        const auto now = fetch(cache, "shield.dds", 64, calls);
        expect(!shield || now == shield, "the shared shield texture is decoded once");
        shield = now;
    }
    expect(calls == 7 && cache.stats().redecodes == 0, "one decode per texture: the finished hulls left instead");
}

// A skirmish load (no early release): death clones and other later placements name hull textures again after the budget
// dropped them. The readers decode them before the step asks, so the compose thread decodes nothing twice.
void evicted_texture_with_a_later_planned_use_goes_back_to_the_readers() {
    using eawr::scene::TextureProcessing;
    constexpr auto colour = TextureProcessing::colour_mip_chain;
    constexpr std::size_t count = 40;
    const auto pixels = eawr::testing::single_level_bc3(64);
    LightTree tree;
    std::vector<std::string> paths;
    for (std::size_t i = 0; i < count; ++i) {
        const std::string name = "hull" + std::to_string(i) + ".dds";
        tree.write(name, eawr::testing::dds_bc3_bytes(pixels));
        paths.push_back("data/art/textures/" + name);
    }
    const std::array mounts{eawr::vfs::MountSpec{"base", tree.root, "data", {}}};
    auto mounted = eawr::vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(mounted), "the fixture mounts");
    if (!mounted) return;
    const auto vfs = std::move(mounted).value();
    eawr::scene::TexturePrefetchOptions options;
    options.fixed_readers = 1;
    options.reoffer_taken = true;
    eawr::scene::TexturePrefetch prefetch(vfs, options);
    ComposeTextureCache cache(1); // only the newest texture stays
    cache.set_prefetch(&prefetch);
    // Decisions 0..39 draw the hulls, 40..79 their clones.
    for (std::size_t decision = 0; decision < 2 * count; ++decision) {
        cache.plan_use(paths[decision % count], colour, decision);
        prefetch.offer(paths[decision % count], decision, colour);
    }
    for (std::size_t decision = 0; decision < 2 * count; ++decision) {
        cache.begin_decision(decision, false);
        prefetch.advance(decision);
        const auto& path = paths[decision % count];
        for (int i = 0; i < 1000 && !prefetch.ready(path, colour); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        const auto got = cache.get(ComposeTextureCache::key(path, colour), [&]() -> std::optional<eawr::assets::Texture> {
            auto decoded = cache.decode(vfs, path, colour);
            return decoded ? std::optional<eawr::assets::Texture>(std::move(decoded.value())) : std::nullopt;
        });
        expect(got != nullptr && got->mips.size() == 7, "every ask gets the texture with its full chain");
    }
    prefetch.finish();
    const auto read = prefetch.stats();
    expect(cache.stats().redecodes == count && cache.stats().reoffered == count, "each clone texture went back to the readers once");
    expect(read.unplanned == 0 && read.served_unstarted == 0 && read.served_ready == 2 * count,
        "the compose thread decoded nothing itself");
}

// The read-ahead (and so the chains) must not be wired for the attract demo only: the choice takes no attract input, so a
// skirmish or replay battle gets it on the Separate render thread, and the A/B override can only switch it off.
void every_live_session_gets_the_read_ahead_on_the_separate_render_thread() {
    using eawr::presentation::godot_backend::choose_texture_prefetch;
    using eawr::presentation::godot_backend::population_uses_texture_prefetch;
    const std::vector<std::string> none;
    expect(choose_texture_prefetch(true, none).enabled, "a session without arguments gets the read-ahead on Separate");
    expect(choose_texture_prefetch(true, none).readers == 0U, "and lets the disk kind pick the reader count");
    expect(!choose_texture_prefetch(false, none).enabled, "the Safe render thread has none");
    const std::vector<std::string> off{"--eawr-live-session", "skirmish", "--eawr-texture-prefetch", "off"};
    expect(!choose_texture_prefetch(true, off).enabled, "the off override stays");
    const std::vector<std::string> on{"--eawr-texture-prefetch", "on"};
    expect(choose_texture_prefetch(true, on).enabled, "on keeps it on");
    expect(!choose_texture_prefetch(false, on).enabled, "on never beats the Safe render thread");
    const std::vector<std::string> readers{"--eawr-texture-readers", "3"};
    expect(choose_texture_prefetch(true, readers).enabled && choose_texture_prefetch(true, readers).readers == 3U,
        "a reader count fixes the readers and leaves the read-ahead on");
    const std::vector<std::string> negative{"--eawr-texture-readers", "-2"};
    expect(choose_texture_prefetch(true, negative).readers == 0U, "a negative reader count means automatic");
    const std::vector<std::string> trailing{"--eawr-texture-prefetch"};
    expect(choose_texture_prefetch(true, trailing).enabled, "a trailing flag without a value changes nothing");
    using eawr::presentation::godot_backend::choose_ship_models_ahead;
    const std::vector<std::string> models_off{"--eawr-ship-models-ahead", "off"}, models_on{"--eawr-ship-models-ahead", "on"};
    expect(choose_ship_models_ahead(true, false, none), "a battle reads its ship models ahead");
    expect(!choose_ship_models_ahead(true, true, none), "the menu's demo battle keeps its own plan");
    expect(!choose_ship_models_ahead(true, false, models_off), "off turns the ship models' read-ahead off");
    expect(choose_ship_models_ahead(true, false, models_on), "on keeps it on");
    expect(!choose_ship_models_ahead(false, false, models_on), "and never beats the Safe render thread");
    using eawr::presentation::godot_backend::choose_ship_builds;
    const std::vector<std::string> per_pose{"--eawr-ship-builds", "per-pose"}, shared{"--eawr-ship-builds", "shared"};
    expect(choose_ship_builds(none).share && !choose_ship_builds(none).digest, "a type is built once, without a digest");
    expect(!choose_ship_builds(per_pose).share && choose_ship_builds(per_pose).digest, "per-pose is the comparison side");
    expect(choose_ship_builds(shared).share && choose_ship_builds(shared).digest, "and shared the other");
    expect(population_uses_texture_prefetch(true, true), "a live session's population runs the read-ahead");
    expect(!population_uses_texture_prefetch(false, true), "a static populate map keeps plain textures");
    expect(!population_uses_texture_prefetch(true, false), "and nothing runs when the choice is off");
}

void live_launch_prefetch_stays_on_the_first_unconditional_surfaces() {
    using eawr::presentation::godot_backend::prefetch_arrival_hull;
    struct Slot {
        bool launch_slot{true}, death_clone{}, projectile_slot{}, placement_preview{}, construction{};
    };
    struct Upload {
        std::uint64_t renderer_asset{};
    };
    struct Piece {
        const Upload* upload{};
        bool gate{}, cloak_hidden{}, cloak_shown{};
        std::optional<unsigned> alternate{};
        std::optional<bool> blast_charged{};
    };
    const Upload first{41}, second{23}, late{75};
    std::array<Piece, 3> hull{{{&first}, {&second}, {&late}}};
    using Ids = std::vector<std::uint64_t>;
    const auto requested = [&](const Slot slot, std::size_t size = 3) {
        Ids ids;
        prefetch_arrival_hull(slot, std::span<const Piece>(hull).first(size), [&](const auto id) { ids.push_back(id); });
        return ids;
    };
    expect(requested({}) == Ids{41, 23}, "an arriving hull requests only the first two surfaces in authored order");
    expect(requested({}, 1) == Ids{41} && requested({}, 0).empty(), "short and empty hulls stay in bounds");
    expect(requested({.launch_slot = false}).empty() && requested({.death_clone = true}).empty()
        && requested({.projectile_slot = true}).empty() && requested({.placement_preview = true}).empty()
        && requested({.construction = true}).empty(), "dormant and conditional slots start no hull requests");
    hull[0].gate = true;
    hull[1].alternate = 0;
    expect(requested({}).empty(), "conditional art does not widen the look-ahead to a later surface");
    hull[0] = {&first, false, true};
    hull[1] = {&second, false, false, true};
    expect(requested({}).empty(), "both sides of a cloak switch wait for demand");
    hull[0] = {};
    hull[1] = {&second, false, false, false, {}, false};
    expect(requested({}).empty(), "an absent upload or charge-dependent surface is skipped");
}

int main() {
    live_launch_prefetch_stays_on_the_first_unconditional_surfaces();
    every_live_session_gets_the_read_ahead_on_the_separate_render_thread();
    ship_materials_choose_their_chain();
    other_bindings_and_alpha_blended_textures_choose_their_chain();
    hull_textures_reach_the_renderer_with_a_full_chain();
    a_see_through_land_texture_gets_only_its_missing_levels();
    menu_plan_preserves_needed_pixels_within_budget();
    budget_evicts_the_texture_needed_furthest_ahead();
    budget_keeps_what_the_current_decision_draws();
    texture_shared_outside_the_plan_outlives_a_finished_one();
    evicted_texture_with_a_later_planned_use_goes_back_to_the_readers();
    menu_releases_completed_holds_before_the_budget_fills();
    failed_base_does_not_replace_a_flat_normal();
    repeated_placements_plan_only_the_first_surface_upload();
    shared_binding_survives_eviction();
    unbounded_holds_everything();
    bounded_release_keeps_the_budget();
    least_recently_used_leaves_first();
    oversized_texture_is_held_until_the_next_request();
    zero_budget_holds_only_the_newest();
    failed_loads_are_not_held();
    budget_can_change_between_requests();
    if (failures != 0) {
        std::cerr << failures << " compose texture cache contract(s) failed\n";
        return 1;
    }
    std::cout << "compose texture cache contracts passed\n";
    return 0;
}
