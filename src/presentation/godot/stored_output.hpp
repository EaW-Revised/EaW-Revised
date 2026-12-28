#pragma once

// Stored-value output on a RenderingDevice backend (docs/rendering.md, colour
// policy).
//
// The retail pipeline (Direct3D 9) samples texels without sRGB decode, does its
// arithmetic on the stored 8-bit values and blends them in the backbuffer. The
// shaders keep those semantics on every backend: no source_color hints, and
// ALBEDO is the stored value. Forward+ blends that value in its half-float
// colour buffer and encodes to sRGB after the tonemapper, so this compositor
// pass, after the transparent pass, clamps each pixel to [0, 1] (the 8-bit
// backbuffer's saturation) and decodes it once; the linear tonemapper at
// exposure 1 / white 1 then writes the stored value back. The Compatibility
// fallback writes ALBEDO to an sRGB output directly and gets no compositor;
// only its compensated ALBEDO writer differs (compatibility_source).
//
// With MSAA (the enhanced render profile, #184) each sample stands for one
// 8-bit backbuffer sample, which saturates before the resolve averages it.
// Godot's resolve averages the unclamped half-float samples, which brightens
// the edges of overbright additive draws, so the pass re-resolves from the
// multisample buffer: clamp each sample, average, then decode. Screen-space
// AA (SMAA) runs after the tonemapper on stored values and needs nothing.

#include "scene_bloom.hpp"
#include "shader_adapter.hpp"

#include <godot_cpp/classes/rd_sampler_state.hpp>
#include <godot_cpp/classes/rd_shader_source.hpp>
#include <godot_cpp/classes/rd_shader_spirv.hpp>
#include <godot_cpp/classes/rd_texture_format.hpp>
#include <godot_cpp/classes/rd_uniform.hpp>
#include <godot_cpp/classes/render_data.hpp>
#include <godot_cpp/classes/render_scene_buffers_rd.hpp>
#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/uniform_set_cache_rd.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/typed_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>

namespace eawr::presentation::godot_backend::stored_output {

// Whether the running backend is a RenderingDevice one (Forward+).
[[nodiscard]] inline bool active() {
    godot::RenderingServer* rendering = godot::RenderingServer::get_singleton();
    return rendering && rendering->get_rendering_device() != nullptr;
}

// Shader text as the running backend compiles it: stored-value sources as
// written, or their Compatibility-fallback form.
[[nodiscard]] inline std::string backend_source(const std::string_view source) {
    std::string text(source);
    return active() ? text : compatibility_source(std::move(text));
}

namespace detail {

constexpr std::string_view decode_glsl = R"GLSL(
#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(rgba16f, set = 0, binding = 0) uniform image2D color_image;
layout(push_constant, std430) uniform Params { ivec2 size; ivec2 pad; } params;
void main() {
    ivec2 pixel = ivec2(gl_GlobalInvocationID.xy);
    if (pixel.x >= params.size.x || pixel.y >= params.size.y) return;
    vec4 color = imageLoad(color_image, pixel);
    vec3 stored = clamp(color.rgb, 0.0, 1.0);
    vec3 linear = mix(pow((stored + 0.055) / 1.055, vec3(2.4)), stored / 12.92,
                      lessThanEqual(stored, vec3(0.04045)));
    imageStore(color_image, pixel, vec4(linear, color.a));
}
)GLSL";

// The multisample form: each of `samples` samples saturates like its 8-bit
// backbuffer sample, then the pixel is their average.
constexpr std::string_view multisample_decode_glsl = R"GLSL(
#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(rgba16f, set = 0, binding = 0) uniform image2D color_image;
layout(set = 0, binding = 1) uniform sampler2DMS color_samples;
layout(push_constant, std430) uniform Params { ivec2 size; int samples; int pad; } params;
void main() {
    ivec2 pixel = ivec2(gl_GlobalInvocationID.xy);
    if (pixel.x >= params.size.x || pixel.y >= params.size.y) return;
    vec4 sum = vec4(0.0);
    for (int index = 0; index < params.samples; ++index) {
        vec4 sample_color = texelFetch(color_samples, pixel, index);
        sum += vec4(clamp(sample_color.rgb, 0.0, 1.0), sample_color.a);
    }
    vec4 color = sum / float(params.samples);
    vec3 stored = color.rgb;
    vec3 linear = mix(pow((stored + 0.055) / 1.055, vec3(2.4)), stored / 12.92,
                      lessThanEqual(stored, vec3(0.04045)));
    imageStore(color_image, pixel, vec4(linear, color.a));
}
)GLSL";

// Render-thread state: the decode pipelines, built on first use.
struct Pipeline final {
    godot::RID shader;
    godot::RID pipeline;
    BuildGate build;
    // The multisample decode and the sampler its texel fetches need.
    godot::RID multisample_shader;
    godot::RID multisample_pipeline;
    godot::RID sampler;
    BuildGate multisample_build;
    PictureGates gates;
    PictureGates dark_gates; // the dark picture was refused too: that frame is far too bright
};

inline Pipeline& pipeline() {
    static Pipeline value;
    return value;
}

