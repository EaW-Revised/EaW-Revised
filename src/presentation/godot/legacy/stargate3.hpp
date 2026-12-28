#pragma once

#include "bindings.hpp"
#include "family.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

// stargate3.fx (CEM-31). A mod-shipped effect, not a retail one: its compiled form was read locally (owner decision, #3834)
// and is described here in our own words, nothing is copied. One rippling picture serves gate discs, suns, a planet's
// ocean and water sheets. The effect has two passes over the same triangles, both with depth writes and LESSEQUAL:
//
// 1. Opaque (ps_2_0). The ripple map is sampled at the texture coordinate times its own tiling, turned about the
//    coordinate origin by TIME x spin radians. The decoded normal (2 x texel - 1) is brought to unit length, and its x and
//    y times the strength move the coordinate (times the picture's tiling) at which the picture is sampled. No light, no
//    team colour, no light scale, no fog factor.
// 2. Added (ONE/ONE, ps_2_0). A second picture at the plain coordinate, times a lamp colour, times the cosine between the
//    tangent-space direction to a lamp and the surface normal. The lamp stands at light1Pos from the mesh's own origin, on
//    the world's axes (the effect turns the constant into object space without the translation).
//
// The mesh's own origin is its bone's, not the drawn model's. A route that uploads the bone chain baked into the vertices
// passes it as eawr_mesh_origin (the sky route, where the offset of a background planet decides which faces are lit). The
// other routes leave it at the model's origin: for the mod's gates and buildings both give the same lit faces.
//
// What the mod's models feed it: all of them author the four scalars and three textures, and none stores tangents. The
// lamp direction then has only its normal component, so the per-pixel cosine is 1 where the face looks toward the lamp and
// 0 elsewhere. All of them author light1Color as one number for a four-component parameter. The original rejects such a
// short write and keeps the declared white (S-35), so the second pass does draw. light1Pos is never authored.
//
// Both passes write the 8-bit target, so one opaque draw of clamp(first + second) is the same picture.
// Stored values throughout (docs/rendering.md).
namespace eawr::presentation::godot_backend::legacy::stargate3 {

inline constexpr std::string_view shader_source = R"GODOT(
shader_type spatial;
render_mode unshaded, fog_disabled, depth_draw_always, depth_test_default, cull_back;

// Declared for the renderer's legacy compile probe; the effect samples only its own texture parameters.
uniform sampler2D BaseTexture : filter_linear_mipmap, repeat_enable;
uniform sampler2D NormalMap_2581 : filter_linear_mipmap, repeat_enable;
uniform sampler2D TextureMap_8490 : filter_linear_mipmap, repeat_enable;
uniform sampler2D TextureMap_3384 : filter_linear_mipmap, repeat_enable;
uniform float eawr_picture_tiling = 0.1;
uniform float eawr_ripple_tiling = 0.01;
uniform float eawr_ripple_spin = 0.1;
uniform float eawr_ripple_strength = 0.1;
uniform float eawr_effect_time = 0.0;
uniform vec3 eawr_lamp_offset = vec3(100.0, 100.0, -100.0);
uniform vec3 eawr_lamp_colour = vec3(1.0);
uniform vec3 eawr_mesh_origin = vec3(0.0);
varying float eawr_facing;

vec3 eawr_stored_albedo(vec3 stored_rgb) {
    return stored_rgb;
}

void vertex() {
    mat3 model_basis = mat3(MODEL_MATRIX);
    eawr_facing = dot(normalize(model_basis * NORMAL), eawr_lamp_offset - model_basis * (VERTEX - eawr_mesh_origin));
}

void fragment() {
    float turn = eawr_effect_time * eawr_ripple_spin;
    vec2 ripple_uv = UV * eawr_ripple_tiling;
    ripple_uv = vec2(ripple_uv.x * cos(turn) - ripple_uv.y * sin(turn), ripple_uv.x * sin(turn) + ripple_uv.y * cos(turn));
    vec3 ripple = 2.0 * texture(NormalMap_2581, ripple_uv).rgb - 1.0;
    vec2 moved = UV * eawr_picture_tiling + ripple.xy / max(length(ripple), 0.000001) * eawr_ripple_strength;
    vec3 stored_rgb = texture(TextureMap_8490, moved).rgb;
    vec3 added = texture(TextureMap_3384, UV).rgb * eawr_lamp_colour;
    stored_rgb = clamp(stored_rgb + (eawr_facing > 0.0 ? added : vec3(0.0)), 0.0, 1.0);
    ALBEDO = eawr_stored_albedo(stored_rgb);
}
)GODOT";

