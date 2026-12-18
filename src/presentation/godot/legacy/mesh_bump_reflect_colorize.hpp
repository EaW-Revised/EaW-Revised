#pragma once

#include "bindings.hpp"
#include "bump_colorize.hpp"
#include "family.hpp"
#include "sky_cube.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// MeshBumpReflectColorize.fx and RSkinBumpReflectColorize.fx sph_t2/sph_t2_p0 (#8037; CEM-21, CEM-22). Mod-shipped
// effects (the Remake chain ships them as compiled programs), not retail ones: following the owner's decision (#3834)
// their compiled form was read locally on a mod host (tools/shaders/d3d9_bytecode.py) to learn what they do, and the
// behaviour is described here in our own words; nothing is copied. Observed in the compiled programs (vs_1_1 and
// ps_1_1): the pass is the bump colorize lighting of bump_colorize.hpp with the specular highlight replaced by a
// reflection of the scene's sky cube.
//
// Vertex stage. D = Diffuse x SPH_LIGHT_FILL irradiance(world normal) x LIGHT_SCALE.rgb + Emissive, alpha
// LIGHT_SCALE.a, a saturated colour output. The sun's toward-light vector is projected on the authored tangent frame
// (v.T, v.B, v.N), normalized and interpolated; there is no half vector. The mesh program works in object space
// with the raw T, B, N, the skinned program in world space after the skin transform with the raw T and B and the
// normalized N, as bump_colorize does. The reflection vector is R = 2 (V.N) N - V in world space with V the unit
// vector from the surface to the eye and N the unit world normal, normalized and interpolated; it addresses the sky
// cube. Both texture coordinates are UV + UVOffset.xy.
//
// Pixel stage (ps_1_1). surface = lerp(base.rgb, Colorization.rgb x base.rgb, base.a); n = 2 (normal.rgb - 0.5), the
// interpolated light vector is not renormalized;
// RGB = 2 surface (saturate(n.L) Diffuse x light-0 diffuse + D.rgb) + normal.a x Specular x skycube(R).rgb, alpha D.a.
// Unlike the DX9 bump colorize pass the pixel sun term carries no LIGHT_SCALE factor (the compiled pixel program has
// no such constant); the vertex term does. Shininess is not read. Declared states match the other opaque hull effects
// (ZWriteEnable TRUE, AlphaBlendEnable FALSE); the adapter keeps its opaque contract and FW-19's per-instance
// geometry transparency supplies the live unit blend.
//
// Sky cube. The effect names the engine-supplied sky cube as its fourth sampler. The renderer binds the scene's sky
// cube (sky_cube.hpp: six faces in one atlas texture) as eawr_sky_cube on every material of a family with
// reads_sky_cube; a scene that renders none (every space scene, as in retail) binds a black one, so the reflection term
// adds nothing and the surface keeps the bump colorize look.
//
// MeshBumpReflectColorize1.fx sph_t2/sph_t2_p0 (legacy #10772; CEM-25) is a second mod-shipped effect, read the same
// way: the MeshBumpReflectColorize mesh program without the team colour. Its compiled pixel stage takes no Colorization
// constant and lerps BaseTexture with itself, so the surface is base.rgb whatever base.a and the unit's colour are.
//
// Colour policy (docs/rendering.md): the arithmetic runs on stored texel and constant values, as the compiled
// ps_1_1 does, and ALBEDO is the stored result; Colorization binds as a stored value like bump_colorize.
namespace eawr::presentation::godot_backend::legacy::mesh_bump_reflect_colorize {

inline constexpr std::string_view shader_head = R"GODOT(
shader_type spatial;
render_mode unshaded, fog_disabled, depth_draw_opaque, depth_test_default, cull_back;

uniform sampler2D BaseTexture : filter_linear_mipmap, repeat_enable;
uniform sampler2D NormalTexture : filter_linear_mipmap, repeat_enable;
uniform sampler2D eawr_sky_cube : filter_linear, repeat_disable;
uniform vec3 eawr_emissive = vec3(0.0);
uniform vec3 eawr_diffuse = vec3(1.0);
uniform vec3 eawr_specular = vec3(1.0);
uniform vec3 eawr_colorization = vec3(0.0, 1.0, 0.0);
// WBP-50: negative alpha preserves the uploaded material colour.
instance uniform vec4 eawr_unit_colorization = vec4(0.0, 0.0, 0.0, -1.0);
uniform vec2 eawr_uv_offset = vec2(0.0);
uniform mat4 eawr_sph_fill_r;
uniform mat4 eawr_sph_fill_g;
uniform mat4 eawr_sph_fill_b;
uniform vec4 eawr_light_scale = vec4(1.0);
// The unit's own light scale (GodotRenderer::set_light_scale), e.g. the shield flash.
instance uniform vec3 eawr_unit_light_scale = vec3(1.0);
uniform vec3 eawr_light_direction = vec3(0.0, 1.0, 0.0);
uniform vec3 eawr_light_diffuse = vec3(2.0, 1.88, 1.72);
varying vec3 eawr_vertex_diffuse;
varying vec3 eawr_tangent_light;
varying vec3 eawr_reflection;

vec3 eawr_stored_albedo(vec3 stored_rgb) {
    return stored_rgb;
}
@SKY_CUBE_UV@
void vertex() {
    mat3 model_basis = mat3(MODEL_MATRIX);
    vec3 position_world = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
    vec3 normal_model = normalize(NORMAL);
    vec3 tangent_model = normalize(TANGENT);
    vec3 binormal_model = CUSTOM0.x * tangent_model + CUSTOM0.y * normal_model
        + CUSTOM0.z * cross(normal_model, tangent_model);
    vec3 normal_world = normalize(model_basis * normal_model);
)GODOT";

inline constexpr std::string_view shader_tail = R"GODOT(    vec3 frame_tangent = model_basis * tangent_model;
    vec3 frame_binormal = model_basis * binormal_model;
    vec3 toward_light = eawr_light_direction;
    eawr_tangent_light = normalize(vec3(dot(toward_light, frame_tangent),
        dot(toward_light, frame_binormal), dot(toward_light, frame_normal)));
    vec3 toward_eye = normalize(CAMERA_POSITION_WORLD - position_world);
    eawr_reflection = normalize(2.0 * dot(toward_eye, normal_world) * normal_world - toward_eye);
    vec4 normal_h = vec4(normal_world, 1.0);
    vec3 fill = vec3(
        dot(normal_h, eawr_sph_fill_r * normal_h),
        dot(normal_h, eawr_sph_fill_g * normal_h),
        dot(normal_h, eawr_sph_fill_b * normal_h));
    eawr_vertex_diffuse = clamp(eawr_diffuse * fill * eawr_light_scale.rgb * eawr_unit_light_scale + eawr_emissive,
        0.0, 1.0);
    UV += eawr_uv_offset;
}

