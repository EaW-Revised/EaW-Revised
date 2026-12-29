#pragma once

#include "eawr/assets/assets.hpp"
#include "eawr/assets/texture_digest.hpp"
#include "eawr/core/load_profile.hpp"
#include "texture_mip_tail.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <span>
#include <utility>

namespace eawr::presentation::godot_backend::detail {

// #2856: process-wide accounting of the GPU resources the renderer uploads,
// by category and content identity. Presentation diagnostics only: it never
// feeds the simulation or decides what is uploaded. A content key is a
// 64-bit digest of exactly the bytes an upload hands to the GPU, so two
// uploads with one key are the same pixels or geometry uploaded twice.
enum class GpuCategory : std::uint8_t { texture, texture_array, mesh, count };

struct GpuItem final {
    GpuCategory category{GpuCategory::texture};
    // `key` and `check` are two independent digests of the same bytes; the
    // pair is the identity under which one GPU copy is shared.
    std::uint64_t key{}, check{};
    // Estimated device bytes (see texture_gpu_bytes / mesh_gpu_bytes).
    std::uint64_t bytes{};
    bool compressed{};
    // Texture shape for the opt-in texture census only (scalars, no allocation).
    assets::PixelFormat format{};
    std::uint32_t width{}, height{}, mips{};
};

struct GpuCategoryTotals final {
    // Live resources and the bytes they hold, duplicates included.
    std::uint64_t live{}, live_bytes{};
    // Live distinct content keys and the bytes one copy of each would hold.
    std::uint64_t unique{}, unique_bytes{};
    // Live bytes in block-compressed (BCn) and uncompressed formats.
    std::uint64_t compressed_bytes{}, uncompressed_bytes{};
    // Every upload since the process started, freed ones included.
    std::uint64_t uploads{};
    // Requests served by an already resident copy instead of an upload.
    std::uint64_t reuses{};
};
using GpuTotals = std::array<GpuCategoryTotals, static_cast<std::size_t>(GpuCategory::count)>;

class GpuMemoryLedger final {
public:
    void add(const GpuItem& item) {
        std::lock_guard lock(mutex_);
        auto& totals = totals_[index(item)];
        ++totals.uploads;
        ++totals.live;
        totals.live_bytes += item.bytes;
        (item.compressed ? totals.compressed_bytes : totals.uncompressed_bytes) += item.bytes;
        auto& entry = keys_[{item.category, item.key}];
        if (entry.first++ == 0) {
            entry.second = item.bytes;
            ++totals.unique;
            totals.unique_bytes += item.bytes;
        }
    }

    void reuse(const GpuItem& item) {
        std::lock_guard lock(mutex_);
        ++totals_[index(item)].reuses;
    }

    void remove(const GpuItem& item) {
        std::lock_guard lock(mutex_);
        auto& totals = totals_[index(item)];
        const auto found = keys_.find({item.category, item.key});
        if (found == keys_.end() || totals.live == 0) return;
        --totals.live;
        totals.live_bytes -= item.bytes;
        (item.compressed ? totals.compressed_bytes : totals.uncompressed_bytes) -= item.bytes;
        if (--found->second.first == 0) {
            --totals.unique;
            totals.unique_bytes -= found->second.second;
            keys_.erase(found);
        }
    }

    // A resident upload rebuilt smaller in place (GM-04): same identity, fewer bytes.
    void resize(const GpuItem& item, const std::uint64_t bytes) {
        std::lock_guard lock(mutex_);
        auto& totals = totals_[index(item)];
        const auto found = keys_.find({item.category, item.key});
        if (found == keys_.end()) return;
        totals.live_bytes = totals.live_bytes - item.bytes + bytes;
        auto& kind = item.compressed ? totals.compressed_bytes : totals.uncompressed_bytes;
        kind = kind - item.bytes + bytes;
        if (found->second.second == item.bytes) {
            totals.unique_bytes = totals.unique_bytes - item.bytes + bytes;
            found->second.second = bytes;
        }
    }

    [[nodiscard]] GpuTotals totals() const {
        std::lock_guard lock(mutex_);
        return totals_;
    }

private:
    [[nodiscard]] static std::size_t index(const GpuItem& item) { return static_cast<std::size_t>(item.category); }

