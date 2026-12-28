#pragma once

#include "bindings.hpp"
#include "family.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// alDefault.fx when a mod ships it (CEM-30). The original game has no such file: there the name is a missing effect and
// draws the green placeholder (ALDEFAULT-01), which the scene selects before it looks at this table. A total-conversion
// mod ships the effect as source only; it was read locally (owner decision, #3834) and is described here in our own
// words, nothing is copied. The technique and pass names below are labels of this project.
//
// The translator cannot draw it: its pixel stage asks for ps_1_1 from source, which the pinned compiler refuses
// (SSC-05 in docs/behaviour/shader-source-compilation.md).
//
// Vertex stage (vs_1_1), all lighting per vertex, N the world normal and L the direction toward light 0:
//   diffuse  = m_materialDiffuse.rgb x (scene ambient + light-0 diffuse x max(0, N.L))
//   specular = m_materialSpecular.rgb x light-0 specular x max(0, R.V)^m_shininess, R = L mirrored about N, V toward the eye
// Both are colour outputs and so clamped to [0, 1]. The effect works in view space; the dot products are the same in
// world space. It reads no fill lights, no object light scale, no team colour, no clock and writes no fog factor.
// Pixel stage (ps_1_1): RGB = texel.rgb x diffuse + texel.a x specular, clamped by the target. The texture's alpha is a
// gloss mask. States: depth write on, no blending, so the diffuse alpha is unused.
// Stored values throughout (docs/rendering.md), as the original stage computes them.
namespace eawr::presentation::godot_backend::legacy::al_default {

inline constexpr std::string_view shader_source = R"GODOT(
shader_type spatial;
render_mode unshaded, fog_disabled, depth_draw_always, depth_test_default, cull_back;

// Declared for the renderer's legacy compile probe; the effect samples only its own texture parameter.
uniform sampler2D BaseTexture : filter_linear_mipmap, repeat_enable;
uniform sampler2D m_diffuseTexture : filter_linear_mipmap_anisotropic, repeat_enable;
uniform vec3 eawr_diffuse = vec3(0.8);
uniform vec3 eawr_specular = vec3(1.0);
uniform float eawr_shininess = 32.0;
uniform vec3 eawr_light_ambient = vec3(0.2);
uniform vec3 eawr_light_diffuse = vec3(2.0, 1.88, 1.72);
uniform vec3 eawr_light_specular = vec3(2.0, 1.88, 1.72);
uniform vec3 eawr_light_direction = vec3(0.0, 1.0, 0.0);
varying vec3 eawr_vertex_diffuse;
varying vec3 eawr_vertex_specular;

vec3 eawr_stored_albedo(vec3 stored_rgb) {
    return stored_rgb;
}

void vertex() {
    vec3 position_world = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
    vec3 normal_world = normalize(mat3(MODEL_MATRIX) * NORMAL);
    float n_dot_l = dot(normal_world, eawr_light_direction);
    vec3 mirrored = normalize(2.0 * n_dot_l * normal_world - eawr_light_direction);
    float r_dot_v = max(dot(mirrored, normalize(CAMERA_POSITION_WORLD - position_world)), 0.0);
    eawr_vertex_diffuse = clamp(
        eawr_diffuse * (eawr_light_ambient + eawr_light_diffuse * max(n_dot_l, 0.0)), 0.0, 1.0);
    eawr_vertex_specular = clamp(
        eawr_specular * eawr_light_specular * pow(r_dot_v, eawr_shininess), 0.0, 1.0);
}

void fragment() {
    vec4 texel = texture(m_diffuseTexture, UV);
    vec3 stored_rgb = clamp(texel.rgb * eawr_vertex_diffuse + texel.a * eawr_vertex_specular, 0.0, 1.0);
    ALBEDO = eawr_stored_albedo(stored_rgb);
}
)GODOT";

inline constexpr std::array<float, 4> default_diffuse{0.8F, 0.8F, 0.8F, 1.0F};
inline constexpr std::array<float, 4> default_specular{1.0F, 1.0F, 1.0F, 1.0F};
inline constexpr float default_shininess = 32.0F;

// The models that use the effect leave its texture unset; the ps_1_1 stage then reads (1, 1, 1, 1) (UMT-03).
inline constexpr TextureBinding sampled_textures[]{
    {"m_diffuseTexture", TexturePlaceholder::black, UnboundSampler::white}};

[[nodiscard]] inline std::string_view shader(const RenderPass pass) noexcept {
    return pass == RenderPass::opaque ? shader_source : std::string_view{};
}

[[nodiscard]] inline std::optional<std::string> binding_problem(const MaterialDescription& material) {
    for (const std::string_view name : {std::string_view("m_materialDiffuse"), std::string_view("m_materialSpecular")}) {
        if (auto problem = bindings::vector_problem(material, name)) return problem;
    }
    if (auto problem = bindings::scalar_problem(material, "m_shininess")) return problem;
    return sampler_problem(material, sampled_textures[0]);
}

[[nodiscard]] inline std::vector<Uniform> uniforms(const MaterialDescription& material) {
    const auto rgb = [&material](const std::string_view name, const std::array<float, 4>& fallback) {
        const auto value = bindings::vector_or(material, name, fallback);
        return std::array<float, 3>{value[0], value[1], value[2]};
    };
    return {
        {"eawr_diffuse", rgb("m_materialDiffuse", default_diffuse)},
        {"eawr_specular", rgb("m_materialSpecular", default_specular)},
        {"eawr_shininess", bindings::scalar_or(material, "m_shininess", default_shininess)},
    };
}

// Engine-free reference for the whole effect at one vertex, on stored values.
struct Inputs final {
    std::array<float, 4> texel{1.0F, 1.0F, 1.0F, 1.0F};
    std::array<float, 3> diffuse{0.8F, 0.8F, 0.8F};
    std::array<float, 3> specular{1.0F, 1.0F, 1.0F};
    float shininess{default_shininess};
    std::array<float, 3> ambient{};
    std::array<float, 3> light_diffuse{};
    std::array<float, 3> light_specular{};
    float n_dot_l{};
    float r_dot_v{};
};

[[nodiscard]] inline std::array<float, 3> reference_pixel(const Inputs& in) noexcept {
    const float lit = in.n_dot_l > 0.0F ? in.n_dot_l : 0.0F;
    const float highlight = std::pow(in.r_dot_v > 0.0F ? in.r_dot_v : 0.0F, in.shininess);
    std::array<float, 3> result{};
    for (std::size_t channel = 0; channel < 3; ++channel) {
        const float diffuse = bindings::saturate(
            in.diffuse[channel] * (in.ambient[channel] + in.light_diffuse[channel] * lit));
        const float specular = bindings::saturate(in.specular[channel] * in.light_specular[channel] * highlight);
        result[channel] = bindings::saturate(in.texel[channel] * diffuse + in.texel[3] * specular);
    }
    return result;
}

inline constexpr Family family{
    .program = "alDefault.fx",
    .technique = "vertex_lit",
    .pass_name = "vertex_lit_p0",
    .opaque = true,
    .transparent = false,
    .receives_shadows = true,
    .binding_textures = sampled_textures,
    .shader = &shader,
    .binding_problem = &binding_problem,
    .uniforms = &uniforms,
};

} // namespace eawr::presentation::godot_backend::legacy::al_default
