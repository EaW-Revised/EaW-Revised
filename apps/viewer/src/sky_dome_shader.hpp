#pragma once

#include "eawr/presentation/godot/renderer.hpp"
#include "eawr/presentation/space/environment_scene.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace eawr::presentation::godot_backend {

// Skydome.fx as the plain BaseTexture, drawn unlit from inside the dome: a space sky object that names no CloudTexture, and every
// star sphere of the galaxy map. Same stored-value policy as the MeshAdditive adapter.
inline constexpr std::string_view skydome_sky_shader = R"GODOT(
shader_type spatial;
render_mode unshaded, fog_disabled, cull_disabled, depth_draw_never;
uniform sampler2D eawr_diffuse : filter_linear_mipmap, repeat_enable;

// ALBEDO under the stored-value output (docs/rendering.md, colour policy);
// the Compatibility fallback compiles compatibility_albedo_writer instead.
vec3 eawr_stored_albedo(vec3 stored_rgb) {
    return stored_rgb;
}

void fragment() {
    ALBEDO = eawr_stored_albedo(texture(eawr_diffuse, UV).rgb);
}
)GODOT";

// Skydome.fx sph_t2 with its cloud layer (docs/behaviour/skydome-effect.md, SKD-01..06; the engine-free reference is
// space::skydome_irradiance, skydome_vertex and skydome_fragment). The renderer sets the irradiance and the light direction on
// every material once the scene has a light. Without one (an unlit preview) the direction stays zero and the two layers are drawn as stored.
inline constexpr std::string_view skydome_cloud_shader = R"GODOT(
shader_type spatial;
render_mode unshaded, fog_disabled, cull_disabled, depth_draw_never;
uniform sampler2D eawr_diffuse : filter_linear_mipmap, repeat_enable;
uniform sampler2D CloudTexture : filter_linear_mipmap, repeat_enable;
uniform vec4 Emissive = vec4(0.0);
uniform float CloudScale = 0.0025;
uniform float CloudScrollRate = 0.0025;
uniform float eawr_effect_time = 0.0;
uniform mat4 eawr_sph_r;
uniform mat4 eawr_sph_g;
uniform mat4 eawr_sph_b;
uniform mat4 eawr_sph_fill_r;
uniform mat4 eawr_sph_fill_g;
uniform mat4 eawr_sph_fill_b;
uniform vec3 eawr_light_ambient = vec3(0.0);
uniform vec3 eawr_light_direction = vec3(0.0);
varying vec3 eawr_tint;
varying float eawr_cloud_weight;
varying vec2 eawr_cloud_uv;

vec3 eawr_stored_albedo(vec3 stored_rgb) {
    return stored_rgb;
}

void vertex() {
    vec4 facing = vec4(-normalize(mat3(MODEL_MATRIX) * NORMAL), 1.0);
    // SKD-02: sun and ambient only. The fill matrices hold ambient and lights 1 and 2, so the difference is the sun.
    vec3 irradiance = eawr_light_ambient + vec3(
        dot(facing, eawr_sph_r * facing) - dot(facing, eawr_sph_fill_r * facing),
        dot(facing, eawr_sph_g * facing) - dot(facing, eawr_sph_fill_g * facing),
        dot(facing, eawr_sph_b * facing) - dot(facing, eawr_sph_fill_b * facing));
    eawr_tint = dot(eawr_light_direction, eawr_light_direction) > 0.0
        ? clamp(irradiance * COLOR.rgb + Emissive.rgb, 0.0, 1.0) : vec3(0.5);
    eawr_cloud_weight = COLOR.a;
    eawr_cloud_uv = vec2(UV.x + eawr_effect_time * CloudScrollRate, UV.y) * CloudScale;
}

void fragment() {
    vec4 cloud = texture(CloudTexture, eawr_cloud_uv);
    vec3 layers = mix(texture(eawr_diffuse, UV).rgb, cloud.rgb, cloud.a * eawr_cloud_weight);
    ALBEDO = eawr_stored_albedo(clamp(2.0 * layers * eawr_tint, 0.0, 1.0));
}
)GODOT";

// The program and bindings of one Skydome.fx surface of the space sky. With a cloud layer
// the caller also uploads the texture of the "CloudTexture" binding, one transparent texel when the named file is missing.
inline void bind_skydome(MaterialDescription& material, const space::SceneSurface& surface) {
    material.program = std::string(surface.skydome ? skydome_cloud_shader : skydome_sky_shader);
    material.bindings.push_back({"eawr_diffuse", std::string{"asset"}});
    if (!surface.skydome) return;
    const space::SkydomeMaterial& values = *surface.skydome;
    material.bindings.push_back({"CloudTexture", std::string{"asset"}});
    material.bindings.push_back({"Emissive", assets::Vec4f{values.emissive.x, values.emissive.y, values.emissive.z, 0.0F}});
    material.bindings.push_back({"CloudScale", values.cloud_scale});
    material.bindings.push_back({"CloudScrollRate", values.cloud_scroll_rate});
    material.bindings.push_back({"eawr_effect_time", 0.0F});
}

[[nodiscard]] inline bool is_skydome_cloud(const space::SceneSurface& surface, const std::string_view binding) noexcept {
    return surface.skydome.has_value() && binding == "CloudTexture";
}

} // namespace eawr::presentation::godot_backend
