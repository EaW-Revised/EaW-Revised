#include "renderer_test_support.hpp"
#include "eawr/presentation/render_churn.hpp"
#include "upload_identity_pool.hpp"
#include "mesh_upload_checks.hpp"
#include "lighting_propagation.hpp"
#include "gpu_memory_ledger.hpp"
#include "block_layers.hpp"
#include "eawr/assets/texture_chain.hpp"
#include "texture_budget.hpp"
#include "texture_stream.hpp"
#include "particle_prewarm.hpp"
#include "device_memory_probe.hpp"
#include "resource_residency.hpp"
#include "mesh_rest_pose.hpp"
#include "mesh_hidden_geometry.hpp"
#include <algorithm>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string_view>

#include <atomic>
#include <chrono>
#include <functional>
#include <future>

namespace eawr_renderer_test {

void churn_contracts() {
    namespace churn = eawr::presentation::render_churn;
    namespace categories = eawr::presentation::render_categories;
    churn::frame = {}; churn::total = {};
    categories::enabled = false;
    struct Rid final { bool valid; bool is_valid() const { return valid; } };
    struct Server final { unsigned calls{}; void free_rid(const Rid&) { ++calls; } } server;
    churn::free_rid(server, Rid{true}, churn::Owner::particle);
    check(server.calls == 1 && churn::total[0].freed == 0,
        "disabled diagnostics preserve the actual server release");
    churn::record(churn::Owner::particle, churn::Event::freed, 3);
    check(churn::total[0].freed == 0, "disabled churn diagnostics do not record events");
    categories::enabled = true;
    churn::free_rid(server, Rid{false}, churn::Owner::particle);
    check(server.calls == 2 && churn::total[0].freed == 0,
        "invalid handles cannot inflate physical RID release counts");
    churn::free_rid(server, Rid{true}, churn::Owner::particle);
    check(server.calls == 3 && churn::total[0].freed == 1 && churn::frame[0].freed == 1,
        "one physical free records one owner event without changing the server call");
    churn::frame = {}; churn::total = {};
    churn::record(churn::Owner::particle, churn::Event::freed, 3);
    churn::record(churn::Owner::particle, churn::Event::retained, 6);
    churn::record(churn::Owner::particle, churn::Event::restored, 3);
    check(churn::frame[0].freed == 3 && churn::frame[0].retained == 6 && churn::frame[0].restored == 3,
        "RID events count physical resources independently");
    std::ostringstream header, values;
    churn::write_csv_header(header); churn::write_csv_row(values, churn::frame);
    const auto header_text = header.str();
    check(header_text.starts_with(",rid_particle_freed,rid_particle_retained,rid_particle_restored,rid_instance_freed")
        && header_text.ends_with(",rid_scene_resource_freed,rid_scene_resource_retained,rid_scene_resource_restored"),
        "production CSV has explicit owner/physical event column names");
    check(values.str().starts_with(",3,6,3,0,0,0")
        && std::count(header_text.begin(), header_text.end(), ',') == 30,
        "production CSV schema and event values preserve all ten owners");
    churn::frame = {};
    check(churn::total[0].freed == 3 && churn::frame[0].freed == 0, "frame reset preserves lifetime totals");
    check(churn::owner(categories::Role::debris, true) == churn::Owner::debris_skeleton
        && churn::owner(categories::Role::wreck) == churn::Owner::wreck,
        "wreck and debris provenance does not collapse into ordinary model ownership");
    const churn::CohortKey key{1, 2, 3, 4, 5, false, false, true,
        {churn::bits(1), churn::bits(1), churn::bits(1), churn::bits(1), churn::bits(1), churn::bits(1), churn::bits(1)}};
    check(key.rigid(), "ordinary unskinned geometry is a rigid census candidate");
    const auto different = [&key](const auto change) { auto next = key; change(next); check(next != key, "cohort key preserves every draw policy"); };
    different([](auto& x) { ++x.asset; }); different([](auto& x) { ++x.material; });
    different([](auto& x) { ++x.fog; }); different([](auto& x) { ++x.pass; });
    different([](auto& x) { ++x.priority; }); different([](auto& x) { x.casts = false; });
    different([](auto& x) { x.skinned = true; check(!x.rigid(), "skins are not rigid"); });
    different([](auto& x) { x.billboard = true; check(!x.rigid(), "billboards are not rigid"); });
    for (std::size_t i = 0; i < key.colour_opacity_light.size(); ++i)
        different([i](auto& x) { ++x.colour_opacity_light[i]; });
    check(churn::bits(0.0F) != churn::bits(-0.0F), "census float identity is conservative");
    churn::Census census;
    census.add(key); census.add(key);
    auto changed = key; ++changed.colour_opacity_light[0]; census.add(changed);
    auto skinned = key; skinned.skinned = true; census.add(skinned);
    auto billboard = key; billboard.billboard = true; census.add(billboard);
    auto both = skinned; both.billboard = true; census.add(both);
    check(census.active == 6 && census.rigid == 3 && census.cohorts.size() == 5 && census.cohorts.at(key) == 2,
        "production census groups repeated exact state and separates incompatible instances");
    check(census.excluded_any == 3 && census.excluded_skin == 2 && census.excluded_billboard == 2,
        "overlapping skin/billboard exclusions count each rejected instance once in the union");
    categories::enabled = false;
}

void particle_texture_contracts() {
    using namespace eawr;
    using presentation::godot_backend::detail::prepare_particle_texture;
    // MT-01: complete the upload copy, retain every authored mip byte.
    for (const auto format : {assets::PixelFormat::bc1, assets::PixelFormat::bc2,
                             assets::PixelFormat::bc3, assets::PixelFormat::rgba8}) {
        assets::Texture partial;
        partial.width = partial.height = 1024;
        partial.format = format;
        auto edge = 1024U;
        const auto block = presentation::godot_backend::detail::texture_block_bytes(format);
        for (unsigned level = 0; level < 7; ++level) {
            const auto pitch = block ? ((edge + 3) / 4) * block : edge * 4;
            const auto rows = block ? (edge + 3) / 4 : edge;
            partial.mips.push_back({edge, edge, pitch,
                std::vector<std::byte>(static_cast<std::size_t>(pitch) * rows, std::byte{42})});
            edge /= 2;
        }
        std::vector<std::byte> authored;
        for (const auto& mip : partial.mips) authored.insert(authored.end(), mip.bytes.begin(), mip.bytes.end());
        const auto upload = prepare_particle_texture(partial);
        const auto expected_tail = block ? 7U * block : 340U;
        check(upload && upload.bytes.size() == authored.size() + expected_tail,
            "1024 seven-level partial chain must get exactly four missing levels");
        check(std::equal(authored.begin(), authored.end(), upload.bytes.begin()),
            "partial upload must preserve all authored mip bytes");
        check(std::all_of(upload.bytes.begin(), upload.bytes.end(),
            [](const auto byte) { return byte == std::byte{42}; }),
            "constant compressed blocks and RGBA pixels must replicate through 1x1");
        check(presentation::godot_backend::detail::texture_item(partial).bytes == upload.bytes.size(),
            "GPU ledger must count generated tail bytes");
        check(partial.mips.size() == 7 && partial.mips.back().width == 16,
            "upload must leave the asset decoder's partial chain untouched");
    }
    assets::Texture odd;
    odd.format = assets::PixelFormat::l8;
    odd.width = 6; odd.height = 2;
    odd.mips = {{6, 2, 6, std::vector<std::byte>(12)},
                {3, 1, 3, {std::byte{0}, std::byte{30}, std::byte{60}}}};
    const auto odd_upload = prepare_particle_texture(odd);
    check(odd_upload && odd_upload.bytes.back() == std::byte{30},
        "tail box filter must include odd edges and handle 1-pixel axes");
    odd.source_origin = assets::ImageOrigin::bottom_left;
    odd.width = 2; odd.height = 6;
    odd.mips = {{2, 6, 2, std::vector<std::byte>(12)},
                {1, 3, 1, {std::byte{0}, std::byte{30}, std::byte{60}}}};
    check(prepare_particle_texture(odd).bytes.back() == std::byte{30},
        "tail completion must consume normalized particle pixels");
    assets::Texture top;
    top.width = 5;
    top.height = 3;
    top.format = assets::PixelFormat::rgba8;
    for (const auto& [width, height] : {std::pair{5U, 3U}, std::pair{2U, 1U}, std::pair{1U, 1U}}) {
        assets::MipLevel mip;
        mip.width = width;
        mip.height = height;
        mip.row_pitch = width * 4;
        for (unsigned y = 0; y < height; ++y) {
            for (unsigned x = 0; x < width; ++x) {
                const auto pixel = byte_vector({10 + x, 20 + y, 30 + x + y, 80 + y * 20});
                mip.bytes.insert(mip.bytes.end(), pixel.begin(), pixel.end());
            }
        }
        top.mips.push_back(std::move(mip));
    }
    assets::Texture bottom = top;
    bottom.source_origin = assets::ImageOrigin::bottom_left;
    for (auto& mip : bottom.mips) {
        for (std::size_t y = 0; y < mip.height / 2; ++y) {
            const std::size_t upper = y * mip.row_pitch;
            const std::size_t lower = (mip.height - 1 - y) * mip.row_pitch;
            for (std::size_t col = 0; col < mip.row_pitch; ++col)
                std::swap(mip.bytes[upper + col], mip.bytes[lower + col]);
        }
    }
    const auto original_bottom = bottom.mips;
    const auto top_upload = prepare_particle_texture(top);
    const auto bottom_upload = prepare_particle_texture(bottom);
    check(top_upload && bottom_upload && top_upload.bytes == bottom_upload.bytes,
        "odd-sized equivalent top/bottom RGBA mips must upload identically");
    bool unchanged = bottom.mips.size() == original_bottom.size();
    for (std::size_t i = 0; unchanged && i < bottom.mips.size(); ++i)
        unchanged = bottom.mips[i].bytes == original_bottom[i].bytes;
    check(unchanged, "particle texture preparation must not mutate decoded source mips");
    check(top_upload && top_upload.bytes.size() == 72,
        "odd 5x3, 2x1, 1x1 RGBA mip chain must have its exact upload length");

    assets::Texture bgra;
    bgra.width = 1;
    bgra.height = 2;
    bgra.format = assets::PixelFormat::bgra8;
    bgra.source_origin = assets::ImageOrigin::bottom_left;
    bgra.has_alpha = true;
    bgra.mips = {{1, 2, 4, byte_vector({3, 2, 1, 40, 6, 5, 4, 70})}};
    const auto bgra_upload = prepare_particle_texture(bgra);
    check(bgra_upload && bgra_upload.bytes == byte_vector({4, 5, 6, 70, 1, 2, 3, 40})
            && bgra.mips[0].bytes == byte_vector({3, 2, 1, 40, 6, 5, 4, 70}),
        "BGRA reversal must keep channel order and alpha without source mutation");
    bgra.format = assets::PixelFormat::bgr8;
    bgra.mips = {{1, 2, 3, byte_vector({3, 2, 1, 6, 5, 4})}};
    const auto bgr_upload = prepare_particle_texture(bgra);
    check(bgr_upload && bgr_upload.bytes == byte_vector({4, 5, 6, 1, 2, 3}),
        "BGR reversal must retain red-first upload order");
    bgra.format = assets::PixelFormat::l8;
    bgra.mips = {{1, 2, 1, byte_vector({15, 230})}};
    const auto l8_upload = prepare_particle_texture(bgra);
    check(l8_upload && l8_upload.bytes == byte_vector({230, 15}),
        "single-channel luminance must reverse by row");
    bgra.format = assets::PixelFormat::a8;
    const auto a8_upload = prepare_particle_texture(bgra);
    check(!a8_upload && a8_upload.failure.find("alpha-only") != std::string::npos,
        "alpha-only particle texture upload must be rejected");

    assets::Texture invalid = top;
    invalid.width = 0;
    check(!prepare_particle_texture(invalid), "zero texture width must be rejected");
    invalid = top;
    invalid.height = 0;
    check(!prepare_particle_texture(invalid), "zero texture height must be rejected");
    invalid = top;
    invalid.mips.clear();
    check(!prepare_particle_texture(invalid), "missing texture mips must be rejected");
    invalid = top;
    invalid.width = static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max()) + 1U;
    check(!prepare_particle_texture(invalid), "dimensions exceeding Godot's signed width must be rejected");
    invalid = top;
    invalid.mips[1].width = 3;
    check(!prepare_particle_texture(invalid), "wrong mip dimensions must be rejected");
    invalid = top;
    invalid.mips[0].row_pitch += 4;
    check(!prepare_particle_texture(invalid), "padded or wrong row pitch must be rejected");
    invalid = top;
    invalid.mips[0].bytes.pop_back();
    check(!prepare_particle_texture(invalid), "short mip payload must be rejected");
    invalid = top;
    invalid.mips[0].bytes.push_back(std::byte{0});
    check(!prepare_particle_texture(invalid), "overlong mip payload must be rejected");
    // A stray level after the first 1x1 level is not part of the declared
    // chain: the upload is the chain up to 1x1, byte for byte.
    invalid = top;
    invalid.mips.push_back(invalid.mips.back());
    const auto with_stray_level = prepare_particle_texture(invalid);
    const auto without_stray_level = prepare_particle_texture(top);
    check(with_stray_level && without_stray_level && with_stray_level.bytes == without_stray_level.bytes,
        "a level after the 1x1 level must be ignored, not uploaded");
    invalid.mips.back().bytes.clear();
    check(static_cast<bool>(prepare_particle_texture(invalid)), "a malformed level after the 1x1 level is ignored with it");

