#pragma once

#include "eawr/assets/assets.hpp"
#include "eawr/presentation/godot/missing_texture.hpp"

#include <algorithm>
#include <cstddef>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <utility>

// What a surface draws when it has no texture of its own (#2614).
namespace eawr::presentation::godot_backend {

// A surface that names no base texture: one neutral grey texel.
[[nodiscard]] inline assets::Texture untextured_texel() {
    assets::MipLevel mip;
    mip.width = 1;
    mip.height = 1;
    mip.row_pitch = 4;
    mip.bytes = {std::byte{190}, std::byte{190}, std::byte{190}, std::byte{255}};
    assets::Texture texture;
    texture.width = 1;
    texture.height = 1;
    texture.format = assets::PixelFormat::rgba8;
    texture.mips.push_back(std::move(mip));
    return texture;
}

// True the first time a texture is reported missing in this process, whatever its case; loads run on several threads.
[[nodiscard]] inline bool first_missing_texture(const std::string_view name) {
    static std::mutex mutex;
    static std::set<std::string> seen;
    std::string folded(name);
    std::ranges::transform(folded, folded.begin(), [](const char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
    const std::lock_guard lock(mutex);
    return seen.insert(std::move(folded)).second;
}

// missing_texture(), with one log line for each name (map_mode.cpp).
[[nodiscard]] assets::Texture report_missing_texture(std::string_view name);

} // namespace eawr::presentation::godot_backend
