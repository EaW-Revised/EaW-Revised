#pragma once

#include "bindings.hpp"
#include "family.hpp"
#include "mesh_additive.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

// MeshHeat.fx t0/t0_p0 (#8037; CEM-24), the DX8 technique every shipped copy of the effect carries. Behaviour read from the
// compiled effect (tools/shaders/d3d9_bytecode.py and the corpus descriptor), described in our own words:
//
// Vertex stage (vs_1_1). The position goes through the world-view-projection with no lighting and no fog (the fog output is
// constant); the first texture coordinate is the vertex UV + TIME x UVScrollRate.xy (UVScrollRate is a float2); the vertex
// colour passes through.
//
// Pixel stage (ps_1_1). RGB is the DistortionTexture texel as it is, alpha is the vertex colour alpha. Declared states:
// AlphaBlendEnable TRUE with SRCALPHA / INVSRCALPHA, ZWriteEnable FALSE, ZFunc LESSEQUAL, no alpha test. The texel is not a
// colour: the pass names the engine's heat render phase, which draws into the distortion map (a neutral clear that the
// scene-heat step reads as a signed screen offset, docs/rendering.md), so blending by the vertex alpha moves the map from
// neutral toward the texel. The particle heat path reads the same map the same way: red and green are a signed offset,
// 2 (texel - 0.5), at most `distortion_amount` of the screen. The viewer has no separate map; like the particle heat
// adapter it replaces the covered pixel with the offset scene sample. The screen copy predates the transparent pass, so a
// full replacement would erase transparent surfaces already drawn behind the heat mesh (a glass tank's liquid); the blend
// weight is therefore the vertex alpha times the offset magnitude (at most 1), so a neutral texel leaves the pixel as
// drawn and only the distorted part is replaced (the texture alpha is not read here, unlike particle heat).
//
// Not reproduced: the viewer draws it in the transparent pass, where the scene bloom source includes it (the same known
// difference as the particle heat), and the HeatDistortion setting that skips particle heat does not yet gate it.
// Colour policy: the offset scene sample is a stored value (docs/rendering.md).
namespace eawr::presentation::godot_backend::legacy::mesh_heat {

// The largest offset as a fraction of the screen; equal to GodotParticleBackend::heat_distortion_amount, both read the
// same distortion map.
inline constexpr float distortion_amount = 0.01F;

inline constexpr std::string_view shader_source = R"GODOT(
shader_type spatial;
render_mode unshaded, fog_disabled, blend_mix, depth_draw_never, depth_test_default, cull_back;

// Declared for the renderer's legacy compile probe; the pass samples only DistortionTexture.
uniform sampler2D BaseTexture : filter_linear_mipmap, repeat_enable;
uniform sampler2D DistortionTexture : filter_linear_mipmap, repeat_enable;
uniform sampler2D eawr_scene : hint_screen_texture, filter_linear, repeat_disable;
uniform vec2 eawr_uv_scroll_rate = vec2(0.0);
uniform float eawr_effect_time = 0.0;
uniform float eawr_distortion_amount = 0.01;
varying vec2 eawr_scrolled_uv;

void vertex() {
    // Unwrapped; the sampler's repeat addressing wraps it per sample.
    eawr_scrolled_uv = UV + eawr_effect_time * eawr_uv_scroll_rate;
}

void fragment() {
    vec2 distort = 2.0 * (texture(DistortionTexture, eawr_scrolled_uv).xy - vec2(0.5));
    float weight = clamp(COLOR.a, 0.0, 1.0);
    ALBEDO = texture(eawr_scene, SCREEN_UV + weight * eawr_distortion_amount * distort).rgb;
    ALPHA = weight * min(length(distort), 1.0);
}
)GODOT";

[[nodiscard]] inline std::string_view shader(const RenderPass pass) noexcept {
    return pass == RenderPass::transparent ? shader_source : std::string_view{};
}

inline constexpr TextureBinding sampled_textures[]{{"DistortionTexture", TexturePlaceholder::black}};

[[nodiscard]] inline std::optional<std::string> binding_problem(const MaterialDescription& material) {
    if (auto problem = bindings::vector_problem(material, "UVScrollRate")) return problem;
    if (auto problem = bindings::scalar_problem(material, "eawr_effect_time")) return problem;
    const std::size_t count = bindings::count(material, "DistortionTexture");
    if (count == 0) return std::string("binds no DistortionTexture; a heat mesh without it would draw black");
    if (count > 1) return std::string("binds DistortionTexture more than once");
    if (!std::holds_alternative<std::string>(bindings::find(material, "DistortionTexture")->value)) {
        return std::string("binds DistortionTexture as a value that is not a texture");
    }
    return std::nullopt;
}

[[nodiscard]] inline std::vector<Uniform> uniforms(const MaterialDescription& material) {
    const auto rate = bindings::vector_or(material, "UVScrollRate", mesh_additive::default_uv_scroll_rate);
    return {{"eawr_uv_scroll_rate", std::array<float, 2>{rate[0], rate[1]}},
        {"eawr_effect_time", bindings::scalar_or(material, "eawr_effect_time", 0.0F)},
        {"eawr_distortion_amount", distortion_amount}};
}

// Engine-free reference for the pixel stage: the screen-space offset a texel and a vertex alpha produce, and the weight the
// offset scene sample is blended with (vertex alpha x offset magnitude, at most 1).
struct Distortion final {
    std::array<float, 2> offset{};
    float weight{};
};

[[nodiscard]] constexpr Distortion reference_distortion(const std::array<float, 2>& texel_rg, const float vertex_alpha) noexcept {
    const float weight = vertex_alpha < 0.0F ? 0.0F : (vertex_alpha > 1.0F ? 1.0F : vertex_alpha);
    const float dx = 2.0F * (texel_rg[0] - 0.5F);
    const float dy = 2.0F * (texel_rg[1] - 0.5F);
    const float magnitude = std::sqrt(dx * dx + dy * dy);
    return {{weight * distortion_amount * dx, weight * distortion_amount * dy}, weight * (magnitude < 1.0F ? magnitude : 1.0F)};
}

inline constexpr Family family{
    .program = "MeshHeat.fx",
    .technique = "t0",
    .pass_name = "t0_p0",
    .opaque = false,
    .transparent = true,
    .receives_shadows = false,
    .binding_textures = sampled_textures,
    .shader = &shader,
    .binding_problem = &binding_problem,
    .uniforms = &uniforms,
};

} // namespace eawr::presentation::godot_backend::legacy::mesh_heat