    // A 32x32 DXT3 as the asset loader returns a file that declares six levels
    // (32..1) and carries one more 16-byte block after the 1x1 level: seven
    // mips, the last one a second 1x1 level. The particle upload ignores it,
    // notes it, and uploads the declared chain.
    {
        assets::Texture dxt3;
        dxt3.width = 32;
        dxt3.height = 32;
        dxt3.format = assets::PixelFormat::bc2;
        dxt3.has_alpha = true;
        const std::uint32_t sizes[] = {32, 16, 8, 4, 2, 1, 1};
        std::size_t declared_bytes{};
        for (std::size_t level = 0; level < 7; ++level) {
            const std::uint32_t blocks = (sizes[level] + 3) / 4;
            const std::uint32_t pitch = blocks * 16;
            dxt3.mips.push_back({sizes[level], sizes[level], pitch,
                std::vector<std::byte>(static_cast<std::size_t>(pitch) * blocks, static_cast<std::byte>(10 + level))});
            if (level < 6) declared_bytes += dxt3.mips.back().bytes.size();
        }
        const auto prepared = prepare_particle_texture(dxt3);
        check(static_cast<bool>(prepared) && prepared.note.find("ignored 1 mip level after the 1x1 level") != std::string::npos,
            "the particle upload ignores the extra level and says so");
        check(static_cast<bool>(prepared) && prepared.bytes.size() == declared_bytes
                && prepared.bytes.back() == static_cast<std::byte>(15),
            "the upload is exactly the six declared levels");
        dxt3.mips.pop_back();
        const auto declared = prepare_particle_texture(dxt3);
        check(static_cast<bool>(declared) && declared.note.empty() && declared.bytes == prepared.bytes,
            "the declared chain alone uploads the same bytes with no note");
    }

    assets::Texture bc;
    bc.width = 5;
    bc.height = 3;
    bc.format = assets::PixelFormat::bc1;
    bc.mips = {{5, 3, 16, std::vector<std::byte>(16, std::byte{42})}};
    const auto bc_upload = prepare_particle_texture(bc);
    check(bc_upload && bc_upload.bytes == bc.mips[0].bytes,
        "top-left block-compressed texture must remain byte-identical");
    assets::Texture invalid_bc = bc;
    invalid_bc.mips[0].row_pitch = 8;
    check(!prepare_particle_texture(invalid_bc), "compressed block row pitch must be validated");
    bc.source_origin = assets::ImageOrigin::bottom_left;
    const auto rejected_bc = prepare_particle_texture(bc);
    check(!rejected_bc && rejected_bc.failure.find("bottom-left block-compressed") != std::string::npos,
        "bottom-left block-compressed texture must fail with an explicit reason");
}

// A repeated upload under a live asset ID is a shared reference only when it
// carries the same render content; the identity covers exactly what upload
// consumes, so provenance alone never splits one asset into two.
void upload_identity_contracts() {
    using namespace eawr;
    using presentation::godot_backend::detail::upload_identity;
    assets::Model model;
    model.bones.resize(2);
    assets::Mesh mesh;
    mesh.bone = 1;
    assets::Submesh submesh;
    submesh.vertices.resize(3);
    for (std::size_t index = 0; index < submesh.vertices.size(); ++index) {
        submesh.vertices[index].position = {static_cast<float>(index), 1.0F, 2.0F};
        submesh.vertices[index].normal = {0.0F, 0.0F, 1.0F};
    }
    submesh.indices = {0, 1, 2};
    mesh.submeshes.push_back(submesh);
    model.meshes.push_back(mesh);
    assets::Texture texture;
    texture.width = 1;
    texture.height = 1;
    texture.mips.push_back({1, 1, 4, byte_vector({10, 20, 30, 255})});
    presentation::MaterialDescription material;
    material.route = presentation::MaterialRoute::modern_spatial;
    material.program = "shader_type spatial; void fragment() { ALBEDO = vec3(1.0); }";
    material.bindings.push_back({"eawr_scale", 0.5F});
    const auto base = upload_identity(model, texture, material);
    check(upload_identity(model, texture, material) == base, "equal uploads must share one identity");
    {
        auto shared = material;
        shared.shared_program = std::make_shared<const std::string>(shared.program);
        check(!presentation::validate_material(shared), "a second source cannot override a selector");
        shared.program.clear();
        check(presentation::validate_material(shared) && upload_identity(model, texture, shared) == base,
            "shared and plain spatial sources validate and hash identically");
        shared.shared_program = std::make_shared<const std::string>(material.program + " ");
        check(upload_identity(model, texture, shared) != base, "changed shared source bytes still change upload identity");
    }

    assets::Model relocated = model;
    relocated.source.logical_path = "data/art/models/other_layer.alo";
    relocated.notices.push_back({1, 2, 3, "provenance only"});
    relocated.meshes[0].name = "renamed";
    assets::Texture retagged = texture;
    retagged.source.logical_path = "data/art/textures/other_layer.dds";
    check(upload_identity(relocated, retagged, material) == base,
        "provenance and names must not change the upload identity");

    const auto differs = [&](const assets::Model& m, const assets::Texture& t,
                             const presentation::MaterialDescription& d, const std::string_view what) {
        check(upload_identity(m, t, d) != base, what);
    };
    assets::Model moved = model;
    moved.meshes[0].submeshes[0].vertices[2].position.z = 2.5F;
    differs(moved, texture, material, "a moved vertex must be a different asset");
    assets::Model uv = model;
    uv.meshes[0].submeshes[0].vertices[1].texcoord[0].x = 0.25F;
    differs(uv, texture, material, "a changed UV must be a different asset");
    assets::Model tinted = model;
    tinted.meshes[0].submeshes[0].vertices[0].color = {1.0F, 0.0F, 0.0F, 1.0F};
    differs(tinted, texture, material, "a changed vertex colour (uploaded as COLOR) must be a different asset");
    assets::Model rewound = model;
    rewound.meshes[0].submeshes[0].indices = {0, 2, 1};
    differs(rewound, texture, material, "reordered indices must be a different asset");
    assets::Model rigid = model;
    rigid.meshes[0].bone = 0;
    differs(rigid, texture, material, "a different rigid bone must be a different asset");
    assets::Model boneless = model;
    boneless.bones.pop_back();
    differs(boneless, texture, material, "a different bone count must be a different asset");
    assets::Model hidden = model;
    hidden.meshes[0].visible = false;
    differs(hidden, texture, material, "hiding a mesh must be a different asset");
    assets::Texture recolored = texture;
    recolored.mips[0].bytes[0] = std::byte{11};
    differs(model, recolored, material, "changed texel bytes must be a different asset");
    assets::Texture reformatted = texture;
    reformatted.format = assets::PixelFormat::bgra8;
    differs(model, reformatted, material, "a changed pixel format must be a different asset");
    presentation::MaterialDescription recompiled = material;
    recompiled.program += " ";
    differs(model, texture, recompiled, "changed shader source must be a different asset");
    presentation::MaterialDescription repassed = material;
    repassed.pass = presentation::RenderPass::transparent;
    differs(model, texture, repassed, "a changed render pass must be a different asset");
    presentation::MaterialDescription solid = material;
    solid.keeps_strength = true;
    differs(model, texture, solid, "a surface that keeps its strength in a fade must be a different asset");
    presentation::MaterialDescription rebound = material;
    rebound.bindings[0].value = 0.75F;
    differs(model, texture, rebound, "a changed binding value must be a different asset");
    presentation::MaterialDescription retyped = material;
    retyped.bindings[0].value = std::int32_t{0};
    differs(model, texture, retyped, "a changed binding type must be a different asset");
    // Length prefixes keep adjacent strings from aliasing.
    presentation::MaterialDescription left = material;
    left.technique = "ab";
    left.pass_name = "c";
    presentation::MaterialDescription right = material;
    right.technique = "a";
    right.pass_name = "bc";
    check(upload_identity(model, texture, left) != upload_identity(model, texture, right),
        "adjacent material selectors must not alias");

    // Per-binding textures (P1 #27 Planet.fx): none keeps the old identity;
    // each bound texture's name and texels are part of it.
    using presentation::godot_backend::detail::NamedTexture;
    check(upload_identity(model, texture, material, {}) == base,
        "an upload without per-binding textures keeps its identity");
    const std::array<NamedTexture, 1> cloud{{{"CloudTexture", &texture}}};
    const auto clouded = upload_identity(model, texture, material, cloud);
    check(clouded != base, "a per-binding texture must be a different asset");
    check(upload_identity(model, texture, material, cloud) == clouded, "equal per-binding textures share one identity");
    const std::array<NamedTexture, 1> renamed{{{"NormalTexture", &texture}}};
    check(upload_identity(model, texture, material, renamed) != clouded,
        "a per-binding texture's binding name is part of the identity");
    const std::array<NamedTexture, 1> recoloured_cloud{{{"CloudTexture", &recolored}}};
    check(upload_identity(model, texture, material, recoloured_cloud) != clouded,
        "a per-binding texture's texels are part of the identity");

    using presentation::godot_backend::detail::UploadIdentity;
    using presentation::godot_backend::detail::UploadIdentityPool;
    using presentation::godot_backend::detail::upload_identity_bytes;
    UploadIdentityPool pool(2, 4096, 8);
    // The queued job owns the canonical bytes even if decoded assets change
    // or disappear before its digest is read.
    auto owned_model = model;
    auto owned_texture = texture;
    const auto owned = pool.submit(upload_identity_bytes(owned_model, owned_texture, material, cloud));
    owned_model.meshes.clear();
    owned_texture.mips.clear();
    check(owned.get() == clouded, "pending identity owns model and all texture bytes");

    std::vector<std::shared_future<UploadIdentity>> pending;
    std::vector<UploadIdentity> expected;
    for (const std::size_t length : {0U, 1U, 55U, 56U, 63U, 64U, 65U, 127U, 1024U, 4096U}) {
        std::vector<std::uint8_t> bytes(length);
        for (std::size_t index = 0; index < length; ++index)
            bytes[index] = static_cast<std::uint8_t>((index * 37U + length) & 255U);
        expected.push_back(core::sha256(bytes));
        pending.push_back(pool.submit(std::move(bytes)));
    }
    for (std::size_t index = 0; index < pending.size(); ++index)
        check(pending[index].get() == expected[index], "pooled SHA matches scalar at padding boundaries");
    auto state = pool.stats();
    check(state.input_capacity == 0 && state.pending == 0,
        "completed futures retain no admitted input capacity");
    check(state.peak_input_capacity <= 4096 && state.peak_pending <= 8,
        "queued and running inputs respect capacity and job limits");

    // Spare allocation, rather than byte length, is the queue's memory cost.
    UploadIdentityPool capacity_pool(2, 4096, 8);
    pending.clear();
    for (std::size_t index = 0; index < 32; ++index) {
        std::vector<std::uint8_t> bytes;
        bytes.reserve(3072);
        bytes.push_back(static_cast<std::uint8_t>(index));
        pending.push_back(capacity_pool.submit(std::move(bytes)));
    }
    for (const auto& future : pending) static_cast<void>(future.get());
    state = capacity_pool.stats();
    check(state.peak_input_capacity >= 3072 && state.peak_input_capacity <= 4096,
        "admission accounts spare vector capacity");
    check(state.pending == 0 && state.input_capacity == 0,
        "retained futures release spare input allocations");

    UploadIdentityPool oversized_pool(2, 4096, 8);
    const std::vector<std::uint8_t> large(128U * 1024U, 17);
    const auto large_expected = core::sha256(large);
    const auto large_first = oversized_pool.submit(large);
    const auto large_second = oversized_pool.submit(large);
    check(large_first.get() == large_expected && large_second.get() == large_expected,
        "oversized inputs still produce exact identities");
    state = oversized_pool.stats();
    check(state.peak_pending == 1 && state.peak_input_capacity == large.capacity(),
        "an oversized input is admitted alone");

    using PendingResult = std::pair<std::shared_future<UploadIdentity>, UploadIdentity>;
    std::array<std::vector<PendingResult>, 4> concurrent;
    std::vector<std::thread> producers;
    for (std::size_t lane = 0; lane < concurrent.size(); ++lane) {
        producers.emplace_back([&, lane] {
            for (std::size_t index = 0; index < 16; ++index) {
                std::vector<std::uint8_t> bytes(256, static_cast<std::uint8_t>(lane * 16 + index));
                const auto digest = core::sha256(bytes);
                concurrent[lane].emplace_back(pool.submit(std::move(bytes)), digest);
            }
        });
    }
    for (std::thread& producer : producers) producer.join();
    for (const auto& lane : concurrent) {
        for (const auto& [future, digest] : lane)
            check(future.get() == digest, "concurrent admissions keep each input's digest");
    }
    state = pool.stats();
    check(state.pending == 0 && state.input_capacity == 0
            && state.peak_pending <= 8 && state.peak_input_capacity <= 4096,
        "concurrent producers preserve admission accounting");

    pending.clear();
    {
        UploadIdentityPool draining(1);
        for (std::size_t index = 0; index < 8; ++index) pending.push_back(draining.submit(large));
        static_cast<void>(draining.submit(large)); // A failed upload may discard its future.
    }
    for (const auto& future : pending)
        check(future.get() == large_expected, "shutdown drains owned work and leaves valid digest futures");
}

