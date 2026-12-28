#pragma once

#include "bindings.hpp"
#include "family.hpp"
#include "sky_cube.hpp"

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// MeshAdditiveReflection.fx sph_t2/sph_t2_p0 (#8037; CEM-29), the glass of a cloud city refinery. Read from the compiled
// effect of the installed game (vs_1_1, ps_1_1) and described in our own words: the scene's sky cube along the mirrored
// view vector R = 2 (V.N) N - V, V the unit vector from the surface to the eye and N the unit world normal, times the
// vertex colour times Color, added to what is behind it. Declared states: blending ONE/ONE, ZWriteEnable FALSE,
// ZFunc LESSEQUAL. The pass samples no material texture and reads no light and no light scale.
//
// Without a sky cube (every space scene, as in the original; sky_cube.hpp) the cube is black and the surface adds nothing.
// Colour policy: stored values, as the other additive families.
namespace eawr::presentation::godot_backend::legacy::mesh_additive_reflection {

inline constexpr std::string_view shader_template = R"GODOT(
shader_type spatial;
render_mode unshaded, fog_disabled, blend_add, depth_draw_never, depth_test_default, cull_back;

// Declared only as the renderer's legacy compile probe: the pass samples no material texture.
uniform sampler2D BaseTexture : filter_nearest, repeat_disable;
uniform sampler2D eawr_sky_cube : filter_linear, repeat_disable;
uniform vec3 eawr_color = vec3(0.5);
varying vec3 eawr_tint;
varying vec3 eawr_reflection;

vec3 eawr_stored_albedo(vec3 stored_rgb) {
    return stored_rgb;
}
@SKY_CUBE_UV@
void vertex() {
    vec3 position_world = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
    vec3 normal_world = normalize(mat3(MODEL_MATRIX) * NORMAL);
    vec3 toward_eye = normalize(CAMERA_POSITION_WORLD - position_world);
    eawr_reflection = normalize(2.0 * dot(toward_eye, normal_world) * normal_world - toward_eye);
    eawr_tint = clamp(COLOR.rgb * eawr_color, 0.0, 1.0);
}

void fragment() {
    vec3 stored_rgb = texture(eawr_sky_cube, eawr_sky_cube_uv(eawr_reflection)).rgb * eawr_tint;
    ALBEDO = eawr_stored_albedo(stored_rgb);
}
)GODOT";

[[nodiscard]] inline std::string_view shader(const RenderPass pass) noexcept {
    static const std::string source = [] {
        constexpr std::string_view marker = "@SKY_CUBE_UV@";
        std::string text(shader_template);
        return text.replace(text.find(marker), marker.size(), sky_cube::glsl_lookup);
    }();
    return pass == RenderPass::transparent ? std::string_view(source) : std::string_view{};
}

[[nodiscard]] inline std::optional<std::string> binding_problem(const MaterialDescription& material) {
    return bindings::vector_problem(material, "Color");
}

[[nodiscard]] inline std::vector<Uniform> uniforms(const MaterialDescription& material) {
    const auto color = bindings::vector_or(material, "Color", {0.5F, 0.5F, 0.5F, 0.0F});
    return {{"eawr_color", std::array<float, 3>{color[0], color[1], color[2]}}};
}

// Engine-free reference: what one draw adds to the framebuffer for the sky cube texel the reflection vector hits.
[[nodiscard]] constexpr std::array<float, 3> reference_added(const std::array<float, 3>& sky,
    const std::array<float, 3>& vertex_colour, const std::array<float, 3>& color) noexcept {
    std::array<float, 3> result{};
    for (std::size_t channel = 0; channel < 3; ++channel)
        result[channel] = sky[channel] * bindings::saturate(vertex_colour[channel] * color[channel]);
    return result;
}

inline constexpr Family family{
    .program = "MeshAdditiveReflection.fx",
    .technique = "sph_t2",
    .pass_name = "sph_t2_p0",
    .opaque = false,
    .transparent = true,
    .receives_shadows = false,
    .reads_sky_cube = true,
    .shader = &shader,
    .binding_problem = &binding_problem,
    .uniforms = &uniforms,
};

} // namespace eawr::presentation::godot_backend::legacy::mesh_additive_reflection