void fragment() {
    vec4 base = texture(BaseTexture, UV);
    vec4 normal_texel = texture(NormalTexture, UV);
@SURFACE@    vec3 normal_vector = 2.0 * (normal_texel.rgb - 0.5);
    float n_dot_l = clamp(dot(normal_vector, eawr_tangent_light), 0.0, 1.0);
    vec3 diffuse = 2.0 * surface * (n_dot_l * eawr_diffuse * eawr_light_diffuse + eawr_vertex_diffuse);
    vec3 reflection = eawr_specular * texture(eawr_sky_cube, eawr_sky_cube_uv(eawr_reflection)).rgb * normal_texel.a;
    vec3 stored_rgb = diffuse + reflection;
    ALBEDO = eawr_stored_albedo(stored_rgb);
}
)GODOT";

// The two effects' surface colour: MeshBumpReflectColorize mixes in the team colour by base alpha, the "1" effect
// does not.
inline constexpr std::string_view team_surface =
    R"GODOT(    vec3 colorization = eawr_unit_colorization.a < 0.0 ? eawr_colorization : eawr_unit_colorization.rgb;
    vec3 surface = mix(base.rgb, colorization * base.rgb, base.a);
)GODOT";
inline constexpr std::string_view plain_surface = "    vec3 surface = base.rgb;\n";

// The whole program: the head with the sky cube lookup (sky_cube.hpp), the frame normal line and the tail with the
// surface colour, each in place of its marker.
[[nodiscard]] inline std::string compose(const std::string_view frame_normal, const std::string_view surface) {
    std::string source = std::string(shader_head) + std::string(frame_normal) + std::string(shader_tail);
    const auto fill = [&source](const std::string_view marker, const std::string_view text) {
        source.replace(source.find(marker), marker.size(), std::string(text));
    };
    fill("@SKY_CUBE_UV@", sky_cube::glsl_lookup);
    fill("@SURFACE@", surface);
    return source;
}

[[nodiscard]] inline std::string_view mesh_shader(const RenderPass pass) noexcept {
    static const std::string source = compose(bump_colorize::mesh_frame_normal, team_surface);
    return pass == RenderPass::opaque ? std::string_view(source) : std::string_view{};
}

[[nodiscard]] inline std::string_view rskin_shader(const RenderPass pass) noexcept {
    static const std::string source = compose(bump_colorize::rskin_frame_normal, team_surface);
    return pass == RenderPass::opaque ? std::string_view(source) : std::string_view{};
}