// The identity is hashed from a stream (no buffer) and, on the pool, from shared snapshots: both give exactly the digest of
// the canonical byte sequence (core::sha256 over upload_identity_bytes).
void upload_identity_streaming_contracts() {
    using namespace eawr;
    using presentation::godot_backend::detail::NamedTexture;
    using presentation::godot_backend::detail::UploadIdentity;
    using presentation::godot_backend::detail::UploadIdentityInputs;
    using presentation::godot_backend::detail::UploadIdentityPool;
    using presentation::godot_backend::detail::upload_identity;
    using presentation::godot_backend::detail::upload_identity_bytes;
    auto model = std::make_shared<assets::Model>();
    model->bones.resize(3);
    for (std::size_t mesh_index = 0; mesh_index < 3; ++mesh_index) {
        assets::Mesh mesh;
        mesh.bone = static_cast<std::int32_t>(mesh_index);
        assets::Submesh submesh;
        // Well past the 64 KiB flush size of the streaming writer, so it flushes mid-vertex-list several times.
        submesh.vertices.resize(4000 + 700 * mesh_index);
        for (std::size_t index = 0; index < submesh.vertices.size(); ++index) {
            submesh.vertices[index].position = {static_cast<float>(index), static_cast<float>(mesh_index), 2.0F};
            submesh.vertices[index].texcoord[0] = {0.5F, static_cast<float>(index % 7)};
        }
        for (std::size_t index = 0; index + 2 < submesh.vertices.size(); ++index)
            submesh.indices.push_back(static_cast<std::uint16_t>(index));
        mesh.submeshes.push_back(std::move(submesh));
        model->meshes.push_back(std::move(mesh));
    }
    // The identity reads the texture through its digest: mips of different sizes and an empty one go into that.
    auto texture = std::make_shared<assets::Texture>();
    texture->width = 512;
    texture->height = 512;
    texture->mips.push_back({512, 512, 2048, std::vector<std::byte>(300U * 1024U, std::byte{7})});
    texture->mips.push_back({256, 256, 1024, std::vector<std::byte>(40U * 1024U, std::byte{9})});
    texture->mips.push_back({1, 1, 4, {}});
    auto cloud = std::make_shared<assets::Texture>(*texture);
    cloud->mips[0].bytes[12345] = std::byte{200};
    presentation::MaterialDescription material;
    material.route = presentation::MaterialRoute::modern_spatial;
    material.program = "shader_type spatial; void fragment() { ALBEDO = vec3(1.0); }";
    material.bindings.push_back({"eawr_scale", 0.5F});
    material.bindings.push_back({"cloud", std::string("cloud_tex")});

    for (const std::optional<presentation::ModelSurface> surface : {std::optional<presentation::ModelSurface>{},
             std::optional<presentation::ModelSurface>{presentation::ModelSurface{1, 0, false}}}) {
        const presentation::ModelView view(*model, surface);
        const std::array<NamedTexture, 1> named{{{"cloud", cloud.get()}}};
        const auto bytes = upload_identity_bytes(view, *texture, material, named);
        check(bytes.size() > 64U * 1024U * 4U, "the streaming test input spans many flushes");
        const auto expected = core::sha256(bytes);
        check(upload_identity(view, *texture, material, named) == expected,
            "the streamed identity equals SHA-256 of the canonical bytes");
        check(upload_identity(view, *texture, material) == core::sha256(upload_identity_bytes(view, *texture, material)),
            "the streamed identity without per-binding textures equals the canonical digest");

        auto inputs = std::make_shared<UploadIdentityInputs>();
        inputs->model = model;
        inputs->surface = surface;
        inputs->texture = assets::compute_texture_digest(*texture);
        inputs->material = material;
        inputs->bindings.emplace_back("cloud", assets::compute_texture_digest(*cloud));
        inputs->cost = 1024U;
        check(inputs->evaluate() == expected, "an identity job evaluates to the canonical digest");

        UploadIdentityPool pool(2, 4096, 8);
        std::shared_ptr<const UploadIdentityInputs> shared = inputs;
        inputs.reset();
        auto future = pool.submit(shared);
        check(future.get() == expected, "the pool evaluates the identity from shared snapshots");
        check(shared.use_count() == 1, "a finished job drops its inputs before the digest is observable");
        const auto state = pool.stats();
        check(state.input_capacity == 0 && state.pending == 0 && state.peak_input_capacity == 1024U,
            "a job's declared cost is its admission size and is released");
    }
}

void mesh_upload_checks_contracts() {
    using namespace eawr;
    using namespace presentation::godot_backend::detail;
    auto model = std::make_shared<assets::Model>();
    model->bones.resize(1);
    auto& mesh = model->meshes.emplace_back();
    mesh.visible = false;
    mesh.bone = 0;
    auto& surface = mesh.submeshes.emplace_back();
    surface.vertices.resize(2048);
    surface.vertices[2].position.z = 13.0F;
    surface.indices = {2, 0, 1};
    auto inputs = std::make_shared<UploadIdentityInputs>();
    inputs->model = model;
    inputs->cost = surface.vertices.size() * sizeof(assets::Vertex) + surface.indices.size() * sizeof(std::uint16_t);
    check(!MeshUploadChecks::eligible(*inputs, true, true), "whole-model uploads keep their local checks");
    inputs->surface = presentation::ModelSurface{0, 0, true};
    check(MeshUploadChecks::eligible(*inputs, true, true) && !MeshUploadChecks::eligible(*inputs, false, true),
        "only resident single surfaces offer checks to their identity job");
    check(!MeshUploadChecks::eligible(*inputs, true, false), "loading retains its original identity budget and work");
    const auto bytes = inputs->cost;
    inputs->cost = 128U * 1024U - 1;
    check(!MeshUploadChecks::eligible(*inputs, true, true), "a tiny surface stays local");
    inputs->cost = 8U * 1024U * 1024U + 1;
    check(!MeshUploadChecks::eligible(*inputs, true, true), "optional work has an upper byte bound");
    inputs->cost = bytes;
    model->bones.resize(4097);
    check(!MeshUploadChecks::eligible(*inputs, true, true), "an oversized skeleton stays local");
    model->bones.resize(1);

    // Block the only worker until the caller has taken the no-wait path.
    UploadIdentityPool pool(1);
    std::promise<void> release;
    const auto barrier = pool.submit_job([gate = release.get_future()] {
        // A future regression that waits in poll must fail instead of hanging the test.
        static_cast<void>(gate.wait_for(std::chrono::seconds(10)));
        return UploadIdentity{};
    }, 0);
    const auto identity = inputs->evaluate();
    auto checks = std::make_shared<MeshUploadChecks>(true, std::uint8_t{2}, false);
    const auto pending = MeshUploadChecks::submit(pool, inputs, checks);
    const auto early = checks->poll();
    auto abandoned = std::make_shared<MeshUploadChecks>(false, std::uint8_t{0}, false);
    const std::weak_ptr<MeshUploadChecks> weak = abandoned;
    const auto discarded = MeshUploadChecks::submit(pool, inputs, abandoned);
    abandoned.reset();
    const bool expired = weak.expired();
    release.set_value();
    barrier.get();
    check(!early && expired, "a late result cannot stall or keep an abandoned check alive");
    check(pending.get() == identity && discarded.get() == identity, "optional checks preserve the canonical identity");
    assets::ContentDigest expected;
    expected.scalar(true);
    expected.scalar(std::uint8_t{2});
    expected.scalar(false);
    expected.scalar(mesh.bone);
    expected.bytes(surface.vertices.data(), surface.vertices.size() * sizeof(assets::Vertex));
    expected.bytes(surface.indices.data(), surface.indices.size() * sizeof(std::uint16_t));
    const auto result = checks->poll();
    check(result && result->hidden && result->digest.value() == expected.value(),
        "the worker publishes both checks for the same forced-visible surface");
    check(pool.stats().pending == 0 && pool.stats().input_capacity == 0 && model.use_count() == 2,
        "published checks retain no model or pool capacity");
    model->bones.front().billboard = 1;
    auto billboard = std::make_shared<MeshUploadChecks>(false, std::uint8_t{0}, false);
    const auto done = MeshUploadChecks::submit(pool, inputs, billboard);
    check(done.get() == inputs->evaluate(), "a play-time upload keeps its identity");
    const auto changed = billboard->poll();
    check(changed && !changed->hidden, "billboard motion still rules out a hidden collapse");
}