// Builds one decode program unless it exists. A refused one leaves nothing behind and is tried again after a pause.
[[nodiscard]] inline bool build(godot::RenderingDevice& device, BuildGate& gate, const std::string_view glsl,
                                godot::RID& shader, godot::RID& compute_pipeline) {
    if (compute_pipeline.is_valid()) return true;
    if (!gate.may_try(picture_pass::now_ms())) return false;
    using namespace godot;
    Ref<RDShaderSource> source;
    source.instantiate();
    source->set_language(RenderingDevice::SHADER_LANGUAGE_GLSL);
    source->set_stage_source(RenderingDevice::SHADER_STAGE_COMPUTE,
        String::utf8(glsl.data(), static_cast<int64_t>(glsl.size())));
    const Ref<RDShaderSPIRV> spirv = device.shader_compile_spirv_from_source(source);
    if (spirv.is_null() || !spirv->get_stage_compile_error(RenderingDevice::SHADER_STAGE_COMPUTE).is_empty()) {
        gate.not_compiled();
        UtilityFunctions::push_error("eawr stored-value output: a decode shader did not compile");
        return false;
    }
    shader = device.shader_create_from_spirv(spirv);
    if (shader.is_valid()) compute_pipeline = device.compute_pipeline_create(shader);
    if (compute_pipeline.is_valid()) return true;
    gate.refused(picture_pass::now_ms());
    if (shader.is_valid()) device.free_rid(shader);
    shader = {};
    return false;
}

[[nodiscard]] inline bool build_multisample(godot::RenderingDevice& device, Pipeline& current) {
    using namespace godot;
    // texelFetch ignores filtering; the default state is nearest.
    if (!current.sampler.is_valid()) {
        if (!current.multisample_build.may_try(picture_pass::now_ms())) return false;
        Ref<RDSamplerState> state;
        state.instantiate();
        current.sampler = device.sampler_create(state);
        if (!current.sampler.is_valid()) {
            current.multisample_build.refused(picture_pass::now_ms());
            return false;
        }
    }
    return build(device, current.multisample_build, multisample_decode_glsl, current.multisample_shader,
                 current.multisample_pipeline);
}

// Decodes every view in place. False: at least one view still holds stored values.
[[nodiscard]] inline bool decode(godot::RenderingDevice& device, godot::RenderSceneBuffersRD& buffers, Pipeline& current,
                                 const godot::Vector2i& size) {
    using namespace godot;
    const bool msaa = buffers.get_msaa_3d() != RenderingServer::VIEWPORT_MSAA_DISABLED;
    const bool samples_program = msaa && build_multisample(device, current);
    const bool resolved_program = build(device, current.build, decode_glsl, current.shader, current.pipeline);
    for (uint32_t view = 0; view < buffers.get_view_count(); ++view) {
        const RID color = buffers.get_color_layer(view, false);
        const RID color_samples = samples_program ? buffers.get_color_layer(view, true) : RID();
        const picture_pass::Image wanted{.format = RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT,
            .usage = RenderingDevice::TEXTURE_USAGE_STORAGE_BIT};
        const picture_pass::Image wanted_samples{.format = wanted.format,
            .usage = RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT, .samples = buffers.get_texture_samples()};
        const DecodePath path = decode_path(picture_pass::fits(device, color, size, wanted), resolved_program,
            samples_program && picture_pass::fits(device, color_samples, size, wanted_samples), samples_program);
        if (path == DecodePath::none) return false;
        const bool multisampled = path == DecodePath::samples;
        Ref<RDUniform> uniform;
        uniform.instantiate();
        uniform->set_uniform_type(RenderingDevice::UNIFORM_TYPE_IMAGE);
        uniform->set_binding(0);
        uniform->add_id(color);
        TypedArray<RDUniform> uniforms;
        uniforms.push_back(uniform);
        if (multisampled) {
            Ref<RDUniform> sampled;
            sampled.instantiate();
            sampled->set_uniform_type(RenderingDevice::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE);
            sampled->set_binding(1);
            sampled->add_id(current.sampler);
            sampled->add_id(color_samples);
            uniforms.push_back(sampled);
        }
        const RID set = picture_pass::uniform_set(device, multisampled ? current.multisample_shader : current.shader, uniforms);
        if (!set.is_valid()) return false;
        const int32_t samples = multisampled ? 1 << static_cast<int32_t>(buffers.get_texture_samples()) : 0;
        const std::array<int32_t, 4> push{size.x, size.y, samples, 0};
        PackedByteArray constants;
        constants.resize(sizeof(push));
        std::memcpy(constants.ptrw(), push.data(), sizeof(push));
        const int64_t list = device.compute_list_begin();
        device.compute_list_bind_compute_pipeline(list, multisampled ? current.multisample_pipeline : current.pipeline);
        device.compute_list_bind_uniform_set(list, set, 0);
        device.compute_list_set_push_constant(list, constants, static_cast<uint32_t>(constants.size()));
        device.compute_list_dispatch(list, static_cast<uint32_t>((size.x + 7) / 8),
                                     static_cast<uint32_t>((size.y + 7) / 8), 1);
        device.compute_list_end();
    }
    return true;
}

