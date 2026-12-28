#pragma once

#include "bindings.hpp"
#include "bump_colorize.hpp"
#include "dx8_mesh.hpp"
#include "family.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// TerrainMeshBump.fx sph_t2 and TerrainMeshGloss.fx sph_t1: the rocks, mountains and paving that stand on a land map as
// models but are shaded like its ground. Written from docs/behaviour/terrain-mesh-effects.md (TME-01..TME-06).
//
// Colour policy (docs/rendering.md): stored-value arithmetic and output, as the other programmable hull adapters. The
// fog-of-war multiply (TME-05) is the renderer's derived land stage; the cloud multiply (TME-06) is its cloud layer step.
namespace eawr::presentation::godot_backend::legacy::terrain_mesh {

inline constexpr std::string_view bump_source = R"GODOT(
shader_type spatial;
render_mode unshaded, fog_disabled, depth_draw_always, depth_test_default, cull_back;

uniform sampler2D BaseTexture : filter_linear_mipmap, repeat_enable;
uniform sampler2D NormalTexture : filter_linear_mipmap, repeat_enable;
uniform vec3 eawr_emissive = vec3(0.0);
uniform vec3 eawr_diffuse = vec3(1.0);
uniform vec3 eawr_specular = vec3(1.0);
uniform mat4 eawr_sph_fill_r;
uniform mat4 eawr_sph_fill_g;
uniform mat4 eawr_sph_fill_b;
uniform vec3 eawr_light_direction = vec3(0.0, 1.0, 0.0);
uniform vec3 eawr_light_diffuse = vec3(2.0, 1.88, 1.72);
uniform vec3 eawr_light_specular = vec3(2.0, 1.88, 1.72);
varying vec3 eawr_vertex_diffuse;
varying vec3 eawr_tangent_light;
varying vec3 eawr_tangent_half;

vec3 eawr_stored_albedo(vec3 stored_rgb) {
    return stored_rgb;
}

void vertex() {
    mat3 model_basis = mat3(MODEL_MATRIX);
    vec3 position_world = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
    vec3 normal_model = normalize(NORMAL);
    vec3 tangent_model = normalize(TANGENT);
    vec3 binormal_model = CUSTOM0.x * tangent_model + CUSTOM0.y * normal_model
        + CUSTOM0.z * cross(normal_model, tangent_model);
    vec3 frame_tangent = model_basis * tangent_model;
    vec3 frame_binormal = model_basis * binormal_model;
    vec3 frame_normal = model_basis * normal_model;
    vec3 half_vector = normalize(normalize(CAMERA_POSITION_WORLD - position_world) + eawr_light_direction);
    eawr_tangent_light = normalize(vec3(dot(eawr_light_direction, frame_tangent),
        dot(eawr_light_direction, frame_binormal), dot(eawr_light_direction, frame_normal)));
    eawr_tangent_half = normalize(vec3(dot(half_vector, frame_tangent),
        dot(half_vector, frame_binormal), dot(half_vector, frame_normal)));
    vec4 normal_h = vec4(normalize(frame_normal), 1.0);
    vec3 fill = vec3(
        dot(normal_h, eawr_sph_fill_r * normal_h),
        dot(normal_h, eawr_sph_fill_g * normal_h),
        dot(normal_h, eawr_sph_fill_b * normal_h));
    eawr_vertex_diffuse = clamp(eawr_diffuse * fill + eawr_emissive, 0.0, 1.0);
}

void fragment() {
    vec4 base = texture(BaseTexture, UV);
    vec3 normal_vector = 2.0 * (texture(NormalTexture, UV).rgb - 0.5);
    float facing = dot(normal_vector, eawr_tangent_light);
    // TME-03: a texel turned away from the sun takes a quarter of its mirrored light, so a dark side keeps its relief.
    float sun = facing >= 0.0 ? facing : -0.25 * facing;
    float highlight = pow(clamp(dot(normal_vector, eawr_tangent_half), 0.0, 1.0), 16.0);
    vec3 stored_rgb = 2.0 * base.rgb * (sun * eawr_diffuse * eawr_light_diffuse + eawr_vertex_diffuse)
        + 2.0 * base.a * highlight * eawr_light_specular * eawr_specular;
    ALBEDO = eawr_stored_albedo(stored_rgb);
}
)GODOT";

[[nodiscard]] inline std::string_view bump_shader(const RenderPass pass) noexcept {
    return pass == RenderPass::opaque ? bump_source : std::string_view{};
}