void upload_identity_job_failure_contracts() {
    using namespace eawr;

    using presentation::godot_backend::detail::UploadIdentity;
    using presentation::godot_backend::detail::UploadIdentityPool;
    UploadIdentityPool pool(1, 4096, 8);
    auto shared = std::make_shared<int>(5);
    const std::weak_ptr<int> captured = shared;
    auto failing = pool.submit_job([held = shared]() -> UploadIdentity { throw std::runtime_error("identity job failed"); }, 512U);
    shared.reset();
    bool thrown = false;
    try {
        static_cast<void>(failing.get());
    } catch (const std::runtime_error& error) {
        thrown = std::string_view(error.what()) == "identity job failed";
    }
    check(thrown, "a failing identity job delivers its exception through the future, it does not end the worker");
    check(captured.expired(), "a failed job drops what it captured before its exception is observable");
    const auto after = pool.stats();
    check(after.pending == 0 && after.input_capacity == 0, "a failed job releases its admission size and its queue slot");
    UploadIdentity expected{};
    expected[0] = 42;
    auto later = pool.submit_job([expected] { return expected; }, 16U);
    check(later.get() == expected, "the pool keeps serving after a job failed");
    auto bytes = pool.submit(std::vector<std::uint8_t>{1, 2, 3});
    check(bytes.get() == core::sha256(std::vector<std::uint8_t>{1, 2, 3}), "the byte path is unchanged");
    bool refused = false;
    try {
        static_cast<void>(pool.submit(std::shared_ptr<const presentation::godot_backend::detail::UploadIdentityInputs>{}));
    } catch (const std::invalid_argument&) {
        refused = true;
    }
    check(refused && pool.stats().pending == 0, "missing identity inputs are refused at the submit, before a job is queued");
}

void lighting_propagation_contracts() {
    using namespace eawr;

    using presentation::godot_backend::detail::materials_need_lighting;
    using presentation::godot_backend::detail::same_material_lighting;
    // The same fields as GodotRenderer::LightingState that the material pass reads, plus the light's own shadow distance.
    struct Lighting final {
        std::array<std::array<float, 16>, 3> sph{};
        std::array<std::array<float, 16>, 3> sph_fill{};
        std::array<float, 3> sun_diffuse{2.0F, 1.88F, 1.72F};
        std::array<float, 3> toward_light{0.0F, 1.0F, 0.0F};
        std::array<float, 3> specular{2.0F, 1.88F, 1.72F};
        std::array<float, 3> shadow_floor{0.5F, 0.5F, 0.5F};
        std::array<float, 3> ambient{0.08F, 0.08F, 0.10F};
        float shadow_max_distance{4096.0F};
        bool operator==(const Lighting&) const = default;
    };
    const Lighting base;
    check(same_material_lighting(base, base), "equal lighting is the same for the materials");
    Lighting moved = base;
    moved.shadow_max_distance = 700.0F;
    check(same_material_lighting(base, moved) && !materials_need_lighting(std::optional<Lighting>(base), moved),
        "a different shadow distance alone does not touch the materials");
    const std::array<std::function<void(Lighting&)>, 7> material_edits{{
        [](Lighting& l) { l.sph[1][5] += 0.25F; }, [](Lighting& l) { l.sph_fill[2][0] += 0.25F; },
        [](Lighting& l) { l.sun_diffuse[0] += 0.25F; }, [](Lighting& l) { l.toward_light[2] += 0.25F; },
        [](Lighting& l) { l.specular[1] += 0.25F; }, [](Lighting& l) { l.shadow_floor[2] += 0.25F; },
        [](Lighting& l) { l.ambient[0] += 0.25F; }}};
    for (std::size_t field = 0; field < material_edits.size(); ++field) {
        Lighting changed = base;
        material_edits[field](changed);
        check(!same_material_lighting(base, changed) && materials_need_lighting(std::optional<Lighting>(base), changed),
            "every value a material reads makes the materials need the new lighting (field " + std::to_string(field) + ")");
    }
    Lighting not_a_number = base;
    not_a_number.specular[0] = std::numeric_limits<float>::quiet_NaN();
    check(materials_need_lighting(std::optional<Lighting>(not_a_number), not_a_number),
        "a NaN never compares equal, so it is always pushed");
    check(materials_need_lighting(std::optional<Lighting>{}, base), "the first lighting always goes to the materials");

    // The renderer's materials: configured under the lighting current at that moment; set_lighting pushes it to all of
    // them (the old pass) or only when the material values moved (the new one). The compose of every arriving slot sets
    // lighting twice with only the shadow distance differing, and creates materials in between.
    struct Store final {
        std::optional<Lighting> current;
        std::vector<std::optional<Lighting>> materials; // empty = the frozen constants, never lit
        std::size_t writes{};
        bool skip{};
        void create() { materials.push_back(current); }
        void set(const Lighting& next) {
            const bool need = skip ? presentation::godot_backend::detail::materials_need_lighting(current, next) : true;
            current = next;
            if (!need) return;
            for (auto& material : materials) {
                material = next;
                ++writes;
            }
        }
    };
    Store every_call;
    Store changed_only;
    changed_only.skip = true;
    for (Store* store : {&every_call, &changed_only}) {
        store->create();
        store->create(); // uploaded before any lighting was set
        Lighting lighting = base;
        for (std::size_t slot = 0; slot < 456; ++slot) {
            if (slot == 200) lighting.sph[0][0] += 1.0F; // a real change in the middle of the growth
            Lighting start = lighting;
            start.shadow_max_distance = 4096.0F; // the compose start: the state's own distance
            store->set(start);
            store->create();
            store->create();
            store->create();
            Lighting finish = lighting;
            finish.shadow_max_distance = 900.0F + static_cast<float>(slot); // the closing pass: the reach of the scene
            store->set(finish);
            if (slot % 7 == 0) store->create(); // a purchase between slots
        }
    }
    check(every_call.materials.size() == changed_only.materials.size(), "both stores hold the same materials");
    bool identical = every_call.current == changed_only.current;
    for (std::size_t index = 0; index < every_call.materials.size(); ++index) {
        auto left = every_call.materials[index];
        auto right = changed_only.materials[index];
        if (left && right) {
            left->shadow_max_distance = right->shadow_max_distance = 0.0F; // the material holds none: compare the rest
            identical = identical && *left == *right;
        } else {
            identical = identical && !left.has_value() && !right.has_value();
        }
    }
    check(identical, "every material ends with the same lighting whether each call pushed it or only a change did");
    check(changed_only.writes * 20 < every_call.writes, "the growth no longer pushes the lighting to every material on every slot");
}

void instance_resource_contracts() {
    using namespace eawr;

    using presentation::godot_backend::detail::InstanceTransition;
    using presentation::godot_backend::detail::reconcile_instance;
    const std::optional<sim::AssetId> visible_asset{91};
    check(reconcile_instance(visible_asset, std::nullopt) == InstanceTransition::remove,
        "a missing requested asset must remove the entity's stale visible instance");
    check(reconcile_instance(std::nullopt, visible_asset) == InstanceTransition::create,
        "the entity must recover by creating an instance after its asset becomes available");
    check(reconcile_instance(visible_asset, visible_asset) == InstanceTransition::retain,
        "a still-valid entity instance must retain its RID");

    // This ledger drives the production RID registry. Exercise the lifecycle
    // that a live viewer sees when multiple scene entities share resources,
    // switch scenes repeatedly, recover an unavailable replacement and then
    // shut down with no retained renderer assets.
    presentation::godot_backend::detail::ResourceLeaseLedger leases;
    check(leases.upload(91), "first successful upload must create a resource lease");
    check(leases.retain(91) && leases.retain(91) && leases.references(91) == 3,
        "shared scene references must hold one stable asset bundle");
    for (std::size_t scene_switch = 0; scene_switch < 32; ++scene_switch) {
        check(reconcile_instance(visible_asset, std::nullopt) == InstanceTransition::remove,
            "unavailable replacement must remove stale scene instances during churn");
        check(reconcile_instance(std::nullopt, visible_asset) == InstanceTransition::create,
            "replacement recovery must create a fresh instance during churn");
    }
    check(leases.release(91) == presentation::godot_backend::detail::ResourceLeaseLedger::Release::retained
            && leases.release(91)
                == presentation::godot_backend::detail::ResourceLeaseLedger::Release::retained
            && leases.release(91) == presentation::godot_backend::detail::ResourceLeaseLedger::Release::free,
        "shared resource bundle must free only after its final release");
    check(!leases.contains(91) && leases.resources().empty(),
        "failed replacement or shutdown must leave no stale leased resource instances");
    check(!leases.retain(404) && leases.release(404)
            == presentation::godot_backend::detail::ResourceLeaseLedger::Release::missing,
        "failed uploads must not create a lease that a later release can free");

    presentation::godot_backend::detail::DiagnosticBuffer diagnostics;
    diagnostics.push(diagnostic("snapshot references unloaded renderer asset 91"));
    for (std::size_t repeat = 0; repeat < 200; ++repeat) {
        diagnostics.push(diagnostic("snapshot references unloaded renderer asset 91"));
    }
    check(diagnostics.entries().size() == 1,
        "consecutive identical missing-asset failures must be deduplicated");
    for (std::size_t index = 0;
         index < presentation::godot_backend::detail::DiagnosticBuffer::capacity + 8;
         ++index) {
        diagnostics.push(diagnostic("snapshot references unloaded renderer asset "
            + std::to_string(100 + index)));
    }
    const auto retained = diagnostics.entries();
    check(retained.size()
            == presentation::godot_backend::detail::DiagnosticBuffer::capacity,
        "renderer diagnostic retention must stay at its fixed capacity");
    check(retained.front().message == "snapshot references unloaded renderer asset 108",
        "bounded diagnostic retention must evict the oldest failure deterministically");
    check(retained.back().message == "snapshot references unloaded renderer asset 171",
        "bounded diagnostic retention must preserve the newest failure");

    // A source triangle with an outward +Z normal is CCW in its local XY plane.
    // Godot's production cull_back path keeps the opposite index order when
    // viewed from +Z. Exercise the same index selector used by upload_mesh.
    assets::Submesh synthetic;
    synthetic.vertices.resize(6);
    synthetic.vertices[0].position = {0.0F, 0.0F, 0.0F};
    synthetic.vertices[1].position = {1.0F, 0.0F, 0.0F};
    synthetic.vertices[2].position = {0.0F, 1.0F, 0.0F};
    synthetic.vertices[3].position = {2.0F, 0.0F, 0.0F};
    synthetic.vertices[4].position = {3.0F, 0.0F, 0.0F};
    synthetic.vertices[5].position = {2.0F, 1.0F, 0.0F};
    for (assets::Vertex& vertex : synthetic.vertices) vertex.normal = {0.0F, 0.0F, 1.0F};
    synthetic.indices = {0, 1, 2, 3, 4, 5};
    std::array<std::uint16_t, 6> uploaded_indices{};
    for (std::size_t index = 0; index < synthetic.indices.size(); ++index) {
        uploaded_indices[index] = presentation::godot_backend::detail::uploaded_triangle_index(
            synthetic.indices, index);
    }
    check(uploaded_indices == std::array<std::uint16_t, 6>{0, 2, 1, 3, 5, 4},
        "ALO outward CCW triangles must reach Godot as clockwise triangles without changing triangle order");
    for (std::size_t index = 0; index < uploaded_indices.size(); index += 3) {
        const assets::Vec3f& a = synthetic.vertices[uploaded_indices[index]].position;
        const assets::Vec3f& b = synthetic.vertices[uploaded_indices[index + 1]].position;
        const assets::Vec3f& c = synthetic.vertices[uploaded_indices[index + 2]].position;
        const float signed_area = (b.x - a.x) * (c.y - a.y)
            - (b.y - a.y) * (c.x - a.x);
        check(signed_area < 0.0F,
            "uploaded triangles must face clockwise while retaining their +Z outward vertex normals");
    }
    check(synthetic.indices == std::vector<std::uint16_t>{0, 1, 2, 3, 4, 5},
        "winding conversion must not mutate decoded ALO geometry");
    // A trailing partial triangle passes through instead of reading past the end.
    const std::vector<std::uint16_t> partial{0, 1, 2, 3, 4};
    check(presentation::godot_backend::detail::uploaded_triangle_index(partial, 3) == 3
            && presentation::godot_backend::detail::uploaded_triangle_index(partial, 4) == 4,
        "indices after the last complete triangle must stay in bounds and unchanged");
}

