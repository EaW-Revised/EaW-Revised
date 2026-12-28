#pragma once

#include "eawr/assets/assets.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace eawr::presentation::godot_backend {

// A surface whose named base texture is absent or cannot be read: our own opaque magenta and dark purple squares, so it
// is seen and fixed (owner, 2026-11-23). The game's own missing-texture image is not used or copied. The levels are drawn
// one by one: squares while they are a texel or more wide, then their average.
[[nodiscard]] inline assets::Texture missing_texture() {
    using Colour = std::array<std::uint8_t, 3>;
    constexpr std::uint32_t side = 64;
    constexpr std::uint32_t squares = 8;
    constexpr Colour light{255, 0, 220};
    constexpr Colour dark{70, 0, 90};
    constexpr Colour average{163, 0, 155};
    assets::Texture texture;
    texture.width = side;
    texture.height = side;
    texture.format = assets::PixelFormat::rgba8;
    for (std::uint32_t size = side; size > 0; size /= 2) {
        assets::MipLevel mip;
        mip.width = size;
        mip.height = size;
        mip.row_pitch = size * 4;
        mip.bytes.reserve(static_cast<std::size_t>(size) * size * 4);
        const std::uint32_t square = size / squares;
        for (std::uint32_t y = 0; y < size; ++y) {
            for (std::uint32_t x = 0; x < size; ++x) {
                const Colour& colour = square == 0 ? average : (x / square + y / square) % 2 == 0 ? light : dark;
                for (const std::uint8_t channel : colour) mip.bytes.push_back(static_cast<std::byte>(channel));
                mip.bytes.push_back(std::byte{255});
            }
        }
        texture.mips.push_back(std::move(mip));
    }
    return texture;
}

} // namespace eawr::presentation::godot_backend