// TME-04: the BatchMeshGloss program with a doubled highlight and without the object's light scale.
inline constexpr std::string_view scaled_fill = "eawr_diffuse.rgb * irradiance * eawr_light_scale.rgb * eawr_unit_light_scale";
inline constexpr std::string_view single_highlight = "+ eawr_vertex_specular * base.a";
static_assert(dx8_mesh::declarations.find(scaled_fill) != std::string_view::npos
    && dx8_mesh::declarations.find(scaled_fill) == dx8_mesh::declarations.rfind(scaled_fill));
static_assert(dx8_mesh::batch_mesh_gloss_pixel.find(single_highlight) != std::string_view::npos
    && dx8_mesh::batch_mesh_gloss_pixel.find(single_highlight) == dx8_mesh::batch_mesh_gloss_pixel.rfind(single_highlight));

[[nodiscard]] inline std::string_view gloss_shader(const RenderPass pass) noexcept {
    if (pass != RenderPass::opaque) return {};
    static const std::string source = [] {
        std::string text(dx8_mesh::batch_mesh_gloss_shader(RenderPass::opaque));
        text.replace(text.find(single_highlight), single_highlight.size(), "+ 2.0 * eawr_vertex_specular * base.a");
        text.replace(text.find(scaled_fill), scaled_fill.size(), "eawr_diffuse.rgb * irradiance");
        return text;
    }();
    return source;
}

// An unset NormalTexture reads (0, 0, 0, 1) in this ps_2_0 stage (UnboundSampler).
inline constexpr TextureBinding sampled_textures[]{
    {"NormalTexture", TexturePlaceholder::flat_normal, UnboundSampler::black_opaque}};

[[nodiscard]] inline std::optional<std::string> bump_problem(const MaterialDescription& material) {
    return bump_colorize::normal_binding_problem(material, sampled_textures[0]);
}

// Engine-free reference of the bump pixel stage on stored values, before the cloud and fog-of-war multiplies.
struct BumpInputs final {
    std::array<float, 4> base{};
    std::array<float, 3> normal{};
    std::array<float, 3> diffuse{};
    std::array<float, 3> specular{};
    std::array<float, 3> light_diffuse{};
    std::array<float, 3> light_specular{};
    std::array<float, 3> vertex_diffuse{};
    std::array<float, 3> tangent_light{};
    std::array<float, 3> tangent_half{};
};

[[nodiscard]] inline std::array<float, 3> reference_bump(const BumpInputs& in) noexcept {
    const auto dot = [&in](const std::array<float, 3>& v) {
        float sum = 0.0F;
        for (std::size_t axis = 0; axis < 3; ++axis) sum += 2.0F * (in.normal[axis] - 0.5F) * v[axis];
        return sum;
    };
    const float facing = dot(in.tangent_light);
    const float sun = facing >= 0.0F ? facing : -0.25F * facing;
    const float highlight = std::pow(bindings::saturate(dot(in.tangent_half)), 16.0F);
    std::array<float, 3> result{};
    for (std::size_t channel = 0; channel < 3; ++channel) {
        result[channel] = 2.0F * in.base[channel]
                * (sun * in.diffuse[channel] * in.light_diffuse[channel] + in.vertex_diffuse[channel])
            + 2.0F * in.base[3] * highlight * in.light_specular[channel] * in.specular[channel];
    }
    return result;
}

inline constexpr Family bump_family{
    .program = "TerrainMeshBump.fx",
    .technique = "sph_t2",
    .pass_name = "sph_t2_p0",
    .opaque = true,
    .transparent = false,
    .receives_shadows = true,
    .cloud_terms = cloud_layer_source::Terms::lit_colour,
    .binding_textures = sampled_textures,
    .authored_binormals = true,
    .shader = &bump_shader,
    .binding_problem = &bump_problem,
    .uniforms = &dx8_mesh::gloss_uniforms,
};

inline constexpr Family gloss_family{
    .program = "TerrainMeshGloss.fx",
    .technique = "sph_t1",
    .pass_name = "sph_t1_p0",
    .opaque = true,
    .transparent = false,
    .receives_shadows = true,
    .cloud_terms = cloud_layer_source::Terms::lit_colour,
    .shader = &gloss_shader,
    .binding_problem = &dx8_mesh::colour_problem,
    .uniforms = &dx8_mesh::gloss_uniforms,
};

} // namespace eawr::presentation::godot_backend::legacy::terrain_mesh