// #2856: the GPU ledger counts duplicate uploads of one content once as unique.
void gpu_memory_ledger_contracts() {
    using namespace eawr;
    namespace detail = presentation::godot_backend::detail;
    detail::GpuMemoryLedger ledger;
    assets::Texture texture;
    texture.format = assets::PixelFormat::bc1;
    texture.width = 4;
    texture.height = 4;
    texture.mips.push_back({.width = 4, .height = 4, .bytes = std::vector<std::byte>(8, std::byte{7})});
    assets::Texture other = texture;
    other.mips[0].bytes[0] = std::byte{8};
    const detail::GpuItem first = detail::texture_item(texture);
    const detail::GpuItem copy = detail::texture_item(texture);
    const detail::GpuItem distinct = detail::texture_item(other);
    check(first.key == copy.key && first.key != distinct.key && first.bytes == 8 && first.compressed,
        "texture content keys follow the uploaded bytes");
    check(first.check == copy.check && first.check != distinct.check && first.check != first.key,
        "the second texture digest is independent of the first");
    ledger.add(first);
    ledger.add(copy);
    ledger.add(distinct);
    auto totals = ledger.totals()[static_cast<std::size_t>(detail::GpuCategory::texture)];
    check(totals.live == 3 && totals.live_bytes == 24 && totals.unique == 2 && totals.unique_bytes == 16
            && totals.compressed_bytes == 24 && totals.uploads == 3,
        "duplicate texture uploads count as live but not unique");
    ledger.reuse(copy);
    check(ledger.totals()[static_cast<std::size_t>(detail::GpuCategory::texture)].reuses == 1,
        "a request served by a resident copy counts as a reuse");
    ledger.remove(first);
    ledger.remove(distinct);
    totals = ledger.totals()[static_cast<std::size_t>(detail::GpuCategory::texture)];
    check(totals.live == 1 && totals.unique == 1 && totals.unique_bytes == 8 && totals.uploads == 3,
        "a key stays unique while one upload still holds it");
    ledger.remove(copy);
    ledger.remove(copy);
    totals = ledger.totals()[static_cast<std::size_t>(detail::GpuCategory::texture)];
    check(totals.live == 0 && totals.live_bytes == 0 && totals.unique == 0 && totals.unique_bytes == 0,
        "released uploads leave nothing live and an extra release is ignored");
    assets::Texture rgb = texture;
    rgb.format = assets::PixelFormat::bgr8;
    rgb.mips[0].bytes.assign(48, std::byte{1});
    check(detail::texture_item(rgb).bytes == 64 && !detail::texture_item(rgb).compressed,
        "three-channel textures are padded to four channels on the GPU");
    assets::Texture alpha = texture;
    alpha.format = assets::PixelFormat::a8;
    alpha.mips = {{4, 4, 4, std::vector<std::byte>(16, std::byte{9})}, {2, 2, 2, std::vector<std::byte>(4, std::byte{9})}};
    const auto alpha_item = detail::texture_item(alpha);
    const auto alpha_digest = assets::compute_texture_digest(alpha);
    check(alpha_item.bytes == 2U * (16U + 4U + 1U) && !alpha_item.compressed,
        "an alpha-only texture counts two device bytes per texel, its generated level included");
    check(alpha_item.key == alpha_digest.key && alpha_item.check == alpha_digest.check && alpha.mips[0].bytes.size() == 16,
        "its key is of the stored bytes, which stay one per texel");
    const std::array<std::uint64_t, 2> layers{detail::texture_item(texture).key, detail::texture_item(other).key};
    const auto unpacked = detail::texture_array_item(layers, 16, false), packed = detail::texture_array_item(layers, 16, true);
    check(unpacked.bytes == 2U * (16U * 16U * 4U * 4U / 3U) && !unpacked.compressed,
        "texture array layers are RGBA8 at the array edge with a full mip chain");
    check(packed.bytes == 2U * (16U + 4U + 1U + 1U + 1U) * 16U && packed.compressed && packed.key != unpacked.key,
        "compressed layers are counted in whole blocks and are another texture");
}

void block_layer_contracts() {
    using namespace eawr;
    namespace detail = eawr::presentation::godot_backend::detail;
    using detail::BlockFit;
    // A smooth picture whose colours lie on one line, as a compressed block stores them.
    const auto picture = [](const std::uint32_t edge) {
        std::vector<std::uint8_t> rgba;
        for (std::uint32_t y = 0; y < edge; ++y) for (std::uint32_t x = 0; x < edge; ++x)
            for (const std::uint32_t value : {64U + (x + y) * 64U / edge, 32U + (x + y) * 64U / edge, 230U, 255U}) rgba.push_back(static_cast<std::uint8_t>(value));
        return rgba;
    };
    const auto file = [&](const std::uint32_t edge, const std::size_t levels, const assets::PixelFormat format) {
        assets::Texture texture;
        texture.width = texture.height = edge;
        texture.format = format;
        auto rgba = picture(edge);
        for (std::uint32_t size = edge; texture.mips.size() < levels; size /= 2U) {
            assets::MipLevel level;
            level.width = level.height = size;
            level.row_pitch = (size + 3U) / 4U * (format == assets::PixelFormat::bc1 ? 8U : 16U);
            level.bytes = assets::encode_blocks(format, rgba, size, size);
            texture.mips.push_back(std::move(level));
            if (size == 1U) break;
            rgba = assets::box_halve_rgba(rgba, size, size);
        }
        return texture;
    };
    constexpr auto bc1 = assets::PixelFormat::bc1, bc3 = assets::PixelFormat::bc3;
    const std::size_t bytes = 16U * (64U + 16U + 4U + 1U + 1U + 1U); // the blocks of 32, 16, 8, 4, 2 and 1 texels
    const auto whole = file(64, 7, bc3), single = file(64, 1, bc3), exact = file(32, 1, bc3);
    check(detail::block_fit(whole, 32) == BlockFit::ready && detail::block_fit(whole, 64) == BlockFit::ready
            && detail::block_fit(single, 32) == BlockFit::made && detail::block_fit(exact, 32) == BlockFit::made
            && detail::block_fit(file(64, 7, bc1), 32) == BlockFit::made && detail::block_fit(file(64, 3, bc3), 32) == BlockFit::made,
        "a file with all its levels is copied, one of another block format or without levels is compressed again");
    auto torn = whole;
    torn.mips[2].bytes.pop_back();
    auto plain = whole;
    plain.format = assets::PixelFormat::rgba8;
    check(detail::block_fit(file(16, 5, bc3), 32) == BlockFit::redone && detail::block_fit(torn, 32) == BlockFit::redone
            && detail::block_fit(plain, 32) == BlockFit::redone && detail::block_chain(plain, 32).empty(),
        "a smaller, a damaged and an uncompressed file go the unpacked way first");
    const auto copied = detail::block_chain(whole, 32);
    std::vector<std::byte> stored;
    for (std::size_t level = 1; level < whole.mips.size(); ++level)
        stored.insert(stored.end(), whole.mips[level].bytes.begin(), whole.mips[level].bytes.end());
    check(copied.size() == bytes && copied == stored, "the levels of the file reach the card byte for byte");
    const std::array<std::uint64_t, 1> one{1};
    check(detail::texture_array_item(one, 32, true).bytes == copied.size(), "the ledger counts what a compressed layer holds");
    const auto kept = detail::block_chain(exact, 32);
    check(kept.size() == bytes && std::equal(exact.mips[0].bytes.begin(), exact.mips[0].bytes.end(), kept.begin()),
        "the largest level of a file of the right size is not compressed a second time");
    for (const auto& made : {detail::block_chain(single, 32), detail::block_chain(file(128, 1, bc3), 32), detail::block_chain(file(64, 7, bc1), 32)}) {
        check(made.size() == bytes, "a chain that is made has every level");
        if (made.size() != bytes) continue;
        auto wanted = picture(64);
        wanted = assets::box_halve_rgba(wanted, 64, 64);
        std::size_t at{};
        bool close = true;
        for (std::uint32_t size = 32; size >= 4; size /= 2U) {
            const std::size_t length = static_cast<std::size_t>(size / 4U) * (size / 4U) * 16U;
            const auto seen = assets::decode_blocks(bc3, std::span(made).subspan(at, length), size, size);
            // A block of a smaller level spans more of the gradient with its four colours.
            const int allowed = 6 + static_cast<int>(64U / size);
            close &= seen.size() == wanted.size();
            for (std::size_t texel = 0; close && texel < seen.size(); ++texel)
                close = std::abs(static_cast<int>(seen[texel]) - static_cast<int>(wanted[texel])) <= allowed;
            at += length;
            wanted = assets::box_halve_rgba(wanted, size, size);
        }
        check(close, "every made level shows the average of the picture");
    }
    using Fits = std::vector<BlockFit>;
    check(detail::blocks_pay(Fits(17, BlockFit::ready)) && detail::blocks_pay(Fits{BlockFit::ready, BlockFit::made})
            && !detail::blocks_pay(Fits(3, BlockFit::made)) && !detail::blocks_pay(Fits(3, BlockFit::redone))
            && !detail::blocks_pay(Fits{BlockFit::ready, BlockFit::redone}) && detail::blocks_pay(Fits{}),
        "a set stays unpacked when compressing it would load slower");
    // The ground's colours of a map with 51 layers and 34 pictures (#12877): 12 copied, 19 with levels to make, 3 to resize.
    Fits ground(12, BlockFit::ready);
    ground.insert(ground.end(), 19, BlockFit::made);
    ground.insert(ground.end(), 3, BlockFit::redone);
    check(!detail::blocks_pay(ground) && detail::blocks_pay(ground, 51) && detail::blocks_pay(ground, 39) && !detail::blocks_pay(ground, 38),
        "a set that replaces more layers than it has is compared with those");
}

