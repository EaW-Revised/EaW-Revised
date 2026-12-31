#pragma once

#include "eawr/assets/assets.hpp"
#include "eawr/assets/texture_chain.hpp"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

// The layers of a texture array that stays block-compressed (BC3) on the card: a quarter of the memory of RGBA8, and nothing to
// unpack for a file that is stored that way with its smaller levels. Plain data work, no engine: any thread, one texture a call.
namespace eawr::presentation::godot_backend::detail {

enum class BlockFit : std::uint8_t {
    ready,  // the file holds BC3 levels from the wanted size down to one texel: they are copied
    made,   // block-compressed at the wanted size or a larger power of two: smaller levels are averaged and compressed
    redone, // anything else: unpacked and resized like a layer that is not compressed, then compressed
};

// The levels of a square chain from `edge` (a power of two) down to one texel.
[[nodiscard]] constexpr std::size_t chain_levels(const std::uint32_t edge) noexcept { return static_cast<std::size_t>(std::bit_width(edge)); }

[[nodiscard]] inline BlockFit block_fit(const assets::Texture& texture, const std::uint32_t edge) {
    const bool blocks = texture.format == assets::PixelFormat::bc1 || texture.format == assets::PixelFormat::bc2
        || texture.format == assets::PixelFormat::bc3;
    if (!blocks || texture.mips.empty() || texture.width != texture.height || texture.width < edge || !std::has_single_bit(texture.width)
        || !std::has_single_bit(edge) || edge < 4U) return BlockFit::redone;
    const std::size_t block_bytes = texture.format == assets::PixelFormat::bc1 ? 8U : 16U;
    std::uint32_t size = texture.width;
    for (const assets::MipLevel& level : texture.mips) {
        const std::size_t across = (size + 3U) / 4U;
        if (level.width != size || level.height != size || level.row_pitch != across * block_bytes
            || level.bytes.size() != across * across * block_bytes) return BlockFit::redone;
        size = std::max(size / 2U, 1U);
    }
    const std::size_t above = chain_levels(texture.width) - chain_levels(edge);
    return texture.format == assets::PixelFormat::bc3 && texture.mips.size() == above + chain_levels(edge) ? BlockFit::ready : BlockFit::made;
}

// Whether a set of layers loads at least as fast compressed as unpacked. Unpacking a layer, resizing it and making its levels
// counts 1. Measured on 2048 pixel files for a 1024 pixel array: averaging and compressing costs 1.6 times that, and a layer
// that is first unpacked and resized pays both. `allowed`: the number of unpacked layers to compare with, for a set that replaces
// more of them than it has; 0 is as many as there are.
[[nodiscard]] inline bool blocks_pay(const std::span<const BlockFit> layers, const std::size_t allowed = 0) {
    double work = 0.0;
    for (const BlockFit fit : layers) work += fit == BlockFit::ready ? 0.0 : fit == BlockFit::made ? 1.6 : 2.6;
    return work <= static_cast<double>(allowed != 0 ? allowed : layers.size());
}

// The BC3 levels of `rgba` (`edge` x `edge`) one after another. Every level is averaged from texels that were never compressed
// again. `top`, when given, is the largest level as the file holds it.
[[nodiscard]] inline std::vector<std::byte> compressed_chain(std::vector<std::uint8_t> rgba, const std::uint32_t edge,
    const std::span<const std::byte> top = {}) {
    std::vector<std::byte> result;
    for (std::uint32_t size = edge;; size /= 2U) {
        if (size == edge && !top.empty()) {
            result.insert(result.end(), top.begin(), top.end());
        } else {
            const auto level = assets::encode_blocks(assets::PixelFormat::bc3, rgba, size, size);
            if (level.empty()) return {};
            result.insert(result.end(), level.begin(), level.end());
        }
        if (size == 1U) return result;
        rgba = assets::box_halve_rgba(rgba, size, size);
    }
}

// The BC3 levels of a texture that is `ready` or `made` for `edge`; empty when it is neither.
[[nodiscard]] inline std::vector<std::byte> block_chain(const assets::Texture& texture, const std::uint32_t edge) {
    const BlockFit fit = block_fit(texture, edge);
    if (fit == BlockFit::redone) return {};
    const std::size_t above = chain_levels(texture.width) - chain_levels(edge);
    if (fit == BlockFit::ready) {
        std::vector<std::byte> result;
        for (std::size_t level = above; level < texture.mips.size(); ++level)
            result.insert(result.end(), texture.mips[level].bytes.begin(), texture.mips[level].bytes.end());
        return result;
    }
    // From the smallest level of the file that is not below the wanted size.
    const assets::MipLevel& from = texture.mips[std::min(above, texture.mips.size() - 1U)];
    if (from.width == edge) {
        const bool kept = texture.format == assets::PixelFormat::bc3;
        return compressed_chain(assets::decode_blocks(texture.format, from.bytes, edge, edge), edge,
            kept ? std::span<const std::byte>(from.bytes) : std::span<const std::byte>{});
    }
    auto rgba = assets::halve_level_rgba(texture.format, from);
    for (std::uint32_t size = from.width / 2U; size > edge; size /= 2U) rgba = assets::box_halve_rgba(rgba, size, size);
    return rgba.empty() ? std::vector<std::byte>{} : compressed_chain(std::move(rgba), edge);
}

} // namespace eawr::presentation::godot_backend::detail
