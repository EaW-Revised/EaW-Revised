#pragma once

#include "dx8_mesh.hpp"
#include "mesh_additive.hpp"

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// MeshAlphaScroll.fx in its two compiled forms (CEM-17). Both are the shared alpha program (dx8_mesh.hpp) with the first texture
// coordinate at UV + TIME x UVScrollRate.xy (a float2 with initializer (0, 0)) and the SRCALPHA/INVSRCALPHA state without
// depth writes. The time term reads the scene's effect clock like the scrolling additive families.
//
// The stock file has one technique, sph_t1, without programs: RGB = 2 D.rgb x base.rgb, alpha base.a x D.a. It declares Specular
// but adds no highlight. Some mods ship a file with a programmable sph_t0 in front, which adds the highlight S of the shared
// alpha program: that form is the family `lit`, under a project label that scene::compiled_effect_alias chooses by the mounted
// file's fingerprint (docs/behaviour/checked-effects.md).
namespace eawr::presentation::godot_backend::legacy::mesh_alpha_scroll {

inline constexpr std::string_view scroll_declarations =
    "uniform vec2 eawr_uv_scroll_rate = vec2(0.0);\nuniform float eawr_effect_time = 0.0;\n";
inline constexpr std::string_view scroll_vertex_line = "    UV += eawr_effect_time * eawr_uv_scroll_rate;\n";

[[nodiscard]] inline std::string with_scroll(std::string source) {
    const auto insert_before = [&source](const std::string_view anchor, const std::string_view text) {
        const auto at = source.find(anchor);
        if (at != std::string::npos) source.insert(at, text);
    };
    insert_before("uniform vec3 eawr_emissive", scroll_declarations);
    insert_before("    eawr_vertex_specular = clamp(", scroll_vertex_line);
    return source;
}

[[nodiscard]] inline std::string without_highlight(std::string source) {
    constexpr std::string_view term = " + eawr_vertex_specular";
    const auto at = source.find(term);
    if (at != std::string::npos) source.erase(at, term.size());
    return source;
}

[[nodiscard]] inline std::string scrolling_alpha() {
    return with_scroll(dx8_mesh::compose(dx8_mesh::alpha_modes, false,
        dx8_mesh::diffuse_rgba, dx8_mesh::material_alpha_line, dx8_mesh::batch_mesh_alpha_pixel));
}

[[nodiscard]] inline std::string_view shader(const RenderPass pass) noexcept {
    static const std::string source = without_highlight(scrolling_alpha());
    return pass == RenderPass::transparent ? std::string_view(source) : std::string_view{};
}

[[nodiscard]] inline std::string_view lit_shader(const RenderPass pass) noexcept {
    static const std::string source = scrolling_alpha();
    return pass == RenderPass::transparent ? std::string_view(source) : std::string_view{};
}

[[nodiscard]] inline std::optional<std::string> binding_problem(const MaterialDescription& material) {
    if (auto problem = dx8_mesh::colour_problem(material)) return problem;
    if (auto problem = bindings::vector_problem(material, "UVScrollRate")) return problem;
    return bindings::scalar_problem(material, "eawr_effect_time");
}

[[nodiscard]] inline std::vector<Uniform> uniforms(const MaterialDescription& material) {
    std::vector<Uniform> result = dx8_mesh::alpha_uniforms(material);
    const auto rate = bindings::vector_or(material, "UVScrollRate", mesh_additive::default_uv_scroll_rate);
    result.push_back({"eawr_uv_scroll_rate", std::array<float, 2>{rate[0], rate[1]}});
    result.push_back({"eawr_effect_time", bindings::scalar_or(material, "eawr_effect_time", 0.0F)});
    return result;
}

inline constexpr Family family{
    .program = "MeshAlphaScroll.fx",
    .technique = "sph_t1",
    .pass_name = "sph_t1_p0",
    .opaque = false,
    .transparent = true,
    .receives_shadows = false,
    .cloud_terms = cloud_layer_source::Terms::base_colour,
    .shader = &shader,
    .binding_problem = &binding_problem,
    .uniforms = &uniforms,
};

inline constexpr Family lit_family{
    .program = "MeshAlphaScrollLit.fx",
    .technique = "sph_t0",
    .pass_name = "sph_t0_p0",
    .opaque = false,
    .transparent = true,
    .receives_shadows = false,
    .cloud_terms = cloud_layer_source::Terms::base_colour,
    .shader = &lit_shader,
    .binding_problem = &binding_problem,
    .uniforms = &uniforms,
};

} // namespace eawr::presentation::godot_backend::legacy::mesh_alpha_scroll