inline constexpr std::string_view picture_tiling = "UIConst_5540";
inline constexpr std::string_view ripple_tiling = "UIConst_798";
inline constexpr std::string_view ripple_spin = "UIConst_6552";
inline constexpr std::string_view ripple_strength = "UIConst_9674";
inline constexpr float default_picture_tiling = 0.1F;
inline constexpr float default_ripple_tiling = 0.01F;
inline constexpr float default_ripple_spin = 0.1F;
inline constexpr float default_ripple_strength = 0.1F;
inline constexpr std::array<float, 3> default_lamp_position{100.0F, 100.0F, 100.0F};
inline constexpr std::array<float, 3> default_lamp_colour{1.0F, 1.0F, 1.0F};

// ps_2_0 stages: an unset texture reads (0, 0, 0, 1) (UMT-03).
inline constexpr TextureBinding sampled_textures[]{
    {"NormalMap_2581", TexturePlaceholder::flat_normal, UnboundSampler::black_opaque},
    {"TextureMap_8490", TexturePlaceholder::black, UnboundSampler::black_opaque},
    {"TextureMap_3384", TexturePlaceholder::black, UnboundSampler::black_opaque}};

[[nodiscard]] inline std::string_view shader(const RenderPass pass) noexcept {
    return pass == RenderPass::opaque ? shader_source : std::string_view{};
}

// S-35: a write of fewer components than the effect declares is rejected and the declared default stays, so a number
// authored for a lamp vector is accepted here and not read.
[[nodiscard]] inline std::optional<std::string> lamp_problem(const MaterialDescription& material, const std::string_view name) {
    if (bindings::count(material, name) == 1) {
        const assets::ParameterValue& value = bindings::find(material, name)->value;
        if (std::holds_alternative<float>(value) || std::holds_alternative<std::int32_t>(value)) return std::nullopt;
    }
    return bindings::vector_problem(material, name);
}

[[nodiscard]] inline std::optional<std::string> binding_problem(const MaterialDescription& material) {
    for (const std::string_view name : {picture_tiling, ripple_tiling, ripple_spin, ripple_strength,
             std::string_view("eawr_effect_time")}) {
        if (auto problem = bindings::scalar_problem(material, name)) return problem;
    }
    for (const std::string_view name : {std::string_view("light1Pos"), std::string_view("light1Color")}) {
        if (auto problem = lamp_problem(material, name)) return problem;
    }
    if (auto problem = bindings::vector_problem(material, "eawr_mesh_origin")) return problem;
    for (const TextureBinding& binding : sampled_textures) {
        if (auto problem = sampler_problem(material, binding)) return problem;
    }
    return std::nullopt;
}

// light1Pos has three components: a vector of three or four supplies them.
[[nodiscard]] inline std::array<float, 3> lamp_position(const MaterialDescription& material) {
    const auto value = bindings::vector_or(material, "light1Pos",
        {default_lamp_position[0], default_lamp_position[1], default_lamp_position[2], 0.0F});
    return {value[0], value[1], value[2]};
}

