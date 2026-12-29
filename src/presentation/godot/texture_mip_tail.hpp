#pragma once

#include "eawr/assets/assets.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>
#include <utility>

namespace eawr::presentation::godot_backend::detail {

[[nodiscard]] inline std::uint32_t texture_block_bytes(const assets::PixelFormat format) {
    switch (format) {
    case assets::PixelFormat::bc1: case assets::PixelFormat::bc4: return 8;
    case assets::PixelFormat::bc2: case assets::PixelFormat::bc3:
    case assets::PixelFormat::bc5: case assets::PixelFormat::bc7: return 16;
    default: return 0;
    }
}

[[nodiscard]] inline std::uint32_t texture_channels(const assets::PixelFormat format) {
    switch (format) {
    case assets::PixelFormat::rgba8: case assets::PixelFormat::bgra8: return 4;
    case assets::PixelFormat::bgr8: return 3;
    default: return 1;
    }
}

// The BMP and uncompressed DDS decoders keep the file's blue-green-red byte order; Godot's uncompressed formats are red
// first. Swaps the first and third byte of every texel of `bytes` (tightly packed levels) for those two formats only.
inline void swap_to_red_first(const assets::PixelFormat format, const std::span<std::byte> bytes) {
    if (format != assets::PixelFormat::bgra8 && format != assets::PixelFormat::bgr8) return;
    const std::size_t texel = texture_channels(format);
    for (std::size_t at = 0U; at + texel <= bytes.size(); at += texel) std::swap(bytes[at], bytes[at + 2U]);
}

// An alpha-only file stores one byte per texel; the engine has no one-channel alpha format. It is uploaded as luminance and
// alpha, two bytes per texel (AlphaOnlyColour). Everything else is uploaded in the size it is stored in.
[[nodiscard]] inline std::uint64_t texture_upload_bytes(const assets::PixelFormat format, const std::uint64_t stored) {
    return format == assets::PixelFormat::a8 ? stored * 2U : stored;
}

// What the stored bytes take on the device: as uploaded, but three channels are padded to four there.
[[nodiscard]] inline std::uint64_t texture_device_bytes(const assets::PixelFormat format, const std::uint64_t stored) {
    return format == assets::PixelFormat::bgr8 ? stored / 3U * 4U : texture_upload_bytes(format, stored);
}

// The colour an alpha-only texel gets beside its stored alpha. Every caller names its side; there is no default.
enum class AlphaOnlyColour : std::uint8_t {
    model_black,     // models sample (0, 0, 0, alpha), as Direct3D 9 gives for this format
    interface_white, // the user interface draws white with the alpha
};

// The one place that turns stored texels into the engine's. `bytes` has the upload size of tightly packed levels, with their
// stored bytes at its front (all of it, except for alpha-only levels, which fill the first half). `alpha_only` counts for
// alpha-only levels alone.
inline void to_upload_texels(const assets::PixelFormat format, const AlphaOnlyColour alpha_only, const std::span<std::byte> bytes) {
    if (format != assets::PixelFormat::a8) return swap_to_red_first(format, bytes);
    const auto colour = alpha_only == AlphaOnlyColour::interface_white ? std::byte{0xFF} : std::byte{0x00};
    // Last texel first: a texel's pair never covers a stored byte that is still to be read.
    for (std::size_t texel = bytes.size() / 2U; texel-- > 0U;) {
        bytes[texel * 2U + 1U] = bytes[texel];
        bytes[texel * 2U] = colour;
    }
}

// Godot's Image consumes top-left-first rows. An uncompressed texture the
// decoder kept in bottom-left order (a TGA without the top-origin bit) would
// sample upside down, unlike the original which reads every file top-first.
[[nodiscard]] inline bool texture_needs_row_flip(const assets::Texture& texture) {
    return texture.source_origin == assets::ImageOrigin::bottom_left && texture_block_bytes(texture.format) == 0;
}

// One level's rows in reverse order, written to `destination` (mip.bytes.size() bytes). A level whose
// pitch does not match its size is copied as stored.
inline void copy_mip_rows_top_first(const assets::MipLevel& mip, std::byte* destination) {
    const std::size_t pitch = mip.row_pitch;
    if (mip.bytes.empty()) return;
    if (pitch == 0 || mip.height < 2 || mip.bytes.size() != pitch * mip.height) {
        std::copy(mip.bytes.begin(), mip.bytes.end(), destination);
        return;
    }
    for (std::size_t row = 0; row < mip.height; ++row) {
        const auto from = mip.bytes.begin() + static_cast<std::ptrdiff_t>((mip.height - 1 - row) * pitch);
        std::copy(from, from + static_cast<std::ptrdiff_t>(pitch),
            destination + static_cast<std::ptrdiff_t>(row * pitch));
    }
}

// A copy of one level with its rows reversed (the tail generator's last level).
[[nodiscard]] inline assets::MipLevel mip_rows_top_first(const assets::MipLevel& mip) {
    assets::MipLevel result = mip;
    copy_mip_rows_top_first(mip, result.bytes.data());
    return result;
}

// A single-level source remains unmipped. Only an authored multi-level chain
// needs a tail to satisfy Godot's all-or-nothing mip flag (MT-01).
[[nodiscard]] inline std::uint64_t texture_mip_tail_bytes(const assets::Texture& texture) {
    if (texture.mips.size() < 2) return 0;
    auto width = texture.mips.back().width;
    auto height = texture.mips.back().height;
    const auto block = texture_block_bytes(texture.format);
    std::uint64_t bytes{};
    while (width > 1 || height > 1) {
        width = std::max(1U, width / 2);
        height = std::max(1U, height / 2);
        bytes += block ? ((static_cast<std::uint64_t>(width) + 3) / 4)
            * ((static_cast<std::uint64_t>(height) + 3) / 4) * block
            : static_cast<std::uint64_t>(width) * height * texture_channels(texture.format);
    }
    return bytes;
}

// Validated, tightly packed source mips only. Authored bytes stay untouched.
// Block replication preserves a valid compressed encoding without a lossy
// decode/re-encode of the authored levels. The missing tail is approximate.
[[nodiscard]] inline std::vector<std::byte> texture_mip_tail(const assets::Texture& texture,
    const assets::MipLevel* normalized_last = nullptr) {
    if (texture_mip_tail_bytes(texture) == 0) return {};
    std::vector<std::byte> result;
    result.reserve(static_cast<std::size_t>(texture_mip_tail_bytes(texture)));
    assets::MipLevel previous = normalized_last ? *normalized_last : texture.mips.back();
    const auto block = texture_block_bytes(texture.format);
    const auto channels = texture_channels(texture.format);
    const auto source_columns = block ? (static_cast<std::uint64_t>(previous.width) + 3) / 4 : previous.width;
    const auto source_rows = block ? (static_cast<std::uint64_t>(previous.height) + 3) / 4 : previous.height;
    if (previous.width == 0 || previous.height == 0
        || previous.row_pitch != source_columns * (block ? block : channels)
        || previous.bytes.size() != static_cast<std::uint64_t>(previous.row_pitch) * source_rows) return {};
    while (previous.width > 1 || previous.height > 1) {
        assets::MipLevel next;
        next.width = std::max(1U, previous.width / 2);
        next.height = std::max(1U, previous.height / 2);
        const auto columns = block ? (next.width + 3) / 4 : next.width;
        const auto rows = block ? (next.height + 3) / 4 : next.height;
        next.row_pitch = columns * (block ? block : channels);
        next.bytes.resize(static_cast<std::size_t>(next.row_pitch) * rows);
        for (std::uint32_t y = 0; y < rows; ++y) {
            for (std::uint32_t x = 0; x < columns; ++x) {
                const auto destination = static_cast<std::size_t>(y) * next.row_pitch
                    + static_cast<std::size_t>(x) * (block ? block : channels);
                if (block) {
                    const auto sx = std::min(x * 2, (previous.width + 3) / 4 - 1);
                    const auto sy = std::min(y * 2, (previous.height + 3) / 4 - 1);
                    const auto offset = static_cast<std::size_t>(sy) * previous.row_pitch
                        + static_cast<std::size_t>(sx) * block;
                    std::copy_n(previous.bytes.begin() + static_cast<std::ptrdiff_t>(offset), block,
                        next.bytes.begin() + static_cast<std::ptrdiff_t>(destination));
                } else {
                    for (std::uint32_t channel = 0; channel < channels; ++channel) {
                        unsigned sum{}, count{};
                        // Proportional bounds include odd edges and 1-pixel axes.
                        for (auto sy = y * previous.height / next.height;
                             sy < (y + 1) * previous.height / next.height; ++sy) {
                            for (auto sx = x * previous.width / next.width;
                                 sx < (x + 1) * previous.width / next.width; ++sx) {
                                sum += std::to_integer<unsigned>(previous.bytes[
                                    static_cast<std::size_t>(sy) * previous.row_pitch + sx * channels + channel]);
                                ++count;
                            }
                        }
                        next.bytes[destination + channel] = static_cast<std::byte>((sum + count / 2) / count);
                    }
                }
            }
        }
        result.insert(result.end(), next.bytes.begin(), next.bytes.end());
        previous = std::move(next);
    }
    return result;
}

// The generated tail of a texture in the row order of its upload, in stored texels.
[[nodiscard]] inline std::vector<std::byte> texture_upload_tail(const assets::Texture& texture) {
    if (!texture_needs_row_flip(texture) || texture.mips.empty()) return texture_mip_tail(texture);
    const assets::MipLevel last = mip_rows_top_first(texture.mips.back());
    return texture_mip_tail(texture, &last);
}

// The size of the image made of the levels from `drop` on and `tail` (texture_upload_tail).
[[nodiscard]] inline std::size_t upload_chain_bytes(const assets::Texture& texture, const std::uint32_t drop,
    const std::span<const std::byte> tail) {
    std::size_t stored = tail.size();
    for (std::size_t level = drop; level < texture.mips.size(); ++level) stored += texture.mips[level].bytes.size();
    return static_cast<std::size_t>(texture_upload_bytes(texture.format, stored));
}

// Writes that image into `target`, which has upload_chain_bytes. This is the upload of model textures: alpha-only texels are
// black with their alpha at every level. The authored chain is read only; bottom-left rows are reversed while they are
// copied (8308).
inline void write_upload_chain(const assets::Texture& texture, const std::uint32_t drop,
    const std::span<const std::byte> tail, const std::span<std::byte> target) {
    const bool flip = texture_needs_row_flip(texture);
    std::byte* out = target.data();
    for (std::size_t level = drop; level < texture.mips.size(); ++level) {
        const assets::MipLevel& mip = texture.mips[level];
        if (flip) copy_mip_rows_top_first(mip, out);
        else std::copy(mip.bytes.begin(), mip.bytes.end(), out);
        out += mip.bytes.size();
    }
    std::copy(tail.begin(), tail.end(), out);
    to_upload_texels(texture.format, AlphaOnlyColour::model_black, target);
}

} // namespace eawr::presentation::godot_backend::detail