    mutable std::mutex mutex_;
    GpuTotals totals_{};
    // (category, key) -> (live references, bytes of one copy)
    std::map<std::pair<GpuCategory, std::uint64_t>, std::pair<std::uint64_t, std::uint64_t>> keys_;
};

[[nodiscard]] inline GpuMemoryLedger& gpu_memory_ledger() {
    static GpuMemoryLedger ledger;
    return ledger;
}

// Measurement switch (--eawr-texture-share off): every texture request gets
// its own GPU copy again, so one build reports both footprints.
[[nodiscard]] inline std::atomic<bool>& texture_sharing() {
    static std::atomic<bool> enabled{true};
    return enabled;
}

using assets::ContentDigest; // the pair keying a texture lives in eawr/assets/texture_digest.hpp

[[nodiscard]] inline bool block_compressed(const assets::PixelFormat format) {
    switch (format) {
    case assets::PixelFormat::bc1: case assets::PixelFormat::bc2: case assets::PixelFormat::bc3:
    case assets::PixelFormat::bc4: case assets::PixelFormat::bc5: case assets::PixelFormat::bc7: return true;
    default: return false;
    }
}

// The bytes a texture takes on the GPU: its stored mip chain and the generated tail, in the device's texel size
// (texture_device_bytes). The keys are of the stored bytes.
[[nodiscard]] inline GpuItem texture_item(const assets::Texture& texture) {
    // A reader thread may already have taken the digest (Texture::content_digest); the result is the same either way.
    assets::TextureDigest digest;
    if (texture.content_digest) {
        digest = *texture.content_digest;
    } else {
        core::load_profile::Scope hash_scope(core::load_profile::Phase::texture_hash);
        digest = assets::compute_texture_digest(texture);
    }
    std::uint64_t bytes{};
    for (const assets::MipLevel& mip : texture.mips) bytes += mip.bytes.size();
    bytes += texture_mip_tail_bytes(texture);
    bytes = texture_device_bytes(texture.format, bytes);
    return {GpuCategory::texture, digest.key, digest.check, bytes, block_compressed(texture.format),
            texture.format, texture.width, texture.height, static_cast<std::uint32_t>(texture.mips.size())};
}

// A layered texture at `edge` with a full mip chain, RGBA8 or BC3 (whole blocks of 16 bytes, so 16 for a level of one texel). `keys`: texture_item(layer).key of each layer.
[[nodiscard]] inline GpuItem texture_array_item(const std::span<const std::uint64_t> keys, const std::uint32_t edge, const bool blocks) {
    ContentDigest digest;
    digest.scalar(edge);
    if (blocks) digest.scalar(blocks);
    for (const std::uint64_t key : keys) digest.scalar(key);
    std::uint64_t layer = static_cast<std::uint64_t>(edge) * edge * 4U * 4U / 3U;
    if (blocks) {
        layer = 0;
        for (std::uint32_t size = edge; size != 0; size /= 2U) {
            const std::uint64_t across = (size + 3U) / 4U;
            layer += across * across * 16U;
        }
    }
    return {GpuCategory::texture_array, digest.value(), 0, layer * keys.size(), blocks,
            blocks ? assets::PixelFormat::bc3 : assets::PixelFormat::rgba8, edge, edge, 0};
}

// Estimated device bytes of one uploaded surface: position (12), packed
// normal and tangent (4 + 4), uv (8), colour (4), optional custom0 binormal
// (12), skin bones and weights (8 + 8), optional second uv (8), 16- or 32-bit indices.
[[nodiscard]] inline std::uint64_t surface_gpu_bytes(const std::size_t vertices, const std::size_t indices,
                                                     const bool skinned, const bool binormals, const bool second_uv = false) {
    const std::uint64_t stride = 32U + (binormals ? 12U : 0U) + (skinned ? 16U : 0U) + (second_uv ? 8U : 0U);
    return stride * vertices + indices * (vertices > 65535U ? 4U : 2U);
}

} // namespace eawr::presentation::godot_backend::detail
