#pragma once

#include "mesh_hidden_geometry.hpp"
#include "upload_identity_pool.hpp"

#include <atomic>
#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <utility>

namespace eawr::presentation::godot_backend::detail {

// GM-03: the existing identity job already visits this immutable surface.
// Publish its ledger and hidden-geometry checks while the caller fills and
// submits the vertex streams. No additional queue entry or model owner.
class MeshUploadChecks final {
public:
    struct Result {
        assets::ContentDigest digest;
        bool hidden{};
    };

    [[nodiscard]] static bool eligible(const UploadIdentityInputs& inputs, const bool resident, const bool play) noexcept {
        // Keep tiny surfaces local. Bound optional work even for unusually large mod geometry.
        return play && resident && inputs.surface && inputs.model && inputs.model->bones.size() <= 4096
            && inputs.cost >= 128U * 1024U && inputs.cost <= 8U * 1024U * 1024U;
    }

    MeshUploadChecks(const bool binormals, const std::uint8_t normal, const bool clump) {
        result_.digest.scalar(binormals);
        result_.digest.scalar(normal);
        result_.digest.scalar(clump);
    }

    // One consumer per upload. A queued job can skip its optional work if
    // the caller already finished. Only the identity uses the pool budget.
    [[nodiscard]] static std::shared_future<UploadIdentity> submit(UploadIdentityPool& pool,
        std::shared_ptr<const UploadIdentityInputs> inputs,
        const std::shared_ptr<MeshUploadChecks>& checks) {
        const auto cost = inputs->cost;
        return pool.submit_job([held = std::move(inputs), weak = std::weak_ptr(checks)] {
            return held->evaluate([&](const ModelView& view) {
                if (const auto job = weak.lock()) job->calculate(view);
            });
        }, cost, false); // the play-time identity never waits for admission
    }

    [[nodiscard]] std::optional<Result> poll() const noexcept {
        if (!ready_.load(std::memory_order_acquire)) return {};
        return result_;
    }

private:
    void calculate(const ModelView& view) noexcept {
        if (view.meshes.size() != 1) return;
        const auto& mesh = view.meshes.front();
        if (!mesh.visible || mesh.submeshes.size() != 1) return;
        result_.hidden = hidden_skin_geometry_collapses(view);
        // Mirror upload_mesh's ledger order, including the raw index stream.
        const auto& surface = mesh.submeshes.front();
        auto digest = result_.digest;
        digest.scalar(mesh.bone);
        digest.bytes(surface.vertices.data(), surface.vertices.size() * sizeof(assets::Vertex));
        digest.bytes(surface.indices.data(), surface.indices.size() * sizeof(std::uint16_t));
        result_.digest = digest;
        ready_.store(true, std::memory_order_release);
    }

    Result result_;
    std::atomic<bool> ready_{false};
};

} // namespace eawr::presentation::godot_backend::detail
