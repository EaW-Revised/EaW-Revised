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
vec3 eawr_fog_attenuation() {
    vec2 source = vec2(eawr_fog_world_position.x, -eawr_fog_world_position.z);
    vec2 uv = (source - eawr_fog_origin) / eawr_fog_extent;
    if (!eawr_fog_bound || uv.x < 0.0 || uv.y < 0.0 || uv.x >= 1.0 || uv.y >= 1.0) return vec3(0.0);
    vec2 d = vec2(0.5) / eawr_fog_size;
    float sight = 0.25 * (texture(eawr_fog_texture, uv - d).r
                        + texture(eawr_fog_texture, uv + d).r
                        + texture(eawr_fog_texture, uv + vec2(d.x, -d.y)).r
                        + texture(eawr_fog_texture, uv + vec2(-d.x, d.y)).r);
    return mix(eawr_land_fog_rgb, vec3(1.0), sight);
}
)GODOT";

} // namespace eawr::presentation::godot_backend