// The compositor callback, on the render thread after the transparent pass.
// Forward+ has already resolved MSAA into the internal colour texture (the
// effect also asks for it), which is the one the tonemapper reads. Without
// MSAA the pass decodes that texture in place; with MSAA it overwrites it with
// the clamped samples' average, decoded.
inline void render(const int32_t, godot::RenderData* data) {
    using namespace godot;
    picture_pass::decoded().begin();
    RenderingDevice* device = RenderingServer::get_singleton()->get_rendering_device();
    if (!device || !data) return;
    const Ref<RenderSceneBuffers> generic = data->get_render_scene_buffers();
    auto* buffers = Object::cast_to<RenderSceneBuffersRD>(generic.ptr());
    if (!buffers) return;
    const Vector2i size = buffers->get_internal_size();
    if (size.x <= 0 || size.y <= 0) return;
    Pipeline& current = pipeline();
    const RID target = buffers->get_render_target();
    const bool done = decode(*device, *buffers, current, size);
    // Not to be kept by a view that is drawn once: a frame that may still be decoded later, and one without its sample
    // buffer, into which the engine has drawn nothing.
    const bool samples_missing = buffers->get_msaa_3d() != RenderingServer::VIEWPORT_MSAA_DISABLED
        && !buffers->get_color_layer(0, true).is_valid();
    lost_pictures().set(picture_pass::id_of(target), samples_missing || !buffers->get_color_layer(0, false).is_valid());
    undecoded_pictures().set(picture_pass::id_of(target), samples_missing || (!done && !current.build.hopeless()));
    const std::uint64_t missing_ms = picture_pass::report(current.gates, target, done, "eawr stored-value output");
    if (done) {
        picture_pass::decoded().done(picture_pass::id_of(target));
        return;
    }
    if (!keep_dark(missing_ms, current.build.hopeless())) return;
    bool dark = true;
    for (uint32_t view = 0; view < buffers->get_view_count(); ++view) {
        const RID color = buffers->get_color_layer(view, false);
        // Without a buffer the engine has drawn nothing that could be too bright.
        if (color.is_valid() && !picture_pass::darken(*device, color)) dark = false;
    }
    static_cast<void>(picture_pass::report(current.dark_gates, target, dark, "eawr dark picture"));
}

// Frees the pipelines on the render thread; a later frame rebuilds them.
inline void free_pipeline() {
    using namespace godot;
    Pipeline& current = pipeline();
    RenderingServer* rendering = RenderingServer::get_singleton();
    RenderingDevice* device = rendering ? rendering->get_rendering_device() : nullptr;
    // Freeing a shader also frees its pipeline and cached uniform sets.
    if (device) {
        for (const RID& owned : {current.shader, current.multisample_shader, current.sampler}) {
            if (owned.is_valid()) device->free_rid(owned);
        }
    }
    current = {};
    undecoded_pictures().clear();
    lost_pictures().clear();
}

// Live compositors, main thread only: the last release frees the pipeline.
inline int& users() {
    static int value{};
    return value;
}

} // namespace detail

struct Compositor final {
    godot::RID compositor;
    godot::RID effect;
    // Scene bloom (scene_bloom.hpp) after the decode, off until configured.
    godot::RID bloom;
};

// The compositor carrying the decode and the scene bloom, or empty RIDs when
// the backend is not a RenderingDevice one.
[[nodiscard]] inline Compositor create(godot::RenderingServer& rendering) {
    using namespace godot;
    if (!active()) return {};
    Compositor result;
    result.effect = rendering.compositor_effect_create();
    rendering.compositor_effect_set_callback(result.effect,
        RenderingServer::COMPOSITOR_EFFECT_CALLBACK_TYPE_POST_TRANSPARENT, callable_mp_static(&detail::render));
    rendering.compositor_effect_set_flag(result.effect, RenderingServer::COMPOSITOR_EFFECT_FLAG_ACCESS_RESOLVED_COLOR, true);
    rendering.compositor_effect_set_enabled(result.effect, true);
    result.bloom = scene_bloom::create_effect(rendering);
    result.compositor = rendering.compositor_create();
    TypedArray<RID> effects;
    effects.push_back(result.effect);
    effects.push_back(result.bloom);
    rendering.compositor_set_compositor_effects(result.compositor, effects);
    ++detail::users();
    return result;
}

inline void release(godot::RenderingServer& rendering, Compositor& value) {
    if (!value.effect.is_valid()) return;
    if (value.compositor.is_valid()) rendering.free_rid(value.compositor);
    rendering.free_rid(value.effect);
    if (value.bloom.is_valid()) rendering.free_rid(value.bloom);
    value = {};
    if (--detail::users() == 0) {
        rendering.call_on_render_thread(callable_mp_static(&detail::free_pipeline));
        rendering.call_on_render_thread(callable_mp_static(&scene_bloom::detail::free_pipelines));
    }
}

} // namespace eawr::presentation::godot_backend::stored_output