namespace {
void device_memory_route_contracts() {
    namespace detail = eawr::presentation::godot_backend::detail;
    // Exercise the production request route with both engine dispatcher contracts.
    for (const bool separate : {false, true}) {
        detail::DeviceMemoryProbe routed;
        unsigned dispatches = 0, warnings = 0;
        auto now = detail::DeviceMemoryProbe::Clock::time_point{};
        std::function<void()> queued;
        const auto sample = [&] { routed.publish({8192, "routed sample"}); };
        const auto dispatch = [&] {
            ++dispatches;
            if (separate) queued = sample;
            else sample();
        };
        const auto request = [&] {
            return detail::request_device_memory(routed, dispatch, [&] { ++warnings; }, now);
        };
        auto result = request();
        check(dispatches == 1 && warnings == 0,
            "the first request dispatches once without a pending warning");
        check(bool(result) == !separate && bool(queued) == separate,
            "Safe publishes immediately while Separate queues the same sample");
        if (separate) {
            for (unsigned upload = 0; upload < 100; ++upload)
                check(!request() && warnings == 0 && dispatches == 1,
                    "normal upload bursts do not warn before the render queue is serviced");
            now += std::chrono::milliseconds{999};
            check(!request() && warnings == 0, "pending for less than a second is not stalled");
            queued();
        }
        now += std::chrono::seconds{2};
        result = request();
        check(result && result->bytes == 8192 && result->source == "routed sample"
                && dispatches == 1 && warnings == 0,
            "both routes return the published sample and completed probes never warn");
    }
    detail::DeviceMemoryProbe stalled;
    unsigned dispatches = 0, warnings = 0;
    auto now = detail::DeviceMemoryProbe::Clock::time_point{};
    const auto request = [&] {
        return detail::request_device_memory(stalled, [&] { ++dispatches; }, [&] { ++warnings; }, now);
    };
    check(!request() && warnings == 0, "dispatch itself never warns");
    now += std::chrono::milliseconds{999};
    check(!request() && warnings == 0, "a pending sample below the stall threshold stays quiet");
    now += std::chrono::milliseconds{1};
    check(!request() && warnings == 1 && dispatches == 1, "a sample stuck for one second warns once");
    now += std::chrono::seconds{3};
    check(!request() && warnings == 1 && dispatches == 1, "a stalled sample neither spams nor redispatches");
    stalled.publish({8192, "late sample"});
    const auto late = request();
    check(late && late->bytes == 8192 && late->source == "late sample" && warnings == 1,
        "a late completion still publishes normally after the diagnostic");
}
} // namespace

