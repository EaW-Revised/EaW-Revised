#pragma once

#include "bindings.hpp"
#include "family.hpp"

#include <array>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Nebula.fx t0/t0_p0 on an ordinary object: a prop, a building or a unit (docs/behaviour/nebula-effect.md, NBE-01..07). The
// arithmetic is that of the space sky's nebula (environment_effect_shader); this family adds what an object has and a sky
// has not: the effect's own defaults for a value the material leaves out, and the object's own light scale. The space map's
// nebulae and the galaxy map keep their own route.
namespace eawr::presentation::godot_backend::legacy::nebula {

inline constexpr std::string_view shader_source = R"GODOT(
shader_type spatial;
render_mode unshaded, fog_disabled, blend_add, depth_draw_never, depth_test_default, cull_disabled;

uniform sampler2D BaseTexture : filter_linear_mipmap, repeat_enable;
uniform vec2 eawr_uv_scroll_rate = vec2(0.0);
uniform float eawr_distortion_scale = 25.0;
uniform float eawr_wave_place = 0.002;
uniform float eawr_wave_time = 0.05;
uniform float eawr_effect_time = 0.0;
uniform vec4 eawr_light_scale = vec4(1.0);
instance uniform vec3 eawr_unit_light_scale = vec3(1.0);
varying vec3 eawr_tint;
varying vec2 eawr_sample_uv;

vec3 eawr_stored_albedo(vec3 stored_rgb) {
    return stored_rgb;
}

void vertex() {
    // NBE-03: the phase is the place on the map, in source axes; the offset is along the object's own axes.
    vec3 world_render = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
    vec3 world = vec3(world_render.x, -world_render.z, world_render.y);
    vec3 wave = sin(6.28 * fract(eawr_wave_place * world + vec3(eawr_wave_time * eawr_effect_time)));
    // NBE-04: squared three times, as the effect does; a power function has no defined result for a normal that faces away.
    float toward = normalize((VIEW_MATRIX * MODEL_MATRIX * vec4(NORMAL, 0.0)).xyz).z;
    float toward_2 = toward * toward;
    float toward_4 = toward_2 * toward_2;
    float facing = 2.0 * toward_4 * toward_4 + 0.1;
    VERTEX += eawr_distortion_scale * vec3(wave.x, wave.z, -wave.y);
    eawr_sample_uv = UV + 3.0 * eawr_effect_time * eawr_uv_scroll_rate;
    eawr_tint = clamp(COLOR.rgb * eawr_light_scale.rgb * eawr_light_scale.a * eawr_unit_light_scale * facing, 0.0, 1.0);
}

void fragment() {
    vec3 stored_rgb = texture(BaseTexture, eawr_sample_uv).rgb * eawr_tint;
    ALBEDO = eawr_stored_albedo(stored_rgb);
}
)GODOT";

// NBE-02: the values the effect declares.
inline constexpr float default_distortion_scale = 25.0F;
inline constexpr float default_wave_place = 0.002F;
inline constexpr float default_wave_time = 0.05F;

[[nodiscard]] inline std::string_view shader(const RenderPass pass) noexcept {
    return pass == RenderPass::transparent ? shader_source : std::string_view{};
}

[[nodiscard]] inline std::optional<std::string> binding_problem(const MaterialDescription& material) {
    if (auto problem = bindings::vector_problem(material, "UVScrollRate")) return problem;
    for (const std::string_view name : {"DistortionScale", "SFreq", "TFreq", "eawr_effect_time"}) {
        if (auto problem = bindings::scalar_problem(material, name)) return problem;
    }
    return std::nullopt;
}

[[nodiscard]] inline std::vector<Uniform> uniforms(const MaterialDescription& material) {
    const auto rate = bindings::vector_or(material, "UVScrollRate", {0.0F, 0.0F, 0.0F, 0.0F});
    return {{"eawr_uv_scroll_rate", std::array<float, 2>{rate[0], rate[1]}},
        {"eawr_distortion_scale", bindings::scalar_or(material, "DistortionScale", default_distortion_scale)},
        {"eawr_wave_place", bindings::scalar_or(material, "SFreq", default_wave_place)},
        {"eawr_wave_time", bindings::scalar_or(material, "TFreq", default_wave_time)},
        {"eawr_effect_time", bindings::scalar_or(material, "eawr_effect_time", 0.0F)}};
}

// The surface moves when its texture scrolls or its wave both has a size and runs with time.
[[nodiscard]] inline bool reads_effect_time(const MaterialDescription& material) noexcept {
    const auto rate = bindings::vector_or(material, "UVScrollRate", {0.0F, 0.0F, 0.0F, 0.0F});
    return rate[0] != 0.0F || rate[1] != 0.0F
        || (bindings::scalar_or(material, "DistortionScale", default_distortion_scale) != 0.0F
            && bindings::scalar_or(material, "TFreq", default_wave_time) != 0.0F);
}

// Engine-free references. `toward` is the third component of the unit normal in view space.
[[nodiscard]] constexpr std::array<float, 3> reference_tint(const std::array<float, 3>& colour,
    const std::array<float, 4>& light_scale, const float toward) noexcept {
    const float power_2 = toward * toward;
    const float power_4 = power_2 * power_2;
    const float facing = 2.0F * power_4 * power_4 + 0.1F;
    std::array<float, 3> result{};
    for (std::size_t channel = 0; channel < result.size(); ++channel) {
        result[channel] = bindings::saturate(colour[channel] * light_scale[channel] * light_scale[3] * facing);
    }
    return result;
}

// The offset of a vertex along one axis, from its place on the map along that axis.
[[nodiscard]] inline float reference_wave(const float place, const float distortion_scale, const float wave_place,
    const float wave_time, const float time) noexcept {
    const float phase = wave_place * place + wave_time * time;
    return distortion_scale * std::sin(6.28F * (phase - std::floor(phase)));
}

inline constexpr Family family{
    .program = "Nebula.fx",
    .technique = "t0",
    .pass_name = "t0_p0",
    .opaque = false,
    .transparent = true,
    .receives_shadows = false,
    .shader = &shader,
    .binding_problem = &binding_problem,
    .uniforms = &uniforms,
};

} // namespace eawr::presentation::godot_backend::legacy::nebula
