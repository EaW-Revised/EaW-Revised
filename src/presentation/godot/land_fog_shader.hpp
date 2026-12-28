#pragma once

#include <string_view>

namespace eawr::presentation::godot_backend {

// LC-87. Terrain, water and scenery use the same stored-RGB multiplier.
// Four bilinear taps give FW-12's [1 2 1] weights per axis at cell centres
// and vary continuously between them. The observer bytes stay raw.
inline constexpr std::string_view land_fog_declarations = R"GODOT(
uniform sampler2D eawr_fog_texture : filter_linear, repeat_disable;
uniform vec3 eawr_land_fog_rgb;
uniform vec2 eawr_fog_origin = vec2(0.0);
uniform vec2 eawr_fog_extent = vec2(1.0);
uniform vec2 eawr_fog_size = vec2(1.0);
uniform bool eawr_fog_bound = false;
varying vec3 eawr_fog_world_position;
vec3 eawr_fog_at_uv(vec2 uv) {
    if (!eawr_fog_bound || uv.x < 0.0 || uv.y < 0.0 || uv.x >= 1.0 || uv.y >= 1.0) return vec3(0.0);
    vec2 d = vec2(0.5) / eawr_fog_size;
    float sight = 0.25 * (texture(eawr_fog_texture, uv - d).r
                        + texture(eawr_fog_texture, uv + d).r
                        + texture(eawr_fog_texture, uv + vec2(d.x, -d.y)).r
                        + texture(eawr_fog_texture, uv + vec2(-d.x, d.y)).r);
    return mix(eawr_land_fog_rgb, vec3(1.0), sight);
}
vec2 eawr_fog_uv() {
    vec2 source = vec2(eawr_fog_world_position.x, -eawr_fog_world_position.z);
    return (source - eawr_fog_origin) / eawr_fog_extent;
}
vec3 eawr_fog_attenuation() {
    return eawr_fog_at_uv(eawr_fog_uv());
}
)GODOT";

// SAC-28. A translated material is prewarmed once, before the scene declares
// its consumers. Only scenery gets the soft edge above. A hiding object's
// exact cell is read without filtering, even though the sampler is linear.
inline constexpr std::string_view translated_fog_declarations = R"GODOT(
uniform int eawr_fog_of_war = 0;
uniform bool eawr_fog_at_place = false;
vec4 eawr_sample_fog(vec2 uv) {
    if (eawr_fog_of_war == 0) return vec4(1.0);
    if (eawr_fog_of_war == 2) return vec4(eawr_fog_at_uv(uv), 1.0);
    if (!eawr_fog_bound || uv.x < 0.0 || uv.y < 0.0 || uv.x >= 1.0 || uv.y >= 1.0) return vec4(0.0, 0.0, 0.0, 1.0);
    vec2 cell = min(floor(uv * eawr_fog_size), eawr_fog_size - vec2(1.0));
    return vec4(vec3(texelFetch(eawr_fog_texture, ivec2(cell), 0).r), 1.0);
}
vec3 eawr_translated_fog() {
    return eawr_sample_fog(eawr_fog_uv()).rgb;
}
)GODOT";

} // namespace eawr::presentation::godot_backend