[[nodiscard]] inline std::string_view untinted_mesh_shader(const RenderPass pass) noexcept {
    static const std::string source = compose(bump_colorize::mesh_frame_normal, plain_surface);
    return pass == RenderPass::opaque ? std::string_view(source) : std::string_view{};
}

// The bindings are the bump colorize ones: the same material inputs reach the pixel program.
using bump_colorize::uniforms;

// An unset NormalTexture reads (1, 1, 1, 1) in this ps_1_1 stage (UnboundSampler), unlike the ps_2_0 bump colorize program.
inline constexpr TextureBinding sampled_textures[]{
    {"NormalTexture", TexturePlaceholder::flat_normal, UnboundSampler::white}};

[[nodiscard]] inline std::optional<std::string> binding_problem(const MaterialDescription& material) {
    return bump_colorize::normal_binding_problem(material, sampled_textures[0]);
}

// The reflection vector the vertex stage writes: R = 2 (V.N) N - V for the unit toward-eye vector V and unit normal N.
[[nodiscard]] inline std::array<float, 3> reflection_vector(
    const std::array<float, 3>& toward_eye, const std::array<float, 3>& normal) noexcept {
    const float along = toward_eye[0] * normal[0] + toward_eye[1] * normal[1] + toward_eye[2] * normal[2];
    std::array<float, 3> result{};
    for (std::size_t axis = 0; axis < 3; ++axis) result[axis] = 2.0F * along * normal[axis] - toward_eye[axis];
    return result;
}

// Engine-free reference for the pixel stage on stored values, given the texture samples, the sky cube texel the
// reflection vector addresses, the clamped vertex fill colour and the interpolated tangent-space light vector.
struct PixelInputs final {
    std::array<float, 4> base{};
    std::array<float, 4> normal{};
    std::array<float, 3> colorization{};
    std::array<float, 3> diffuse{};
    std::array<float, 3> specular{};
    std::array<float, 3> light_diffuse{};
    std::array<float, 3> vertex_diffuse{};
    std::array<float, 3> tangent_light{};
    std::array<float, 3> sky{};
};

[[nodiscard]] inline std::array<float, 3> reference_pixel(const PixelInputs& in) noexcept {
    float n_dot_l = 0.0F;
    for (std::size_t axis = 0; axis < 3; ++axis) n_dot_l += 2.0F * (in.normal[axis] - 0.5F) * in.tangent_light[axis];
    n_dot_l = bindings::saturate(n_dot_l);
    std::array<float, 3> result{};
    for (std::size_t channel = 0; channel < 3; ++channel) {
        const float base = in.base[channel];
        const float surface = base + (in.colorization[channel] * base - base) * in.base[3];
        const float light = n_dot_l * in.diffuse[channel] * in.light_diffuse[channel] + in.vertex_diffuse[channel];
        result[channel] = 2.0F * surface * light + in.normal[3] * in.specular[channel] * in.sky[channel];
    }
    return result;
}

inline constexpr Family mesh_family{
    .program = "MeshBumpReflectColorize.fx",
    .technique = "sph_t2",
    .pass_name = "sph_t2_p0",
    .opaque = true,
    .transparent = false,
    .receives_shadows = true,
    .reads_sky_cube = true,
    .binding_textures = sampled_textures,
    .authored_binormals = true,
    .shader = &mesh_shader,
    .binding_problem = &binding_problem,
    .uniforms = &uniforms,
};

inline constexpr Family rskin_family{
    .program = "RSkinBumpReflectColorize.fx",
    .technique = "sph_t2",
    .pass_name = "sph_t2_p0",
    .opaque = true,
    .transparent = false,
    .receives_shadows = true,
    .reads_sky_cube = true,
    .binding_textures = sampled_textures,
    .authored_binormals = true,
    .shader = &rskin_shader,
    .binding_problem = &binding_problem,
    .uniforms = &uniforms,
};

// CEM-25: the mesh program of MeshBumpReflectColorize1.fx. No mod ships a skinned one.
inline constexpr Family untinted_mesh_family{
    .program = "MeshBumpReflectColorize1.fx",
    .technique = "sph_t2",
    .pass_name = "sph_t2_p0",
    .opaque = true,
    .transparent = false,
    .receives_shadows = true,
    .reads_sky_cube = true,
    .binding_textures = sampled_textures,
    .authored_binormals = true,
    .shader = &untinted_mesh_shader,
    .binding_problem = &binding_problem,
    .uniforms = &uniforms,
};

} // namespace eawr::presentation::godot_backend::legacy::mesh_bump_reflect_colorize
