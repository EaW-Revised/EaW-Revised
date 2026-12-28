#pragma once

#include "eawr/assets/assets.hpp"
#include "eawr/assets/texture_digest.hpp"
#include "eawr/presentation/model_upload.hpp"
#include "upload_identity.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>

namespace eawr::presentation::godot_backend::detail {

// The loader's captured content owner must outlive every recipe. A generated or
// transformed model keeps its snapshot unless the loader reproduces it exactly.
using ModelLoader = std::function<std::optional<assets::Model>(const assets::Source&)>;

// Digest of every model field admission or the mesh upload can read (bones,
// all meshes including hidden ones that a surface may force visible, all geometry).
// A submesh's own shader and parameters are not in it: a re-admission takes the material from the recipe, never from the
// file. Not cryptographic, like the texture recipe's: it notices a changed file, it does not resist a forged one, and nothing
// outside this process reads it. A SHA-256 here kept the upload pool busy for about 5 s of a big battle load.
[[nodiscard]] inline UploadIdentity model_identity(const assets::Model& model) {
    assets::ContentDigest first;
    assets::ContentDigest second(1);
    const auto raw = [&](const void* data, const std::size_t size) {
        assets::ContentDigest::bytes_both(first, second, data, size);
    };
    const auto scalar = [&](const auto value) {
        static_assert(std::is_arithmetic_v<decltype(value)>);
        raw(&value, sizeof(value));
    };
    const auto size = [&](const std::size_t value) { scalar(static_cast<std::uint64_t>(value)); };
    // Vertices are hashed as they lie in memory: every byte must belong to a field.
    static_assert(std::is_trivially_copyable_v<assets::Vertex> && sizeof(assets::Vertex) == 32 * sizeof(float));
    static_assert(sizeof(assets::Vec3f) == 3 * sizeof(float));
    size(model.bones.size());
    for (const assets::Bone& bone : model.bones) {
        size(bone.name.size());
        raw(bone.name.data(), bone.name.size());
        scalar(bone.parent);
        scalar(bone.visible);
        scalar(bone.billboard);
        raw(bone.relative_transform.data(), sizeof(bone.relative_transform));
    }
    size(model.meshes.size());
    for (const assets::Mesh& mesh : model.meshes) {
        scalar(mesh.visible);
        scalar(mesh.bone);
        raw(&mesh.bounds_min, sizeof(mesh.bounds_min));
        raw(&mesh.bounds_max, sizeof(mesh.bounds_max));
        size(mesh.submeshes.size());
        for (const assets::Submesh& submesh : mesh.submeshes) {
            size(submesh.skin_bones.size());
            raw(submesh.skin_bones.data(), submesh.skin_bones.size() * sizeof(std::uint32_t));
            size(submesh.vertices.size());
            raw(submesh.vertices.data(), submesh.vertices.size() * sizeof(assets::Vertex));
            size(submesh.indices.size());
            raw(submesh.indices.data(), submesh.indices.size() * sizeof(std::uint16_t));
        }
    }
    const std::array<std::uint64_t, 4> words{first.value(), second.value(), model.bones.size(), model.meshes.size()};
    UploadIdentity result{};
    static_assert(sizeof(words) == sizeof(result));
    std::memcpy(result.data(), words.data(), sizeof(words));
    return result;
}

// Cumulative per-renderer counts (never decremented when a recipe is destroyed):
// recipes ever released, and recipes that could never be released (derived or
// generated model, no loader, no source path) and so keep a full snapshot.
struct ModelRecipeStats final {
    std::size_t ever_released{};
    std::size_t ever_fallback{};
};

// Mirrors TextureRecipe: after successful initial admission the geometry of an
// authoritative loader/cache model is released (digest taken from the uploaded
// model, no second decode); later admissions re-read the source and fail rather
// than upload bytes whose digest differs. Derived models never release.
class ModelRecipe final {
public:
    ModelRecipe() = default;
    // `authoritative`: the upload is exactly what `loader` returns for its source
    // (the ModelUpload overload). Derived/transformed models pass false and keep their snapshot.
    ModelRecipe(ModelUpload upload, ModelLoader loader, const bool authoritative)
        : retained_(std::move(upload.model)), surface_(upload.surface),
          loader_(authoritative ? std::move(loader) : ModelLoader{}) {}

