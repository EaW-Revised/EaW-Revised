#pragma once

#include "bump_colorize.hpp"

#include <optional>
#include <string>
#include <string_view>

// MeshBumpSpecColorize.fx sph_t2/sph_t2_p0 (CEM-26; #9949), a mod-shipped effect: the bump colorize program whose
// highlight takes its colour from GlossTexture.rgb instead of the material Specular, saturated before it is added.
// The vertex stage, the team colour, the sun and the fill are bump_colorize's, so the source is derived from it.
namespace eawr::presentation::godot_backend::legacy::mesh_bump_spec_colorize {

inline constexpr std::string_view base_sampler =
    "uniform sampler2D BaseTexture : filter_linear_mipmap, repeat_enable;";
inline constexpr std::string_view bump_highlight =
    "eawr_light_specular * eawr_specular * pow(n_dot_h, 16.0) * normal_texel.a";
static_assert(bump_colorize::shader_head.find(base_sampler) != std::string_view::npos
    && bump_colorize::shader_head.find(base_sampler) == bump_colorize::shader_head.rfind(base_sampler));
static_assert(bump_colorize::shader_tail.find(bump_highlight) != std::string_view::npos
    && bump_colorize::shader_tail.find(bump_highlight) == bump_colorize::shader_tail.rfind(bump_highlight));

[[nodiscard]] inline std::string_view shader(const RenderPass pass) noexcept {
    if (pass != RenderPass::opaque) return {};
    static const std::string source = [] {
        std::string text(bump_colorize::mesh_shader(RenderPass::opaque));
        text.replace(text.find(bump_highlight), bump_highlight.size(),
            "clamp(eawr_light_specular * texture(GlossTexture, UV).rgb * pow(n_dot_h, 16.0) * normal_texel.a, 0.0, 1.0)");
        text.insert(text.find(base_sampler) + base_sampler.size(),
            "\nuniform sampler2D GlossTexture : filter_linear_mipmap, repeat_enable;");
        return text;
    }();
    return source;
}

// An unset NormalTexture or GlossTexture reads (0, 0, 0, 1) in this ps_2_0 stage (UnboundSampler).
inline constexpr TextureBinding sampled_textures[]{
    {"NormalTexture", TexturePlaceholder::flat_normal, UnboundSampler::black_opaque},
    {"GlossTexture", TexturePlaceholder::black, UnboundSampler::black_opaque}};

[[nodiscard]] inline std::optional<std::string> binding_problem(const MaterialDescription& material) {
    if (auto problem = bump_colorize::normal_binding_problem(material, sampled_textures[0])) return problem;
    return sampler_problem(material, sampled_textures[1]);
}

inline constexpr Family family{
    .program = "MeshBumpSpecColorize.fx",
    .technique = "sph_t2",
    .pass_name = "sph_t2_p0",
    .opaque = true,
    .transparent = false,
    .receives_shadows = true,
    .binding_textures = sampled_textures,
    .authored_binormals = true,
    .shader = &shader,
    .binding_problem = &binding_problem,
    .uniforms = &bump_colorize::uniforms, // the material Specular is carried and unread
};

} // namespace eawr::presentation::godot_backend::legacy::mesh_bump_spec_colorize
