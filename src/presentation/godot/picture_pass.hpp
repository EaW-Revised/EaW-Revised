#pragma once
// What the stored-value decode and the bloom share on the render thread: checked images, checked uniform sets and the log
// lines of a pass that has to wait (the rules are in picture_gate.hpp).

#include "picture_gate.hpp"
#include "picture_marks.hpp"

#include <godot_cpp/classes/framebuffer_cache_rd.hpp>
#include <godot_cpp/classes/rd_framebuffer_pass.hpp>
#include <godot_cpp/classes/rd_texture_format.hpp>
#include <godot_cpp/classes/rd_uniform.hpp>
#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/uniform_set_cache_rd.hpp>
#include <godot_cpp/variant/color.hpp>
#include <godot_cpp/variant/packed_color_array.hpp>
#include <godot_cpp/variant/typed_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <godot_cpp/variant/vector2i.hpp>

#include <cstdint>

namespace eawr::presentation::godot_backend::picture_pass {

struct Image final {
    godot::RenderingDevice::DataFormat format;
    godot::RenderingDevice::TextureUsageBits usage;
    godot::RenderingDevice::TextureSamples samples{godot::RenderingDevice::TEXTURE_SAMPLES_1};
};

[[nodiscard]] inline std::uint64_t now_ms() { return godot::Time::get_singleton()->get_ticks_msec(); }

[[nodiscard]] inline std::uint64_t id_of(const godot::RID& rid) { return static_cast<std::uint64_t>(rid.get_id()); }

// The image exists and is what the pass's shader expects.
[[nodiscard]] inline bool fits(godot::RenderingDevice& device, const godot::RID& image, const godot::Vector2i& size,
                               const Image& wanted) {
    if (!image.is_valid() || !device.texture_is_valid(image)) return false;
    const godot::Ref<godot::RDTextureFormat> format = device.texture_get_format(image);
    return format.is_valid() && format->get_format() == wanted.format && format->get_samples() == wanted.samples
        && static_cast<std::int32_t>(format->get_width()) == size.x
        && static_cast<std::int32_t>(format->get_height()) == size.y
        && (static_cast<std::int64_t>(format->get_usage_bits()) & static_cast<std::int64_t>(wanted.usage)) != 0;
}

// The cached uniform set, or an invalid RID when the driver refused it.
[[nodiscard]] inline godot::RID uniform_set(godot::RenderingDevice& device, const godot::RID& shader,
                                            const godot::TypedArray<godot::RDUniform>& uniforms) {
    const godot::RID set = godot::UniformSetCacheRD::get_cache(shader, 0, uniforms);
    return set.is_valid() && device.uniform_set_is_valid(set) ? set : godot::RID();
}

// Makes the picture dark without a shader or a uniform set, so it still works when those are refused. The framebuffer is
// the engine's cached one and goes with the picture. False: the picture is as it was.
[[nodiscard]] inline bool darken(godot::RenderingDevice& device, const godot::RID& color) {
    using godot::RenderingDevice;
    if (!color.is_valid() || !device.texture_is_valid(color)) return false;
    const godot::Ref<godot::RDTextureFormat> format = device.texture_get_format(color);
    if (format.is_null()) return false;
    const auto usage = static_cast<std::int64_t>(format->get_usage_bits());
    const godot::Color dark(0.0F, 0.0F, 0.0F, 0.0F);
    if ((usage & static_cast<std::int64_t>(RenderingDevice::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT)) != 0) {
        godot::TypedArray<godot::RID> attachments;
        attachments.push_back(color);
        const godot::RID framebuffer = godot::FramebufferCacheRD::get_cache_multipass(
            attachments, godot::TypedArray<godot::RDFramebufferPass>(), 1);
        if (framebuffer.is_valid() && device.framebuffer_is_valid(framebuffer)) {
            godot::PackedColorArray clear;
            clear.push_back(dark);
            if (device.draw_list_begin(framebuffer, RenderingDevice::DRAW_CLEAR_COLOR_0, clear) >= 0) {
                device.draw_list_end();
                return true;
            }
        }
    }
    return (usage & static_cast<std::int64_t>(RenderingDevice::TEXTURE_USAGE_CAN_COPY_TO_BIT)) != 0
        && device.texture_clear(color, dark, 0, 1, 0, 1) == godot::OK;
}

// One frame of a pass: writes its log line, if there is one, and says how long the pass has been missing.
inline std::uint64_t report(PictureGates& gates, const godot::RID& target, const bool ran, const char* pass) {
    const PictureGates::Result result = gates.observe(id_of(target), ran, now_ms());
    if (result.note == PictureGates::Note::lost) {
        godot::UtilityFunctions::push_warning(pass, " waits: the engine refused a picture, a pipeline or a uniform set");
    } else if (result.note == PictureGates::Note::back) {
        godot::UtilityFunctions::print(pass, " runs again after ", static_cast<int64_t>(result.skipped), " frame(s)");
    }
    return result.missing_ms;
}

[[nodiscard]] inline DecodedPicture& decoded() {
    static DecodedPicture value;
    return value;
}

} // namespace eawr::presentation::godot_backend::picture_pass
