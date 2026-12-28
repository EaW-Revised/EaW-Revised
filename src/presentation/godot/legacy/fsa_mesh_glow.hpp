#pragma once

#include "dx8_mesh.hpp"

#include <string>
#include <string_view>

// FSAMeshGlow.fx sph_t0/sph_t0_p0 (CEM-28), a mod-shipped effect: the BatchMeshGloss program whose highlight is replaced by
// a constant glow, the material Specular masked by the base alpha, whatever the sun does. The source is derived from it.
namespace eawr::presentation::godot_backend::legacy::fsa_mesh_glow {

inline constexpr std::string_view sun_highlight = "clamp(eawr_specular * highlight * eawr_light_specular, 0.0, 1.0)";
static_assert(dx8_mesh::vertex_tail.find(sun_highlight) != std::string_view::npos
    && dx8_mesh::vertex_tail.find(sun_highlight) == dx8_mesh::vertex_tail.rfind(sun_highlight));

[[nodiscard]] inline std::string_view shader(const RenderPass pass) noexcept {
    if (pass != RenderPass::opaque) return {};
    static const std::string source = [] {
        std::string text(dx8_mesh::batch_mesh_gloss_shader(RenderPass::opaque));
        text.replace(text.find(sun_highlight), sun_highlight.size(), "clamp(eawr_specular, 0.0, 1.0)");
        return text;
    }();
    return source;
}

inline constexpr Family family{
    .program = "FSAMeshGlow.fx",
    .technique = "sph_t0",
    .pass_name = "sph_t0_p0",
    .opaque = true,
    .transparent = false,
    .receives_shadows = true,
    .shader = &shader,
    .binding_problem = &dx8_mesh::colour_problem,
    .uniforms = &dx8_mesh::gloss_uniforms,
};

} // namespace eawr::presentation::godot_backend::legacy::fsa_mesh_glow
