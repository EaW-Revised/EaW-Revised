#pragma once

#include <optional>
#include <string>
#include <string_view>

// The one place where shader text reads the map cloud layer (docs/behaviour/map-cloud-layer.md): a step on an adapter's Godot
// source. A legacy adapter and the water take it only when the scene has a cloud layer and the mounted effect file reads it,
// so every other source stays byte-identical. The terrain shader always carries it behind a material switch that is off by
// default. The texture and the two coordinate rows are shared (global) shader values.
namespace eawr::presentation::godot_backend::cloud_layer_source {

inline constexpr std::string_view texture_name = "eawr_cloud_texture";
inline constexpr std::string_view u_name = "eawr_cloud_u";
inline constexpr std::string_view v_name = "eawr_cloud_v";
// The material switch of a source made with `switched`: 1 draws the clouds, 0 (the default) multiplies by exactly 1.
inline constexpr std::string_view switch_name = "eawr_cloud_layer";

enum class Terms {
    none,
    lit_colour,  // MCL-03: everything written to ALBEDO, highlight included
    base_colour, // MCL-08: the lit base texture only; the highlight is added undarkened
    own,         // the source calls eawr_cloud_shadow() itself; it only gets the function and its inputs
};

inline constexpr std::string_view declarations = R"GODOT(
global uniform sampler2D eawr_cloud_texture : hint_default_white, filter_linear_mipmap, repeat_enable;
global uniform vec4 eawr_cloud_u;
global uniform vec4 eawr_cloud_v;
varying vec3 eawr_cloud_position;
)GODOT";
inline constexpr std::string_view switch_declaration = "uniform float eawr_cloud_layer = 0.0;\n";
inline constexpr std::string_view shadow_open = "vec3 eawr_cloud_shadow() {\n";
inline constexpr std::string_view switch_line = "    if (eawr_cloud_layer < 0.5) return vec3(1.0);\n";
inline constexpr std::string_view shadow_body = R"GODOT(    vec4 source_position = vec4(eawr_cloud_position, 1.0);
    return texture(eawr_cloud_texture,
        vec2(dot(eawr_cloud_u, source_position), dot(eawr_cloud_v, source_position))).rgb;
}
)GODOT";
// Render (x, y, z) -> source (x, -z, y).
inline constexpr std::string_view vertex_lines =
    "    vec3 eawr_cloud_world = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;\n"
    "    eawr_cloud_position = vec3(eawr_cloud_world.x, -eawr_cloud_world.z, eawr_cloud_world.y);\n";

// The source with the multiply, or nullopt when it is not a spatial shader with one fragment() and the statement `terms`
// acts on, or already reads the clouds.
[[nodiscard]] inline std::optional<std::string> clouded(
    const std::string_view source, const Terms terms, const bool switched = false) {
    constexpr std::string_view spatial = "shader_type spatial;", vertex_open = "void vertex() {\n",
                               fragment_open = "void fragment() {", stored = "    vec3 stored_rgb = ",
                               albedo = "    ALBEDO = ";
    const std::size_t header = source.find(spatial);
    const std::size_t fragment = source.find(fragment_open);
    if (terms == Terms::none || header == std::string_view::npos || fragment == std::string_view::npos
        || source.find(u_name) != std::string_view::npos || source.find("skip_vertex_transform") != std::string_view::npos) {
        return std::nullopt;
    }
    if (terms == Terms::own && source.find("eawr_cloud_shadow()") == std::string_view::npos) return std::nullopt;
    std::size_t at = source.find(terms == Terms::base_colour ? stored : albedo, fragment);
    if (at == std::string_view::npos) return std::nullopt;
    if (terms == Terms::lit_colour) at = source.find(';', at);
    if (at == std::string_view::npos) return std::nullopt;
    std::string result(source);
    // Last offset first, so the earlier ones stay valid.
    if (terms != Terms::own)
        result.insert(at, terms == Terms::base_colour ? "    base.rgb *= eawr_cloud_shadow();\n" : " * eawr_cloud_shadow()");
    const std::size_t vertex = source.find(vertex_open);
    if (vertex != std::string_view::npos && vertex < fragment) {
        result.insert(vertex + vertex_open.size(), vertex_lines);
    } else {
        result.insert(fragment, std::string(vertex_open) + std::string(vertex_lines) + "}\n");
    }
    std::string head(declarations);
    if (switched) head += switch_declaration;
    head += shadow_open;
    if (switched) head += switch_line;
    head += shadow_body;
    result.insert(header + spatial.size(), head);
    return result;
}

} // namespace eawr::presentation::godot_backend::cloud_layer_source