// #3027 GM-04: the texture budget drops mips only when the device's memory is known and full.
void texture_budget_contracts() {
    using namespace eawr;
    namespace detail = presentation::godot_backend::detail;
    {
        constexpr std::uint64_t mib = 1024U * 1024U;
        detail::TextureBudget budget;
        budget.set_override(100 * mib);
        const auto limit = budget.state().texture_budget;
        budget.add(limit - 2 * mib);
        detail::ParticleWarmBudget explosions, proxies(512, 96 * mib);
        const detail::ParticleWarmPolicy fire{"fire", "bump", "program", 1};
        const std::array charges{detail::ParticleWarmBudget::TextureCharge{"fire", 4 * mib},
            detail::ParticleWarmBudget::TextureCharge{"bump", mib}};
        const auto fits = [&](std::uint64_t bytes) { return budget.fits_optional(bytes, 0, 1); };
        check(explosions.admits(fire, charges) && proxies.admits(fire, charges)
            && !explosions.admits(fire, charges, fits) && !proxies.admits(fire, charges, fits),
            "two MiB free on the card refuses a five MiB effect despite both backend allowances");
        budget.remove(4 * mib, 1);
        check(explosions.admits(fire, charges, fits), "optional textures fit after space becomes available");
        unsigned colour_refs = 1, normal_refs = 2; // another draw shares the normal
        detail::ParticleTextureHolds holds(budget, [&](const std::string& name) {
            if (name == "fire" && !--colour_refs) budget.remove(4 * mib, 2);
            if (name == "bump" && !--normal_refs) budget.remove(mib, 2);
        });
        budget.add(5 * mib);
        explosions.commit(fire, charges);
        holds.hold("fire", "bump");
        budget.add(4 * mib); // newly visible surface
        detail::TextureDropProgress progress;
        progress.at_upload(budget, 2, [](std::size_t) { return true; });
        check(holds.evicted() && colour_refs == 0 && normal_refs == 1 && budget.drop() == 0
            && budget.state().resident_bytes == limit - mib,
            "a late visible arrival sheds only optional particle references before lowering mip detail");
        holds.clear();
        check(normal_refs == 1, "teardown does not release a shared texture twice after pressure");
    }
    {
        using Stream = detail::TextureStream<unsigned*, std::function<std::optional<unsigned*>()>>;
        detail::TextureBudget budget;
        budget.set_override(1000);
        budget.add(830); // 70 bytes left in the usable share
        unsigned freed{};
        Stream stream(1);
        const auto size = [](unsigned* const&) { return std::uint64_t{40}; };
        const auto release = [](unsigned* const& counter) { ++*counter; };
        const auto frame = [] { return std::uint64_t{1}; };
        const auto warm = [&](Stream::Batch batch) {
            return stream.prewarm(std::move(batch), budget, 830, 1, size, release, frame);
        };
        const Stream::Candidate shared{40, [&] { return &freed; }, {1, 2}};
        const Stream::Key first{1, 1}, second{2, 2};
        check(!warm({{first, shared}, {second, shared}}) && !stream.warming(),
            "two alternates fitting individually but exceeding the remaining budget queue nothing");
        check(warm({{first, shared}}) && budget.fits_optional(30, 0, 1) && !budget.fits_optional(31, 0, 1),
            "two wrecks sharing a texture reserve its cost once before installation");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!stream.finished() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
        check(stream.finished() == 1 && stream.find(first) == Stream::Found::absent,
            "a finished speculative result stays reclaimable until requested by a draw");
        budget.measure(870, 1);
        check(budget.state().other_bytes == 0, "a ready result is not charged twice from the device counter");
        detail::TextureWaiters waiters;
        waiters.add(first);
        waiters.add(first);
        check(!waiters.last(first) && stream.warming(), "one pending wreck still owns the shared result");
        if (waiters.last(first)) {
            if (const auto unused = stream.discard(first)) release(*unused);
        }
        check(freed == 1 && !stream.warming() && budget.fits_optional(70, 0, 1) && stream.stop().empty(),
            "evicting the last pending wreck frees its result and reservation before shutdown");
        enum class Outcome { abandoned, taken, failed };
        for (const auto outcome : {Outcome::abandoned, Outcome::taken, Outcome::failed}) {
            std::atomic<bool> started{}, proceed{};
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            Stream running(1);
            const auto job = [&]() -> std::optional<unsigned*> {
                started = true;
                while (!proceed && std::chrono::steady_clock::now() < until) std::this_thread::yield();
                if (outcome == Outcome::failed) return {};
                return &freed;
            };
            const bool admitted = running.prewarm({{first, {40, job, {1}}}}, budget, 830, 1, size, release, frame);
            while (admitted && !started && std::chrono::steady_clock::now() < until) std::this_thread::yield();
            check(started && !running.discard(first) && !budget.fits_optional(31, 0, 1),
                "discard returns without waiting and the running job retains its charge");
            if (outcome == Outcome::taken) running.request(first, [] { return std::nullopt; }, true);
            proceed = true;
            while (!running.finished() && std::chrono::steady_clock::now() < until) std::this_thread::yield();
            if (outcome == Outcome::taken) {
                check(running.take(first, [] { return std::nullopt; }) == &freed && running.take_unwanted().empty(),
                    "a new visible request takes over the running texture and its charge");
            } else {
                const auto unused = running.take_unwanted();
                check(unused.size() == (outcome == Outcome::failed ? 0U : 1U) && running.take_unwanted().empty(),
                    "a late abandoned result is returned exactly once and a failed read returns none");
            }
            check(running.stop().empty() && budget.fits_optional(70, 0, 1),
                "the taken, abandoned or failed result leaves no charge for the next batch");
        }
        Stream queued(0);
        const auto enqueue = [&] {
            return queued.prewarm({{first, shared}}, budget, 830, 1, size, release, frame);
        };
        check(enqueue() && queued.demand(2) && queued.take(first, [] { return std::nullopt; }) == &freed
            && budget.fits_optional(70, 0, 1), "demand takes the job and retires the reservation");
        check(enqueue(), "a second speculative job fits before a visible arrival");
        budget.add(50);
        detail::TextureDropProgress progress;
        progress.at_upload(budget, 1, [](std::size_t) { return true; });
        check(!queued.warming() && budget.drop() == 0 && freed == 1 && !enqueue(),
            "late visible texture cancels queued work without creating a texture or lowering detail");
    }
    {
        detail::DeviceMemoryProbe probe;
        detail::TextureBudget budget;
        check(!probe.memory() && !budget.probed(), "a pending VRAM probe leaves the budget unprobed");
        check(probe.begin() && !probe.begin(), "only one render-thread sample is dispatched");
        check(!probe.memory(), "dispatch does not publish a zero-byte fallback while pending");
        probe.publish({4096, "device sample", 8192});
        const auto memory = probe.memory();
        check(memory && memory->bytes == 4096 && memory->device_local_bytes == 8192 && memory->source == "device sample",
            "render-thread completion publishes local heap capacity, process budget and source together");
        budget.set_device(memory->bytes, memory->source);
        check(budget.probed() && budget.constrained() && !probe.begin(),
            "the cached render-thread sample enables the budget without another dispatch");
        budget.set_override(2048);
        budget.set_device(memory->bytes, memory->source);
        check(budget.state().device_bytes == 2048, "an explicit budget still wins over the cached sample");
        check(probe.begin(detail::DeviceMemoryProbe::Clock::now(), true) && !probe.memory()
                && !probe.begin(detail::DeviceMemoryProbe::Clock::now(), true),
            "a live target change requests one fresh sample and cannot use the stale budget while pending");
        probe.publish({3072, "fresh device sample", 8192});
        check(probe.memory()->bytes == 3072 && budget.state().device_bytes == 2048,
            "AA refresh sees current device pressure without changing the upload budget override");
        detail::DeviceMemoryProbe unsupported;
        check(unsupported.begin(), "unsupported probes also dispatch once");
        unsupported.publish({0, "unsupported driver"});
        const auto fallback = unsupported.memory();
        check(fallback && fallback->bytes == 0 && fallback->source == "unsupported driver"
                && !unsupported.begin(), "completed unsupported probes preserve the explicit fallback");
        device_memory_route_contracts();
        check(!unsupported.warn_pending_once(), "an unsupported completed probe is never pending");
        detail::TextureBudget disabled;
        disabled.disable();
        disabled.set_device(memory->bytes, memory->source);
        check(disabled.state().source == "off" && !disabled.constrained(),
            "a late probe result cannot enable an explicitly disabled budget");
    }
    {
        detail::ResourceResidency residency;
        residency.pressure();
        residency.budget(1000, 0);
        residency.add(7, false);
        residency.add(8, false);
        const std::array<std::uint64_t, 2> demand{7, 8};
        const auto before = detail::ResourceResidency::facts();
        std::uint64_t attempts{};
        detail::TextureBudget changing_budget;
        changing_budget.set_override(1000);
        changing_budget.add(500);
        for (unsigned frame = 0; frame < 120; ++frame) {
            check(!residency.eager(1000 + frame, 2, 1000),
                "GM-05: changing device usage keeps pressure active without clearing refusals");
            changing_budget.measure(600 + frame % 2 * 100, frame);
            const auto state = changing_budget.state();
            check(state.other_bytes == 100 + frame % 2 * 100,
                "GM-05: fixture varies measured non-texture usage every frame");
            residency.budget(state.device_bytes, state.drop);
            for (const auto asset : residency.plan(demand).admit) {
                ++attempts;
                if (asset == 7) residency.admission_failed(asset); // forced allocator refusal
                else residency.resident(asset, true);
            }
        }
        check(attempts == 2 && detail::ResourceResidency::facts().admission_failures == before.admission_failures + 1,
            "GM-05: a forced refusal is counted once and never retried on unchanged frames");
        check(detail::ResourceResidency::facts().admissions == before.admissions + 1,
            "GM-05: a refused asset does not block other admissions");
        const std::array<std::uint64_t, 1> absent{8};
        static_cast<void>(residency.plan(absent));
        check(residency.plan(demand).admit == std::vector<std::uint64_t>{7},
            "GM-05: demand re-entry permits a new admission attempt");
        residency.admission_failed(7);
        residency.budget(2000, 0);
        check(residency.plan(demand).admit == std::vector<std::uint64_t>{7},
            "GM-05: device budget changes permit a new attempt");

        residency.admission_failed(7);
        residency.budget(2000, 1);
        check(residency.plan(demand).admit == std::vector<std::uint64_t>{7},
            "GM-05: changed mip detail permits a smaller admission");
        residency.admission_failed(7);
        residency.remove(7);
        residency.add(7, false);
        check(residency.plan(demand).admit == std::vector<std::uint64_t>{7},
            "GM-05: a released asset cannot leave a refusal on a replacement");
    }
    {
        assets::Model model;
        model.bones.resize(2);
        model.bones[0].parent = 1;
        model.bones[1].parent = -1;
        for (auto& bone : model.bones) bone.relative_transform = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        model.meshes.resize(1);
        model.meshes[0].bone = 0;
        model.meshes[0].visible = true;
        model.meshes[0].submeshes.resize(1);
        const auto upload_rest = [&](const bool eager) {
            detail::ResourceResidency residency;
            const bool resident = residency.eager(0, 2, eager ? 100 : 1);
            check(resident == eager, "GM-05: parity fixture selects eager and dormant upload");
            std::optional<presentation::animation::Pose> rest;
            // The production mesh uploader calls this shared validation before its residency split.
            return detail::prepare_rigid_rest_pose(model, model.meshes[0].bone >= 0, rest);
        };
        const bool eager = upload_rest(true);
        const bool dormant = upload_rest(false);
        check(!eager && !dormant, "GM-05: child-before-parent rigid upload is refused in both residency modes");
        model.bones[0].parent = -1;
        model.bones[1].parent = 0;
        check(upload_rest(true) && upload_rest(false),
            "GM-05: parent-first rigid upload validates in both residency modes");

        detail::RigidRestCache cache;
        std::optional<presentation::animation::Pose> scratch;
        auto owner = std::make_shared<const assets::Model>(model);
        const std::weak_ptr<const assets::Model> weak = owner;
        auto& first = cache.select(*owner, owner, scratch);
        check(detail::prepare_rigid_rest_pose(*owner, true, first), "rigid surface samples a valid bind pose");
        std::optional<presentation::animation::Pose> next;
        auto& second = cache.select(*owner, owner, next);
        check(&first == &second && &second != &next && second.has_value(),
            "adjacent surfaces of one immutable model reuse its validated pose");
        check(&cache.select(model, owner, next) == &next && !next,
            "a derived view cannot borrow the owner's cached pose");
        check(&cache.select(*owner, {}, next) == &next,
            "a reloaded model without a retained snapshot uses upload-local storage");
        owner.reset();
        check(weak.expired(), "a cached pose cannot pin the model or its geometry");
        model.bones[0].parent = 1;
        owner = std::make_shared<const assets::Model>(model);
        auto& invalid = cache.select(*owner, owner, next);
        check(!invalid && !detail::prepare_rigid_rest_pose(*owner, true, invalid),
            "GM-05: switching models validates the new hierarchy even after a successful upload");
        model.bones.resize(4097);
        owner = std::make_shared<const assets::Model>(model);
        check(&cache.select(*owner, owner, next) == &next, "large hierarchies stay local to one upload");
    }
    {
        assets::Mesh mesh;
        mesh.bone = 0;
        assets::Submesh surface;
        surface.vertices.resize(4);
        surface.indices = {0, 1, 2, 2, 1, 0};
        const auto collapsed = [&] { return detail::hidden_surface_collapses(mesh, surface, 1); };
        check(collapsed(), "UA-C6: a rigid indexed surface collapses to one bone origin");
        surface.vertices[3].position.x = std::numeric_limits<float>::infinity();
        check(collapsed(), "an unused non-finite vertex must not change the referenced triangles");
        surface.indices.back() = 3;
        check(!collapsed(), "a referenced non-finite vertex prevents the hidden shortcut");
        surface.vertices[3].position.x = 1.0F;
        surface.indices.back() = 4;
        check(!collapsed(), "rigid triangles reject out-of-range indices even with all finite positions");
        surface.indices.pop_back();
        check(!collapsed(), "an incomplete rigid triangle cannot collapse");
        surface.indices.clear();
        surface.vertices.resize(3);
        check(collapsed(), "a complete unindexed rigid triangle collapses");
    }
    {
        detail::ResourceResidency residency;
        check(residency.eager(400, 600, 1000), "GM-05: exactly fitting content stays eager");
        residency.add(1, true);
        const std::array<std::uint64_t, 1> demand{2};
        check(residency.plan(demand).evict.empty() && residency.plan(demand).admit.empty(),
            "GM-05: fitting cards never evict unused content");
        check(!residency.eager(1000, 1, 1000), "GM-05: projected pressure defers before allocation");
        residency.add(2, false);
        const auto changes = residency.plan(demand);
        check(changes.evict == std::vector<std::uint64_t>{1} && changes.admit == std::vector<std::uint64_t>{2},
            "GM-05: unused content leaves before demanded reserve content enters");
        residency.resident(1, false);
        residency.resident(2, true);
        check(residency.plan(demand).evict.empty() && residency.plan(demand).admit.empty(),
            "GM-05: unchanged demand does not churn uploads");
        residency.remove(1);
        const std::array<std::uint64_t, 2> duplicate{2, 2};
        check(residency.plan(duplicate).admit.empty(), "GM-05: duplicate instances share residency");
        detail::ResourceResidency unknown;
        check(unknown.eager(UINT64_MAX, UINT64_MAX, 0), "GM-05: unknown device memory is unconstrained");
        check(!unknown.eager(UINT64_MAX, 1, UINT64_MAX), "GM-05: admission comparison cannot overflow");
        detail::ResourceResidency measured;
        measured.add(1, true);
        measured.add(2, true);
        measured.pressure();
        const std::array<std::uint64_t, 1> visible{1};
        check(measured.plan(visible).evict == std::vector<std::uint64_t>{2},
            "GM-05: measured pressure evicts unused content without another upload");
    }
    using Budget = detail::TextureBudget;
    assets::Texture texture;
    for (std::uint32_t edge = 1024; edge >= 1; edge /= 2) texture.mips.push_back({.width = edge, .height = edge, .row_pitch = 0, .bytes = {}});
    const Budget::MipEdges edges = Budget::mip_edges(texture);
    check(Budget::usable_drop(edges, 0) == 0 && Budget::usable_drop(edges, 2) == 2,
        "a drop removes the asked number of top mips");
    check(Budget::usable_drop(edges, 9) == 4, "a drop stops before the top edge falls under 64");
    const Budget::MipEdges single{{2048, 2048}};
    check(Budget::usable_drop(single, 3) == 0, "a texture without a stored chain is never dropped");
    const Budget::MipEdges small{{64, 64}, {32, 32}, {16, 16}};
    check(Budget::usable_drop(small, 2) == 0, "a small texture keeps its top mip");

    Budget budget;
    budget.add(1ULL << 40U);
    check(!budget.constrained() && !budget.over() && budget.drop() == 0, "an unknown device is never over budget");
    budget.set_device(1000, "test device");
    check(budget.probed() && budget.state().texture_budget == 900, "the process may fill nine tenths of the device");
    check(budget.over(), "the pool is over a known budget");
    budget.remove(1ULL << 40U, 0);
    budget.add(400);
    budget.measure(700, 10);
    check(budget.state().other_bytes == 300 && budget.state().texture_budget == 600 && !budget.over(),
        "memory outside the pool leaves the pool the rest, and a pool that fits drops nothing");
    budget.add(300);
    check(budget.over() && budget.raise() && budget.drop() == 1, "over budget, the drop rises one level");
    budget.downsized(700, 175, 10);
    check(!budget.over() && budget.state().resident_bytes == 175 && budget.state().downsized == 1,
        "a rebuilt texture frees the difference");
    budget.measure(1000, 11);
    check(budget.state().other_bytes == 300 && !budget.over(),
        "freed copies the device still holds are not memory outside the pool");
    budget.measure(475, 10 + Budget::release_frames);
    check(budget.state().other_bytes == 300 && budget.state().texture_budget == 600,
        "once the engine has released them the counter is taken as it is");
    budget.set_override(4000);
    budget.set_device(100, "late device");
    check(budget.state().device_bytes == 4000 && budget.state().source == "override"
            && budget.state().texture_budget == 3300,
        "an override wins over the device's figure");
    budget.set_minimum_drop(7);
    check(budget.drop() == Budget::max_drop && budget.state().minimum_drop == Budget::max_drop,
        "the detail setting clamps to the deepest drop and sets the floor");
    check(!budget.raise() && budget.state().over_budget == 1, "the deepest drop cannot rise further");
    budget.set_minimum_drop(1);
    check(budget.drop() == Budget::max_drop, "lowering the floor keeps a raised drop while textures are resident");
    budget.remove(175, 20);
    check(budget.drop() == 1, "an empty pool starts over from the detail setting");

    // #13663: with keep_loaded nothing resident is rebuilt; what is made later is smaller.
    {
        constexpr std::uint64_t mib = 1024U * 1024U;
        Budget kept;
        kept.set_device(1000 * mib, "test device");
        kept.add(800 * mib);
        kept.measure(850 * mib, 1);
        const auto as_today = kept.state();
        kept.set_keep_loaded(true);
        check(kept.drop() == 0 && kept.state().texture_budget == as_today.texture_budget && !kept.over()
            && kept.fits_optional(50 * mib, 0, 1) && !kept.fits_optional(51 * mib, 0, 1),
            "a card with room has the same budget with the rule on");
        std::size_t rebuilt = 0;
        const auto apply = [&](std::size_t) { ++rebuilt; return true; };
        detail::TextureDropProgress progress;
        kept.add(100 * mib); // 50 MiB past the card
        check(kept.over() && kept.drop() == 1, "a battle that outgrows its plan makes the next textures one level smaller");
        progress.at_upload(kept, 2, apply);
        check(!progress.at_frame(kept, 40, [&] { return 950 * mib; }, apply) && rebuilt == 0 && kept.state().resident_bytes == 900 * mib,
            "what is on the card stays as it is, while loading and in play");
        progress.arrived(kept, edges, 0);
        check(!progress.behind(kept.resident_drop()), "a texture that arrives whole is not made smaller either");
        kept.add(64 * mib);
        check(kept.drop() == 2, "the further past the limit, the smaller");
        kept.add(4000 * mib);
        check(kept.drop() == Budget::max_drop, "never below the deepest drop");
        kept.remove(4064 * mib, 41);
        kept.plan(200 * mib, 0);
        check(!kept.over() && kept.drop() == 0 && kept.state().overflow_bytes == 200 * mib,
            "what may lie in main memory counts as room");
        kept.plan(200 * mib, 1);
        check(kept.drop() == 1 && kept.resident_drop() == 0 && kept.fits_optional(mib, 0, 80),
            "the level chosen before loading holds for new textures only, and leaves the look-ahead on");
        kept.set_minimum_drop(2);
        check(kept.drop() == 2 && kept.resident_drop() == 2, "the detail setting still reaches every texture");
        check(!progress.at_frame(kept, 80, [&] { return 950 * mib; }, apply) && rebuilt == 1, "and is applied in play");
        kept.set_minimum_drop(0);
        unsigned references = 1;
        detail::ParticleTextureHolds holds(kept, [&](const std::string&) { --references; });
        holds.hold("fire", "");
        kept.add(1000 * mib);
        progress.at_upload(kept, 81, apply);
        static_cast<void>(progress.at_frame(kept, 120, [&] { return 1950 * mib; }, apply));
        check(kept.over() && references == 1 && !holds.evicted(), "what was made ahead stays on the card under pressure");
        const auto chosen = kept.chain_choice();
        check(kept.drop() == Budget::max_drop && kept.chain_drop(chosen) == 1,
            "the smaller copies added to a texture on the card keep the level chosen before loading");
        kept.plan(200 * mib, 2);
        check(kept.chain_drop(chosen) == 1 && kept.chain_drop(kept.chain_choice()) == 2,
            "a job that waits across the next choice keeps its own level");
        kept.plan(200 * mib, 1);
        Budget before;
        before.set_device(1000, "test device");
        const auto open = before.chain_choice();
        before.add(1000);
        check(!open && before.raise() && before.chain_drop(open) == 1, "without the rule the drop of the moment counts, as before");
        kept.remove(1000 * mib, 121);
        holds.clear();
        kept.set_keep_loaded(false);
        check(kept.state().overflow_bytes == 200 * mib && kept.over(), "without the rule the allowance does not count");
    }

    {
        Budget game{true};
        check(game.keeps_loaded() && !Budget{}.keeps_loaded(), "the game's budget starts with the rule on");
        game.set_keep_loaded(false);
        game.add(100);
        game.reset();
        check(game.keeps_loaded() && game.state().resident_bytes == 0 && detail::texture_budget().keeps_loaded(),
            "and goes back to it");
    }

    // Releases are stamped with the frame they happen in, not the last measure's.
    Budget timed;
    timed.set_device(1000, "test device");
    timed.add(400);
    timed.measure(500, 100);
    check(timed.state().other_bytes == 100 && timed.state().constrained, "the first measure sees the rest of the device");
    // No submit (no measure, no frame note) between the last measure and the release: the
    // release still carries its own frame.
    timed.remove(200, 129);
    timed.measure(500, 130);
    check(timed.state().other_bytes == 100,
        "a texture released one frame before a measure is still left out of the memory outside the pool");
    timed.measure(300, 129 + Budget::release_frames);
    check(timed.state().other_bytes == 100, "once the engine has released it the counter is taken as it is");
    timed.add(300);
    timed.measure(600, 200);
    timed.downsized(300, 100, 230);
    timed.remove(50, 228);
    timed.measure(600, 231);
    check(timed.state().other_bytes == 100, "an earlier release in the window keeps the latest release's frame");

    // A renderer's progress through the drop: a fake pool of eight textures, each with the drop
    // it was rebuilt at. Nothing here shrinks the pool's bytes, so the budget stays over.
    struct FakePool final {
        Budget& budget;
        std::array<std::uint32_t, 8> dropped{};
        std::size_t calls{};
        bool operator()(const std::size_t limit) {
            ++calls;
            std::size_t rebuilt = 0;
            for (std::uint32_t& drop : dropped) {
                if (drop >= budget.drop()) continue;
                if (rebuilt == limit) return false;
                ++rebuilt;
                drop = budget.drop();
            }
            return true;
        }
        [[nodiscard]] bool at(const std::uint32_t drop) const {
            return std::ranges::all_of(dropped, [&](const std::uint32_t level) { return level == drop; });
        }
    };
    Budget shared;
    shared.set_device(1000, "test device");
    shared.add(2000);
    FakePool pool{.budget = shared};
    detail::TextureDropProgress progress;
    const auto in_use = [] { return std::uint64_t{2000}; };
    for (std::uint32_t level = 0; level < Budget::max_drop; ++level) static_cast<void>(shared.raise());
    progress.at_frame(shared, 1, in_use, pool);
    check(pool.calls == 1 && static_cast<std::size_t>(std::ranges::count(pool.dropped, Budget::max_drop)) == Budget::rebuilds_per_frame
            && progress.behind(Budget::max_drop),
        "a drop raised elsewhere reaches the renderer's textures a few per frame");
    progress.at_upload(shared, 1, pool);
    check(pool.at(Budget::max_drop) && !progress.behind(Budget::max_drop),
        "an upload at the deepest drop finishes an unfinished in-frame rebuild before marking it reached");
    const std::size_t calls = pool.calls;
    check(progress.at_frame(shared, 2, in_use, pool),
        "measured pressure at the deepest drop requests demand residency");
    check(pool.calls == calls, "a reached drop starts no rebuild in the next frame");

    Budget fitting;
    fitting.set_device(1000, "fitting device");
    fitting.add(100);
    detail::TextureDropProgress fit_progress;
    std::size_t reads = 0, rebuilds = 0;
    const auto read_fitting = [&] { ++reads; return std::uint64_t{100}; };
    const auto rebuild_fitting = [&](std::size_t) { ++rebuilds; return true; };
    check(!fit_progress.at_frame(fitting, 1, read_fitting, rebuild_fitting),
        "a fitting measurement leaves demand residency inactive");
    check(!fit_progress.at_frame(fitting, 2, read_fitting, rebuild_fitting) && reads == 1 && rebuilds == 0,
        "a fitting frame between measurements does no counter or drop work");

    Budget loading;
    loading.set_device(1000, "test device");
    loading.add(2000);
    FakePool loaded{.budget = loading};
    detail::TextureDropProgress fresh;
    fresh.at_upload(loading, 1, loaded);
    check(loaded.at(Budget::max_drop) && !fresh.behind(Budget::max_drop) && loading.state().over_budget == 1,
        "an upload over budget rises to the deepest drop with every texture rebuilt");

    // One renderer waits to take resources off the card: no renderer lowers the detail meanwhile.
    Budget waiting;
    waiting.set_device(1000, "test device");
    waiting.add(2000);
    FakePool battle{.budget = waiting}, compass{.budget = waiting};
    detail::TextureDropProgress battle_progress, compass_progress;
    waiting.hold(10);
    check(!battle_progress.at_frame(waiting, 11, in_use, battle) && !compass_progress.at_frame(waiting, 11, in_use, compass)
            && waiting.drop() == 0 && battle.calls + compass.calls == 0,
        "while a renderer waits for snapshots no renderer raises the drop");
    compass_progress.at_upload(waiting, 11, compass);
    check(waiting.drop() == 0 && compass.calls == 0, "nor does an upload");
    waiting.remove(1950, 11);
    check(!compass_progress.at_frame(waiting, 10 + Budget::measure_frames, [] { return std::uint64_t{50}; }, compass)
            && waiting.drop() == 0 && compass.calls == 0,
        "the room those resources gave keeps the detail");
    waiting.add(1950);
    waiting.hold(50);
    static_cast<void>(compass_progress.at_frame(waiting, 50 + Budget::measure_frames, in_use, compass));
    check(waiting.drop() == 1 && compass.calls == 1, "a renderer that no longer waits holds nothing back");

    // The counter is read once per measure_frames frames for the whole process.
    Budget cadence;
    check(!cadence.due(1), "an unknown device is never measured");
    cadence.set_device(1000, "test device");
    check(cadence.due(1), "the first frame with a known device is due");
    cadence.measure(0, 1);
    check(cadence.due(2), "until the counter reads nonzero it is read every frame");
    cadence.measure(400, 2);
    check(!cadence.due(3) && !cadence.due(1 + Budget::measure_frames) && cadence.due(2 + Budget::measure_frames),
        "a live counter is read once per measure_frames frames");

    Budget off;
    off.disable();
    off.set_device(1000, "late device");
    off.add(1ULL << 40U);
    check(off.probed() && !off.constrained() && !off.over() && !off.due(10) && off.state().source == "off",
        "the off switch keeps every texture and never probes or measures");
    off.rebuild_failed();
    check(off.state().rebuild_failures == 1, "refused rebuilds are counted");

    detail::GpuMemoryLedger ledger;
    assets::Texture bc;
    bc.format = assets::PixelFormat::bc1;
    bc.width = 4;
    bc.height = 4;
    bc.mips.push_back({.width = 4, .height = 4, .bytes = std::vector<std::byte>(64, std::byte{3})});
    const detail::GpuItem item = detail::texture_item(bc);
    ledger.add(item);
    ledger.resize(item, 16);
    const auto totals = ledger.totals()[static_cast<std::size_t>(detail::GpuCategory::texture)];
    check(totals.live == 1 && totals.live_bytes == 16 && totals.unique_bytes == 16 && totals.compressed_bytes == 16
            && totals.uploads == 1,
        "a resized upload keeps its identity and holds the new bytes");
    detail::GpuItem resized = item;
    resized.bytes = 16;
    ledger.remove(resized);
    const auto after = ledger.totals()[static_cast<std::size_t>(detail::GpuCategory::texture)];
    check(after.live == 0 && after.live_bytes == 0 && after.unique_bytes == 0, "a resized upload releases cleanly");
}

} // namespace eawr_renderer_test