    [[nodiscard]] const std::optional<ModelSurface>& surface() const { return surface_; }
    [[nodiscard]] const assets::Model* retained() const { return retained_.get(); }
    [[nodiscard]] const std::shared_ptr<const assets::Model>& snapshot() const { return retained_; }
    [[nodiscard]] bool released() const { return !retained_; }

    // Called after successful GPU admission. No second decode: the digest comes
    // from the model that was uploaded and is checked only when a reload happens.
    // Returns true when geometry was released.
    // `identity_of` may answer from a memo: every surface of one shared model asks for the same digest (#5197).
    using IdentityOf = std::function<UploadIdentity(const std::shared_ptr<const assets::Model>&)>;
    bool uploaded(ModelRecipeStats& stats, const IdentityOf& identity_of = {}) const {
        if (verified_ || !retained_) return false;
        verified_ = true;
        if (!loader_ || retained_->source.logical_path.empty()) { loader_ = {}; ++stats.ever_fallback; return false; }
        source_ = retained_->source;
        identity_ = identity_of ? identity_of(retained_) : model_identity(*retained_);
        retained_.reset();
        ++stats.ever_released;
        return true;
    }

    // The same release with the digest computed elsewhere (a pool worker): the recipe keeps the geometry until `settle` finds
    // the digest ready, so the caller never waits for the hash. `start` is asked for the digest only when this recipe can
    // release at all. Returns true when a digest is now pending. Any read of the digest or the reloaded model settles first.
    using IdentityFuture = std::shared_future<UploadIdentity>;
    using StartIdentity = std::function<IdentityFuture(const std::shared_ptr<const assets::Model>&)>;
    bool uploaded_deferred(ModelRecipeStats& stats, const StartIdentity& start) const {
        if (verified_ || !retained_) return false;
        verified_ = true;
        if (!loader_ || retained_->source.logical_path.empty()) { loader_ = {}; ++stats.ever_fallback; return false; }
        source_ = retained_->source;
        pending_ = start(retained_);
        ++stats.ever_released;
        return true;
    }
    [[nodiscard]] bool pending() const { return pending_.valid(); }
    // Applies a finished digest (always, with `block`): the geometry is released. True when this call released it.
    bool settle(const bool block) const {
        if (!pending_.valid()) return false;
        if (!block && pending_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
        auto digest = std::move(pending_);
        pending_ = {};
        identity_ = digest.get();
        retained_.reset();
        return true;
    }

    // The whole model (siblings share the caller's batch-local `shared`) or
    // empty when the exact identity can no longer be reproduced (counted by the caller).
    using Batch = std::map<UploadIdentity, std::shared_ptr<const assets::Model>>;
    [[nodiscard]] std::optional<ModelUpload> read(Batch& batch) const {
        settle(true);
        if (retained_) return ModelUpload{retained_, surface_};
        if (!loader_) return std::nullopt;
        auto& shared = batch[identity_];
        if (!shared) {
            auto decoded = loader_(source_);
            if (!decoded || model_identity(*decoded) != identity_) { batch.erase(identity_); return std::nullopt; }
            shared = std::make_shared<const assets::Model>(std::move(*decoded));
        }
        ModelUpload upload{shared, surface_};
        if (!upload.valid()) return std::nullopt;
        return upload;
    }

    [[nodiscard]] const assets::Source& source() const { return source_; }
    [[nodiscard]] const UploadIdentity& identity() const { settle(true); return identity_; }

private:
    // Release state is mutated through the shared const recipe after admission.
    mutable std::shared_ptr<const assets::Model> retained_;
    std::optional<ModelSurface> surface_;
    mutable ModelLoader loader_;
    mutable assets::Source source_;
    mutable UploadIdentity identity_{};
    mutable bool verified_{};
    mutable std::shared_future<UploadIdentity> pending_;
};

} // namespace eawr::presentation::godot_backend::detail
