#pragma once

#include "mesh_additive.hpp"

// MT-07: a mounted MeshAdditive effect may declare anisotropic filtering on its sampler (a mod's does; the stock one is
// linear). The original hands those states to the device (S-31), so this variant differs from mesh_additive in the sampler
// hint alone; the level is the render profile's, as for every anisotropic effect sampler here.
namespace eawr::presentation::godot_backend::legacy::mesh_additive_anisotropic {

inline constexpr std::string_view linear_hint = "uniform sampler2D BaseTexture : filter_linear_mipmap, repeat_enable;";
inline constexpr std::size_t hint_offset = mesh_additive::shader_source.find(linear_hint);
static_assert(hint_offset != std::string_view::npos);

[[nodiscard]] inline std::string_view shader(const RenderPass pass) noexcept {
    if (pass != RenderPass::transparent) return {};
    static const std::string source = [] {
        std::string result(mesh_additive::shader_source);
        result.replace(hint_offset, linear_hint.size(),
            "uniform sampler2D BaseTexture : filter_linear_mipmap_anisotropic, repeat_enable;");
        return result;
    }();
    return source;
}

inline constexpr Family family{
    .program = "MeshAdditive.fx",
    .technique = "t0_anisotropic",
    .pass_name = "t0_p0",
    .opaque = false,
    .transparent = true,
    .receives_shadows = false,
    .shader = &shader,
    .binding_problem = &mesh_additive::binding_problem,
    .uniforms = &mesh_additive::uniforms,
};

} // namespace eawr::presentation::godot_backend::legacy::mesh_additive_anisotropic
