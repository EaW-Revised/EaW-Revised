#include <algorithm>
#include <atomic>
#include <optional>
#include <system_error>
#include <thread>
#include <vector>

#include "eawr/core/load_profile.hpp"
#include "eawr/presentation/render_sync.hpp"
#include "renderer_upload_internal.hpp"
#include "texture_budget.hpp"
#include "texture_mip_tail.hpp"
#include "mesh_rest_pose.hpp"
#include "mesh_hidden_geometry.hpp"
#include <godot_cpp/classes/engine.hpp>
// Last: it may include <windows.h>.
#include "vram_probe.hpp"

namespace eawr::presentation::godot_backend {
namespace {
[[nodiscard]] Vector3 axis_convert(const assets::Vec3f& value) {
    return {value.x, value.z, -value.y};
}

// Grab the packed array's writable storage once, while it is still private. A failed
// resize must not leave the caller writing through a short buffer.
template <typename Packed>
[[nodiscard]] auto resize_stream(Packed& stream, const std::size_t count) -> decltype(stream.ptrw()) {
    if (count == 0) return nullptr;
    const auto size = static_cast<int64_t>(count);
    stream.resize(size);
    return stream.size() == size ? stream.ptrw() : nullptr;
}

[[nodiscard]] Image::Format image_format(const assets::PixelFormat format) {
    switch (format) {
    case assets::PixelFormat::rgba8: return Image::FORMAT_RGBA8;
    case assets::PixelFormat::bgra8: return Image::FORMAT_RGBA8;
    case assets::PixelFormat::bgr8: return Image::FORMAT_RGB8;
    case assets::PixelFormat::l8: return Image::FORMAT_L8;
    case assets::PixelFormat::a8: return Image::FORMAT_LA8;
    case assets::PixelFormat::bc1: return Image::FORMAT_DXT1;
    case assets::PixelFormat::bc2: return Image::FORMAT_DXT3;
    case assets::PixelFormat::bc3: return Image::FORMAT_DXT5;
    case assets::PixelFormat::bc4: return Image::FORMAT_RGTC_R;
    case assets::PixelFormat::bc5: return Image::FORMAT_RGTC_RG;
    case assets::PixelFormat::bc7: return Image::FORMAT_BPTC_RGBA;
    }
    return Image::FORMAT_MAX;
}

// GM-04: the device bytes of a stored chain without its top `drop` levels.
[[nodiscard]] std::uint64_t resident_bytes(const std::vector<std::uint64_t>& mip_bytes, const std::uint32_t drop) {
    std::uint64_t total{};
    for (std::size_t level = drop; level < mip_bytes.size(); ++level) total += mip_bytes[level];
    return total;
}
} // namespace

void GodotRenderer::Impl::note_shared_census(const detail::TextureOwnerKind owner_kind, const std::string& name,
    const detail::GpuItem& item, const assets::Source* source) {
    if (!detail::TextureCensusRegistry::enabled().load(std::memory_order_relaxed)) return;
    detail::TextureCensusRegistry::instance().add(this, owner_kind, name, item, source);
    shared_census_.emplace_back(owner_kind, name, item);
}

[[nodiscard]] core::Result<void> GodotRenderer::Impl::register_shared_texture(
    const std::string_view name, const assets::Texture& texture) {
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (!rendering) {
        return failure(diagnostic_codes::backend_unavailable, "Godot RenderingServer is unavailable");
    }
    const std::string key(name);
    if (key.empty() || shared_textures_.contains(key)) {
        return failure(diagnostic_codes::upload_failed,
            "shared texture '" + key + "' is empty or already registered");
    }
    const RID target = create_texture(*rendering, texture);
    if (!target.is_valid()) {
        return failure(diagnostic_codes::upload_failed,
            "Godot rejected shared texture '" + key + "'");
    }
    shared_gpu_items_.push_back(detail::texture_item(texture));
    detail::gpu_memory_ledger().add(shared_gpu_items_.back());
    note_shared_census(detail::TextureOwnerKind::shared_named, key, shared_gpu_items_.back(), &texture.source);
    shared_textures_.emplace(key, target);
    return core::Result<void>::success();
}

// One layer of a shared texture array as the image the layered texture takes: decompressed, RGBA8, resized to `edge`, with its
// mip chain. Image work only (no server call, nothing shared): safe on any thread, one layer per call.
struct GodotRenderer::PreparedTextureArray final {
    struct Layer final {
        Ref<Image> image;
        std::string failure; // empty: image is ready
    };
    std::vector<Layer> layers;
};

namespace {
[[nodiscard]] GodotRenderer::PreparedTextureArray::Layer prepare_array_layer(const assets::Texture& layer, const std::uint32_t edge) {
    GodotRenderer::PreparedTextureArray::Layer result;
    const Image::Format format = image_format(layer.format);
    if (format == Image::FORMAT_MAX || layer.mips.empty()) {
        result.failure = "has a layer in an unsupported format";
        return result;
    }
    // The top mip alone: the chain is regenerated after the resize.
    const assets::MipLevel& top = layer.mips.front();
    PackedByteArray bytes;
    bytes.resize(static_cast<int64_t>(top.bytes.size()));
    if (!top.bytes.empty()) std::memcpy(bytes.ptrw(), top.bytes.data(), top.bytes.size());
    detail::swap_to_red_first(layer.format, {reinterpret_cast<std::byte*>(bytes.ptrw()), top.bytes.size()});
    Ref<Image> image = Image::create_from_data(static_cast<int32_t>(layer.width),
        static_cast<int32_t>(layer.height), false, format, bytes);
    if (image.is_null() || image->is_empty()) {
        result.failure = "has a layer Godot rejected";
        return result;
    }
    if (image->is_compressed() && image->decompress() != OK) {
        result.failure = "has a layer that could not be decompressed";
        return result;
    }
    image->convert(Image::FORMAT_RGBA8);
    if (image->get_width() != static_cast<int32_t>(edge) || image->get_height() != static_cast<int32_t>(edge)) {
        image->resize(static_cast<int32_t>(edge), static_cast<int32_t>(edge), Image::INTERPOLATE_CUBIC);
    }
    image->generate_mipmaps();
    result.image = std::move(image);
    return result;
}
} // namespace

std::shared_ptr<GodotRenderer::PreparedTextureArray> GodotRenderer::Impl::prepare_texture_array(
    const std::span<const assets::Texture> layers, const std::uint32_t edge, const unsigned threads) {
    auto prepared = std::make_shared<GodotRenderer::PreparedTextureArray>();
    prepared->layers.resize(layers.size());
    // Layers are claimed in order by the caller and up to `threads - 1` helpers; each writes only its own slot.
    std::atomic<std::size_t> next{0};
    const auto work = [&] {
        for (std::size_t index = next.fetch_add(1); index < layers.size(); index = next.fetch_add(1)) {
            prepared->layers[index] = prepare_array_layer(layers[index], edge);
        }
    };
    std::vector<std::thread> helpers;
    const std::size_t wanted = std::min<std::size_t>(std::max(1U, threads), layers.size());
    for (std::size_t index = 1; index < wanted; ++index) {
        try {
            helpers.emplace_back(work);
        } catch (const std::system_error&) {
            break; // no thread: the layers the caller claims are all that is left
        }
    }
    work();
    for (std::thread& helper : helpers) helper.join();
    return prepared;
}

[[nodiscard]] core::Result<void> GodotRenderer::Impl::register_prepared_texture_array(
    const std::string_view name, const std::shared_ptr<GodotRenderer::PreparedTextureArray>& prepared,
    const std::span<const assets::Texture> layers, const std::uint32_t edge) {
    RenderingServer* rendering = RenderingServer::get_singleton();
    if (!rendering) {
        return failure(diagnostic_codes::backend_unavailable, "Godot RenderingServer is unavailable");
    }
    const std::string key(name);
    if (key.empty() || shared_textures_.contains(key) || layers.empty() || edge == 0 || edge > 4096 || !prepared
        || prepared->layers.size() != layers.size()) {
        return failure(diagnostic_codes::upload_failed,
            "shared texture array '" + key + "' is empty, already registered or has an invalid edge");
    }
    TypedArray<Image> images;
    for (const GodotRenderer::PreparedTextureArray::Layer& layer : prepared->layers) {
        if (!layer.failure.empty() || layer.image.is_null()) {
            return failure(diagnostic_codes::upload_failed,
                "shared texture array '" + key + "' " + (layer.failure.empty() ? "has an empty layer" : layer.failure));
        }
        images.push_back(layer.image);
    }
    const RID texture = rendering->texture_2d_layered_create(images, RenderingServer::TEXTURE_LAYERED_2D_ARRAY);
    if (!texture.is_valid()) {
        return failure(diagnostic_codes::upload_failed,
            "Godot rejected shared texture array '" + key + "'");
    }
    shared_gpu_items_.push_back(detail::texture_array_item(layers, edge));
    detail::gpu_memory_ledger().add(shared_gpu_items_.back());
    note_shared_census(detail::TextureOwnerKind::shared_array, key, shared_gpu_items_.back(), nullptr);
    shared_textures_.emplace(key, texture);
    return core::Result<void>::success();
}

[[nodiscard]] core::Result<void> GodotRenderer::Impl::register_shared_texture_array(
    const std::string_view name, const std::span<const assets::Texture> layers, const std::uint32_t edge) {
    if (name.empty() || layers.empty() || edge == 0 || edge > 4096) {
        return failure(diagnostic_codes::upload_failed,
            "shared texture array '" + std::string(name) + "' is empty, already registered or has an invalid edge");
    }
    if (shared_textures_.contains(std::string(name))) {
        return failure(diagnostic_codes::upload_failed,
            "shared texture array '" + std::string(name) + "' is empty, already registered or has an invalid edge");
    }
    return register_prepared_texture_array(name, prepare_texture_array(layers, edge, 1), layers, edge);
}

[[nodiscard]] bool GodotRenderer::Impl::acquire_texture(RenderingServer& rendering, const assets::Texture& source,
    RID& target, std::vector<detail::GpuItem>& items, const detail::GpuItem* known) {
    core::load_profile::Scope upload_scope(core::load_profile::Phase::texture_upload);
    // GM-01 (docs/performance/gpu-memory.md): one GPU texture per content;
    // every resource that samples the same pixels shares it. Textures are
    // never written after creation, except a GM-04 rebuild of the whole
    // texture at a smaller mip, which every sharer wants alike.
    detail::GpuItem item = known != nullptr ? *known : detail::texture_item(source);
    // Unshared, each request is its own pool entry under a serial.
    if (!detail::texture_sharing()) item.check = ++unshared_textures_;
    if (const auto found = texture_pool_.find({item.key, item.check}); found != texture_pool_.end()) {
        ++found->second.references;
        detail::gpu_memory_ledger().reuse(item);
        target = found->second.rid;
        items.push_back(item);
        return true;
    }
    detail::TextureBudget& budget = detail::texture_budget();
    if (!budget.probed()) {
        if (const auto memory = detail::probe_device_memory()) {
            budget.set_device(memory->bytes, memory->source);
        }
    }
    auto pooled = make_pooled(rendering, source, item, budget.drop());
    if (!pooled) return false;
    target = pooled->rid;
    items.push_back(item);
    commit_pooled(rendering, std::move(*pooled));
    return true;
}

std::optional<GodotRenderer::Impl::PooledTexture> GodotRenderer::Impl::make_pooled(RenderingServer& rendering,
    const assets::Texture& source, const detail::GpuItem& item, const std::uint32_t drop) {
    PooledTexture pooled{.rid = {}, .references = 1, .item = item, .dropped = 0,
                         .mip_edges = detail::TextureBudget::mip_edges(source), .mip_bytes = {}};
    for (const assets::MipLevel& mip : source.mips) {
        const std::uint64_t bytes = mip.bytes.size();
        pooled.mip_bytes.push_back(source.format == assets::PixelFormat::bgr8 ? bytes / 3U * 4U : bytes);
    }
    if (!pooled.mip_bytes.empty()) {
        const auto tail_bytes = detail::texture_mip_tail_bytes(source);
        pooled.mip_bytes.back() += source.format == assets::PixelFormat::bgr8 ? tail_bytes / 3U * 4U : tail_bytes;
    }
    pooled.dropped = detail::TextureBudget::usable_drop(pooled.mip_edges, drop);
    pooled.rid = create_texture(rendering, source, pooled.dropped);
    if (!pooled.rid.is_valid()) return std::nullopt;
    pooled.item.bytes = resident_bytes(pooled.mip_bytes, pooled.dropped);
    return pooled;
}

void GodotRenderer::Impl::commit_pooled(RenderingServer& rendering, PooledTexture pooled) {
    detail::TextureBudget& budget = detail::texture_budget();
    detail::gpu_memory_ledger().add(pooled.item);
    budget.add(pooled.item.bytes);
    const auto key = std::pair{pooled.item.key, pooled.item.check};
    texture_pool_.emplace(key, std::move(pooled));
    // GM-04: over budget, every resident texture steps down a mip together (at upload time,
    // that is while loading, all at once).
    texture_drop_.at_upload(budget, [&](const std::size_t limit) { return apply_texture_drop(rendering, limit); });
}

void GodotRenderer::Impl::enforce_texture_budget(RenderingServer& rendering) {
    // Publish a queued sample even when there are no further texture uploads.
    auto& budget = detail::texture_budget();
    if (!budget.probed()) {
        if (const auto memory = detail::probe_device_memory()) {
            budget.set_device(memory->bytes, memory->source);
        }
    }
    if (texture_drop_.at_frame(detail::texture_budget(), drawn_frame(),
        [&] { return static_cast<std::uint64_t>(rendering.get_rendering_info(RenderingServer::RENDERING_INFO_VIDEO_MEM_USED)); },
        [&](const std::size_t limit) { return apply_texture_drop(rendering, limit); })) residency_.pressure();
}

std::uint64_t GodotRenderer::Impl::drawn_frame() {
    Engine* engine = Engine::get_singleton();
    return engine ? static_cast<std::uint64_t>(engine->get_frames_drawn()) : 0;
}

void GodotRenderer::Impl::release_texture(RenderingServer& rendering, const detail::GpuItem& item) {
    const auto found = texture_pool_.find({item.key, item.check});
    if (found == texture_pool_.end() || --found->second.references != 0) return;
    render_churn::free_rid(rendering, found->second.rid, render_churn::Owner::model_resource);
    detail::gpu_memory_ledger().remove(found->second.item);
    detail::texture_budget().remove(found->second.item.bytes, drawn_frame());
    texture_pool_.erase(found);
}

bool GodotRenderer::Impl::apply_texture_drop(RenderingServer& rendering, const std::size_t limit) {
    detail::TextureBudget& budget = detail::texture_budget();
    const std::uint32_t wanted = budget.drop();
    const std::uint64_t frame = drawn_frame();
    std::size_t rebuilt = 0;
    for (auto& [key, pooled] : texture_pool_) {
        static_cast<void>(key);
        const std::uint32_t drop = detail::TextureBudget::usable_drop(pooled.mip_edges, wanted);
        if (drop <= pooled.dropped || !pooled.rid.is_valid() || pooled.rebuild_failed) continue;
        if (rebuilt == limit) return false;
        ++rebuilt;
        // A refused rebuild leaves the texture at its older drop, counted, and is not retried.
        const auto refused = [&] {
            pooled.rebuild_failed = true;
            budget.rebuild_failed();
        };
        // The resident chain is read back once and rebuilt from its smaller levels; the RID,
        // and so every material that samples it, stays.
        const Ref<Image> resident = rendering.texture_2d_get(pooled.rid);
        if (resident.is_null() || resident->is_empty() || !resident->has_mipmaps()) {
            refused();
            continue;
        }
        const int64_t offset = resident->get_mipmap_offset(static_cast<int32_t>(drop - pooled.dropped));
        const PackedByteArray tail = resident->get_data().slice(offset);
        const auto& edge = pooled.mip_edges[drop];
        const Ref<Image> smaller = Image::create_from_data(static_cast<int32_t>(edge[0]),
            static_cast<int32_t>(edge[1]), (edge[0] > 1 || edge[1] > 1), resident->get_format(), tail);
        if (smaller.is_null() || smaller->is_empty()) {
            refused();
            continue;
        }
        const RID replacement = rendering.texture_2d_create(smaller);
        if (!replacement.is_valid()) {
            refused();
            continue;
        }
        // The replacement's contents move into the pooled RID; Godot frees the old contents and
        // then the replacement RID itself (TextureStorage::texture_replace, renderer_rd).
        rendering.texture_replace(pooled.rid, replacement);
        const std::uint64_t bytes = resident_bytes(pooled.mip_bytes, drop);
        detail::gpu_memory_ledger().resize(pooled.item, bytes);
        budget.downsized(pooled.item.bytes, bytes, frame);
        pooled.item.bytes = bytes;
        pooled.dropped = drop;
    }
    return true;
}

[[nodiscard]] RID GodotRenderer::Impl::create_texture(RenderingServer& rendering, const assets::Texture& source,
    const std::uint32_t drop) {
    // Bottom-left (TGA) rows are reversed while copying into the upload buffer; the authored chain is not copied (8308).
    const bool flip = detail::texture_needs_row_flip(source);
    const Image::Format format = image_format(source.format);
    if (format == Image::FORMAT_MAX || source.mips.size() <= drop) return {};
    std::size_t byte_count{};
    for (std::size_t level = drop; level < source.mips.size(); ++level) byte_count += source.mips[level].bytes.size();
    std::vector<std::byte> tail;
    if (flip) {
        const assets::MipLevel last = detail::mip_rows_top_first(source.mips.back());
        tail = detail::texture_mip_tail(source, &last);
    } else {
        tail = detail::texture_mip_tail(source);
    }
    byte_count += tail.size();
    PackedByteArray bytes;
    bytes.resize(static_cast<int64_t>(byte_count));
    std::size_t offset{};
    for (std::size_t level = drop; level < source.mips.size(); ++level) {
        const assets::MipLevel& mip = source.mips[level];
        if (!mip.bytes.empty()) {
            if (flip) detail::copy_mip_rows_top_first(mip, reinterpret_cast<std::byte*>(bytes.ptrw()) + offset);
            else std::memcpy(bytes.ptrw() + offset, mip.bytes.data(), mip.bytes.size());
        }
        offset += mip.bytes.size();
    }
    if (!tail.empty()) std::memcpy(bytes.ptrw() + offset, tail.data(), tail.size());
    detail::swap_to_red_first(source.format, {reinterpret_cast<std::byte*>(bytes.ptrw()), byte_count});
    const std::uint32_t width = drop == 0 ? source.width : source.mips[drop].width;
    const std::uint32_t height = drop == 0 ? source.height : source.mips[drop].height;
    const Ref<Image> image = Image::create_from_data(
        static_cast<int32_t>(width), static_cast<int32_t>(height),
        source.mips.size() > drop + 1 || !tail.empty(), format, bytes);
    if (image.is_null() || image->is_empty()) return {};
    return rendering.texture_2d_create(image);
}


[[nodiscard]] bool GodotRenderer::Impl::upload_mesh(
    RenderingServer& rendering, const ModelView& source, Resource& target, const bool authored_binormals,
    const bool resident, const bool bone_space_normals) {
    core::load_profile::Scope scope(core::load_profile::Phase::mesh_upload);
    const render_sync::Scope sync_scope(render_sync::Site::upload_mesh);
    target.category_triangles = 0;
    target.diagnostic_surface_names.clear();
    target.diagnostic_bounds.reset();
    target.batch_bounds.reset();
    if (render_categories::ablation == "hull-census") {
        target.diagnostic_model_meshes = source.original.meshes.size();
        target.diagnostic_model_submeshes = 0;
        for (const auto& mesh : source.original.meshes)
            target.diagnostic_model_submeshes += mesh.submeshes.size();
    }
    if (resident) target.mesh = rendering.mesh_create();
    target.surface_count = 0;
    target.bone_count = source.bones.size();
    target.skin_used_bones.assign(source.bones.size(), 0);
    target.skinned = false;
    target.census_rigid_surfaces = target.census_palette_surfaces = target.census_plain_surfaces = target.census_rigid_bones = 0;
    target.rigid_bone = -1;
    std::vector<std::uint8_t> census_rigid_bone_seen(source.bones.size(), 0);
    target.hidden_geometry_collapses = detail::hidden_skin_geometry_collapses(source);
    target.billboard_modes.clear();
    target.bone_parents.clear();
    target.bind_models.clear();
    target.billboard_distances.clear();
    bool has_surface = false;
    bool has_billboard = false;
    for (const assets::Bone& bone : source.bones) {
        const std::uint32_t mode = bone.billboard & 15U;
        has_billboard = has_billboard || mode == 1 || mode == 2 || mode == 3 || mode == 6 || mode == 7;
    }
    if (has_billboard) {
        billboard_candidates_stale_ = true;
        billboard_pose_.prepare(source.bones.size());
        auto player = animation::Player::create(source.original);
        if (!player) return false;
        auto rest_pose = player.value().sample({});
        if (!rest_pose) return false;
        for (std::size_t index = 0; index < source.bones.size(); ++index) {
            target.billboard_modes.push_back(source.bones[index].billboard);
            target.bone_parents.push_back(source.bones[index].parent);
            target.bind_models.push_back(transform_from(animation::Player::asset_to_render_transform(
                rest_pose.value().bones[index].model_asset)));
            const auto& bind = source.bones[index].relative_transform;
            target.billboard_distances.push_back(std::hypot(bind[3], bind[7], bind[11]));
        }
    }
    // Rigid ALO vertices are stored in their bone's space and move to bind
    // model space here, so one animated * inverse(bind) palette places
    // both routes (Player::rigid_vertex_to_bind).
    std::optional<animation::Pose> rest;
    detail::ContentDigest mesh_digest;
    mesh_digest.scalar(authored_binormals);
    mesh_digest.scalar(bone_space_normals);
    const bool custom0 = legacy::carries_custom0(authored_binormals, bone_space_normals);
    std::uint64_t mesh_bytes{};
    for (const auto& mesh : source.meshes) {
        if (!mesh.visible) continue;
        for (const assets::Submesh& submesh : mesh.submeshes) {
            const bool palette_skinned = !submesh.skin_bones.empty();
            const bool rigid_skinned = !palette_skinned && mesh.bone >= 0;
            if ((palette_skinned || rigid_skinned) && source.bones.empty()) return false;
            if (rigid_skinned
                && static_cast<std::size_t>(mesh.bone) >= source.bones.size()) return false;
            has_surface = true;
            if (palette_skinned) ++target.census_palette_surfaces;
            else if (rigid_skinned) {
                ++target.census_rigid_surfaces;
                auto& seen = census_rigid_bone_seen[static_cast<std::size_t>(mesh.bone)];
                if (!seen) { seen = 1; ++target.census_rigid_bones; }
            } else ++target.census_plain_surfaces;
            if (render_categories::ablation != "off") target.diagnostic_surface_names.emplace_back(mesh.diagnostic_name);
            if (render_categories::ablation != "off") target.category_triangles += submesh.indices.size() / 3;
            if (!detail::prepare_rigid_rest_pose(source.original, rigid_skinned, rest)) return false;
            if (!resident) {
                target.skinned = target.skinned || palette_skinned || rigid_skinned;
                for (const assets::Vertex& vertex : submesh.vertices) {
                    if (rigid_skinned && !mark_skin_bone_usage(target.skin_used_bones,
                            static_cast<std::uint32_t>(mesh.bone), 1.0F)) return false;
                    if (palette_skinned) {
                        for (std::size_t influence = 0; influence < 4; ++influence) {
                            const auto local = vertex.bone_indices[influence];
                            const float weight = vertex.bone_weights[influence];
                            if (!std::isfinite(weight) || weight < 0.0F
                                || (weight != 0.0F && local >= submesh.skin_bones.size())) return false;
                            const auto global = weight == 0.0F ? 0U : submesh.skin_bones[local];
                            if (global >= source.bones.size()
                                || !mark_skin_bone_usage(target.skin_used_bones, global, weight)) return false;
                        }
                    }
                }
                continue;
            }
            const animation::Matrix* rigid_bind = rigid_skinned
                ? &rest->bones[static_cast<std::size_t>(mesh.bone)].model_asset : nullptr;
            PackedVector3Array vertices;
            PackedVector3Array normals;
            PackedVector2Array uv;
            PackedColorArray colors;
            PackedFloat32Array tangents;
            PackedFloat32Array binormals;
            PackedInt32Array bones;
            PackedFloat32Array weights;
            PackedInt32Array indices;
            // No resize or assignment to the engine until every stream has been filled.
            // Avoid a GDExtension method call per vertex component and triangle index.
            const auto count = submesh.vertices.size();
            const bool skinned = palette_skinned || rigid_skinned;
            auto* const vertex_out = resize_stream(vertices, count);
            auto* const normal_out = resize_stream(normals, count);
            auto* const uv_out = resize_stream(uv, count);
            auto* const color_out = resize_stream(colors, count);
            auto* const tangent_out = resize_stream(tangents, count * 4);
            auto* const binormal_out = custom0 ? resize_stream(binormals, count * 3) : nullptr;
            auto* const bone_out = skinned ? resize_stream(bones, count * 4) : nullptr;
            auto* const weight_out = skinned ? resize_stream(weights, count * 4) : nullptr;
            if (count != 0 && (!vertex_out || !normal_out || !uv_out || !color_out || !tangent_out
                || (custom0 && !binormal_out) || (skinned && (!bone_out || !weight_out)))) return false;
            if (skinned) target.skinned = true;
            for (std::size_t index = 0; index < submesh.vertices.size(); ++index) {
                const assets::Vertex vertex = rigid_bind
                    ? animation::Player::rigid_vertex_to_bind(*rigid_bind, submesh.vertices[index])
                    : submesh.vertices[index];
                // A rigid mesh's stored normal is in its bone's space; a family that reads it there keeps it.
                const Vector3 point = axis_convert(vertex.position);
                const Vector3 normal = axis_convert(legacy::upload_normal(
                    bone_space_normals, submesh.vertices[index].normal, vertex.normal)).normalized();
                if (render_categories::ablation != "off") {
                    if (!target.diagnostic_bounds) target.diagnostic_bounds = AABB(point, Vector3());
                    else target.diagnostic_bounds->expand_to(point);
                }
                const Vector3 tangent = axis_convert(vertex.tangent).normalized();
                const Vector3 binormal = axis_convert(vertex.binormal).normalized();
                vertex_out[index] = point;
                if (!target.batch_bounds) target.batch_bounds = AABB(point, Vector3());
                else target.batch_bounds->expand_to(point);
                normal_out[index] = normal;
                uv_out[index] = Vector2(vertex.texcoord[0].x, vertex.texcoord[0].y);
                // Authored vertex colour; only shaders that read COLOR see it.
                color_out[index] = Color(vertex.color.x, vertex.color.y, vertex.color.z, vertex.color.w);
                tangent_out[index * 4] = tangent.x;
                tangent_out[index * 4 + 1] = tangent.y;
                tangent_out[index * 4 + 2] = tangent.z;
                tangent_out[index * 4 + 3] = normal.cross(tangent).dot(binormal) < 0.0 ? -1.0F : 1.0F;
                if (bone_space_normals) {
                    const Vector3 authored_normal = axis_convert(submesh.vertices[index].normal);
                    const auto channel = legacy::authored_normal_channel({static_cast<float>(authored_normal.x),
                        static_cast<float>(authored_normal.y), static_cast<float>(authored_normal.z)});
                    for (std::size_t axis = 0; axis < 3; ++axis) {
                        binormal_out[index * 3 + axis] = channel[axis];
                    }
                } else if (authored_binormals) {
                    const Vector3 authored = axis_convert(vertex.binormal);
                    const auto coefficients = legacy::binormal_coefficients(
                        {static_cast<float>(normal.x), static_cast<float>(normal.y), static_cast<float>(normal.z)},
                        {static_cast<float>(tangent.x), static_cast<float>(tangent.y), static_cast<float>(tangent.z)},
                        {static_cast<float>(authored.x), static_cast<float>(authored.y),
                            static_cast<float>(authored.z)});
                    for (std::size_t axis = 0; axis < 3; ++axis) {
                        binormal_out[index * 3 + axis] = coefficients[axis];
                    }
                }
                if (rigid_skinned) {
                    if (!mark_skin_bone_usage(target.skin_used_bones, static_cast<std::uint32_t>(mesh.bone), 1.0F))
                        return false;
                    bone_out[index * 4] = mesh.bone;
                    weight_out[index * 4] = 1.0F;
                    for (std::size_t influence = 1; influence < 4; ++influence) {
                        bone_out[index * 4 + influence] = 0;
                        weight_out[index * 4 + influence] = 0.0F;
                    }
                } else if (palette_skinned) {
                    for (std::size_t influence = 0; influence < 4; ++influence) {
                        const std::uint32_t local = vertex.bone_indices[influence];
                        const float weight = vertex.bone_weights[influence];
                        if (!std::isfinite(weight) || weight < 0.0F
                            || (weight != 0.0F && local >= submesh.skin_bones.size())) return false;
                        const std::uint32_t global = weight == 0.0F
                            ? 0U : submesh.skin_bones[local];
                        if (global >= source.bones.size()) return false;
                        if (!mark_skin_bone_usage(target.skin_used_bones, global, weight)) return false;
                        bone_out[index * 4 + influence] = static_cast<std::int32_t>(global);
                        weight_out[index * 4 + influence] = weight;
                    }
                }
            }
            auto* const index_out = resize_stream(indices, submesh.indices.size());
            if (!submesh.indices.empty() && !index_out) return false;
            for (std::size_t index = 0; index < submesh.indices.size(); ++index) {
                index_out[index] = detail::uploaded_triangle_index(submesh.indices, index);
            }
            Array arrays;
            arrays.resize(RenderingServer::ARRAY_MAX);
            arrays[RenderingServer::ARRAY_VERTEX] = vertices;
            arrays[RenderingServer::ARRAY_NORMAL] = normals;
            arrays[RenderingServer::ARRAY_TANGENT] = tangents;
            arrays[RenderingServer::ARRAY_TEX_UV] = uv;
            arrays[RenderingServer::ARRAY_COLOR] = colors;
            if (custom0) arrays[RenderingServer::ARRAY_CUSTOM0] = binormals;
            if (palette_skinned || rigid_skinned) {
                arrays[RenderingServer::ARRAY_BONES] = bones;
                arrays[RenderingServer::ARRAY_WEIGHTS] = weights;
            }
            arrays[RenderingServer::ARRAY_INDEX] = indices;
            {
                core::load_profile::DetailScope add(core::load_profile::Phase::mesh_add_surface);
                rendering.mesh_add_surface_from_arrays(
                    target.mesh, RenderingServer::PRIMITIVE_TRIANGLES, arrays, Array(), Dictionary(),
                    custom0 ? static_cast<BitField<RenderingServer::ArrayFormat>>(
                        static_cast<int64_t>(RenderingServer::ARRAY_CUSTOM_RGB_FLOAT)
                        << RenderingServer::ARRAY_FORMAT_CUSTOM0_SHIFT) : BitField<RenderingServer::ArrayFormat>(0));
            }
            // The mesh is new and every surface comes from here, so its next index is our own count: asking the
            // engine would make this thread wait for the render thread after each surface. A surface without a
            // vertex or an index stream is one the engine refuses, so it takes no index.
            if (!submesh.vertices.empty() && !submesh.indices.empty()) {
                rendering.mesh_surface_set_material(target.mesh, target.surface_count, target.material);
                ++target.surface_count;
            }
            mesh_digest.scalar(mesh.bone);
            mesh_digest.bytes(submesh.vertices.data(), submesh.vertices.size() * sizeof(assets::Vertex));
            mesh_digest.bytes(submesh.indices.data(), submesh.indices.size() * sizeof(std::uint16_t));
            mesh_bytes += detail::surface_gpu_bytes(submesh.vertices.size(), submesh.indices.size(),
                palette_skinned || rigid_skinned, custom0);
        }
    }
    // One rigid bone for the whole model: every surface rigid, on the same bone.
    if (target.census_rigid_surfaces > 0 && target.census_palette_surfaces == 0 && target.census_plain_surfaces == 0
        && target.census_rigid_bones == 1) {
        for (std::size_t bone = 0; bone < census_rigid_bone_seen.size(); ++bone)
            if (census_rigid_bone_seen[bone]) target.rigid_bone = static_cast<std::int32_t>(bone);
    }
    if (!resident) return has_surface;
    if (!target.mesh.is_valid()) return false;
    if (target.surface_count == 0) return false;
    target.gpu_items.push_back({detail::GpuCategory::mesh, mesh_digest.value(), 0, mesh_bytes, false});
    detail::gpu_memory_ledger().add(target.gpu_items.back());
    return true;
}


} // namespace eawr::presentation::godot_backend