// light1Color has four components: only a vector of four supplies them.
[[nodiscard]] inline std::array<float, 3> lamp_colour(const MaterialDescription& material) {
    const MaterialBinding* binding = bindings::find(material, "light1Color");
    const auto* four = binding == nullptr ? nullptr : std::get_if<assets::Vec4f>(&binding->value);
    return four == nullptr ? default_lamp_colour : std::array<float, 3>{four->x, four->y, four->z};
}

[[nodiscard]] inline std::vector<Uniform> uniforms(const MaterialDescription& material) {
    const auto lamp = lamp_position(material);
    const auto origin = bindings::vector_or(material, "eawr_mesh_origin", {0.0F, 0.0F, 0.0F, 0.0F});
    return {
        {"eawr_picture_tiling", bindings::scalar_or(material, picture_tiling, default_picture_tiling)},
        {"eawr_ripple_tiling", bindings::scalar_or(material, ripple_tiling, default_ripple_tiling)},
        {"eawr_ripple_spin", bindings::scalar_or(material, ripple_spin, default_ripple_spin)},
        {"eawr_ripple_strength", bindings::scalar_or(material, ripple_strength, default_ripple_strength)},
        {"eawr_effect_time", bindings::scalar_or(material, "eawr_effect_time", 0.0F)},
        // Source axes (x, y, z up) to render axes.
        {"eawr_lamp_offset", std::array<float, 3>{lamp[0], lamp[2], -lamp[1]}},
        {"eawr_lamp_colour", lamp_colour(material)},
        {"eawr_mesh_origin", std::array<float, 3>{origin[0], origin[2], -origin[1]}},
    };
}

// A ripple that does not turn or does not move the picture needs no clock.
[[nodiscard]] inline bool reads_effect_time(const MaterialDescription& material) {
    return bindings::scalar_or(material, ripple_spin, default_ripple_spin) != 0.0F
        && bindings::scalar_or(material, ripple_strength, default_ripple_strength) != 0.0F;
}

// Engine-free references: where the ripple map and the picture are sampled, and the stored result.
[[nodiscard]] inline std::array<float, 2> reference_ripple_uv(
    const std::array<float, 2>& uv, const float tiling, const float spin, const float time) noexcept {
    const float turn = time * spin;
    const float x = uv[0] * tiling;
    const float y = uv[1] * tiling;
    return {x * std::cos(turn) - y * std::sin(turn), x * std::sin(turn) + y * std::cos(turn)};
}

[[nodiscard]] inline std::array<float, 2> reference_picture_uv(const std::array<float, 2>& uv, const float tiling,
    const std::array<float, 3>& ripple_texel, const float strength) noexcept {
    const std::array<float, 3> ripple{
        2.0F * ripple_texel[0] - 1.0F, 2.0F * ripple_texel[1] - 1.0F, 2.0F * ripple_texel[2] - 1.0F};
    const float length = std::sqrt(ripple[0] * ripple[0] + ripple[1] * ripple[1] + ripple[2] * ripple[2]);
    const float scale = strength / (length > 0.000001F ? length : 0.000001F);
    return {uv[0] * tiling + ripple[0] * scale, uv[1] * tiling + ripple[1] * scale};
}

[[nodiscard]] inline std::array<float, 3> reference_pixel(const std::array<float, 3>& picture,
    const std::array<float, 3>& added, const std::array<float, 3>& lamp, const float facing) noexcept {
    std::array<float, 3> result{};
    for (std::size_t channel = 0; channel < 3; ++channel)
        result[channel] = bindings::saturate(picture[channel] + (facing > 0.0F ? added[channel] * lamp[channel] : 0.0F));
    return result;
}

inline constexpr Family family{
    .program = "stargate3.fx",
    .technique = "Complete",
    .pass_name = "ambient",
    .opaque = true,
    .transparent = false,
    .receives_shadows = false,
    .samples_base_texture = false,
    .binding_textures = sampled_textures,
    .shader = &shader,
    .binding_problem = &binding_problem,
    .uniforms = &uniforms,
};

} // namespace eawr::presentation::godot_backend::legacy::stargate3
