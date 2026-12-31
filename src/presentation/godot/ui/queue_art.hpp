#pragma once

#include "eawr/presentation/ui/build_tray_queue.hpp"

#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>

#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

namespace eawr::presentation::godot_backend::queue_art {
using namespace godot;
namespace build_tray = presentation::ui::build_tray;

// Every shown interface element under `node` that an icon can lie over, excluding its own layer.
inline void collect_behind(const Node& node, const Node* skip, const float edge, const Vector2 limit, std::vector<Rect2>& out) {
    for (int index = 0; index < node.get_child_count(); ++index) {
        const Node* child = node.get_child(index);
        if (child == skip) continue;
        if (const auto* control = Object::cast_to<Control>(child)) {
            if (!control->is_visible()) continue;
            const String kind = control->get_class();
            const Rect2 rect = control->get_global_rect();
            if ((kind.contains("Button") || kind.contains("Label") || kind.contains("TextureRect") || kind.contains("Panel")
                    || kind.contains("Text") || kind.contains("NinePatch") || kind.contains("List"))
                && rect.size.x > 2.0F && rect.size.y > 2.0F && rect.size.x <= limit.x && rect.size.y <= limit.y
                && rect.position.y < edge - 2.0F)
                out.push_back(rect);
        }
        collect_behind(*child, skip, edge, limit, out);
    }
}

inline std::vector<std::uint8_t> read_alpha(const Ref<Texture2D>& icon, const int width, const int height) {
    Ref<Image> image = icon->get_image();
    if (image.is_null()) return {};
    image = image->duplicate();
    if (image->is_compressed()) image->decompress();
    image->resize(width, height, Image::INTERPOLATE_BILINEAR);
    std::vector<std::uint8_t> art(static_cast<std::size_t>(width) * static_cast<std::size_t>(height));
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            art[static_cast<std::size_t>(y * width + x)] = static_cast<std::uint8_t>(std::lround(image->get_pixel(x, y).a * 255.0F));
    return art;
}

inline Ref<Texture2D> shadow(const std::span<const std::uint8_t> art, const int width, const int height,
    const std::span<const build_tray::Box> boxes) {
    const auto alpha = build_tray::queue_shadow(art, width, height, boxes);
    const int out_width = width + 2 * build_tray::queue_shadow_pad, out_height = height + 2 * build_tray::queue_shadow_pad;
    PackedByteArray pixels;
    pixels.resize(static_cast<int64_t>(alpha.size()) * 4);
    pixels.fill(0);
    for (std::size_t index = 0; index < alpha.size(); ++index) pixels[static_cast<int64_t>(index) * 4 + 3] = alpha[index];
    return ImageTexture::create_from_image(
        Image::create_from_data(out_width, out_height, false, Image::FORMAT_RGBA8, pixels));
}

} // namespace eawr::presentation::godot_backend::queue_art
